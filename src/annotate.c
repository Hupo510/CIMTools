/* ============================================================================
 *  annotate.c —— 标注菜单 / 输入对话框 / Lua 标注插件加载
 * ----------------------------------------------------------------------------
 *  这里不碰 CUI 的绘制细节（菜单与对话框都是 CUI 公开控件），也不碰备注树
 *  （写完内容后调用 cui_logview_view_annotation_set_card）。它只做三件事：
 *
 *    1) 加载 Lua 标注插件：扫描目录 %LOCALAPPDATA%\<app>\script\plugins\annotate\
 *       下的 *.lua，给每个脚本注入 annot 模块，用 annot.register{...} 登记；
 *       目录为空时退回内置的"手写标注"，保证功能始终可用。
 *    2) 插件菜单：右键"标注 Ctrl+Shift+A"后用 cui_context_menu 列出所有插件。
 *    3) 输入对话框：cui_dialog + 多行 textarea；确认后（可选）调用插件的 run
 *       函数加工内容，再创建标注卡片。取消/关闭时归还 annotation_handler 的
 *       请求槽位。
 *
 *  插件脚本运行在与串口脚本不同的独立 Lua 状态里：标注插件只应做纯数据
 *  处理（改文案、补时间戳等），不绑定串口主题/IO；独立状态也避免用户脚本
 *  的全局变量污染标注插件。指令守卫按 5,000,000 条指令封顶，写死循环的
 *  插件会被中止并在对话框里显示错误，而不是卡死界面。
 * ==========================================================================*/
#include "annotate.h"

#include "appconfig.h"

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wchar.h>
#endif

/* ============================================================================
 *  一、Lua 插件加载
 * ==========================================================================*/
#define ANNOT_SCRIPT_MAX (256 * 1024)   /* 单个插件脚本上限：超过不加载 */

/* 指令守卫：界面线程单线程调用，用文件级计数器即可。每 10000 条指令减一。 */
static int g_annot_budget = 0;
static void annot_lua_hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    if (--g_annot_budget <= 0) luaL_error(L, "annotation plugin exceeded instruction budget");
}

static void annot_copy_str(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* 登记一个插件表：annot.register{ id, title, kind, label, placeholder, run } */
static int annot_lua_register(lua_State *L) {
    annot_plugins *p = (annot_plugins *)lua_touserdata(L, lua_upvalueindex(1));
    if (!p) return 0;
    if (!lua_istable(L, 1)) {
        return luaL_error(L, "annot.register expects a table");
    }
    const char *id = NULL, *title = NULL, *kind = NULL, *label = NULL, *placeholder = NULL;
    lua_getfield(L, 1, "id");        id = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "title");     title = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "kind");      kind = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "label");     label = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "placeholder"); placeholder = lua_tostring(L, -1); lua_pop(L, 1);
    if (!id || !id[0] || !title || !title[0]) {
        return luaL_error(L, "annot.register: id and title are required");
    }
    int kind_id = 0;
    if (kind && kind[0] && strcmp(kind, "text") != 0) {
        return luaL_error(L, "annot.register: unsupported kind '%s' (only 'text')", kind);
    }
    /* 重复 id：原地替换（脚本热改/多个文件同 id 时后加载的生效）。 */
    int slot = -1;
    for (int i = 0; i < p->count; i++)
        if (strcmp(p->items[i].id, id) == 0) { slot = i; break; }
    if (slot < 0) {
        if (p->count >= ANNOT_PLUGIN_MAX) {
            return luaL_error(L, "annot.register: too many plugins (max %d)", ANNOT_PLUGIN_MAX);
        }
        slot = p->count++;
        memset(&p->items[slot], 0, sizeof p->items[slot]);
        p->items[slot].run_ref = -1;
    } else {
        if (p->items[slot].run_ref >= 0) luaL_unref(L, LUA_REGISTRYINDEX, p->items[slot].run_ref);
        p->items[slot].run_ref = -1;
    }
    annot_plugin *item = &p->items[slot];
    annot_copy_str(item->id, sizeof item->id, id);
    annot_copy_str(item->title, sizeof item->title, title);
    annot_copy_str(item->label, sizeof item->label, label && label[0] ? label : "标注内容");
    annot_copy_str(item->placeholder, sizeof item->placeholder,
                   placeholder && placeholder[0] ? placeholder : "输入标注内容…");
    item->kind = kind_id;
    lua_getfield(L, 1, "run");
    if (lua_isfunction(L, -1)) item->run_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    else lua_pop(L, 1);
    return 0;
}

