/* ============================================================================
 *  annotate.c —— 标注菜单 / 参数对话框 / 插件异步调用与结果落地
 * ----------------------------------------------------------------------------
 *  这里不碰 CUI 的绘制细节（菜单与对话框都是 CUI 公开控件），也不碰备注树
 *  （写完内容后调用 cui_logview_view_annotation_set_card[_ranges]）。它只做：
 *
 *    1) 按插件注册表（lua_plugin.h 后台扫描所得）里 @type 含 annotate 的插件
 *       构建多级菜单：@menu:annotate "a/b/项":"函数名" 按 '/' 拆层级；内置的
 *       "手写标注"永远排在菜单第一位（图标 CUI_ICON_PENCIL），其余插件菜单项
 *       用 CUI_ICON_PACKAGE；父菜单（不可直接执行）用 CUI_ICON_FOLDER。
 *    2) 选中菜单项后：先把当前生效值凑齐——普通 @param 取"设置 → 插件参数…"
 *       保存到 plugins.json 的值（缺省用 @param 默认值），没有对话框；带 temp
 *       标记的临时参数如果当前 Lua 虚拟机里还没记录，则先弹询问对话框（只问
 *       缺的那些），确认后用于本次调用（随 VM 记录，失败弹窗可一键重置重填）。
 *    3) 首次需要建 VM / 加载脚本模块时，先弹 loading 框并让它上屏数帧，再分帧
 *       执行 VM 创建与模块加载（PREP），随后异步读取选区原文
 *       （cui_logview_view_read_range），经 lua_plugin_call_async 放进 sys.task
 *       协程执行，每帧 tick 推进并显示等待对话框；结果按三种约定落地：
 *          · nil               → 失败提示（有临时参数的插件附「重置临时参数」）
 *          · 字符串            → 标注卡片 + 整段波浪线（与旧卡片标记区间相交时
 *                                自动移除旧卡片，普通备注不受影响）
 *          · 字符串 + 区间数组 → 区间 [起始偏移, 长度] 加上选区起点换成绝对
 *                                字节坐标，再 set_card_ranges
 *    4) 内置"手写标注"（不依赖任何插件文件）：直接弹多行输入框写卡片。
 *
 *  插件返回约定与头部/参数语法见 lua/Plugin.md。线程约定：只在 UI 线程调用。
 * ==========================================================================*/
#include "annotate.h"

#include "lua_plugin.h"
#include "plugin_settings.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* ============================================================================
 *  一、小工具
 * ==========================================================================*/
static void ann_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) { dst[0] = 0; return; }
    snprintf(dst, cap, "%s", src);
}

static bool ann_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == *b;
}

static void ann_release_request(annot_session *s) {
    if (!s) return;
    if (s->request && s->view) cui_logview_view_annotation_cancel(s->view, s->request);
    s->request = 0;
}

/* 失败：关掉参数/输入/等待对话框，改弹失败提示。 */
static void ann_fail(annot_session *s, const char *fmt, ...) {
    if (!s) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->error, sizeof s->error, fmt, ap);
    va_end(ap);
    s->running = false;
    s->stage = ANNOT_STAGE_NONE;
    s->cancel_pending = false;
    s->dialog_open = false;
    s->open = false;
    s->error_open = true;
    ann_release_request(s);
}

static void ann_card_error(cui_logview_status st, char *err, size_t errcap) {
    const char *why = st == CUI_LOGVIEW_LIMIT ? "标注内容超过上限"
                    : st == CUI_LOGVIEW_NOMEM ? "内存不足"
                    : st == CUI_LOGVIEW_RANGE ? "选区范围无效"
                    : st == CUI_LOGVIEW_INVALID ? "标注内容或标记区间无效"
                    : "标注失败";
    snprintf(err, errcap, "%s（%d）", why, (int)st);
}

/* 新建卡片。ranges 是插件返回的相对选区起点的 [offset, length]；为 NULL /
 * range_count=0 时整段选中文本画波浪线。成功返回 true。 */
static bool ann_create_card(annot_session *s, const char *text,
                            const lua_plugin_range *ranges, size_t range_count,
                            char *err, size_t errcap) {
    if (!s || !s->view) {
        snprintf(err, errcap, "目标视图不可用");
        return false;
    }
    if (!text || !text[0]) {
        snprintf(err, errcap, "插件返回了空的标注内容");
        return false;
    }
    static const size_t k_max_ranges = 256;
    if (range_count > k_max_ranges) {
        snprintf(err, errcap, "标记区间过多（最多 256 个）");
        return false;
    }
    cui_logview_annotation_range abs_ranges[256];
    if (range_count) {
        uint64_t span = s->end > s->start ? s->end - s->start : 0;
        for (size_t i = 0; i < range_count; i++) {
            long long off = ranges[i].offset;
            long long len = ranges[i].length;
            if (off < 0 || len <= 0 || (uint64_t)off >= span ||
                (uint64_t)len > span - (uint64_t)off) {
                snprintf(err, errcap, "标记区间超出选中文本范围（第 %d 个）", (int)i + 1);
                return false;
            }
            abs_ranges[i].start = s->start + (uint64_t)off;
            abs_ranges[i].end = abs_ranges[i].start + (uint64_t)len;
        }
    }
    uint64_t id = s->next_id ? s->next_id + 1 : (((uint64_t)GetTickCount64() << 8) | 1u);
    if (!id) id = 1;
    for (int tries = 0; tries < 64; tries++, id++) {
        cui_logview_annotation_card tmp;
        if (!cui_logview_view_annotation_card_get(s->view, id, &tmp)) break;
    }
    cui_logview_status st;
    if (range_count) {
        st = cui_logview_view_annotation_set_card_ranges(s->view, id, s->start, s->end,
                                                        text, NULL, abs_ranges, range_count);
    } else {
        st = cui_logview_view_annotation_set_card(s->view, id, s->start, s->end, text, NULL);
    }
    if (st != CUI_LOGVIEW_OK) {
        ann_card_error(st, err, errcap);
        return false;
    }
    s->next_id = id;
    return true;
}

