/* ============================================================================
 *  appconfig.c —— 配置的读、写、默认值
 * ----------------------------------------------------------------------------
 *  一、文件在哪
 * ----------------------------------------------------------------------------
 *      %LOCALAPPDATA%\CIMTools\config.json
 *
 *  用 LOCALAPPDATA 而不是程序目录：安装到 Program Files 时那里通常不可写，
 *  而"每个用户一套配置"本来就更合理。目录不存在就建（只建一层）。
 *
 *  二、为什么用 Jansson
 * ----------------------------------------------------------------------------
 *  配置里全是嵌套结构（规则是数组、每条又是对象），自己拼文本既要转义又要
 *  兼容旧版本缺字段，容易写成半吊子解析器。Jansson 已随工程静态编译，直接
 *  json_loadf / json_dumpf 就行；它负责转义、类型和错误位置。
 *
 *  三、写盘为什么"临时文件 + 改名"
 * ----------------------------------------------------------------------------
 *  直接覆写正式文件时，如果进程在写到一半崩溃（或断电），留下的是半个 JSON：
 *  下次启动解析失败，用户的主题、历史、波特率全都回到默认值。先写
 *  `config.json.tmp`，fflush 之后再 MoveFileExW 原子替换，任何时刻正式文件
 *  要么是旧的完整版、要么是新的完整版。
 *
 *  四、字段缺失 / 类型不对怎么办
 * ----------------------------------------------------------------------------
 *  一律"保留默认值"。这样加字段不需要写迁移代码，用户手改坏了某个字段也只
 *  影响那一个字段。唯一需要版本号的地方是将来真做了不兼容改动，那时读
 *  root["version"] 判断即可（现在只写不读）。
 * ==========================================================================*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>     /* SHGetKnownFolderPath：LOCALAPPDATA 的规范取法 */

#include <jansson.h>

#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <wchar.h>

#include "appconfig.h"

/* ============================================================================
 *  一、内置默认值
 * ----------------------------------------------------------------------------
 *  这些就是"没配置过"时的样子，必须和改动前的硬编码值完全一致，否则老用户
 *  升级上来会看到界面突然变了样。
 *
 *  默认高亮规则（11 条）覆盖串口/嵌入式日志里最常见的记号。宿主只提供 pattern，
 *  编译、缓存与视图绑定都由 cui_logview_rules_* 负责。
 *
 *      时间戳 [12:34:56.789]     灰   最不抢眼，但保留结构
 *      浮点数 / 科学计数法        绿   ADC、温度、电压
 *      MAC 地址 AA:BB:CC:DD:EE:FF 青   蓝牙/WiFi 调试
 *      "引号字符串"              青绿 AT 命令与响应
 *      0x 十六进制               紫   寄存器值
 *      十六进制字节串            橙   收发的原始帧
 *      长十六进制串              蓝   CRC / 句柄 / 地址
 *      普通整数                  蓝   计数、状态码
 *      info / debug / error      黄/蓝/红 日志级别
 *
 *  注意 regex=false 表示"区分大小写的字面量"（不是正则）。info/debug/error
 *  故意用字面量 —— 日志级别通常就是小写，字面量比正则快一个数量级。
 * ==========================================================================*/
static const cui_logview_rule k_default_rules[] = {
    /* 时间戳：[12:34:56.789] —— 灰色，让眼睛能快速跳过 */
    {.pattern = "\\[\\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\]", .regex = true, .foreground = 0x666678},
    /* 浮点数与科学计数法：1.23e-5 */
    {.pattern = "\\d*\\.\\d+([eE][-+]?\\d+)?", .regex = true, .foreground = 0x2e7d32},
    /* MAC 地址：AA:BB:CC:DD:EE:FF */
    {.pattern = "[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}", .regex = true, .foreground = 0x008c64},
    /* 双引号串：AT 命令与模组响应 */
    {.pattern = "\"\\S+?\"", .regex = true, .foreground = 0x009688},
    /* 0x 前缀的十六进制常量 */
    {.pattern = "0[xX][0-9a-fA-F]+", .regex = true, .foreground = 0xcc31c9},
    /* 空格分隔的十六进制字节串：收发的原始帧 */
    {.pattern = "\\b([0-9a-fA-F]{2}\\s)+([0-9a-fA-F]{2})", .regex = true, .foreground = 0xff9800},
    /* 4 位以上的十六进制串：CRC、句柄、地址 */
    {.pattern = "\\b[0-9a-fA-F]{4,}\\b", .regex = true, .foreground = 0x3680af},
    /* 普通十进制整数 */
    {.pattern = "\\d+", .regex = true, .foreground = 0x3680af},
    /* 日志级别：字面量匹配，info 加粗突出 */
    {.pattern = "info",  .regex = false, .foreground = 0xfbbd01, .bold = true},
    {.pattern = "debug", .regex = false, .foreground = 0x01aeed, .underline = true},
    {.pattern = "error", .regex = false, .foreground = 0xff0000, .bold = true},
};
#define CFG_DEFAULT_RULE_COUNT ((size_t)(sizeof k_default_rules / sizeof k_default_rules[0]))