/* 内置兜底：没有部署插件脚本（比如开发期只跑 exe 没打包）时仍然有"手写标注"。 */
static void annot_add_builtin(annot_plugins *p) {
    if (p->count > 0) return;
    annot_plugin *it = &p->items[0];
    memset(it, 0, sizeof *it);
    it->run_ref = -1;
    annot_copy_str(it->id, sizeof it->id, "manual");
    annot_copy_str(it->title, sizeof it->title, "手写标注");
    annot_copy_str(it->label, sizeof it->label, "标注内容");
    annot_copy_str(it->placeholder, sizeof it->placeholder, "输入标注内容（可多行）…");
    it->kind = 0;
    p->count = 1;
}

#ifdef _WIN32
/* 读取一个 UTF-16 路径的文本文件（≤ ANNOT_SCRIPT_MAX）。 */
static bool annot_read_file(const wchar_t *path, char **out, size_t *out_len) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > ANNOT_SCRIPT_MAX) {
        CloseHandle(h);
        return false;
    }
    char *buf = (char *)malloc((size_t)size.QuadPart + 1);
    if (!buf) { CloseHandle(h); return false; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)size.QuadPart, &got, NULL);
    CloseHandle(h);
    if (!ok) { free(buf); return false; }
    buf[got] = 0;
    *out = buf;
    *out_len = got;
    return true;
}

/* 扫描插件目录，收集文件名（按名字排序，菜单顺序稳定）。 */
typedef struct { wchar_t name[128]; wchar_t path[1024]; } annot_file;
static int annot_collect(const wchar_t *dir, annot_file *files, int cap) {
    int n = 0;
    wchar_t pattern[1024];
    swprintf(pattern, 1024, L"%ls\\*.lua", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (n >= cap) break;
        swprintf(files[n].name, 128, L"%ls", fd.cFileName);
        swprintf(files[n].path, 1024, L"%ls\\%ls", dir, fd.cFileName);
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    /* 简单稳定排序（按文件名，忽略大小写差异；中文/ASCII 都可用） */
    for (int i = 1; i < n; i++) {
        annot_file key = files[i];
        int j = i - 1;
        while (j >= 0 && wcscmp(files[j].name, key.name) > 0) {
            files[j + 1] = files[j];
            j--;
        }
        files[j + 1] = key;
    }
    return n;
}
#endif

/* 首次访问时加载：建 Lua 状态 → 注入 annot 模块 → 加载插件目录下的脚本 → 兜底。
 * 页面创建时会调 annot_plugin_count 预热一次，避免在绘制帧里做磁盘 IO。 */
static void annot_plugins_load(annot_plugins *p) {
    if (!p || p->loaded) return;
    p->loaded = true;
    p->count = 0;
    p->error[0] = 0;
    lua_State *L = luaL_newstate();
    if (!L) {
        annot_copy_str(p->error, sizeof p->error, "cannot create Lua state");
        annot_add_builtin(p);
        return;
    }
    p->L = L;
    luaL_openlibs(L);
    lua_newtable(L);
    lua_pushlightuserdata(L, p);
    lua_pushcclosure(L, annot_lua_register, 1);
    lua_setfield(L, -2, "register");
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "available");
    lua_setglobal(L, "annot");
#ifdef _WIN32
    const wchar_t *base = cim_config_dir_w();
    if (base && base[0]) {
        wchar_t dir[1024];
        swprintf(dir, 1024, L"%ls\\script\\plugins\\annotate", base);
        annot_file files[32];
        int n = annot_collect(dir, files, 32);
        for (int i = 0; i < n; i++) {
            char *src = NULL;
            size_t len = 0;
            if (!annot_read_file(files[i].path, &src, &len)) {
                if (!p->error[0]) annot_copy_str(p->error, sizeof p->error, "cannot read plugin script");
                continue;
            }
            char name[256];
            WideCharToMultiByte(CP_UTF8, 0, files[i].name, -1, name, sizeof name, NULL, NULL);
            /* 加载期同样加指令守卫：插件顶层写死循环不能卡死界面 */
            g_annot_budget = 500;
            lua_sethook(L, annot_lua_hook, LUA_MASKCOUNT, 10000);
            int status = luaL_loadbufferx(L, src, len, name, "t");
            if (status == LUA_OK) status = lua_pcall(L, 0, 0, 0);
            lua_sethook(L, NULL, 0, 0);
            if (status != LUA_OK) {
                const char *msg = lua_tostring(L, -1);
                snprintf(p->error, sizeof p->error, "%s: %s", name, msg ? msg : "error");
                lua_pop(L, 1);
            }
            free(src);
        }
    }
#endif
    annot_add_builtin(p);
}

void annot_plugins_init(annot_plugins *p) {
    if (!p) return;
    memset(p, 0, sizeof *p);
}