/* ============================================================================
 *  二、菜单树（按注册表里 annotate 类型的 @menu 条目构建）
 * ==========================================================================*/
static int ann_child_get(annot_session *s, int *first, const char *label) {
    int prev = -1;
    for (int n = *first; n >= 0; n = s->nodes[n].next_sibling) {
        if (strcmp(s->nodes[n].label, label) == 0) return n;
        prev = n;
    }
    if (s->node_count >= ANNOT_MENU_NODES_MAX) return -1;
    int idx = s->node_count++;
    annot_menu_node *nd = &s->nodes[idx];
    memset(nd, 0, sizeof *nd);
    ann_copy(nd->label, sizeof nd->label, label);
    nd->first_child = -1;
    nd->next_sibling = -1;
    nd->cmd = -1;
    if (prev >= 0) s->nodes[prev].next_sibling = idx;
    else *first = idx;
    return idx;
}

static void ann_add_path(annot_session *s, const char *path, int cmd) {
    if (!s || !path || !path[0]) return;
    int *first = &s->root_first;
    int last = -1;
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        const char *b = p;
        const char *e = p + n;
        while (b < e && (*b == ' ' || *b == '\t')) b++;
        while (e > b && (e[-1] == ' ' || e[-1] == '\t')) e--;
        char seg[ANNOT_MENU_LABEL_CAP];
        size_t sn = (size_t)(e - b);
        if (sn >= sizeof seg) sn = sizeof seg - 1;
        memcpy(seg, b, sn);
        seg[sn] = 0;
        if (sn) {
            int node = ann_child_get(s, first, seg);
            if (node < 0) return;
            last = node;
            first = &s->nodes[node].first_child;
        }
        if (!slash) break;
        p = slash + 1;
    }
    if (last >= 0) s->nodes[last].cmd = cmd;
}

static int ann_add_command(annot_session *s, const lua_plugin *plugin,
                           const char *path, const char *action) {
    if (s->cmd_count >= ANNOT_MENU_CMDS_MAX) return -1;
    int cmd = s->cmd_count++;
    s->cmds[cmd].plugin = plugin;
    ann_copy(s->cmds[cmd].action, sizeof s->cmds[cmd].action, action ? action : "");
    ann_add_path(s, path, cmd);
    return cmd;
}

static void ann_build_menu(annot_session *s) {
    s->node_count = 0;
    s->root_first = -1;
    s->cmd_count = 0;
    s->menu_built = true;
    /* 内置"手写标注"不依赖插件文件，永远排在菜单第一位。 */
    ann_add_command(s, NULL, "手写标注", "");
    int count = lua_plugin_registry_count();
    for (int i = 0; i < count; i++) {
        const lua_plugin *pl = lua_plugin_registry_at(i);
        if (!pl || !pl->type_annotate) continue;
        for (int m = 0; m < pl->menu_count; m++) {
            const lua_plugin_menu *mn = &pl->menus[m];
            if (mn->type[0] && !ann_ieq(mn->type, "annotate")) continue;
            if (!mn->path[0] || !mn->action[0]) continue;
            ann_add_command(s, pl, mn->path, mn->action);
        }
    }
}

/* 递归画一层菜单；返回被选中的 cmd 下标，-1 表示本帧没有点中。 */
static int ann_render_nodes(cui_ctx *ui, annot_session *s, int first) {
    for (int n = first; n >= 0; n = s->nodes[n].next_sibling) {
        annot_menu_node *nd = &s->nodes[n];
        if (nd->first_child >= 0) {
            /* 父菜单只负责展开子项、不能直接执行 → 文件夹图标 */
            const cui_menu_submenu_opts so = { .icon = CUI_ICON_FOLDER };
            if (cui_menu_submenu_begin(ui, nd->label, &so)) {
                int hit = ann_render_nodes(ui, s, nd->first_child);
                cui_menu_submenu_end(ui);
                if (hit >= 0) return hit;
            }
        } else {
            /* 内置"手写标注"（plugin == NULL）用铅笔，其余插件菜单项用包裹 */
            const char *icon = (nd->cmd >= 0 && !s->cmds[nd->cmd].plugin)
                                   ? CUI_ICON_PENCIL : CUI_ICON_PACKAGE;
            if (cui_menu_item(ui, nd->label, .icon = icon) && nd->cmd >= 0)
                return nd->cmd;
        }
    }
    return -1;
}

/* ============================================================================
 *  三、参数初始化 / 校验 / 发起调用
 * ==========================================================================*/