/* 强调色的名字（写进 JSON 用，可读性比枚举数字好）。顺序必须与 cui_accent 一致。 */
static const char *const k_accent_names[] = {
    "neutral", "violet", "blue", "green", "amber", "orange", "coral", "rose"
};
#define CFG_ACCENT_COUNT ((int)(sizeof k_accent_names / sizeof k_accent_names[0]))

/* ============================================================================
 *  二、内存模型
 * ==========================================================================*/
typedef struct {
    bool ready;                 /* 已经尝试过 load（成功与否都算） */
    bool loaded_ok;             /* 这次确实读到了可用文件 */

    bool light;                 /* false = 深色（与旧版默认一致） */
    int accent;                 /* cui_accent，默认 CUI_ACCENT_BLUE */

    wchar_t dir_w[512];
    wchar_t path_w[640];
    char path_u8[1024];

    /* 词法规则：pattern 深拷贝到下面的二维数组，rules[i].pattern 指过来 */
    size_t rule_count;
    cui_logview_rule rules[CIM_CONFIG_RULE_MAX];
    char pattern[CIM_CONFIG_RULE_MAX][CIM_CONFIG_PATTERN_CAP];

    int baud[CIM_CONFIG_BAUD_MAX];   /* 最近添加的在前 */
    int baud_count;

    char ports[CIM_CONFIG_PORT_MAX][CIM_CONFIG_PORT_CAP];  /* 最近打开的在前 */
    int port_count;

    cui_logview_history *history;
    unsigned long long history_rev;   /* 已经写进文件的历史版本 */
} cfg_state;

static cfg_state g;

/* ============================================================================
 *  三、工具
 * ==========================================================================*/
static void cfg_warn(const char *what, const wchar_t *path) {
    /* 配置出错不该打扰用户：只往 stderr 写一行，界面照常跑。 */
    fprintf(stderr, "[config] %s: %ls\n", what, path ? path : L"(null)");
}

/* 把内置默认规则拷进模型（深拷贝 pattern）。set_rules 与首次加载共用。 */
static bool cfg_copy_rules(const cui_logview_rule *rules, size_t count) {
    if (!rules || !count || count > CIM_CONFIG_RULE_MAX) return false;
    /* 自己拷自己会把 pattern 缓冲的 src/dst 叠在一起：调用方传回 g.rules 时直接认。 */
    if (rules == g.rules) { g.rule_count = count; return true; }
    /* 先校验，避免拷到一半失败留下半张表 */
    for (size_t i = 0; i < count; i++) {
        if (!rules[i].pattern) return false;
        if (strlen(rules[i].pattern) >= CIM_CONFIG_PATTERN_CAP) return false;
    }
    for (size_t i = 0; i < count; i++) {
        snprintf(g.pattern[i], sizeof g.pattern[i], "%s", rules[i].pattern);
        g.rules[i] = rules[i];
        g.rules[i].pattern = g.pattern[i];
    }
    g.rule_count = count;
    return true;
}

static void cfg_defaults(void) {
    g.light = false;                         /* 深色优先，见 main.c 的注释 */
    g.accent = CUI_ACCENT_BLUE;
    cfg_copy_rules(k_default_rules, CFG_DEFAULT_RULE_COUNT);
    g.baud_count = 0;
    g.port_count = 0;
}

/* ============================================================================
 *  四、路径
 * ==========================================================================*/