void annot_plugins_free(annot_plugins *p) {
    if (!p) return;
    if (p->L) {
        lua_close((lua_State *)p->L);
        p->L = NULL;
    }
    p->count = 0;
    p->loaded = false;
    p->error[0] = 0;
}

int annot_plugin_count(annot_plugins *p) {
    if (!p) return 0;
    annot_plugins_load(p);
    return p->count;
}

const annot_plugin *annot_plugin_at(annot_plugins *p, int index) {
    if (!p) return NULL;
    annot_plugins_load(p);
    if (index < 0 || index >= p->count) return NULL;
    return &p->items[index];
}

/* 调用插件的 run 函数（如果注册了）。返回 false 表示脚本报错；out 为空串表
 * 示"沿用用户输入"。 */
static bool annot_plugin_call(annot_plugins *p, int index, const char *content,
                              uint64_t start, uint64_t end,
                              char *out, size_t cap, char *err, size_t errcap) {
    if (out && cap) out[0] = 0;
    const annot_plugin *it = annot_plugin_at(p, index);
    if (!it || it->run_ref < 0 || !p->L) return true;
    lua_State *L = (lua_State *)p->L;
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, it->run_ref);
    if (!lua_isfunction(L, -1)) {
        lua_settop(L, top);
        return true;
    }
    lua_createtable(L, 0, 4);
    lua_pushstring(L, content ? content : "");
    lua_setfield(L, -2, "content");
    lua_pushinteger(L, (lua_Integer)start);
    lua_setfield(L, -2, "start");
    lua_pushinteger(L, (lua_Integer)end);
    lua_setfield(L, -2, "end");
    lua_pushinteger(L, (lua_Integer)(end - start));
    lua_setfield(L, -2, "length");

    g_annot_budget = 500;   /* 500 * 10000 条指令 */
    lua_sethook(L, annot_lua_hook, LUA_MASKCOUNT, 10000);
    int status = lua_pcall(L, 1, 1, 0);
    lua_sethook(L, NULL, 0, 0);
    if (status != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        if (err && errcap) annot_copy_str(err, errcap, msg ? msg : "plugin error");
        lua_settop(L, top);
        return false;
    }
    if (lua_isstring(L, -1)) {
        const char *res = lua_tostring(L, -1);
        if (res && res[0] && out && cap) annot_copy_str(out, cap, res);
    }
    lua_settop(L, top);
    return true;
}

/* ============================================================================
 *  二、标注会话
 * ==========================================================================*/
void annot_session_init(annot_session *s, annot_plugins *plugins, const char *menu_id) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->plugins = plugins;
    s->menu_id = menu_id ? menu_id : "annot.menu";
    s->plugin = -1;
}

bool annot_session_active(const annot_session *s) {
    return s && (s->open || s->dialog_open);
}

void annot_session_cancel(annot_session *s) {
    if (!s) return;
    if (s->request && s->view) {
        cui_logview_view_annotation_cancel(s->view, s->request);
    }
    s->request = 0;
    s->open = false;
    s->dialog_open = false;
    s->just_opened = false;
    s->plugin = -1;
    s->error[0] = 0;
}

void annot_session_detach(annot_session *s) {
    if (!s) return;
    s->view = NULL;
    s->request = 0;
    s->open = false;
    s->dialog_open = false;
    s->just_opened = false;
    s->plugin = -1;
    s->error[0] = 0;
}

void annot_session_begin(annot_session *s, annot_plugins *plugins, cui_logview_view *view,
                         uint64_t request, uint64_t start, uint64_t end, float x, float y) {
    if (!s) return;
    /* 已有未决请求先归还槽位（同一个页面重复触发标注时） */
    if (s->request && s->view && (s->view != view || s->request != request))
        cui_logview_view_annotation_cancel(s->view, s->request);
    s->plugins = plugins;
    s->view = view;
    if (start > end) { uint64_t t = start; start = end; end = t; }
    s->request = request;
    s->start = start;
    s->end = end;
    s->plugin = -1;
    s->open = true;
    s->dialog_open = false;
    s->just_opened = true;
    s->menu_x = x;
    s->menu_y = y;
    s->content[0] = 0;
    s->error[0] = 0;
}

/* 确定按钮：校验 → 调插件 run → set_card。失败时把原因写进 s->error 并保持
 * 对话框打开；成功时归还请求槽位并关闭对话框。 */