/* 把当前生效值填满 param_values：临时参数取当前 Lua VM 里的记录（可能还缺），
 * 普通参数取"设置 → 插件参数…"保存的 plugins.json，没有再用 @param 默认值。 */
static void ann_collect_values(annot_session *s, const lua_plugin *pl) {
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_values[i][0] = 0;
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
        const lua_plugin_param *pr = &pl->params[i];
        char v[LP_PARAM_VALUE_CAP];
        v[0] = 0;
        bool got = pr->temporary ? lua_plugin_temp_get(pl, pr->name, v, sizeof v)
                                 : plugin_settings_get(pl, pr->name, v, sizeof v);
        if (!got) lua_plugin_param_default_text(pr, v, sizeof v);
        snprintf(s->param_values[i], sizeof s->param_values[i], "%s", v);
    }
}

/* 打开临时参数询问对话框：只把当前 VM 里还缺的临时参数设为"要编辑"，
 * 初值取 @param 的 default（没有就是空串 / 0 / false / 枚举首项）。 */
static void ann_init_temp_dialog(annot_session *s, const lua_plugin *pl, const bool *missing) {
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_ask[i] = false;
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
        if (!missing[i]) continue;
        const lua_plugin_param *pr = &pl->params[i];
        s->param_ask[i] = true;
        snprintf(s->param_ids[i], sizeof s->param_ids[i], "annot.temp.%d", i);
        char def[LP_PARAM_VALUE_CAP];
        lua_plugin_param_default_text(pr, def, sizeof def);
        s->param_values[i][0] = 0;
        s->param_numbers[i] = 0;
        s->param_bools[i] = false;
        s->param_enums[i] = 0;
        switch (pr->type) {
        case LP_PARAM_STR:
            snprintf(s->param_values[i], sizeof s->param_values[i], "%s", def);
            break;
        case LP_PARAM_ENUM:
            for (int j = 0; j < pr->enum_count; j++) {
                if (strcmp(pr->enum_values[j], def) == 0) { s->param_enums[i] = j; break; }
            }
            break;
        case LP_PARAM_INT:
        case LP_PARAM_FLOAT: {
            char *end = NULL;
            double v = strtod(def, &end);
            if (end && end != def) s->param_numbers[i] = v;
            break;
        }
        case LP_PARAM_BOOL:
            s->param_bools[i] = strcmp(def, "true") == 0;
            break;
        }
    }
}

/* 把临时参数对话框里的值校验并规范化回 param_values。校验失败把原因写进
 * s->error 并返回 false，对话框保持打开。未被询问的参数（普通参数 / 已有记录的
 * 临时参数）保持 ann_collect_values 填好的生效值不动。 */
static bool ann_params_prepare(annot_session *s, const lua_plugin *pl) {
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
        if (!s->param_ask[i]) continue;
        const lua_plugin_param *pr = &pl->params[i];
        const char *label = pr->desc[0] ? pr->desc : pr->name;
        char candidate[LP_PARAM_VALUE_CAP];
        switch (pr->type) {
        case LP_PARAM_STR:
            snprintf(candidate, sizeof candidate, "%s", s->param_values[i]);
            break;
        case LP_PARAM_ENUM: {
            int idx = s->param_enums[i];
            if (idx < 0 || idx >= pr->enum_count) idx = 0;
            s->param_enums[i] = idx;
            snprintf(candidate, sizeof candidate, "%s",
                     pr->enum_count ? pr->enum_values[idx] : "");
            break;
        }
        case LP_PARAM_INT:
            if (pr->has_min && s->param_numbers[i] < pr->min_val) {
                snprintf(s->error, sizeof s->error, "参数「%s」不能小于 %.0f", label, pr->min_val);
                return false;
            }
            if (pr->has_max && s->param_numbers[i] > pr->max_val) {
                snprintf(s->error, sizeof s->error, "参数「%s」不能大于 %.0f", label, pr->max_val);
                return false;
            }
            snprintf(candidate, sizeof candidate, "%lld", (long long)s->param_numbers[i]);
            break;
        case LP_PARAM_FLOAT:
            if (pr->has_min && s->param_numbers[i] < pr->min_val) {
                snprintf(s->error, sizeof s->error, "参数「%s」不能小于 %g", label, pr->min_val);
                return false;
            }
            if (pr->has_max && s->param_numbers[i] > pr->max_val) {
                snprintf(s->error, sizeof s->error, "参数「%s」不能大于 %g", label, pr->max_val);
                return false;
            }
            snprintf(candidate, sizeof candidate, "%.17g", s->param_numbers[i]);
            break;
        case LP_PARAM_BOOL:
            snprintf(candidate, sizeof candidate, "%s", s->param_bools[i] ? "true" : "false");
            break;
        }
        if (pr->temporary && pr->type == LP_PARAM_STR) {
            bool blank = true;
            for (const char *q = candidate; *q; q++) {
                if (*q != ' ' && *q != '\t' && *q != '\r' && *q != '\n') { blank = false; break; }
            }
            if (blank) {
                snprintf(s->error, sizeof s->error, "请填写参数「%s」", label);
                return false;
            }
        }
        char norm[LP_PARAM_VALUE_CAP];
        if (!lua_plugin_param_normalize(pr, candidate, norm, sizeof norm)) {
            snprintf(s->error, sizeof s->error, "参数「%s」的值不合法", label);
            return false;
        }
        snprintf(s->param_values[i], sizeof s->param_values[i], "%s", norm);
    }
    s->error[0] = 0;
    return true;
}