static void cfg_make_path(void) {
    wchar_t base[384] = {0};
    PWSTR known = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, KF_FLAG_CREATE, NULL, &known)) && known) {
        wcsncpy(base, known, (sizeof base / sizeof base[0]) - 1);
        CoTaskMemFree(known);
    } else {
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, (DWORD)(sizeof base / sizeof base[0]));
        if (!n || n >= sizeof base / sizeof base[0]) { base[0] = 0; }
    }
    if (!base[0]) return;   /* 连这个都没有：内存模式，不落盘 */

    wchar_t app[64] = {0};
    if (!MultiByteToWideChar(CP_UTF8, 0, CIMTOOLS_APP_NAME, -1, app, (int)(sizeof app / sizeof app[0])))
        return;

    _snwprintf(g.dir_w, sizeof g.dir_w / sizeof g.dir_w[0], L"%ls\\%ls", base, app);
    _snwprintf(g.path_w, sizeof g.path_w / sizeof g.path_w[0], L"%ls\\config.json", g.dir_w);
    /* 目录不存在就建；已存在时 CreateDirectory 返回 FALSE + ERROR_ALREADY_EXISTS，
     * 这种情况不需要处理。 */
    CreateDirectoryW(g.dir_w, NULL);

    if (!WideCharToMultiByte(CP_UTF8, 0, g.path_w, -1, g.path_u8, (int)sizeof g.path_u8, NULL, NULL))
        g.path_u8[0] = 0;
}

/* ============================================================================
 *  五、读
 * ==========================================================================*/
/* 从 JSON 里取整数，类型不对就保留默认。 */
static bool cfg_get_int(json_t *obj, const char *key, int *out) {
    json_t *v = json_object_get(obj, key);
    if (!json_is_integer(v)) return false;
    json_int_t n = json_integer_value(v);
    if (n < INT_MIN || n > INT_MAX) return false;
    *out = (int)n;
    return true;
}

static void cfg_apply_rules(json_t *root) {
    json_t *lexer = json_object_get(root, "lexer");
    json_t *list = lexer ? json_object_get(lexer, "rules") : NULL;
    if (!json_is_array(list)) return;
    size_t n = json_array_size(list);
    if (!n || n > CIM_CONFIG_RULE_MAX) return;

    /* 先落到临时表再统一拷贝：任何一条不合法都整张表作废，回退默认。
     * pattern 指向 API 给的临时缓冲，cfg_copy_rules 会深拷贝。 */
    cui_logview_rule tmp[CIM_CONFIG_RULE_MAX];
    memset(tmp, 0, sizeof tmp);
    size_t used = 0;
    for (size_t i = 0; i < n; i++) {
        json_t *item = json_array_get(list, i);
        if (!json_is_object(item)) return;
        json_t *pattern = json_object_get(item, "pattern");
        if (!json_is_string(pattern) || !json_string_length(pattern)) return;
        memset(&tmp[used], 0, sizeof tmp[used]);
        tmp[used].pattern = json_string_value(pattern);
        json_t *regex = json_object_get(item, "regex");
        tmp[used].regex = json_is_true(regex);
        int value = 0;
        if (cfg_get_int(item, "foreground", &value)) tmp[used].foreground = (unsigned)value;
        if (cfg_get_int(item, "background", &value)) tmp[used].background = (unsigned)value;
        tmp[used].bold = json_is_true(json_object_get(item, "bold"));
        tmp[used].italic = json_is_true(json_object_get(item, "italic"));
        tmp[used].underline = json_is_true(json_object_get(item, "underline"));
        tmp[used].background_set = json_is_true(json_object_get(item, "background_set"));
        tmp[used].fixed_background = json_is_true(json_object_get(item, "fixed_background"));
        used++;
    }
    cfg_copy_rules(tmp, used);
}

