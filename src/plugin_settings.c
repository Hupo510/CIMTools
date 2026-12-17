/* ============================================================================
 *  plugin_settings.c —— 插件持久参数存储（plugins.json）与设置抽屉
 * ----------------------------------------------------------------------------
 *  一、存储
 *    %LOCALAPPDATA%\CIMTools\plugins.json（可用 CIM_CONFIG_DIR 覆盖配置目录）。
 *    内存里维护一棵 Jansson 对象树：读一次，之后 put 只改内存，save 整份原子
 *    重写（先写 plugins.json.tmp 再 MoveFileExW 替换）。字段非法、文件损坏都只
 *    当"没设置"，下次保存时重建干净文件。
 *
 *  二、设置抽屉
 *    导航栏"设置"菜单 →「插件参数…」打开右侧抽屉（cui_sheet，宽 720）。启动时插件
 *    目录在后台线程扫描，抽屉内左右分栏：
 *        · 左：cui_nav_item 列表（cui_scroll id "ps.nav"）——每个"声明过 @param 的
 *          插件"一项（图标 CUI_ICON_PACKAGE），点击切换 sel_plugin，并把右侧详情
 *          滚回顶部；
 *        · 右：选中插件的详情（cui_scroll id "ps.detail"）——名称/路径·版本/描述，
 *          普通参数按类型画输入框 / 数字框 / 开关 / 下拉，临时参数（temp）只列一行
 *          提示"首次调用时询问"，不可编辑。
 *    草稿在打开抽屉时从存储同步一次；控件改动只写草稿并去抖 250 ms 落盘，关闭
 *    抽屉时立刻补写。抽屉的插件指针直接引用注册表快照（快照只在进程退出时释放）。
 * ==========================================================================*/
#include "plugin_settings.h"

#include "appconfig.h"      /* cim_config_dir_w() */

#include <jansson.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* ============================================================================
 *  一、持久参数存储
 * ==========================================================================*/
static json_t *g_root = NULL;
static bool g_loaded = false;
static char g_path_u8[1024];
static wchar_t g_path_w[1024];
static char g_err[256];

static char *ps_read_file(const wchar_t *path, size_t *out_len) {
    *out_len = 0;
    if (!path || !path[0]) return NULL;
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    char *buf = NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 4 * 1024 * 1024) {
        buf = (char *)malloc((size_t)size.QuadPart);
        if (buf) {
            DWORD got = 0;
            if (ReadFile(h, buf, (DWORD)size.QuadPart, &got, NULL) &&
                got == (DWORD)size.QuadPart)
                *out_len = (size_t)got;
            else {
                free(buf);
                buf = NULL;
            }
        }
    }
    CloseHandle(h);
    return buf;
}

static json_t *ps_new_root(void) {
    json_t *root = json_object();
    if (!root) return NULL;
    json_object_set_new(root, "version", json_integer(1));
    json_object_set_new(root, "plugins", json_object());
    return root;
}

void plugin_settings_load(void) {
    if (g_loaded) return;
    g_loaded = true;
    g_err[0] = 0;
    g_path_w[0] = 0;
    g_path_u8[0] = 0;
    g_root = ps_new_root();
    if (!g_root) return;

    const wchar_t *dir = cim_config_dir_w();
    if (!dir || !dir[0]) return;      /* 内存模式：能改，但不落盘 */
    if (_snwprintf(g_path_w, sizeof g_path_w / sizeof g_path_w[0],
                   L"%ls\\plugins.json", dir) < 0) {
        g_path_w[0] = 0;
        return;
    }
    g_path_w[sizeof g_path_w / sizeof g_path_w[0] - 1] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, g_path_w, -1, g_path_u8,
                             (int)sizeof g_path_u8, NULL, NULL))
        g_path_u8[0] = 0;

    size_t len = 0;
    char *bytes = ps_read_file(g_path_w, &len);
    if (!bytes) return;
    json_error_t je;
    json_t *root = json_loadb(bytes, len, 0, &je);
    free(bytes);
    if (!json_is_object(root)) {
        if (root) json_decref(root);
        return;
    }
    if (!json_is_object(json_object_get(root, "plugins"))) {
        json_decref(root);
        return;
    }
    if (!json_object_get(root, "version"))
        json_object_set_new(root, "version", json_integer(1));
    json_decref(g_root);
    g_root = root;
}