static bool ann_start_action(annot_session *s) {
    if (!s || !s->view) {
        ann_fail(s, "目标视图不可用");
        return false;
    }
    if (s->running) return true;
    if (s->start >= s->end) {
        ann_fail(s, "选区范围无效");
        return false;
    }
    cui_logview_status st = cui_logview_view_read_range(s->view, s->start, s->end);
    if (st != CUI_LOGVIEW_OK) {
        if (st == CUI_LOGVIEW_WOULD_BLOCK) ann_fail(s, "正在读取上一段选区，请稍后重试");
        else if (st == CUI_LOGVIEW_LIMIT) ann_fail(s, "选区超过单次读取上限");
        else if (st == CUI_LOGVIEW_RANGE) ann_fail(s, "选区范围无效");
        else ann_fail(s, "读取选区失败（%d）", (int)st);
        return false;
    }
    s->running = true;
    s->cancel_pending = false;
    s->stage = ANNOT_STAGE_READ;
    s->error[0] = 0;
    return true;
}

/* 进入分帧准备阶段：先把 loading 对话框画出来并在屏幕上呈现数帧，再真正建 VM、
 * 写临时参数、加载插件脚本模块，避免首次点击菜单时在回调里同步卡界面而看不到提示。 */
static void ann_begin_prep(annot_session *s) {
    if (!s) return;
    s->open = false;
    s->dialog_open = false;
    s->error_open = false;
    s->builtin = false;
    s->temp_dialog = false;
    s->running = true;
    s->stage = ANNOT_STAGE_PREP;
    s->prep_step = 0;
    s->prep_frames = 0;
    s->cancel_pending = false;
    s->error[0] = 0;
}

static bool ann_plugin_has_temp(const lua_plugin *pl) {
    if (!pl) return false;
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++)
        if (pl->params[i].temporary) return true;
    return false;
}

/* 选中菜单项：先把当前生效值凑齐（普通参数取设置页保存的值，临时参数取当前
 * Lua VM 里的记录）；仍有缺失的临时参数则先弹询问对话框，否则直接发起调用；
 * 内置手写弹输入框。 */
static void ann_pick_command(annot_session *s, int cmd_index) {
    if (!s || cmd_index < 0 || cmd_index >= s->cmd_count) return;
    annot_command *c = &s->cmds[cmd_index];
    s->error[0] = 0;
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_ask[i] = false;
    s->temp_dialog = false;
    if (!c->plugin) {
        s->builtin = true;
        s->plugin = NULL;
        s->action[0] = 0;
        ann_copy(s->title, sizeof s->title, "手写标注");
        s->content[0] = 0;
        s->dialog_open = true;
        s->error_open = false;
        return;
    }
    s->builtin = false;
    s->plugin = c->plugin;
    ann_copy(s->action, sizeof s->action, c->action);
    ann_copy(s->title, sizeof s->title, c->plugin->name[0] ? c->plugin->name : "标注");
    ann_collect_values(s, c->plugin);

    /* 先用不触发 VM 创建的方式查临时参数缺项：首次点插件菜单绝不在菜单回调里
     * 同步建 Lua VM 或读插件脚本。缺临时参数立即弹询问框；不缺时若脚本模块已在
     * VM 缓存里直接发起调用，否则交给 PREP 在 loading 提示上屏后再分帧加载。 */
    bool missing[LP_PARAMS_MAX];
    int nmiss = 0;
    for (int i = 0; i < LP_PARAMS_MAX; i++) missing[i] = false;
    for (int i = 0; i < c->plugin->param_count && i < LP_PARAMS_MAX; i++) {
        const lua_plugin_param *pr = &c->plugin->params[i];
        if (!pr->temporary) continue;
        char cur[LP_PARAM_VALUE_CAP];
        if (!lua_plugin_temp_get(c->plugin, pr->name, cur, sizeof cur)) {
            missing[i] = true;
            nmiss++;
        }
    }
    if (nmiss > 0) {
        ann_init_temp_dialog(s, c->plugin, missing);
        s->temp_dialog = true;
        s->dialog_open = true;
        s->error_open = false;
        return;
    }
    s->dialog_open = false;
    s->error_open = false;
    if (lua_plugin_module_loaded(c->plugin)) ann_start_action(s);
    else ann_begin_prep(s);
}

/* 内置手写：校验非空 → 直接写卡片。失败留在对话框里显示错误。 */
static bool ann_builtin_submit(annot_session *s) {
    if (!s || !s->view) return false;
    const char *content = s->content;
    size_t len = strlen(content);
    bool blank = true;
    for (size_t i = 0; i < len; i++) {
        if (content[i] != ' ' && content[i] != '\t' && content[i] != '\r' && content[i] != '\n') {
            blank = false;
            break;
        }
    }
    if (blank) {
        ann_copy(s->error, sizeof s->error, "请输入标注内容");
        return false;
    }
    char err[ANNOT_ERROR_CAP];
    if (!ann_create_card(s, content, NULL, 0, err, sizeof err)) {
        ann_copy(s->error, sizeof s->error, err);
        return false;
    }
    ann_release_request(s);
    s->dialog_open = false;
    s->builtin = false;
    s->error[0] = 0;
    return true;
}