static bool annot_session_submit(annot_session *s) {
    if (!s || !s->view) return false;
    size_t len = strlen(s->content);
    bool blank = true;
    for (size_t i = 0; i < len; i++) {
        if (s->content[i] != ' ' && s->content[i] != '\t' && s->content[i] != '\r' && s->content[i] != '\n') {
            blank = false;
            break;
        }
    }
    if (blank) {
        annot_copy_str(s->error, sizeof s->error, "请输入标注内容");
        return false;
    }
    char result[ANNOT_CONTENT_CAP];
    const char *content = s->content;
    const annot_plugin *pl = annot_plugin_at(s->plugins, s->plugin);
    if (pl && pl->kind == 0 && pl->run_ref >= 0) {
        char err[ANNOT_ERROR_CAP];
        err[0] = 0;
        bool ok = annot_plugin_call(s->plugins, s->plugin, s->content, s->start, s->end,
                                    result, sizeof result, err, sizeof err);
        if (!ok) {
            snprintf(s->error, sizeof s->error, "插件执行失败：%s", err[0] ? err : "未知错误");
            return false;
        }
        if (result[0]) content = result;
    }
    if (!content[0]) {
        annot_copy_str(s->error, sizeof s->error, "请输入标注内容");
        return false;
    }
    /* 生成不与现有卡片冲突的 id（与时间相关，首次使用从时钟起步） */
    uint64_t id = s->next_id ? s->next_id + 1 : (((uint64_t)GetTickCount64() << 8) | 1u);
    if (!id) id = 1;
    for (int tries = 0; tries < 64; tries++, id++) {
        cui_logview_annotation_card tmp;
        if (!cui_logview_view_annotation_card_get(s->view, id, &tmp)) break;
    }
    cui_logview_status st = cui_logview_view_annotation_set_card(s->view, id, s->start, s->end,
                                                                 content, NULL);
    if (st != CUI_LOGVIEW_OK) {
        const char *why = st == CUI_LOGVIEW_LIMIT ? "标注内容超过上限"
                        : st == CUI_LOGVIEW_NOMEM ? "内存不足"
                        : st == CUI_LOGVIEW_RANGE ? "选区范围无效"
                        : "标注失败";
        snprintf(s->error, sizeof s->error, "%s（%d）", why, (int)st);
        return false;
    }
    s->next_id = id;
    if (s->request) {
        cui_logview_view_annotation_cancel(s->view, s->request);
        s->request = 0;
    }
    s->dialog_open = false;
    s->error[0] = 0;
    return true;
}

void annot_session_draw(cui_ctx *ui, annot_session *s) {
    if (!ui || !s || !annot_session_active(s)) return;
    if (!s->view) { s->open = false; s->dialog_open = false; return; }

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
        if (cui_context_menu_begin_at(ui, s->menu_id)) {
            int n = annot_plugin_count(s->plugins);
            if (n <= 0) {
                cui_menu_item(ui, "没有可用的标注插件", .disabled = true);
            }
            for (int i = 0; i < n; i++) {
                const annot_plugin *pl = annot_plugin_at(s->plugins, i);
                if (!pl) continue;
                if (cui_menu_item(ui, pl->title, .icon = CUI_CODICON_EDIT)) {
                    s->open = false;
                    cui_popover_close(ui, s->menu_id);
                    if (pl->kind == 0) {
                        s->dialog_open = true;
                        s->plugin = i;
                        s->content[0] = 0;
                        s->error[0] = 0;
                    }
                    break;
                }
            }
            cui_context_menu_end(ui);
        } else {
            /* 菜单被 Esc / 点击外部关闭 */
            s->open = false;
            if (!s->dialog_open) annot_session_cancel(s);
        }
    }

    /* 2) 内容输入对话框 */
    if (s->dialog_open) {
        const annot_plugin *pl = annot_plugin_at(s->plugins, s->plugin);
        const char *title = pl && pl->title[0] ? pl->title : "手写标注";
        cui_input_opts io;
        memset(&io, 0, sizeof io);
        io.label = pl && pl->label[0] ? pl->label : "标注内容";
        io.placeholder = pl && pl->placeholder[0] ? pl->placeholder : "输入标注内容…";
        io.autofocus = true;
        io.height = 110;
        io.error = s->error[0] ? s->error : NULL;
        bool open = true;
        cui_dialog(ui, title, &open,
                   .description = "为选中的文本添加标注；卡片会显示在选中行上方，"
                                  "可拖动手柄、钉住常驻或复制完整内容。",
                   .width = 440) {
            int r = cui_textarea_ex(ui, "annot.content", s->content, sizeof s->content, &io);
            if (r & CUI_CHANGED) s->error[0] = 0;
            cui_dialog_footer(ui) {
                if (cui_button(ui, "取消")) open = false;
                bool go = (r & CUI_SUBMITTED) != 0;
                if (cui_button(ui, "确定", .variant = CUI_BUTTON_PRIMARY)) go = true;
                if (go && annot_session_submit(s)) open = false;
            }
        }
        if (!open && s->dialog_open) {
            s->dialog_open = false;
            annot_session_cancel(s);
        }
    }
}