void plugin_settings_shutdown(void) {
    if (g_root) json_decref(g_root);
    g_root = NULL;
    g_loaded = false;
    g_path_w[0] = 0;
    g_path_u8[0] = 0;
    g_err[0] = 0;
}

const char *plugin_settings_path(void) {
    plugin_settings_load();
    return g_path_u8;
}

const char *plugin_settings_error(void) {
    return g_err;
}

static const char *ps_key(const lua_plugin *pl) {
    if (!pl) return "";
    return pl->namespace[0] ? pl->namespace : pl->rel_path;
}

static const lua_plugin_param *ps_param(const lua_plugin *pl, const char *name) {
    if (!pl || !name || !name[0]) return NULL;
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++)
        if (strcmp(pl->params[i].name, name) == 0) return &pl->params[i];
    return NULL;
}

static bool ps_json_to_text(const json_t *v, char *out, size_t cap) {
    if (!v || !out || !cap) return false;
    if (json_is_string(v)) {
        const char *s = json_string_value(v);
        snprintf(out, cap, "%s", s ? s : "");
        return true;
    }
    if (json_is_true(v)) { snprintf(out, cap, "true"); return true; }
    if (json_is_false(v)) { snprintf(out, cap, "false"); return true; }
    if (json_is_integer(v)) {
        snprintf(out, cap, "%lld", (long long)json_integer_value(v));
        return true;
    }
    if (json_is_real(v)) { snprintf(out, cap, "%.17g", json_real_value(v)); return true; }
    return false;
}

bool plugin_settings_get(const lua_plugin *pl, const char *param, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!pl || !param || !out || !cap) return false;
    plugin_settings_load();
    const lua_plugin_param *pr = ps_param(pl, param);
    if (!pr || pr->temporary) return false;
    json_t *plugins = json_object_get(g_root, "plugins");
    json_t *po = json_is_object(plugins) ? json_object_get(plugins, ps_key(pl)) : NULL;
    json_t *v = json_is_object(po) ? json_object_get(po, param) : NULL;
    char raw[512];
    if (!ps_json_to_text(v, raw, sizeof raw)) return false;
    return lua_plugin_param_normalize(pr, raw, out, cap);
}

static json_t *ps_value_to_json(const lua_plugin_param *pr, const char *norm) {
    switch (pr->type) {
    case LP_PARAM_STR:
    case LP_PARAM_ENUM:
        return json_string(norm);
    case LP_PARAM_INT:
        return json_integer((json_int_t)strtoll(norm, NULL, 10));
    case LP_PARAM_FLOAT:
        return json_real(strtod(norm, NULL));
    case LP_PARAM_BOOL:
        return json_boolean(strcmp(norm, "true") == 0);
    }
    return NULL;
}

bool plugin_settings_put(const lua_plugin *pl, const char *param, const char *value) {
    if (!pl || !param || !value) return false;
    plugin_settings_load();
    const lua_plugin_param *pr = ps_param(pl, param);
    if (!pr || pr->temporary) return false;
    char norm[LP_PARAM_VALUE_CAP];
    if (!lua_plugin_param_normalize(pr, value, norm, sizeof norm)) return false;
    if (!g_root) return false;

    json_t *plugins = json_object_get(g_root, "plugins");
    if (!json_is_object(plugins)) {
        plugins = json_object();
        if (!plugins || json_object_set_new(g_root, "plugins", plugins) != 0) return false;
    }
    const char *key = ps_key(pl);
    json_t *po = json_object_get(plugins, key);
    if (!json_is_object(po)) {
        po = json_object();
        if (!po || json_object_set_new(plugins, key, po) != 0) return false;
    }
    json_t *v = ps_value_to_json(pr, norm);
    if (!v) return false;
    if (json_object_set_new(po, param, v) != 0) return false;
    if (!json_object_get(g_root, "version"))
        json_object_set_new(g_root, "version", json_integer(1));
    return true;
}