static void cfg_apply_history(json_t *root) {
    json_t *find = json_object_get(root, "find");
    json_t *list = find ? json_object_get(find, "history") : NULL;
    if (!json_is_array(list) || !g.history) return;
    size_t n = json_array_size(list);
    if (n > CUI_LOGVIEW_HISTORY_MAX) n = CUI_LOGVIEW_HISTORY_MAX;
    /* 文件里 0 号是"最近使用"。倒着 push，先压最旧的，最后压最新的，
     * 于是它正好落在 0 位——和 MRU 的构造顺序一致。 */
    for (size_t i = n; i > 0; i--) {
        json_t *item = json_array_get(list, i - 1);
        if (!json_is_object(item)) continue;
        json_t *text = json_object_get(item, "text");
        if (!json_is_string(text) || !json_string_length(text)) continue;
        cui_logview_search_rule rule;
        memset(&rule, 0, sizeof rule);
        rule.text = json_string_value(text);
        rule.case_sensitive = json_is_true(json_object_get(item, "case"));
        rule.whole_word = json_is_true(json_object_get(item, "whole"));
        rule.regex = json_is_true(json_object_get(item, "regex"));
        rule.enabled = true;
        cui_logview_history_push(g.history, &rule);
    }
    g.history_rev = cui_logview_history_revision(g.history);
}

static void cfg_apply_uart(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) return;
    json_t *list = json_object_get(uart, "bauds");
    if (json_is_array(list)) {
        size_t n = json_array_size(list);
        for (size_t i = 0; i < n && g.baud_count < CIM_CONFIG_BAUD_MAX; i++) {
            json_t *item = json_array_get(list, i);
            if (!json_is_integer(item)) continue;
            json_int_t v = json_integer_value(item);
            if (v < 50 || v > 4000000) continue;
            /* 去重：同一个速率出现两次（用户手改过）时只留第一个 */
            bool dup = false;
            for (int k = 0; k < g.baud_count; k++) if (g.baud[k] == (int)v) dup = true;
            if (!dup) g.baud[g.baud_count++] = (int)v;
        }
    }
    json_t *ports = json_object_get(uart, "ports");
    if (json_is_array(ports)) {
        size_t n = json_array_size(ports);
        for (size_t i = 0; i < n && g.port_count < CIM_CONFIG_PORT_MAX; i++) {
            json_t *item = json_array_get(ports, i);
            if (!json_is_string(item) || !json_string_length(item)) continue;
            snprintf(g.ports[g.port_count], sizeof g.ports[0], "%s", json_string_value(item));
            g.port_count++;
        }
    }
}

static void cfg_apply(json_t *root) {
    json_t *theme = json_object_get(root, "theme");
    if (json_is_string(theme)) {
        const char *v = json_string_value(theme);
        if (!strcmp(v, "light")) g.light = true;
        else if (!strcmp(v, "dark")) g.light = false;
    }
    json_t *accent = json_object_get(root, "accent");
    if (json_is_string(accent)) {
        const char *v = json_string_value(accent);
        for (int i = 0; i < CFG_ACCENT_COUNT; i++)
            if (!strcmp(v, k_accent_names[i])) g.accent = i;
    }
    cfg_apply_rules(root);
    cfg_apply_history(root);
    cfg_apply_uart(root);
}

/* ============================================================================
 *  六、写
 * ==========================================================================*/
static json_t *cfg_rules_json(void) {
    json_t *list = json_array();
    for (size_t i = 0; i < g.rule_count; i++) {
        const cui_logview_rule *r = &g.rules[i];
        json_t *item = json_object();
        json_object_set_new(item, "pattern", json_string(r->pattern));
        json_object_set_new(item, "regex", json_boolean(r->regex));
        json_object_set_new(item, "foreground", json_integer((json_int_t)r->foreground));
        json_object_set_new(item, "background", json_integer((json_int_t)r->background));
        json_object_set_new(item, "bold", json_boolean(r->bold));
        json_object_set_new(item, "italic", json_boolean(r->italic));
        json_object_set_new(item, "underline", json_boolean(r->underline));
        json_object_set_new(item, "background_set", json_boolean(r->background_set));
        json_object_set_new(item, "fixed_background", json_boolean(r->fixed_background));
        json_array_append_new(list, item);
    }
    return list;
}

static json_t *cfg_history_json(void) {
    json_t *list = json_array();
    int n = cui_logview_history_count(g.history);
    for (int i = 0; i < n; i++) {
        cui_logview_search_rule rule;
        if (!cui_logview_history_get(g.history, i, &rule)) continue;
        json_t *item = json_object();
        json_object_set_new(item, "text", json_string(rule.text));
        json_object_set_new(item, "case", json_boolean(rule.case_sensitive));
        json_object_set_new(item, "whole", json_boolean(rule.whole_word));
        json_object_set_new(item, "regex", json_boolean(rule.regex));
        json_array_append_new(list, item);
    }
    return list;
}