/* ============================================================================
 *  四、运行中的异步推进
 * ==========================================================================*/
static void ann_poll_running(cui_ctx *ui, annot_session *s) {
    lua_plugin_tick();
    if (s->stage == ANNOT_STAGE_PREP) {
        /* 前 2 帧只绘制 loading 框（帧末 cui_end_frame 后上屏呈现），再开始干活 */
        if (s->prep_frames < 2) {
            s->prep_frames++;
            cui_request_wakeup(ui, .03f);
            return;
        }
        char err[ANNOT_ERROR_CAP];
        err[0] = 0;
        if (s->prep_step == 0) {
            if (!lua_plugin_runtime_ensure(err, sizeof err)) {
                ann_fail(s, "%s", err[0] ? err : "无法创建插件 Lua 虚拟机");
                return;
            }
            const lua_plugin *pl = s->plugin;
            if (pl) {
                for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
                    if (!pl->params[i].temporary) continue;
                    if (!lua_plugin_temp_set(pl, pl->params[i].name, s->param_values[i])) {
                        ann_fail(s, "无法记录临时参数「%s」",
                                 pl->params[i].desc[0] ? pl->params[i].desc : pl->params[i].name);
                        return;
                    }
                }
            }
            s->prep_step = 1;
            s->prep_frames = 1;   /* 再隔 1 帧让标签切成“正在加载标注插件…”后再加载 */
            s->error[0] = 0;
            cui_request_wakeup(ui, .03f);
            return;
        }
        if (!s->plugin || !lua_plugin_module_ensure(s->plugin, err, sizeof err)) {
            ann_fail(s, "%s", err[0] ? err : "加载标注插件失败");
            return;
        }
        s->running = false;   /* ann_start_action 对 running 有重入保护，先清再调 */
        ann_start_action(s);
        return;
    }
    if (s->stage == ANNOT_STAGE_READ) {
        char *text = NULL;
        size_t len = 0;
        cui_logview_status st = cui_logview_view_take_range(s->view, &text, &len);
        if (st == CUI_LOGVIEW_PENDING) {
            cui_request_wakeup(ui, .02f);
            return;
        }
        if (st != CUI_LOGVIEW_OK) {
            free(text);
            if (s->cancel_pending) {
                s->running = false;
                s->stage = ANNOT_STAGE_NONE;
                s->cancel_pending = false;
                return;
            }
            const char *why = st == CUI_LOGVIEW_LIMIT ? "选区超过单次读取上限"
                            : st == CUI_LOGVIEW_NOMEM ? "内存不足"
                            : st == CUI_LOGVIEW_RANGE ? "选区范围无效"
                            : "读取选区失败";
            ann_fail(s, "%s（%d）", why, (int)st);
            return;
        }
        if (s->cancel_pending) {
            free(text);
            s->running = false;
            s->stage = ANNOT_STAGE_NONE;
            s->cancel_pending = false;
            return;
        }
        if (!s->plugin) {
            free(text);
            s->running = false;
            s->stage = ANNOT_STAGE_NONE;
            return;
        }
        const char *vals[LP_PARAMS_MAX];
        int vcount = s->plugin->param_count;
        if (vcount > LP_PARAMS_MAX) vcount = LP_PARAMS_MAX;
        for (int i = 0; i < vcount; i++) vals[i] = s->param_values[i];
        char err[ANNOT_ERROR_CAP];
        err[0] = 0;
        bool ok = lua_plugin_call_async(s->plugin, s->action, text, len, vals, vcount,
                                        err, sizeof err);
        free(text);
        if (!ok) {
            ann_fail(s, "%s", err[0] ? err : "无法启动插件");
            return;
        }
        s->stage = ANNOT_STAGE_RUN;
        return;
    }
    if (s->stage == ANNOT_STAGE_RUN) {
        lua_plugin_result res;
        lua_plugin_result_kind kind = lua_plugin_call_poll(&res);
        if (kind == LP_RESULT_PENDING) {
            cui_request_wakeup(ui, .05f);
            return;
        }
        if (kind == LP_RESULT_IDLE) {
            s->running = false;
            s->stage = ANNOT_STAGE_NONE;
            if (!s->cancel_pending) ann_fail(s, "插件任务已结束");
            s->cancel_pending = false;
            return;
        }
        s->running = false;
        s->stage = ANNOT_STAGE_NONE;
        if (s->cancel_pending) {
            s->cancel_pending = false;
            lua_plugin_result_free(&res);
            return;
        }
        if (kind == LP_RESULT_TEXT) {
            char perr[ANNOT_ERROR_CAP];
            perr[0] = 0;
            bool ok = false;
            if (!res.text) {
                ann_copy(perr, sizeof perr, "插件返回了空的标注内容");
            } else if (res.text_len && memchr(res.text, 0, res.text_len)) {
                ann_copy(perr, sizeof perr, "标注内容包含 NUL 字符");
            } else {
                ok = ann_create_card(s, res.text, res.ranges, res.range_count, perr, sizeof perr);
            }
            lua_plugin_result_free(&res);
            if (ok) {
                ann_release_request(s);
                s->error[0] = 0;
                s->error_open = false;
            } else {
                ann_fail(s, "%s", perr[0] ? perr : "标注失败");
            }
        } else if (kind == LP_RESULT_NIL) {
            char why[ANNOT_ERROR_CAP];
            ann_copy(why, sizeof why, res.error[0] ? res.error : "插件返回了 nil，标注失败");
            lua_plugin_result_free(&res);
            ann_fail(s, "%s", why);
        } else {
            char why[ANNOT_ERROR_CAP];
            ann_copy(why, sizeof why, res.error[0] ? res.error : "插件执行出错");
            lua_plugin_result_free(&res);
            ann_fail(s, "%s", why);
        }
        return;
    }
}