bool plugin_settings_save(void) {
    plugin_settings_load();
    g_err[0] = 0;
    if (!g_root) {
        snprintf(g_err, sizeof g_err, "插件参数存储不可用");
        return false;
    }
    if (!g_path_w[0]) {
        snprintf(g_err, sizeof g_err, "无法取得配置目录");
        return false;
    }
    char *text = json_dumps(g_root, JSON_INDENT(2) | JSON_ENSURE_ASCII);
    if (!text) {
        snprintf(g_err, sizeof g_err, "序列化插件参数失败");
        return false;
    }
    size_t len = strlen(text);
    wchar_t tmp[1100];
    _snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", g_path_w);
    tmp[sizeof tmp / sizeof tmp[0] - 1] = 0;
    bool ok = false;
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) {
        snprintf(g_err, sizeof g_err, "无法写入 %s", g_path_u8[0] ? g_path_u8 : "plugins.json");
        free(text);
        return false;
    }
    ok = fwrite(text, 1, len, f) == len;
    if (ok && fputc('\n', f) == EOF) ok = false;
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    free(text);
    if (ok) {
        bool moved = false;
        for (int i = 0; i < 10; i++) {
            if (MoveFileExW(tmp, g_path_w, MOVEFILE_REPLACE_EXISTING)) { moved = true; break; }
            DWORD e = GetLastError();
            if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
            Sleep(10);
        }
        ok = moved;
    }
    if (!ok) {
        _wremove(tmp);
        if (!g_err[0]) snprintf(g_err, sizeof g_err, "写入 %s 失败", g_path_u8[0] ? g_path_u8 : "plugins.json");
    }
    return ok;
}

bool plugin_settings_set(const lua_plugin *pl, const char *param, const char *value) {
    if (!plugin_settings_put(pl, param, value)) return false;
    return plugin_settings_save();
}

/* ============================================================================
 *  二、设置抽屉
 * ==========================================================================*/
#define PS_TITLE    "插件参数"
#define PS_WIDTH    720.0f
#define PS_DEBOUNCE 0.25
#define PS_NAV_W    190.0f

typedef struct {
    char text[LP_PARAM_VALUE_CAP];   /* 草稿文本（str 直接编辑这里，其余类型同步） */
    double number;                   /* int / float */
    bool boolean;                    /* bool */
    int enum_index;                  /* enum 候选下标 */
    bool dirty;                      /* 自上次落盘后有改动 */
} ps_draft;

struct plugin_panel {
    ps_draft *draft;                 /* [LP_MAX_PLUGINS][LP_PARAMS_MAX] */
    int sel_plugin;                  /* 当前选中的插件下标（注册表下标；-1 = 无） */
    bool was_open;
    bool synced_ready;               /* 扫描就绪后是否已同步过草稿 */
    bool dirty_any;
    double touched_at;
    bool error_valid;
    char error[256];
};

/* 下拉抽屉里"有参数可看"的插件才出现在左侧导航；返回第一个的下标，没有返回 -1。 */
static int ps_first_plugin(void) {
    int count = lua_plugin_registry_count();
    if (count > LP_MAX_PLUGINS) count = LP_MAX_PLUGINS;
    for (int i = 0; i < count; i++) {
        const lua_plugin *pl = lua_plugin_registry_at(i);
        if (pl && pl->param_count > 0) return i;
    }
    return -1;
}

static ps_draft *ps_at(plugin_panel *p, int plugin_index, int param_index) {
    return &p->draft[(size_t)plugin_index * LP_PARAMS_MAX + param_index];
}