static json_t *cfg_bauds_json(void) {
    json_t *list = json_array();
    for (int i = 0; i < g.baud_count; i++)
        json_array_append_new(list, json_integer(g.baud[i]));
    return list;
}

static json_t *cfg_ports_json(void) {
    json_t *list = json_array();
    for (int i = 0; i < g.port_count; i++)
        json_array_append_new(list, json_string(g.ports[i]));
    return list;
}

/* 写盘。任何一步失败都只打一行日志：配置是"锦上添花"，不能因为它不让程序跑。 */
static void cfg_write(void) {
    if (!g.path_w[0]) return;

    json_t *root = json_object();
    json_object_set_new(root, "version", json_integer(1));
    json_object_set_new(root, "theme", json_string(g.light ? "light" : "dark"));
    int accent = (g.accent >= 0 && g.accent < CFG_ACCENT_COUNT) ? g.accent : CUI_ACCENT_BLUE;
    json_object_set_new(root, "accent", json_string(k_accent_names[accent]));

    json_t *lexer = json_object();
    json_object_set_new(lexer, "rules", cfg_rules_json());
    json_object_set_new(root, "lexer", lexer);

    json_t *find = json_object();
    json_object_set_new(find, "history", cfg_history_json());
    json_object_set_new(root, "find", find);

    json_t *uart = json_object();
    json_object_set_new(uart, "bauds", cfg_bauds_json());
    json_object_set_new(uart, "ports", cfg_ports_json());
    json_object_set_new(root, "uart", uart);

    wchar_t tmp[700];
    _snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", g.path_w);
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) {
        cfg_warn("open temp failed", tmp);
        json_decref(root);
        return;
    }
    /* JSON_ENSURE_ASCII：非 ASCII 一律 \u 转义，文件本身永远是纯 ASCII，
     * 用什么编码打开都不会乱码；JSON_INDENT 只为手改时能看懂。 */
    bool ok = json_dumpf(root, f, JSON_INDENT(2) | JSON_ENSURE_ASCII) == 0;
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    json_decref(root);

    if (!ok) {
        _wremove(tmp);
        cfg_warn("write failed", tmp);
        return;
    }
    /* 原子替换：要么旧文件完整，要么新文件完整，不存在半截 JSON。 */
    if (!MoveFileExW(tmp, g.path_w, MOVEFILE_REPLACE_EXISTING)) {
        cfg_warn("replace failed", g.path_w);
        _wremove(tmp);
    }
}

/* ============================================================================
 *  七、公开接口
 * ==========================================================================*/
bool cim_config_load(void) {
    if (g.ready) return g.loaded_ok;

    memset(&g, 0, sizeof g);
    g.ready = true;
    g.history = cui_logview_history_create();
    cfg_defaults();
    cfg_make_path();

    json_error_t error;
    if (g.path_w[0]) {
        FILE *f = _wfopen(g.path_w, L"rb");
        if (f) {
            json_t *root = json_loadf(f, 0, &error);
            fclose(f);
            if (root) {
                cfg_apply(root);
                json_decref(root);
                g.loaded_ok = true;
            } else {
                /* 解析失败：保留默认值，并把这个坏文件挪开一点的代价不值得，
                 * 下一次写盘就会覆盖它。这里只报位置，方便排查手改错误。 */
                fprintf(stderr, "[config] parse error at line %d column %d: %s\n",
                        error.line, error.column, error.text);
            }
        }
    }
    /* 历史是组件侧维护的，初始版本号以加载完为准，避免启动第一帧就写一次盘。 */
    g.history_rev = cui_logview_history_revision(g.history);

    /* 第一次运行（没有文件，或文件坏了）：把默认值原样落一份盘。这样用户
     * 打开 config.json 就能看到有哪些字段、默认值长什么样，也能直接改。 */
    if (!g.loaded_ok && g.path_w[0]) cfg_write();
    return g.loaded_ok;
}