/* ============================================================================
 *  五、会话生命周期
 * ==========================================================================*/
void annot_session_init(annot_session *s, const char *menu_id) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->menu_id = menu_id ? menu_id : "annot.menu";
    s->root_first = -1;
    for (int i = 0; i < ANNOT_MENU_NODES_MAX; i++) {
        s->nodes[i].first_child = -1;
        s->nodes[i].next_sibling = -1;
        s->nodes[i].cmd = -1;
    }
}

bool annot_session_active(const annot_session *s) {
    return s && (s->open || s->dialog_open || s->error_open || s->running);
}

void annot_session_cancel(annot_session *s) {
    if (!s) return;
    if (s->running) {
        if (s->stage == ANNOT_STAGE_RUN) {
            lua_plugin_call_abandon();
            s->running = false;
            s->stage = ANNOT_STAGE_NONE;
            s->cancel_pending = false;
        } else if (s->stage == ANNOT_STAGE_READ) {
            /* 选区读取还在路上：等它回来后丢弃，不启动插件。 */
            s->cancel_pending = true;
        }
    }
    ann_release_request(s);
    s->open = false;
    s->dialog_open = false;
    s->error_open = false;
    s->just_opened = false;
    s->menu_built = false;
    s->builtin = false;
    s->temp_dialog = false;
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_ask[i] = false;
    s->plugin = NULL;
    s->error[0] = 0;
    s->prep_step = 0;
    s->prep_frames = 0;
}

void annot_session_detach(annot_session *s) {
    if (!s) return;
    if (s->running && s->stage == ANNOT_STAGE_RUN) lua_plugin_call_abandon();
    s->view = NULL;
    s->request = 0;
    s->open = false;
    s->dialog_open = false;
    s->error_open = false;
    s->running = false;
    s->cancel_pending = false;
    s->just_opened = false;
    s->menu_built = false;
    s->builtin = false;
    s->temp_dialog = false;
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_ask[i] = false;
    s->stage = ANNOT_STAGE_NONE;
    s->plugin = NULL;
    s->action[0] = 0;
    s->error[0] = 0;
    s->prep_step = 0;
    s->prep_frames = 0;
}

void annot_session_begin(annot_session *s, cui_logview_view *view,
                         uint64_t request, uint64_t start, uint64_t end, float x, float y) {
    if (!s) return;
    if (s->request && s->view && (s->view != view || s->request != request))
        cui_logview_view_annotation_cancel(s->view, s->request);
    if (s->running && s->stage == ANNOT_STAGE_RUN) lua_plugin_call_abandon();
    s->view = view;
    if (start > end) { uint64_t t = start; start = end; end = t; }
    s->request = request;
    s->start = start;
    s->end = end;
    s->plugin = NULL;
    s->action[0] = 0;
    s->builtin = false;
    s->temp_dialog = false;
    for (int i = 0; i < LP_PARAMS_MAX; i++) s->param_ask[i] = false;
    s->open = true;
    s->dialog_open = false;
    s->error_open = false;
    s->running = false;
    s->cancel_pending = false;
    s->stage = ANNOT_STAGE_NONE;
    s->just_opened = true;
    s->menu_built = false;
    s->menu_x = x;
    s->menu_y = y;
    s->content[0] = 0;
    s->error[0] = 0;
    s->prep_step = 0;
    s->prep_frames = 0;
}

/* ============================================================================
 *  六、绘制
 * ==========================================================================*/