static void ps_draft_from_text(ps_draft *d, const lua_plugin_param *pr, const char *val) {
    snprintf(d->text, sizeof d->text, "%s", val ? val : "");
    switch (pr->type) {
    case LP_PARAM_INT:
    case LP_PARAM_FLOAT:
        d->number = strtod(d->text, NULL);
        break;
    case LP_PARAM_BOOL:
        d->boolean = strcmp(d->text, "true") == 0;
        break;
    case LP_PARAM_ENUM:
        d->enum_index = 0;
        for (int k = 0; k < pr->enum_count; k++) {
            if (strcmp(pr->enum_values[k], d->text) == 0) { d->enum_index = k; break; }
        }
        break;
    case LP_PARAM_STR:
    default:
        break;
    }
}

static void ps_draft_to_text(const ps_draft *d, const lua_plugin_param *pr,
                             char *out, size_t cap) {
    switch (pr->type) {
    case LP_PARAM_STR:
        snprintf(out, cap, "%s", d->text);
        break;
    case LP_PARAM_INT: {
        long long v = (long long)d->number;
        if (pr->has_min && (double)v < pr->min_val) v = (long long)pr->min_val;
        if (pr->has_max && (double)v > pr->max_val) v = (long long)pr->max_val;
        snprintf(out, cap, "%lld", v);
        break;
    }
    case LP_PARAM_FLOAT:
        snprintf(out, cap, "%.17g", d->number);
        break;
    case LP_PARAM_BOOL:
        snprintf(out, cap, "%s", d->boolean ? "true" : "false");
        break;
    case LP_PARAM_ENUM: {
        int idx = d->enum_index;
        if (idx < 0 || idx >= pr->enum_count) idx = 0;
        snprintf(out, cap, "%s", pr->enum_count ? pr->enum_values[idx] : "");
        break;
    }
    }
}

static void ps_sync(plugin_panel *p) {
    if (!p || !p->draft) return;
    memset(p->draft, 0, sizeof(ps_draft) * (size_t)LP_MAX_PLUGINS * LP_PARAMS_MAX);
    p->dirty_any = false;
    p->error_valid = false;
    p->error[0] = 0;
    if (!lua_plugin_registry_ready()) return;
    int count = lua_plugin_registry_count();
    if (count > LP_MAX_PLUGINS) count = LP_MAX_PLUGINS;
    for (int i = 0; i < count; i++) {
        const lua_plugin *pl = lua_plugin_registry_at(i);
        if (!pl) continue;
        for (int j = 0; j < pl->param_count && j < LP_PARAMS_MAX; j++) {
            const lua_plugin_param *pr = &pl->params[j];
            if (pr->temporary) continue;
            ps_draft *d = ps_at(p, i, j);
            char val[LP_PARAM_VALUE_CAP];
            if (!plugin_settings_get(pl, pr->name, val, sizeof val))
                lua_plugin_param_default_text(pr, val, sizeof val);
            ps_draft_from_text(d, pr, val);
            d->dirty = false;
        }
    }
    int count_all = lua_plugin_registry_count();
    if (p->sel_plugin < 0 || p->sel_plugin >= count_all ||
        !lua_plugin_registry_at(p->sel_plugin) ||
        lua_plugin_registry_at(p->sel_plugin)->param_count <= 0)
        p->sel_plugin = ps_first_plugin();
}

static void ps_flush(plugin_panel *p) {
    if (!p || !p->draft) return;
    int count = lua_plugin_registry_count();
    if (count > LP_MAX_PLUGINS) count = LP_MAX_PLUGINS;
    bool any_put = false, failed = false;
    char first_err[256] = {0};
    for (int i = 0; i < count; i++) {
        const lua_plugin *pl = lua_plugin_registry_at(i);
        if (!pl) continue;
        for (int j = 0; j < pl->param_count && j < LP_PARAMS_MAX; j++) {
            ps_draft *d = ps_at(p, i, j);
            if (!d->dirty) continue;
            const lua_plugin_param *pr = &pl->params[j];
            d->dirty = false;
            if (pr->temporary) continue;
            char text[LP_PARAM_VALUE_CAP];
            ps_draft_to_text(d, pr, text, sizeof text);
            if (plugin_settings_put(pl, pr->name, text)) {
                any_put = true;
            } else {
                failed = true;
                if (!first_err[0])
                    snprintf(first_err, sizeof first_err, "参数「%s」的值无效：%s",
                             pr->desc[0] ? pr->desc : pr->name, text);
            }
        }
    }
    if (any_put && !plugin_settings_save()) {
        failed = true;
        if (!first_err[0])
            snprintf(first_err, sizeof first_err, "%s",
                     plugin_settings_error()[0] ? plugin_settings_error() : "写入 plugins.json 失败");
    }
    if (failed) {
        p->error_valid = true;
        snprintf(p->error, sizeof p->error, "%s", first_err[0] ? first_err : "保存失败");
    }
}