void cim_config_shutdown(void) {
    if (g.history) cui_logview_history_destroy(g.history);
    g.history = NULL;
}

const char *cim_config_path(void) {
    cim_config_load();
    return g.path_u8;
}

void cim_config_save(void) {
    cim_config_load();
    cfg_write();
}

void cim_config_tick(void) {
    cim_config_load();
    if (!g.history) return;
    unsigned long long rev = cui_logview_history_revision(g.history);
    if (rev == g.history_rev) return;    /* 绝大多数帧走到这里就返回 */
    g.history_rev = rev;
    cfg_write();
}

/* ---- 主题与强调色 ---- */
bool cim_config_light(void) {
    cim_config_load();
    return g.light;
}

void cim_config_set_light(bool light) {
    cim_config_load();
    if (g.light == light) return;
    g.light = light;
    cfg_write();
}

int cim_config_accent(void) {
    cim_config_load();
    return g.accent;
}

void cim_config_set_accent(int accent) {
    cim_config_load();
    if (accent < 0 || accent >= CFG_ACCENT_COUNT || g.accent == accent) return;
    g.accent = accent;
    cfg_write();
}

/* ---- 词法规则 ---- */
const cui_logview_rule *cim_config_rules(size_t *count) {
    cim_config_load();
    if (count) *count = g.rule_count;
    return g.rules;
}

bool cim_config_set_rules(const cui_logview_rule *rules, size_t count) {
    cim_config_load();
    if (!cfg_copy_rules(rules, count)) return false;
    cfg_write();
    return true;
}

/* ---- 查找历史 ---- */
cui_logview_history *cim_config_history(void) {
    cim_config_load();
    return g.history;
}

/* ---- 自定义波特率 ---- */
int cim_config_baud_count(void) {
    cim_config_load();
    return g.baud_count;
}

int cim_config_baud_at(int index) {
    cim_config_load();
    return (index >= 0 && index < g.baud_count) ? g.baud[index] : 0;
}

bool cim_config_baud_add(int rate) {
    cim_config_load();
    if (rate <= 0 || !g.path_w[0]) return false;
    int at = -1;
    for (int i = 0; i < g.baud_count; i++) if (g.baud[i] == rate) { at = i; break; }
    if (at == 0) return false;                    /* 已经在最前，不用写盘 */
    if (at > 0) {                                 /* 提前：MRU */
        memmove(g.baud + 1, g.baud, sizeof g.baud[0] * (size_t)at);
    } else {
        int keep = g.baud_count < CIM_CONFIG_BAUD_MAX ? g.baud_count : CIM_CONFIG_BAUD_MAX - 1;
        memmove(g.baud + 1, g.baud, sizeof g.baud[0] * (size_t)keep);
        if (g.baud_count < CIM_CONFIG_BAUD_MAX) g.baud_count++;
    }
    g.baud[0] = rate;
    cfg_write();
    return true;
}

/* ---- 最近打开的串口 ---- */
int cim_config_port_count(void) {
    cim_config_load();
    return g.port_count;
}

const char *cim_config_port_at(int index) {
    cim_config_load();
    return (index >= 0 && index < g.port_count) ? g.ports[index] : "";
}

const char *cim_config_last_port(void) {
    cim_config_load();
    return g.port_count ? g.ports[0] : "";
}

bool cim_config_port_add(const char *name) {
    cim_config_load();
    if (!name || !name[0] || !g.path_w[0]) return false;
    if (strlen(name) >= CIM_CONFIG_PORT_CAP) return false;
    int at = -1;
    for (int i = 0; i < g.port_count; i++) if (!strcmp(g.ports[i], name)) { at = i; break; }
    if (at == 0) return false;
    if (at > 0) {
        memmove(g.ports + 1, g.ports, sizeof g.ports[0] * (size_t)at);
    } else {
        int keep = g.port_count < CIM_CONFIG_PORT_MAX ? g.port_count : CIM_CONFIG_PORT_MAX - 1;
        memmove(g.ports + 1, g.ports, sizeof g.ports[0] * (size_t)keep);
        if (g.port_count < CIM_CONFIG_PORT_MAX) g.port_count++;
    }
    snprintf(g.ports[0], sizeof g.ports[0], "%s", name);
    cfg_write();
    return true;
}