static void ann_draw_param_dialog(cui_ctx *ui, annot_session *s) {
    const lua_plugin *pl = s->plugin;
    if (!pl) { s->dialog_open = false; return; }
    bool open = true;
    bool do_submit = false;
    char title[LP_NAME_CAP + 32];
    if (s->temp_dialog)
        snprintf(title, sizeof title, "%s · 临时参数", s->title[0] ? s->title : pl->name);
    else
        snprintf(title, sizeof title, "%s", s->title[0] ? s->title : pl->name);
    const char *desc = s->temp_dialog
        ? "临时参数确认后记在当前 Lua 虚拟机中，本次运行期间不再询问；若参数有误导致标注失败，可在失败窗口重置后重新填写。"
        : (pl->description[0] ? pl->description : "设置本次标注调用的参数。");
    cui_dialog(ui, title, &open, .description = desc, .width = 460) {
        bool submitted = false;
        for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
            if (!s->param_ask[i]) continue;
            const lua_plugin_param *pr = &pl->params[i];
            const char *label = pr->desc[0] ? pr->desc : pr->name;
            switch (pr->type) {
            case LP_PARAM_STR: {
                int r = cui_input(ui, s->param_ids[i], s->param_values[i],
                                  sizeof s->param_values[i],
                                  .label = label, .width = CUI_FILL);
                if (r & CUI_CHANGED) s->error[0] = 0;
                if (r & CUI_SUBMITTED) submitted = true;
                break;
            }
            case LP_PARAM_INT: {
                double lo = pr->has_min ? pr->min_val : -9007199254740991.0;
                double hi = pr->has_max ? pr->max_val : 9007199254740991.0;
                if (cui_number(ui, s->param_ids[i], &s->param_numbers[i], lo, hi,
                               .label = label, .step = 1, .decimals = 0, .width = CUI_FILL))
                    s->error[0] = 0;
                break;
            }
            case LP_PARAM_FLOAT: {
                double lo = pr->has_min ? pr->min_val : -1e15;
                double hi = pr->has_max ? pr->max_val : 1e15;
                if (cui_number(ui, s->param_ids[i], &s->param_numbers[i], lo, hi,
                               .label = label, .step = 0.1, .decimals = 4, .width = CUI_FILL))
                    s->error[0] = 0;
                break;
            }
            case LP_PARAM_BOOL: {
                if (cui_switch(ui, label, &s->param_bools[i])) s->error[0] = 0;
                break;
            }
            case LP_PARAM_ENUM: {
                const char *items[LP_PARAM_ENUM_MAX];
                int n = pr->enum_count;
                if (n > LP_PARAM_ENUM_MAX) n = LP_PARAM_ENUM_MAX;
                for (int j = 0; j < n; j++) items[j] = pr->enum_values[j];
                int idx = s->param_enums[i];
                if (cui_select(ui, s->param_ids[i], items, n, &idx,
                               .label = label, .width = CUI_FILL)) {
                    s->param_enums[i] = idx;
                    s->error[0] = 0;
                }
                break;
            }
            }
        }
        if (s->error[0]) {
            cui_text(ui, s->error, .size = 12, .color = CUI_COLOR_DANGER);
        }
        cui_dialog_footer(ui) {
            if (cui_button(ui, "取消")) open = false;
            if (cui_button(ui, "确定", .variant = CUI_BUTTON_PRIMARY)) submitted = true;
            if (submitted) do_submit = true;
        }
    }
    if (open && do_submit) {
        if (ann_params_prepare(s, pl)) {
            s->dialog_open = false;
            s->temp_dialog = false;
            s->error[0] = 0;
            if (lua_plugin_module_loaded(pl)) {
                /* VM 与模块都已就绪：写临时参数只是微秒级表写入，写完直接重跑 */
                bool stored = true;
                for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
                    if (!s->param_ask[i]) continue;
                    if (!lua_plugin_temp_set(pl, pl->params[i].name, s->param_values[i])) {
                        snprintf(s->error, sizeof s->error, "无法记录临时参数「%s」",
                                 pl->params[i].desc[0] ? pl->params[i].desc : pl->params[i].name);
                        stored = false;
                        break;
                    }
                }
                if (stored) {
                    ann_start_action(s);
                } else {
                    s->dialog_open = true;
                    s->temp_dialog = true;
                }
            } else {
                /* 首次调用（VM 未建或脚本模块未加载）：不在点击回调里同步建 VM，
                 * 交给 PREP 在 loading 框上屏后再分帧建 VM、记临时参数并加载模块 */
                ann_begin_prep(s);
            }
        }
    }
    if (!open && s->dialog_open) {
        s->dialog_open = false;
        s->temp_dialog = false;
        annot_session_cancel(s);
    }
}

static void ann_draw_input_dialog(cui_ctx *ui, annot_session *s) {
    bool open = true;
    bool do_submit = false;
    cui_input_opts io;
    memset(&io, 0, sizeof io);
    io.label = "标注内容";
    io.placeholder = "输入标注内容（可多行）…";
    io.autofocus = true;
    io.height = 110;
    io.error = s->error[0] ? s->error : NULL;
    cui_dialog(ui, s->title, &open,
               .description = "为选中的文本添加标注；卡片会显示在选中行上方，"
                              "可拖动手柄、钉住常驻或复制完整内容。",
               .width = 440) {
        int r = cui_textarea_ex(ui, "annot.content", s->content, sizeof s->content, &io);
        if (r & CUI_CHANGED) s->error[0] = 0;
        cui_dialog_footer(ui) {
            if (cui_button(ui, "取消")) open = false;
            bool go = (r & CUI_SUBMITTED) != 0;
            if (cui_button(ui, "确定", .variant = CUI_BUTTON_PRIMARY)) go = true;
            if (go) do_submit = true;
        }
    }
    if (open && do_submit) {
        if (ann_builtin_submit(s)) open = false;
    }
    if (!open && s->dialog_open) {
        s->dialog_open = false;
        annot_session_cancel(s);
    }
}