plugin_panel *plugin_panel_create(void) {
    plugin_panel *p = (plugin_panel *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->draft = (ps_draft *)calloc((size_t)LP_MAX_PLUGINS * LP_PARAMS_MAX, sizeof(ps_draft));
    if (!p->draft) {
        free(p);
        return NULL;
    }
    return p;
}

void plugin_panel_destroy(plugin_panel *p) {
    if (!p) return;
    if (p->dirty_any) {
        ps_flush(p);
        p->dirty_any = false;
    }
    free(p->draft);
    free(p);
}

bool plugin_panel_draw(cui_ctx *ui, plugin_panel *p, bool *open) {
    if (!ui || !p || !open) return false;

    bool ready = lua_plugin_registry_ready();
    if (*open && (!p->was_open || (ready && !p->synced_ready))) {
        ps_sync(p);
        p->synced_ready = ready;
    }
    if (!*open && p->dirty_any) {
        ps_flush(p);
        p->dirty_any = false;
    }

    bool touched = false;
    cui_sheet(ui, PS_TITLE, open, .side = CUI_SIDE_RIGHT, .size = PS_WIDTH,
              .description = "这里设置插件的持久参数，修改后自动保存到 plugins.json；\n"
                             "标记 temp 的临时参数不在此处设置，首次调用插件时会弹框询问。") {
        if (!ready) {
            cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER) {
                cui_spinner(ui, 16);
                cui_text(ui, "正在扫描插件…", .size = 13,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            }
        } else {
            if (p->error_valid)
                cui_alert(ui, "参数没有保存成功", .description = p->error, .tone = CUI_TONE_DANGER);
            int count = lua_plugin_registry_count();
            if (count > LP_MAX_PLUGINS) count = LP_MAX_PLUGINS;
            int first = ps_first_plugin();
            if (first < 0) {
                cui_text(ui, "当前插件没有声明任何参数。", .size = 12,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            } else {
                if (p->sel_plugin < 0 || p->sel_plugin >= count ||
                    !lua_plugin_registry_at(p->sel_plugin) ||
                    lua_plugin_registry_at(p->sel_plugin)->param_count <= 0)
                    p->sel_plugin = first;
                /* 左：插件导航（cui_nav_item，点击切换右侧显示的插件参数） */
                /* 右：当前插件的参数详情（独立滚动） */
                cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 12,
                        .align = CUI_ALIGN_START) {
                    cui_scroll(ui, .id = "ps.nav", .width = CUI_PX(PS_NAV_W),
                               .height = CUI_FILL, .gap = 2) {
                        for (int i = 0; i < count; i++) {
                            const lua_plugin *pl = lua_plugin_registry_at(i);
                            if (!pl || pl->param_count <= 0) continue;
                            cui_push_id_int(ui, i);
                            const char *nav_label = pl->name[0] ? pl->name : pl->rel_path;
                            bool is_sel = p->sel_plugin == i;
                            if (cui_nav_item(ui, nav_label, .icon = CUI_ICON_PACKAGE,
                                             .selected = is_sel, .group = "ps.nav")) {
                                if (!is_sel) {
                                    p->sel_plugin = i;
                                    cui_scroll_to(ui, "ps.detail", 0);
                                }
                            }
                            cui_pop_id(ui);
                        }
                    }
                    const lua_plugin *pl = lua_plugin_registry_at(p->sel_plugin);
                    if (pl) {
                        int i = p->sel_plugin;
                        cui_scroll(ui, .id = "ps.detail", .width = CUI_FILL,
                                   .height = CUI_FILL, .gap = 12) {
                            cui_column(ui, .gap = 8) {
                                cui_text(ui, pl->name, .size = 15, .nowrap = true);
                                char meta[LP_REL_PATH_CAP + LP_VERSION_CAP + 16];
                                if (pl->version[0])
                                    snprintf(meta, sizeof meta, "%s · v%s", pl->rel_path, pl->version);
                                else
                                    snprintf(meta, sizeof meta, "%s", pl->rel_path);
                                cui_text(ui, meta, .size = 12, .color = CUI_COLOR_TEXT_MUTED,
                                         .nowrap = true);
                                if (pl->description[0])
                                    cui_text(ui, pl->description, .size = 12,
                                             .color = CUI_COLOR_TEXT_SECONDARY);
                            }
                            cui_column(ui, .gap = 10) {
                                for (int j = 0; j < pl->param_count && j < LP_PARAMS_MAX; j++) {
                                    const lua_plugin_param *pr = &pl->params[j];
                                    const char *label = pr->desc[0] ? pr->desc : pr->name;
                                    if (pr->temporary) {
                                        char line[LP_PARAM_DESC_CAP + 64];
                                        snprintf(line, sizeof line, "%s（临时参数，首次调用时询问）", label);
                                        cui_text(ui, line, .size = 12,
                                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                                        continue;
                                    }
                                    ps_draft *d = ps_at(p, i, j);
                                    char id[32];
                                    snprintf(id, sizeof id, "ps.%d.%d", i, j);
                                    bool ch = false;
                                    switch (pr->type) {
                                    case LP_PARAM_STR: {
                                        int r = cui_input(ui, id, d->text, sizeof d->text,
                                                          .label = label, .width = CUI_FILL);
                                        if (r & CUI_CHANGED) ch = true;
                                        break;
                                    }
                                    case LP_PARAM_INT: {
                                        double lo = pr->has_min ? pr->min_val : -9007199254740991.0;
                                        double hi = pr->has_max ? pr->max_val : 9007199254740991.0;
                                        if (cui_number(ui, id, &d->number, lo, hi,
                                                       .label = label, .step = 1, .decimals = 0,
                                                       .width = CUI_FILL))
                                            ch = true;
                                        break;
                                    }
                                    case LP_PARAM_FLOAT: {
                                        double lo = pr->has_min ? pr->min_val : -1e15;
                                        double hi = pr->has_max ? pr->max_val : 1e15;
                                        if (cui_number(ui, id, &d->number, lo, hi,
                                                       .label = label, .step = 0.1, .decimals = 4,
                                                       .width = CUI_FILL))
                                            ch = true;
                                        break;
                                    }
                                    case LP_PARAM_BOOL:
                                        if (cui_switch(ui, label, &d->boolean)) ch = true;
                                        break;
                                    case LP_PARAM_ENUM: {
                                        const char *items[LP_PARAM_ENUM_MAX];
                                        int n = pr->enum_count;
                                        if (n > LP_PARAM_ENUM_MAX) n = LP_PARAM_ENUM_MAX;
                                        for (int k = 0; k < n; k++) items[k] = pr->enum_values[k];
                                        int idx = d->enum_index;
                                        if (cui_select(ui, id, items, n, &idx,
                                                       .label = label, .width = CUI_FILL)) {
                                            d->enum_index = idx;
                                            ch = true;
                                        }
                                        break;
                                    }
                                    }
                                    if (ch) {
                                        d->dirty = true;
                                        touched = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (touched) {
        p->dirty_any = true;
        p->touched_at = cui_time(ui);
        p->error_valid = false;
        p->error[0] = 0;
        cui_request_wakeup(ui, (float)PS_DEBOUNCE + 0.02f);
    }
    if (p->dirty_any && cui_time(ui) - p->touched_at >= PS_DEBOUNCE) {
        ps_flush(p);
        p->dirty_any = false;
    }
    p->was_open = *open;
    return touched;
}