void annot_session_draw(cui_ctx *ui, annot_session *s) {
    if (!ui || !s) return;
    if (!s->view) {
        if (annot_session_active(s)) annot_session_detach(s);
        return;
    }
    if (!annot_session_active(s)) return;

    /* 0) 异步任务推进：选区读取完成 → 调插件；插件完成 → 写卡片 / 报失败。 */
    if (s->running) ann_poll_running(ui, s);

    /* 1) 插件菜单 */
    if (s->open) {
        if (s->just_opened) {
            /* x/y 为负数表示"从键盘触发，没有鼠标坐标"：弹出时取当前指针位置 */
            float mx = s->menu_x, my = s->menu_y;
            if (mx < 0 || my < 0) {
                cui_vec2 m = cui_mouse_pos(ui);
                mx = m.x;
                my = m.y;
            }
            cui_context_menu_open_at(ui, s->menu_id, mx, my);
            s->just_opened = false;
        }
        int picked = -1;
        if (cui_context_menu_begin_at(ui, s->menu_id)) {
            if (!lua_plugin_registry_ready()) {
                cui_menu_item(ui, "正在扫描插件…", .disabled = true);
                s->menu_built = false;
            } else {
                if (!s->menu_built) ann_build_menu(s);
                if (s->root_first < 0) {
                    cui_menu_item(ui, "没有可用的标注插件", .disabled = true);
                } else {
                    picked = ann_render_nodes(ui, s, s->root_first);
                    if (picked >= 0) {
                        s->open = false;
                        cui_popover_close(ui, s->menu_id);
                    }
                }
                const char *regerr = lua_plugin_registry_error();
                if (regerr && regerr[0]) {
                    cui_menu_separator(ui);
                    cui_menu_label(ui, regerr);
                }
            }
            cui_context_menu_end(ui);
        } else {
            /* 菜单被 Esc / 点击外部关闭 */
            s->open = false;
            if (!s->dialog_open && !s->error_open && !s->running) annot_session_cancel(s);
        }
        if (picked >= 0) ann_pick_command(s, picked);
    }

    /* 2) 参数 / 手写输入对话框 */
    if (s->dialog_open) {
        if (s->builtin) ann_draw_input_dialog(ui, s);
        else ann_draw_param_dialog(ui, s);
    }

    /* 3) 等待对话框（环境准备 / 插件模块加载 / 选区读取 / 插件执行期间） */
    if (s->running && !s->cancel_pending) {
        bool open = true;
        const char *title = s->title[0] ? s->title : "正在标注";
        const char *desc = s->stage == ANNOT_STAGE_PREP
                         ? "正在准备标注插件环境，请稍候…" : "正在处理选中的文本，请稍候…";
        const char *status = s->stage == ANNOT_STAGE_PREP
                           ? (s->prep_step == 0 ? "正在准备插件运行环境…" : "正在加载标注插件…")
                           : (s->stage == ANNOT_STAGE_READ ? "正在读取选中文本…" : "正在调用标注插件…");
        cui_dialog(ui, title, &open, .description = desc, .width = 360) {
            cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER) {
                cui_spinner(ui, 20);
                cui_text(ui, status, .size = 13);
            }
            cui_dialog_footer(ui) {
                if (cui_button(ui, "取消")) open = false;
            }
        }
        if (!open) {
            if (s->stage == ANNOT_STAGE_RUN) {
                lua_plugin_call_abandon();
                s->running = false;
                s->stage = ANNOT_STAGE_NONE;
                ann_release_request(s);
            } else if (s->stage == ANNOT_STAGE_PREP) {
                /* PREP 按帧分步、单步原子完成：点取消的这一帧不在任何重步骤里，可直接收尾 */
                s->running = false;
                s->stage = ANNOT_STAGE_NONE;
                s->cancel_pending = false;
                s->prep_step = 0;
                s->prep_frames = 0;
                ann_release_request(s);
            } else if (s->stage == ANNOT_STAGE_READ) {
                s->cancel_pending = true;
            }
        }
    }

    /* 4) 失败提示对话框：插件带临时参数时多给一个「重置临时参数」按钮，
     * 清掉该插件在当前 VM 里记住的临时参数并立即弹出重填对话框，确认后自动重跑 */
    if (s->error_open) {
        bool open = true;
        bool reset_temp = false;
        bool has_temp = s->plugin && !s->builtin && ann_plugin_has_temp(s->plugin);
        cui_dialog(ui, "标注失败", &open, .width = 420) {
            cui_text(ui, s->error[0] ? s->error : "插件未返回有效标注", .size = 13);
            if (has_temp) {
                cui_text(ui, "若临时参数填写有误，可重置临时参数后重新填写并标注。",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }
            cui_dialog_footer(ui) {
                if (has_temp && cui_button(ui, "重置临时参数")) {
                    reset_temp = true;
                    open = false;
                }
                if (cui_button(ui, "确定", .variant = CUI_BUTTON_PRIMARY)) open = false;
            }
        }
        if (reset_temp) {
            const lua_plugin *pl = s->plugin;
            if (pl && lua_plugin_temp_reset(pl)) {
                s->error_open = false;
                s->error[0] = 0;
                s->open = false;
                s->builtin = false;
                ann_collect_values(s, pl);
                bool missing[LP_PARAMS_MAX];
                for (int i = 0; i < LP_PARAMS_MAX; i++) missing[i] = false;
                for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++)
                    if (pl->params[i].temporary) missing[i] = true;
                ann_init_temp_dialog(s, pl, missing);
                s->temp_dialog = true;
                s->dialog_open = true;
            } else {
                ann_fail(s, "重置临时参数失败");
            }
        } else if (!open) {
            s->error_open = false;
            s->error[0] = 0;
        }
    }
}
