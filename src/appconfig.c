/* ============================================================================
 *  appconfig.c —— 配置的读、写、默认值、多实例同步
 * ----------------------------------------------------------------------------
 *  一、文件在哪
 * ----------------------------------------------------------------------------
 *      %LOCALAPPDATA%\CIMTools\config.json
 *
 *  用 LOCALAPPDATA 而不是程序目录：安装到 Program Files 时那里通常不可写，
 *  而"每个用户一套配置"本来就更合理。目录不存在就建（只建一层）。
 *  调试/自动化验收可以用环境变量 `CIM_CONFIG_DIR` 换成任意目录（比如
 *  同时起两个实例、又不污染用户真实配置时）。
 *
 *  二、为什么用 Jansson
 * ----------------------------------------------------------------------------
 *  配置里全是嵌套结构（规则是数组、每条又是对象），自己拼文本既要转义又要
 *  兼容旧版本缺字段，容易写成半吊子解析器。Jansson 已随工程静态编译，直接
 *  用 json_loadb / json_dumpb 就行；它负责转义、类型和错误位置。
 *
 *  三、写盘为什么"临时文件 + 改名"
 * ----------------------------------------------------------------------------
 *  直接覆写正式文件时，如果进程在写到一半崩溃（或断电），留下的是半个 JSON：
 *  下次启动解析失败，用户的主题、历史、波特率全都回到默认值。先写
 *  `config.json.tmp`，写完再 MoveFileExW 原子替换，任何时刻正式文件要么是旧的
 *  完整版、要么是新的完整版。
 *
 *  四、多开（同一台机器同时跑多个实例）—— 这是本文件最需小心的地方
 * ----------------------------------------------------------------------------
 *  ① 写盘不是"把内存里的整份模型倒出去"，而是**读-改-写**：拿锁 → 重新读盘上
 *     那份 JSON → 只覆盖本次真正改过的那几个子树（theme/accent、lexer、find、
 *     uart.bauds、uart.ports）→ 原子替换 → 放锁。别的实例写的字段原样留在盘上，
 *     不会因为我这份内存旧就被抹掉。代价是每次写多一次读盘 + 解析，配置只有
 *     几十 KB，而且写盘是用户操作触发的（点主题、加波特率），完全值得。
 *  ② 互斥用**锁文件**（独占打开 `config.lock`）而不是命名互斥量：跨会话可用、
 *     进程崩了由系统自动释放、不需要任何权限。等锁最多 200 ms（正常写一次是
 *     毫秒级，等不到就说明撞上了一个很慢的对手），跳过这次写盘、dirty 位留着，
 *     下一帧 tick 再试——配置晚一帧落地没关系，卡住界面才是大事。
 *  ③ 列表型配置（波特率 / 最近串口 / 查找历史）写入时做**并集**：本地顺序在前，
 *     盘上有而本地没有的接在后面。并发下 MRU 的精确顺序无法保证，但一条都不能丢。
 *  ④ 监听别人的改动：后台线程 ReadDirectoryChangesW 盯住配置目录，只认
 *     `config.json`（`.tmp`、`.lock` 一律不理）；命中就置标志 + PostMessage 敲一下
 *     主循环（界面静止时它睡在消息循环里，不敲不会出帧，也就不会有人去同步）。
 *  ⑤ 主循环每帧 tick 一次：盘上内容的哈希与"我自己上次写下的字节"不同，才整份
 *     吸收；相同就说明是自己刚写的，什么都不做（否则自己的写会触发自己重载）。
 *  ⑥ 兜底：ReadDirectoryChangesW 在网络盘、某些安全软件下面会丢通知，所以 tick
 *     里每秒还会 stat 一次（只比 mtime + 尺寸）。丢了通知最迟 1 秒也能同步。
 *
 *  五、字段缺失 / 类型不对怎么办
 * ----------------------------------------------------------------------------
 *  一律"回默认值"（不是"保留上一份"）。这样加字段不需要写迁移代码，用户手改坏了
 *  某个字段也只影响那一个字段。唯一的例外是整份文件解析失败：这时保留当前内存里
 *  的设置不动（多半是用户正在编辑器里改到一半），等他存好下一份干净的再吸收。
 *
 *  六、监听线程里能用什么
 * ----------------------------------------------------------------------------
 *  只用 Win32 API（CreateFile / ReadDirectoryChangesW / PostMessage /
 *  InterlockedExchange），不碰 CRT，也不碰 g 里除 `watch_hit` / `wake` 之外的字段。
 *  原因：这是 CreateThread 起出来的线程，走 CRT 要 _beginthreadex；而所有模型
 *  读写都必须留在 UI 线程，否则要再加一层锁。监听线程只做"敲一下"，活儿全在主线程。
 * ==========================================================================*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>     /* SHGetKnownFolderPath：LOCALAPPDATA 的规范取法 */

#include <jansson.h>

#include <stdio.h>
#include <stdlib.h>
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

/* 待写盘的子树。setter 只置位，真正落盘由 cfg_commit() 统一做：一次用户操作
 * 可能同时改好几处，攒在一个事务里只写一次文件。 */
#define CFG_DIRTY_THEME   0x01u
#define CFG_DIRTY_LEXER   0x02u
#define CFG_DIRTY_HISTORY 0x04u
#define CFG_DIRTY_BAUD    0x08u
#define CFG_DIRTY_PORTS   0x10u
#define CFG_DIRTY_DEFBAUD 0x20u
#define CFG_DIRTY_SEND    0x40u
#define CFG_DIRTY_FAV     0x80u
#define CFG_DIRTY_FNSPLIT 0x100u
#define CFG_DIRTY_LUASCRIPT 0x200u
#define CFG_DIRTY_ALL     0x3FFu

/* FNV-1a 64：比 CRC32 少一层查表，用来判断"盘上这份内容是不是我自己写的"。 */
static unsigned long long cfg_hash(const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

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
    wchar_t lock_w[700];
    char path_u8[1024];
    char dir_u8[512];

    /* 词法规则：pattern 深拷贝到下面的二维数组，rules[i].pattern 指过来 */
    size_t rule_count;
    cui_logview_rule rules[CIM_CONFIG_RULE_MAX];
    char pattern[CIM_CONFIG_RULE_MAX][CIM_CONFIG_PATTERN_CAP];

    int baud[CIM_CONFIG_BAUD_MAX];   /* 最近添加的在前 */
    int baud_count;
    int baud_last;                   /* 上次真正用过的速率，0 = 还没记录 */

    char ports[CIM_CONFIG_PORT_MAX][CIM_CONFIG_PORT_CAP];  /* 最近打开的在前 */
    int port_count;

    /* 串口参数收藏：0 号是卡片区最前面那张。整表由本模块持有，界面只读。 */
    cim_favorite favorites[CIM_CONFIG_FAVORITE_MAX];
    int favorite_count;

    /* 串口页功能区的分栏比例（千分比，0 = 收起）。见 appconfig.h 的说明。 */
    int fn_split;

    /* 串口页「Lua脚本」页签上次打开的那个文件：相对 script 根，空串 = 没记录。
     * 只在首帧扫描时被读一次，所以别的实例改它不会打断正在编辑的缓冲。 */
    char lua_script[CIM_CONFIG_LUA_SCRIPT_CAP];

    cui_logview_history *history;
    unsigned long long history_rev;   /* 已经写进文件的历史版本 */

    /* 单条发送面板：界面每帧把当前值推过来（cim_config_set_send_single），
     * 变了才置 pending，去抖 0.6 秒再落盘——文本框每敲一个字都要写盘的话
     * 磁盘和锁都受不了。 */
    cim_send_state send;
    /* 多条发送的指令条：与单条共用 period_ms，条目各自带编码/追加/勾选。 */
    cim_send_multi multi;
    bool send_pending;
    unsigned long long send_at;

    /* ---- 多实例同步 ---- */
    unsigned dirty;                      /* 待写盘的 CFG_DIRTY_* 位 */
    unsigned long long disk_hash;        /* 盘上那份内容的哈希（自己写的/刚读的） */
    unsigned long long bad_hash;         /* 解析失败的那份内容，避免每帧重试同一个坏文件 */
    unsigned long long file_sig;         /* stat 兜底用：mtime + 尺寸 */
    unsigned long long poll_at;          /* 上次 stat 的时刻（GetTickCount64） */

    HANDLE watch_thread;
    HANDLE watch_stop;
    HWND wake;                           /* 监听线程往这里 PostMessage */
    volatile LONG watch_hit;             /* 监听线程看到 config.json 变了 */
    bool watch_ok;
} cfg_state;

static cfg_state g;

/* ============================================================================
 *  三、工具
 * ==========================================================================*/
static void cfg_warn(const char *what, const wchar_t *path) {
    /* 配置出错不该打扰用户：只往 stderr 写一行，界面照常跑。 */
    fprintf(stderr, "[config] %s: %ls\n", what, path ? path : L"(null)");
}

/* 把规则表深拷贝进模型。count 为 0 或 pattern 非法时返回 false，模型不动。
 * set_rules、默认值、从盘上加载三处共用，避免各写一份拷贝逻辑。 */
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

/* ============================================================================
 *  四、路径
 * ==========================================================================*/
static void cfg_make_path(void) {
    static const size_t cap = sizeof g.dir_w / sizeof g.dir_w[0];

    /* 调试开关优先：`CIM_CONFIG_DIR` 直接指定配置目录。自动化验收同时起两个
     * 实例时用它隔离，不会把开发机的真实配置改掉。 */
    DWORD env = GetEnvironmentVariableW(L"CIM_CONFIG_DIR", g.dir_w, (DWORD)cap);
    if (!env || env >= cap) {
        wchar_t base[384] = {0};
        PWSTR known = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, KF_FLAG_CREATE, NULL, &known)) && known) {
            wcsncpy(base, known, (sizeof base / sizeof base[0]) - 1);
            CoTaskMemFree(known);
        } else {
            DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, (DWORD)(sizeof base / sizeof base[0]));
            if (!n || n >= sizeof base / sizeof base[0]) { base[0] = 0; }
        }
        if (!base[0]) { g.dir_w[0] = 0; return; }   /* 连这个都没有：内存模式，不落盘 */

        wchar_t app[64] = {0};
        if (!MultiByteToWideChar(CP_UTF8, 0, CIMTOOLS_APP_NAME, -1, app, (int)(sizeof app / sizeof app[0]))) {
            g.dir_w[0] = 0;
            return;
        }
        _snwprintf(g.dir_w, cap, L"%ls\\%ls", base, app);
    }

    _snwprintf(g.path_w, sizeof g.path_w / sizeof g.path_w[0], L"%ls\\config.json", g.dir_w);
    _snwprintf(g.lock_w, sizeof g.lock_w / sizeof g.lock_w[0], L"%ls\\config.lock", g.dir_w);
    /* 目录不存在就建；已存在时 CreateDirectory 返回 FALSE + ERROR_ALREADY_EXISTS，
     * 这种情况不需要处理。这里只管一层，与 LOCALAPPDATA 一定存在的前提一致。 */
    CreateDirectoryW(g.dir_w, NULL);

    if (!WideCharToMultiByte(CP_UTF8, 0, g.path_w, -1, g.path_u8, (int)sizeof g.path_u8, NULL, NULL))
        g.path_u8[0] = 0;
}

/* ============================================================================
 *  五、读
 * ==========================================================================*/
/* 从 JSON 里取整数，类型不对就保留默认。 */
static bool cfg_get_int(json_t *obj, const char *key, int *out) {
    if (!json_is_object(obj)) return false;
    json_t *v = json_object_get(obj, key);
    if (!json_is_integer(v)) return false;
    json_int_t n = json_integer_value(v);
    if (n < INT_MIN || n > INT_MAX) return false;
    *out = (int)n;
    return true;
}

/* 把 JSON 数组解析成规则表（pattern 指向 Jansson 内部存储，拷贝由调用方做）。
 * 任何一条不合法就整张表作废：宁可回到默认规则，也不要一半新一半旧。 */
static bool cfg_parse_rules(json_t *list, cui_logview_rule *out, size_t cap, size_t *count) {
    *count = 0;
    if (!json_is_array(list)) return false;
    size_t n = json_array_size(list);
    if (!n || n > cap) return false;
    for (size_t i = 0; i < n; i++) {
        json_t *item = json_array_get(list, i);
        if (!json_is_object(item)) return false;
        json_t *pattern = json_object_get(item, "pattern");
        if (!json_is_string(pattern) || !json_string_length(pattern)) return false;
        if (strlen(json_string_value(pattern)) >= CIM_CONFIG_PATTERN_CAP) return false;
        cui_logview_rule *r = &out[i];
        memset(r, 0, sizeof *r);
        r->pattern = json_string_value(pattern);
        r->regex = json_is_true(json_object_get(item, "regex"));
        int value = 0;
        if (cfg_get_int(item, "foreground", &value)) r->foreground = (unsigned)value;
        if (cfg_get_int(item, "background", &value)) r->background = (unsigned)value;
        r->bold = json_is_true(json_object_get(item, "bold"));
        r->italic = json_is_true(json_object_get(item, "italic"));
        r->underline = json_is_true(json_object_get(item, "underline"));
        r->background_set = json_is_true(json_object_get(item, "background_set"));
        r->fixed_background = json_is_true(json_object_get(item, "fixed_background"));
        /* 新键 case_sensitive（true = 区分大小写，默认 false = 不区分）。
         * 老配置里是反义键 ignore_case，读到时取反迁移，免得升级后所有规则的
         * 大小写敏感度悄悄翻一遍。 */
        json_t *cs = json_object_get(item, "case_sensitive");
        if (json_is_boolean(cs)) {
            r->case_sensitive = json_is_true(cs);
        } else {
            json_t *legacy = json_object_get(item, "ignore_case");
            r->case_sensitive = json_is_boolean(legacy) ? !json_is_true(legacy) : false;
        }
        r->whole_word = json_is_true(json_object_get(item, "whole_word"));
        /* 互斥由写入口保证；文件是手改的也可能出现"正则 + 整词"，
         * 这种组合本身不矛盾（正则里包边界），照收。 */
    }
    *count = n;
    return true;
}

/* 规则表：文件是权威的，缺字段/任何一条不合法都整张表回默认（不能留半张）。 */
static void cfg_apply_rules(const json_t *root) {
    json_t *lexer = json_object_get(root, "lexer");
    json_t *list = lexer ? json_object_get(lexer, "rules") : NULL;
    cui_logview_rule tmp[CIM_CONFIG_RULE_MAX];
    size_t count = 0;
    if (cfg_parse_rules(list, tmp, CIM_CONFIG_RULE_MAX, &count) && cfg_copy_rules(tmp, count)) return;
    cfg_copy_rules(k_default_rules, CFG_DEFAULT_RULE_COUNT);
}

/* 查找历史：先清空再按文件重建。对象是共享的（视图借用了指针），所以只能用
 * replace 就地改内容，不能新建对象。 */
static void cfg_apply_history(const json_t *root) {
    if (!g.history) return;
    json_t *list = json_object_get(json_object_get(root, "find"), "history");
    cui_logview_history_replace(g.history, NULL, 0);
    if (!json_is_array(list)) return;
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
}

static void cfg_apply_uart(const json_t *root) {
    g.baud_count = 0;
    g.port_count = 0;
    g.baud_last = 0;
    g.fn_split = CIM_CONFIG_FN_SPLIT_DEF;
    g.lua_script[0] = 0;
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) return;

    /* Lua 页签上次打开的文件：相对路径，超过容量或含空字符的一律当没记录
     * （路径要拼到脚本根后面去，截断过的路径拼出来是个不存在的文件）。 */
    json_t *lua = json_object_get(uart, "lua_script");
    if (json_is_string(lua)) {
        const char *v = json_string_value(lua);
        size_t n = json_string_length(lua);
        if (n && n < CIM_CONFIG_LUA_SCRIPT_CAP && strlen(v) == n)
            snprintf(g.lua_script, sizeof g.lua_script, "%s", v);
    }

    /* 功能区分栏比例。0 是合法值（收起），所以这里不能用"0 = 没配过"的约定：
     * 字段缺失或越界都回默认值，只有 0..1000 的整数才认。 */
    json_t *fn = json_object_get(uart, "fn_split");
    if (json_is_integer(fn)) {
        json_int_t v = json_integer_value(fn);
        if (v >= 0 && v <= CIM_CONFIG_FN_SPLIT_MAX) g.fn_split = (int)v;
    }

    /* 默认波特率是个标量，独立于候选表存在：用户可能手删了 bauds 里的那一档，
     * 但"上次用的速率"仍然是有效信息。越界值一律当没记录。 */
    json_t *last = json_object_get(uart, "last_baud");
    if (json_is_integer(last)) {
        json_int_t v = json_integer_value(last);
        if (v >= 50 && v <= 4000000) g.baud_last = (int)v;
    }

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
            const char *name = json_string_value(item);
            if (strlen(name) >= CIM_CONFIG_PORT_CAP) continue;
            bool dup = false;
            for (int k = 0; k < g.port_count; k++) if (!strcmp(g.ports[k], name)) dup = true;
            if (dup) continue;
            snprintf(g.ports[g.port_count], sizeof g.ports[0], "%s", name);
            g.port_count++;
        }
    }
}

/* 收藏卡：整表按文件顺序铺开（0 号在最前）。缺字段、越界、描述为空的一律跳过——
 * 卡片是"点一下就能用"的东西，宁可少一张，也不要放一张点了会写出非法 DCB 的卡。 */
static void cfg_apply_favorites(const json_t *root) {
    g.favorite_count = 0;
    json_t *list = json_object_get(json_object_get(root, "uart"), "favorites");
    if (!json_is_array(list)) return;
    size_t n = json_array_size(list);
    for (size_t i = 0; i < n && g.favorite_count < CIM_CONFIG_FAVORITE_MAX; i++) {
        json_t *item = json_array_get(list, i);
        if (!json_is_object(item)) continue;
        json_t *desc = json_object_get(item, "desc");
        json_t *baud = json_object_get(item, "baud");
        if (!json_is_string(desc) || !json_string_length(desc)) continue;
        if (!json_is_integer(baud)) continue;
        json_int_t rate = json_integer_value(baud);
        json_int_t db = json_integer_value(json_object_get(item, "data_bits"));
        json_int_t sb = json_integer_value(json_object_get(item, "stop_bits"));
        json_int_t par = json_integer_value(json_object_get(item, "parity"));
        if (rate < 50 || rate > 4000000) continue;
        if (db < 5 || db > 8) continue;
        if (sb < 0 || sb > 2) continue;
        if (par < 0 || par > 4) continue;

        cim_favorite f;
        memset(&f, 0, sizeof f);
        snprintf(f.desc, sizeof f.desc, "%s", json_string_value(desc));
        f.baud = (int)rate;
        f.data_bits = (int)db;
        f.stop_bits = (int)sb;
        f.parity = (int)par;
        g.favorites[g.favorite_count++] = f;
    }
}

/* 单条发送面板的状态。字段都是"缺了就用默认"，范围越界也回默认：
 * 手改配置把 period 写成 0，界面不该因此每 0 毫秒发一次。 */
#define CFG_SEND_PERIOD_MIN 10
#define CFG_SEND_PERIOD_MAX 600000
#define CFG_SEND_PERIOD_DEF 1000
/* 输入框这类"高频改"的字段攒这么久再写盘：手打那段命令的过程中不会有任何磁盘
 * 动作，停手 0.6 秒后写一次。比"每帧写"省掉成百次 JSON 序列化 + 文件替换。 */
#define CFG_SEND_DEBOUNCE_MS 600

static void cfg_apply_send(const json_t *root) {
    if (g.send_pending) return;   /* 本地刚改过：盘上那份是旧的，别拿它盖掉用户正在打的字 */
    memset(&g.send, 0, sizeof g.send);
    g.send.cr_index = 0;                       /* CRLF */
    g.send.period_ms = CFG_SEND_PERIOD_DEF;
    memset(&g.multi, 0, sizeof g.multi);
    g.multi.period_ms = CFG_SEND_PERIOD_DEF;

    json_t *send = json_object_get(root, "send");
    json_t *single = json_object_get(send, "single");
    if (json_is_object(single)) {
        json_t *text = json_object_get(single, "text");
        if (json_is_string(text)) {
            const char *v = json_string_value(text);
            snprintf(g.send.text, sizeof g.send.text, "%s", v ? v : "");
        }
        json_t *cr = json_object_get(single, "append");
        if (json_is_integer(cr)) {
            json_int_t v = json_integer_value(cr);
            if (v >= 0 && v <= 3) g.send.cr_index = (int)v;
        }
        json_t *period = json_object_get(single, "period_ms");
        if (json_is_integer(period)) {
            json_int_t v = json_integer_value(period);
            if (v >= CFG_SEND_PERIOD_MIN && v <= CFG_SEND_PERIOD_MAX) g.send.period_ms = (int)v;
        }
        g.send.hex = json_is_true(json_object_get(single, "hex"));
        g.send.esc = json_is_true(json_object_get(single, "esc"));
        g.send.rts = json_is_true(json_object_get(single, "rts"));
        g.send.dtr = json_is_true(json_object_get(single, "dtr"));
    }

    /* 多条发送：{"period_ms": n, "items": [{text,note,enc,append,on}, ...]} */
    bool have_multi_period = false;
    json_t *multi = json_object_get(send, "multi");
    if (json_is_object(multi)) {
        json_t *period = json_object_get(multi, "period_ms");
        if (json_is_integer(period)) {
            json_int_t v = json_integer_value(period);
            if (v >= CFG_SEND_PERIOD_MIN && v <= CFG_SEND_PERIOD_MAX) {
                g.multi.period_ms = (int)v;
                have_multi_period = true;
            }
        }
        json_t *items = json_object_get(multi, "items");
        if (json_is_array(items)) {
            size_t n = json_array_size(items);
            if (n > CIM_CONFIG_SEND_ITEM_MAX) n = CIM_CONFIG_SEND_ITEM_MAX;
            for (size_t i = 0; i < n; i++) {
                json_t *it = json_array_get(items, i);
                if (!json_is_object(it)) continue;
                cim_send_item *d = &g.multi.items[g.multi.count];
                memset(d, 0, sizeof *d);
                json_t *text = json_object_get(it, "text");
                if (json_is_string(text)) {
                    const char *v = json_string_value(text);
                    snprintf(d->text, sizeof d->text, "%s", v ? v : "");
                }
                json_t *note = json_object_get(it, "note");
                if (json_is_string(note)) {
                    const char *v = json_string_value(note);
                    snprintf(d->note, sizeof d->note, "%s", v ? v : "");
                }
                json_t *enc = json_object_get(it, "enc");
                if (json_is_integer(enc)) {
                    json_int_t v = json_integer_value(enc);
                    if (v >= 0 && v <= 2) d->enc = (int)v;
                }
                json_t *cr = json_object_get(it, "append");
                if (json_is_integer(cr)) {
                    json_int_t v = json_integer_value(cr);
                    if (v >= 0 && v <= 3) d->cr = (int)v;
                }
                d->on = json_is_true(json_object_get(it, "on"));
                g.multi.count++;
            }
        }
    }
    /* 周期是**一份**：两个页签说的是同一个"每隔多久发一次"，分开存只会让用户
     * 在两个页签里看到两个数字。谁在盘上有值就以谁为准，另一个跟着它走。 */
    if (have_multi_period) g.send.period_ms = g.multi.period_ms;
    else g.multi.period_ms = g.send.period_ms;
}

/* 整份应用（root 为 NULL 就是"全用默认值"）。文件是权威的：缺什么就回什么默认，
 * 不保留上一份的残值——否则用户把某个字段删掉之后界面不会有任何变化。 */
static void cfg_apply(const json_t *root) {
    g.light = false;                         /* 深色优先，见 main.c 的注释 */
    g.accent = CUI_ACCENT_BLUE;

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
    cfg_apply_favorites(root);
    cfg_apply_send(root);
}

/* ============================================================================
 *  六、内容指纹（判断"外部改动到底改了哪部分"）
 * ----------------------------------------------------------------------------
 *  吸收外部改动时，界面只该被推"真的变了"的那几块：主题变了才切主题，规则变了
 *  才重编规则。逐字段比对太啰嗦，这里给每块算一个 64 位指纹，应用前后各算一次，
 *  不相等就是变了。碰撞概率 2^-64，对"要不要刷新界面"这种判断完全够用。
 * ==========================================================================*/
static unsigned long long cfg_sig_theme(void) {
    unsigned v[2] = { g.light ? 1u : 0u, (unsigned)g.accent };
    return cfg_hash(v, sizeof v);
}

static unsigned long long cfg_sig_lexer(void) {
    unsigned long long h = 1469598103934665603ULL ^ (unsigned long long)g.rule_count;
    for (size_t i = 0; i < g.rule_count; i++) {
        const cui_logview_rule *r = &g.rules[i];
        for (const char *c = r->pattern ? r->pattern : ""; *c; c++) {
            h ^= (unsigned char)*c;
            h *= 1099511628211ULL;
        }
        unsigned long long flags = (unsigned)r->foreground
                                 | ((unsigned long long)(unsigned)r->background << 32);
        flags ^= (unsigned long long)(r->regex ? 1u : 0u) | (r->bold ? 2u : 0u)
               | (r->italic ? 4u : 0u) | (r->underline ? 8u : 0u)
               | (r->background_set ? 16u : 0u) | (r->fixed_background ? 32u : 0u)
               | (r->case_sensitive ? 64u : 0u) | (r->whole_word ? 128u : 0u);
        h ^= flags;
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned long long cfg_sig_history(void) {
    unsigned long long h = 1469598103934665603ULL;
    int n = g.history ? cui_logview_history_count(g.history) : 0;
    h ^= (unsigned long long)n;
    for (int i = 0; i < n; i++) {
        cui_logview_search_rule r;
        if (!cui_logview_history_get(g.history, i, &r)) continue;
        for (const char *c = r.text ? r.text : ""; *c; c++) {
            h ^= (unsigned char)*c;
            h *= 1099511628211ULL;
        }
        h ^= (unsigned long long)((r.case_sensitive ? 1u : 0u)
                                | (r.whole_word ? 2u : 0u) | (r.regex ? 4u : 0u));
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned long long cfg_sig_bauds(void) {
    unsigned long long h = 1469598103934665603ULL ^ (unsigned long long)g.baud_count;
    return cfg_hash(g.baud, sizeof g.baud[0] * (size_t)g.baud_count) ^ h;
}

/* 默认波特率只是一个整数，直接比；与 bauds 分开算，因为两者独立变化
 * （列表可能没变，只有"上次用的那个"变了，界面只需改预填值）。 */
static unsigned long long cfg_sig_defbaud(void) {
    return (unsigned long long)(unsigned)g.baud_last;
}

static unsigned long long cfg_sig_ports(void) {
    unsigned long long h = 1469598103934665603ULL ^ (unsigned long long)g.port_count;
    for (int i = 0; i < g.port_count; i++)
        for (const char *c = g.ports[i]; *c; c++) { h ^= (unsigned char)*c; h *= 1099511628211ULL; }
    return h;
}

/* 收藏表：顺序也是内容的一部分（0 号是卡片区最前），所以按位置逐字段算，
 * 不能排序后再比。 */
static unsigned long long cfg_sig_favorites(void) {
    unsigned long long h = 1469598103934665603ULL ^ (unsigned long long)g.favorite_count;
    for (int i = 0; i < g.favorite_count; i++) {
        const cim_favorite *f = &g.favorites[i];
        for (const char *c = f->desc; *c; c++) { h ^= (unsigned char)*c; h *= 1099511628211ULL; }
        unsigned v[4] = { (unsigned)f->baud, (unsigned)f->data_bits,
                          (unsigned)f->stop_bits, (unsigned)f->parity };
        for (int k = 0; k < 4; k++) { h ^= v[k]; h *= 1099511628211ULL; }
    }
    return h;
}

/* 分栏比例：一个整数，直接比（同默认波特率）。 */
static unsigned long long cfg_sig_fnsplit(void) {
    return (unsigned long long)(unsigned)g.fn_split;
}

/* ============================================================================
 *  七、文件读写
 * ==========================================================================*/
/* 读整个文件。返回 malloc 的缓冲（调用方 free），失败返回 NULL。
 * 上限 4 MiB：配置不可能这么大，超过就是拿错了文件。
 *
 * 共享模式特意带上 FILE_SHARE_DELETE：CRT 的 fopen 默认不带它，只要我们正在读，
 * 另一个实例的 MoveFileEx 替换就会失败。这里读的是几 KB，删掉这个限制省掉一整类
 * "写盘偶发失败"。 */
static char *cfg_read_file(size_t *out_len) {
    *out_len = 0;
    if (!g.path_w[0]) return NULL;
    HANDLE h = CreateFileW(g.path_w, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size;
    char *buf = NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 4 * 1024 * 1024) {
        buf = (char *)malloc((size_t)size.QuadPart);
        if (buf) {
            DWORD got = 0;
            if (ReadFile(h, buf, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart)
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

/* 读盘上的 JSON。文件不存在或解析失败都返回 NULL——调用方当作"从空白开始"，
 * 也就是下一次写盘会重建一份完整文件。 */
static json_t *cfg_read_root(void) {
    size_t len = 0;
    char *bytes = cfg_read_file(&len);
    if (!bytes) return NULL;
    json_t *root = json_loadb(bytes, len, 0, NULL);
    free(bytes);
    if (!json_is_object(root)) { json_decref(root); return NULL; }
    return root;
}

/* 原子替换。别的实例（或编辑器、杀毒软件）可能正好开着这个文件，
 * ERROR_ACCESS_DENIED / ERROR_SHARING_VIOLATION 值得重试几次。 */
static bool cfg_replace_file(const wchar_t *tmp, const wchar_t *dst) {
    for (int i = 0; i < 10; i++) {
        if (MoveFileExW(tmp, dst, MOVEFILE_REPLACE_EXISTING)) return true;
        DWORD err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) return false;
        Sleep(10);
    }
    return false;
}

/* 当前文件的 stat 指纹（mtime + 尺寸）。读不到（文件不存在）返回 0。 */
static unsigned long long cfg_stat_now(void) {
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!g.path_w[0]) return 0;
    if (!GetFileAttributesExW(g.path_w, GetFileExInfoStandard, &attr)) return 0;
    unsigned long long t = ((unsigned long long)attr.ftLastWriteTime.dwHighDateTime << 32)
                         | attr.ftLastWriteTime.dwLowDateTime;
    return t ^ ((unsigned long long)attr.nFileSizeLow << 1);
}

/* 序列化整棵 root 并原子落盘。成功后记住这串字节的哈希——监听线程看到自己这次
 * 写入时，靠它认出"是我写的"，不至于自己触发自己重载。 */
static bool cfg_write_root(const json_t *root) {
    if (!g.path_w[0]) return false;
    const size_t flags = JSON_INDENT(2) | JSON_ENSURE_ASCII;
    /* JSON_ENSURE_ASCII：非 ASCII 一律 \u 转义，文件本身永远是纯 ASCII，
     * 用什么编码打开都不会乱码；JSON_INDENT 只为手改时能看懂。 */
    size_t need = json_dumpb(root, NULL, 0, flags);
    if (!need) { cfg_warn("dump failed", g.path_w); return false; }
    char *buf = (char *)malloc(need + 1);
    if (!buf) return false;
    size_t n = json_dumpb(root, buf, need, flags);
    if (!n || n > need) { free(buf); cfg_warn("dump truncated", g.path_w); return false; }
    buf[n++] = '\n';      /* 收尾换行：编辑器打开时不会把最后一行并上来 */

    wchar_t tmp[720];
    _snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", g.path_w);
    bool ok = false;
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) {
        cfg_warn("open temp failed", tmp);
        free(buf);
        return false;
    }
    ok = fwrite(buf, 1, n, f) == n;
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (ok) {
        /* 原子替换：要么旧文件完整，要么新文件完整，不存在半截 JSON。 */
        ok = cfg_replace_file(tmp, g.path_w);
        if (!ok) cfg_warn("replace failed", g.path_w);
    }
    if (!ok) _wremove(tmp);
    else {
        g.disk_hash = cfg_hash(buf, n);
        g.file_sig = cfg_stat_now();
        g.poll_at = GetTickCount64();
    }
    free(buf);
    return ok;
}

/* ============================================================================
 *  八、跨实例互斥
 * ----------------------------------------------------------------------------
 *  用"独占打开锁文件"而不是命名互斥量：
 *    · 命名对象在 `Local\` 命名空间下是**按会话**隔离的，同一用户的两个会话
 *      会拿到两把不冲突的锁，等于没锁；`Global\` 又可能因权限创建失败。
 *    · 文件锁由系统在进程退出时自动释放，崩死也不会留下死锁。
 *    · 不需要任何权限，也不依赖 CreateMutex 的名字空间细节。
 *  等锁上限 200 ms（每 10 ms 重试一次）。写一次配置是毫秒级的事，正常一次就拿到；
 *  等不到说明别的实例卡在 IO 上，这次跳过、下一帧再试，不值得为它冻住界面。
 * ==========================================================================*/
#define CFG_LOCK_TRIES 20
#define CFG_LOCK_WAIT_MS 10

static HANDLE cfg_lock_acquire(void) {
    if (!g.lock_w[0]) return NULL;
    for (int i = 0; i < CFG_LOCK_TRIES; i++) {
        HANDLE h = CreateFileW(g.lock_w, GENERIC_READ | GENERIC_WRITE,
                               0 /* 独占：共享模式为 0 就是别的进程打不开 */, NULL,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) return h;
        DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) return NULL;
        Sleep(CFG_LOCK_WAIT_MS);
    }
    return NULL;
}

static void cfg_lock_release(HANDLE h) {
    if (h) CloseHandle(h);
}

/* ============================================================================
 *  九、写：补丁式（读-改-写）
 * ==========================================================================*/
static json_t *cfg_rules_json(void) {
    json_t *list = json_array();
    for (size_t i = 0; i < g.rule_count; i++) {
        const cui_logview_rule *r = &g.rules[i];
        json_t *item = json_object();
        json_object_set_new(item, "pattern", json_string(r->pattern ? r->pattern : ""));
        json_object_set_new(item, "regex", json_boolean(r->regex));
        json_object_set_new(item, "foreground", json_integer((json_int_t)r->foreground));
        json_object_set_new(item, "background", json_integer((json_int_t)r->background));
        json_object_set_new(item, "bold", json_boolean(r->bold));
        json_object_set_new(item, "italic", json_boolean(r->italic));
        json_object_set_new(item, "underline", json_boolean(r->underline));
        json_object_set_new(item, "background_set", json_boolean(r->background_set));
        json_object_set_new(item, "fixed_background", json_boolean(r->fixed_background));
        json_object_set_new(item, "case_sensitive", json_boolean(r->case_sensitive));
        json_object_set_new(item, "whole_word", json_boolean(r->whole_word));
        json_array_append_new(list, item);
    }
    return list;
}

/* 并集提示：把盘上数组里我们还没有的项接到本地表尾部。
 * 并发下 MRU 顺序只能近似，但条目一条都不能丢——所以是并集，不是覆盖。 */

typedef struct {
    char text[CUI_LOGVIEW_SEARCH_QUERY];
    bool case_sensitive, whole_word, regex;
} cfg_hist_entry;

static void cfg_patch_history(json_t *root) {
    if (!g.history) return;
    cfg_hist_entry *items = (cfg_hist_entry *)calloc(CUI_LOGVIEW_HISTORY_MAX, sizeof *items);
    if (!items) return;
    int count = 0;

    /* ① 本地在前：本地顺序就是 MRU 顺序，最近用的那条必须在最前 */
    int local = cui_logview_history_count(g.history);
    for (int i = 0; i < local && count < CUI_LOGVIEW_HISTORY_MAX; i++) {
        cui_logview_search_rule r;
        if (!cui_logview_history_get(g.history, i, &r)) continue;
        if (!r.text || !r.text[0] || strlen(r.text) >= sizeof items[0].text) continue;
        snprintf(items[count].text, sizeof items[0].text, "%s", r.text);
        items[count].case_sensitive = r.case_sensitive;
        items[count].whole_word = r.whole_word;
        items[count].regex = r.regex;
        count++;
    }
    /* ② 盘上有、本地没有的接在后面（另一个实例刚搜过的词） */
    json_t *list = json_object_get(json_object_get(root, "find"), "history");
    if (json_is_array(list)) {
        size_t n = json_array_size(list);
        for (size_t i = 0; i < n && count < CUI_LOGVIEW_HISTORY_MAX; i++) {
            json_t *item = json_array_get(list, i);
            if (!json_is_object(item)) continue;
            json_t *text = json_object_get(item, "text");
            if (!json_is_string(text) || !json_string_length(text)) continue;
            const char *s = json_string_value(text);
            if (strlen(s) >= sizeof items[0].text) continue;
            bool cs = json_is_true(json_object_get(item, "case"));
            bool ww = json_is_true(json_object_get(item, "whole"));
            bool re = json_is_true(json_object_get(item, "regex"));
            bool dup = false;
            for (int k = 0; k < count; k++)
                if (!strcmp(items[k].text, s) && items[k].case_sensitive == cs
                    && items[k].whole_word == ww && items[k].regex == re) { dup = true; break; }
            if (dup) continue;
            snprintf(items[count].text, sizeof items[0].text, "%s", s);
            items[count].case_sensitive = cs;
            items[count].whole_word = ww;
            items[count].regex = re;
            count++;
        }
    }

    /* ③ 写回 JSON 的 find.history */
    json_t *out = json_array();
    cui_logview_search_rule merged[CUI_LOGVIEW_HISTORY_MAX];
    for (int i = 0; i < count; i++) {
        json_t *item = json_object();
        json_object_set_new(item, "text", json_string(items[i].text));
        json_object_set_new(item, "case", json_boolean(items[i].case_sensitive));
        json_object_set_new(item, "whole", json_boolean(items[i].whole_word));
        json_object_set_new(item, "regex", json_boolean(items[i].regex));
        json_array_append_new(out, item);
        memset(&merged[i], 0, sizeof merged[i]);
        merged[i].text = items[i].text;
        merged[i].case_sensitive = items[i].case_sensitive;
        merged[i].whole_word = items[i].whole_word;
        merged[i].regex = items[i].regex;
        merged[i].enabled = true;
    }
    json_t *find = json_object_get(root, "find");
    if (!json_is_object(find)) {
        find = json_object();
        json_object_set_new(root, "find", find);
    }
    json_object_set_new(find, "history", out);

    /* ④ 本地也换成并集：下拉里立刻能看到别的实例刚搜的词。
     *    replace 会推进 revision，所以这里同步记一次，免得下帧又当成"新变化"再写一遍。 */
    cui_logview_history_replace(g.history, merged, count);
    g.history_rev = cui_logview_history_revision(g.history);
    free(items);
}

static void cfg_patch_bauds(json_t *root) {
    int merged[CIM_CONFIG_BAUD_MAX];
    int n = g.baud_count;
    if (n > CIM_CONFIG_BAUD_MAX) n = CIM_CONFIG_BAUD_MAX;
    memcpy(merged, g.baud, sizeof merged[0] * (size_t)n);

    json_t *uart = json_object_get(root, "uart");
    json_t *list = json_is_object(uart) ? json_object_get(uart, "bauds") : NULL;
    if (json_is_array(list)) {
        size_t cnt = json_array_size(list);
        for (size_t i = 0; i < cnt && n < CIM_CONFIG_BAUD_MAX; i++) {
            json_t *item = json_array_get(list, i);
            if (!json_is_integer(item)) continue;
            json_int_t v = json_integer_value(item);
            if (v < 50 || v > 4000000) continue;
            bool dup = false;
            for (int k = 0; k < n; k++) if (merged[k] == (int)v) dup = true;
            if (!dup) merged[n++] = (int)v;
        }
    }
    memcpy(g.baud, merged, sizeof merged[0] * (size_t)n);
    g.baud_count = n;

    json_t *out = json_array();
    for (int i = 0; i < n; i++) json_array_append_new(out, json_integer(merged[i]));
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "bauds", out);
}

/* 功能区分栏比例：同样是标量，后写的就是最新的（谁刚拖过就是谁的）。 */
static void cfg_patch_fnsplit(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "fn_split", json_integer(g.fn_split));
}

/* Lua 页签上次打开的文件：标量，后写的就是最新的——它记录的是**这台机器上
 * 最近一次在这里打开的文件**，没有"并集"可谈（两个实例各开一个脚本，最后
 * 写的那个是下次启动要恢复的）。空串就写空串，不删键：字段存在与否不该成为
 * "用户清过记录"和"从没记录过"的两种状态。 */
static void cfg_patch_luascript(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "lua_script", json_string(g.lua_script));
}

/* 默认波特率：标量，没有"并集"可言——后写的就是最新的（这正是语义本身）。
 * 放在 uart 里而不是根部：它和 uart 的其它字段一起看更顺。 */
static void cfg_patch_defbaud(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "last_baud", json_integer(g.baud_last));
}

static void cfg_patch_ports(json_t *root) {    char merged[CIM_CONFIG_PORT_MAX][CIM_CONFIG_PORT_CAP];
    int n = g.port_count;
    if (n > CIM_CONFIG_PORT_MAX) n = CIM_CONFIG_PORT_MAX;
    memcpy(merged, g.ports, sizeof merged[0] * (size_t)n);

    json_t *uart = json_object_get(root, "uart");
    json_t *list = json_is_object(uart) ? json_object_get(uart, "ports") : NULL;
    if (json_is_array(list)) {
        size_t cnt = json_array_size(list);
        for (size_t i = 0; i < cnt && n < CIM_CONFIG_PORT_MAX; i++) {
            json_t *item = json_array_get(list, i);
            if (!json_is_string(item) || !json_string_length(item)) continue;
            const char *name = json_string_value(item);
            if (strlen(name) >= CIM_CONFIG_PORT_CAP) continue;
            bool dup = false;
            for (int k = 0; k < n; k++) if (!strcmp(merged[k], name)) dup = true;
            if (dup) continue;
            snprintf(merged[n], sizeof merged[0], "%s", name);
            n++;
        }
    }
    memcpy(g.ports, merged, sizeof merged[0] * (size_t)n);
    g.port_count = n;

    json_t *out = json_array();
    for (int i = 0; i < n; i++) json_array_append_new(out, json_string(merged[i]));
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "ports", out);
}

/* 发送面板。整棵 "send.single" / "send.multi" 覆盖（这是"最后一次用过的样子"，
 * 没有并集可言）。 */
static void cfg_patch_send(json_t *root) {
    json_t *send = json_object_get(root, "send");
    if (!json_is_object(send)) {
        send = json_object();
        json_object_set_new(root, "send", send);
    }
    json_t *single = json_object();
    json_object_set_new(single, "text", json_string(g.send.text));
    json_object_set_new(single, "append", json_integer(g.send.cr_index));
    json_object_set_new(single, "period_ms", json_integer(g.send.period_ms));
    json_object_set_new(single, "hex", json_boolean(g.send.hex));
    json_object_set_new(single, "esc", json_boolean(g.send.esc));
    json_object_set_new(single, "rts", json_boolean(g.send.rts));
    json_object_set_new(single, "dtr", json_boolean(g.send.dtr));
    json_object_set_new(send, "single", single);

    json_t *multi = json_object();
    json_object_set_new(multi, "period_ms", json_integer(g.multi.period_ms));
    json_t *items = json_array();
    for (int i = 0; i < g.multi.count; i++) {
        const cim_send_item *it = &g.multi.items[i];
        json_t *o = json_object();
        json_object_set_new(o, "text", json_string(it->text));
        json_object_set_new(o, "note", json_string(it->note));
        json_object_set_new(o, "enc", json_integer(it->enc));
        json_object_set_new(o, "append", json_integer(it->cr));
        json_object_set_new(o, "on", json_boolean(it->on));
        json_array_append_new(items, o);
    }
    json_object_set_new(multi, "items", items);
    json_object_set_new(send, "multi", multi);
}

/* 收藏卡：整张表覆盖（顺序即语义，没有"并集"可言）。写在 uart 下面：
 * 它和 bauds / ports 一样属于串口参数，放一起看顺。 */
static void cfg_patch_favorites(json_t *root) {
    json_t *out = json_array();
    for (int i = 0; i < g.favorite_count; i++) {
        const cim_favorite *f = &g.favorites[i];
        json_t *item = json_object();
        json_object_set_new(item, "desc", json_string(f->desc));
        json_object_set_new(item, "baud", json_integer(f->baud));
        json_object_set_new(item, "data_bits", json_integer(f->data_bits));
        json_object_set_new(item, "stop_bits", json_integer(f->stop_bits));
        json_object_set_new(item, "parity", json_integer(f->parity));
        json_array_append_new(out, item);
    }
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "favorites", out);
}

/* 把本次 dirty 的那几块覆盖到盘上那份 JSON 上。没改的部分（包括别的实例刚写的、
 * 以及将来版本新增的字段）一个字节都不动。 */
static void cfg_patch(json_t *root, unsigned dirty) {
    if (!json_is_integer(json_object_get(root, "version")))
        json_object_set_new(root, "version", json_integer(1));

    if (dirty & CFG_DIRTY_THEME) {
        json_object_set_new(root, "theme", json_string(g.light ? "light" : "dark"));
        int accent = (g.accent >= 0 && g.accent < CFG_ACCENT_COUNT) ? g.accent : CUI_ACCENT_BLUE;
        json_object_set_new(root, "accent", json_string(k_accent_names[accent]));
    }
    if (dirty & CFG_DIRTY_LEXER) {
        /* lexer 目前只有 rules 一个字段，整棵替换即可；将来加字段时改成逐键覆盖。 */
        json_t *lexer = json_object();
        json_object_set_new(lexer, "rules", cfg_rules_json());
        json_object_set_new(root, "lexer", lexer);
    }
    if (dirty & CFG_DIRTY_HISTORY) cfg_patch_history(root);
    if (dirty & CFG_DIRTY_BAUD) cfg_patch_bauds(root);
    if (dirty & CFG_DIRTY_DEFBAUD) cfg_patch_defbaud(root);
    if (dirty & CFG_DIRTY_PORTS) cfg_patch_ports(root);
    if (dirty & CFG_DIRTY_SEND) cfg_patch_send(root);
    if (dirty & CFG_DIRTY_FAV) cfg_patch_favorites(root);
    if (dirty & CFG_DIRTY_FNSPLIT) cfg_patch_fnsplit(root);
    if (dirty & CFG_DIRTY_LUASCRIPT) cfg_patch_luascript(root);
}

/* 拿锁 → 读盘 → 打补丁 → 原子落盘 → 放锁。
 * 拿不到锁就什么都不动，dirty 留着下一次 tick 再试（最多等 200 ms，不会把界面冻住）。 */
static void cfg_commit(void) {
    if (!g.dirty || !g.path_w[0]) return;
    HANDLE lock = cfg_lock_acquire();
    if (!lock) {
        cfg_warn("lock timeout, retry next frame", g.lock_w);
        return;
    }
    unsigned dirty = g.dirty;
    json_t *root = cfg_read_root();
    if (!root) root = json_object();
    if (root) {
        cfg_patch(root, dirty);
        if (cfg_write_root(root)) g.dirty &= ~dirty;
        json_decref(root);
    }
    cfg_lock_release(lock);
}

/* ============================================================================
 *  十、监听外部改动
 * ==========================================================================*/
/* 只要 config.json 本身。`config.json.tmp`（写到一半）、`config.lock` 一律不理，
 * 否则自己每写一次都会多触发一轮重载。长度先卡死再逐字符比，不做 locale 转换。 */
static bool cfg_is_config_name(const wchar_t *name, DWORD bytes) {
    static const wchar_t kName[] = L"config.json";
    size_t n = (size_t)bytes / sizeof(wchar_t);
    if (!name || n != 11) return false;
    for (size_t i = 0; i < 11; i++) {
        wchar_t c = name[i];
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
        if (c != kName[i]) return false;
    }
    return true;
}

/* 目录监听线程。参考 `D:\Hupo\NoteSerial\storage\watchdog.c` 的做法，改了三处：
 *   ① 用重叠 I/O + 停止事件，进程退出时线程能立刻走（原版是死循环，只能靠进程结束）；
 *   ② 监听 LAST_WRITE / FILE_NAME / SIZE（原版监听的是 ATTRIBUTES，写文件内容不触发）；
 *   ③ 缓冲区溢出（dwBytesReturned == 0）当成"有变化"，不能当没看见。 */
static DWORD WINAPI cfg_watch_proc(LPVOID param) {
    (void)param;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE dir = CreateFileW(g.dir_w, FILE_LIST_DIRECTORY, share, NULL, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (dir == INVALID_HANDLE_VALUE) return 1;

    static BYTE buffer[4096];
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) { CloseHandle(dir); return 2; }

    for (;;) {
        DWORD got = 0;
        ResetEvent(ov.hEvent);
        if (!ReadDirectoryChangesW(dir, buffer, sizeof buffer, FALSE,
                                   FILE_NOTIFY_CHANGE_LAST_WRITE
                                       | FILE_NOTIFY_CHANGE_FILE_NAME
                                       | FILE_NOTIFY_CHANGE_SIZE,
                                   NULL, &ov, NULL))
            break;
        HANDLE waits[2] = { g.watch_stop, ov.hEvent };
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        if (!GetOverlappedResult(dir, &ov, &got, FALSE)) break;

        bool hit = (got == 0);   /* 0 = 内核缓冲被塞爆，内容不可信：当成"有变化" */
        BYTE *p = buffer;
        BYTE *end = buffer + got;
        while (!hit && p < end) {
            const FILE_NOTIFY_INFORMATION *info = (const FILE_NOTIFY_INFORMATION *)p;
            if (cfg_is_config_name(info->FileName, info->FileNameLength)) hit = true;
            if (!info->NextEntryOffset) break;
            p += info->NextEntryOffset;
        }
        if (!hit) continue;

        InterlockedExchange(&g.watch_hit, 1);
        /* 主循环静止时睡在消息循环里，不敲一下不会出帧，也就没人去同步。
         * PostMessage 是少数几个允许跨线程调用的 API 之一（消息文本无所谓，
         * 我们只要"醒一次"）。窗口已经销毁时它会失败，失败也无害。 */
        HWND w = g.wake;
        if (w) PostMessageW(w, WM_NULL, 0, 0);
    }

    CloseHandle(ov.hEvent);
    CloseHandle(dir);
    return 0;
}

static void cfg_watch_start(void) {
    if (!g.dir_w[0] || g.watch_thread) return;
    g.watch_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g.watch_stop) return;
    /* 这个线程只用 Win32 API、不碰 CRT，CreateThread 是安全的（不需要 _beginthreadex）。 */
    g.watch_thread = CreateThread(NULL, 0, cfg_watch_proc, NULL, 0, NULL);
    if (!g.watch_thread) {
        CloseHandle(g.watch_stop);
        g.watch_stop = NULL;
        return;
    }
    g.watch_ok = true;
}

static void cfg_watch_stop(void) {
    if (g.watch_stop) SetEvent(g.watch_stop);
    if (g.watch_thread) {
        WaitForSingleObject(g.watch_thread, 1000);
        CloseHandle(g.watch_thread);
        g.watch_thread = NULL;
    }
    if (g.watch_stop) {
        CloseHandle(g.watch_stop);
        g.watch_stop = NULL;
    }
    g.watch_ok = false;
}

/* 盘上有没有新东西？先看监听线程的标志，每秒再 stat 一次兜底
 * （网络盘、被安全软件拦住时通知会丢，最多慢 1 秒也比永远不同步强）。 */
static bool cfg_disk_touched(void) {
    if (!g.path_w[0]) return false;
    if (InterlockedExchange(&g.watch_hit, 0)) return true;
    unsigned interval = g.watch_ok ? 1000u : 400u;
    unsigned long long now = GetTickCount64();
    if (now - g.poll_at < interval) return false;
    g.poll_at = now;
    return cfg_stat_now() != g.file_sig;
}

/* 吸收盘上的内容。返回"哪些部分真的变了"，界面据此增量刷新。 */
static cim_config_changes cfg_reload(void) {
    cim_config_changes chg;
    memset(&chg, 0, sizeof chg);

    size_t len = 0;
    char *bytes = cfg_read_file(&len);
    g.file_sig = cfg_stat_now();
    /* 文件暂时读不到：多半正卡在"我们或别人做替换"的那一瞬间，下一帧再说。
     * 注意不能把 file_sig 清成 0，否则会每帧都来试一次。 */
    if (!bytes) return chg;

    unsigned long long h = cfg_hash(bytes, len);
    if (h == g.disk_hash || h == g.bad_hash) {   /* 自己写的 / 已经报过的坏文件 */
        free(bytes);
        return chg;
    }

    json_t *root = json_loadb(bytes, len, 0, NULL);
    if (!json_is_object(root)) {
        /* 用户在编辑器里改到一半（或手写坏了）。保留当前设置，不覆盖他的文件，
         * 记下这份内容，别每帧都重复报错。 */
        json_decref(root);
        g.bad_hash = h;
        cfg_warn("external change is not valid JSON, ignored", g.path_w);
        free(bytes);
        return chg;
    }

    g.bad_hash = 0;
    g.disk_hash = h;

    unsigned long long t0 = cfg_sig_theme(), l0 = cfg_sig_lexer(), h0 = cfg_sig_history();
    unsigned long long b0 = cfg_sig_bauds(), p0 = cfg_sig_ports(), d0 = cfg_sig_defbaud();
    unsigned long long f0 = cfg_sig_favorites();
    unsigned long long n0 = cfg_sig_fnsplit();
    cfg_apply(root);
    chg.theme   = cfg_sig_theme() != t0;
    chg.lexer   = cfg_sig_lexer() != l0;
    chg.history = cfg_sig_history() != h0;
    chg.bauds   = cfg_sig_bauds() != b0;
    chg.baud_last = cfg_sig_defbaud() != d0;
    chg.ports   = cfg_sig_ports() != p0;
    chg.favorites = cfg_sig_favorites() != f0;
    chg.fn_split = cfg_sig_fnsplit() != n0;
    /* 吸收进来的历史就是盘上的历史，版本号对齐，免得下帧又被当成"新变化"写回去。 */
    g.history_rev = cui_logview_history_revision(g.history);

    json_decref(root);
    free(bytes);
    return chg;
}

/* ============================================================================
 *  十一、公开接口
 * ==========================================================================*/
bool cim_config_load(void) {
    if (g.ready) return g.loaded_ok;

    memset(&g, 0, sizeof g);
    g.ready = true;
    g.history = cui_logview_history_create();
    cfg_make_path();

    /* 先按默认值铺一遍：读不到文件时这就是最终状态，不用到处判空。 */
    cfg_apply(NULL);

    if (g.path_w[0]) {
        size_t len = 0;
        char *bytes = cfg_read_file(&len);
        if (bytes) {
            json_error_t error;
            json_t *root = json_loadb(bytes, len, 0, &error);
            if (json_is_object(root)) {
                cfg_apply(root);
                g.loaded_ok = true;
                g.disk_hash = cfg_hash(bytes, len);
                g.file_sig = cfg_stat_now();
            } else {
                /* 解析失败：保留默认值。下一次写盘会把这份坏文件覆盖掉，
                 * 这里只报位置，方便排查手改错误。 */
                fprintf(stderr, "[config] parse error at line %d column %d: %s\n",
                        error.line, error.column, error.text);
            }
            json_decref(root);
            free(bytes);
        }
    }
    /* 历史是组件侧维护的，初始版本号以加载完为准，避免启动第一帧就写一次盘。 */
    g.history_rev = cui_logview_history_revision(g.history);
    g.poll_at = GetTickCount64();

    /* 第一次运行（没有文件，或文件坏了）：把默认值整份落盘。这样用户打开
     * config.json 就能看到有哪些字段、默认值长什么样，也能直接改。 */
    if (!g.loaded_ok) {
        g.dirty = CFG_DIRTY_ALL;
        cfg_commit();
    }

    /* 监听线程放在最后：它只认"盘上变了"，启动期间的写盘不用它管。 */
    cfg_watch_start();
    return g.loaded_ok;
}

void cim_config_shutdown(void) {
    /* 退出前补一次：用户可能"搜完立刻关窗"，那一帧的 tick 还没跑到，历史会丢。
     * 正常情况这里什么都不写。 */
    if (g.ready && g.history
        && cui_logview_history_revision(g.history) != g.history_rev) {
        g.history_rev = cui_logview_history_revision(g.history);
        g.dirty |= CFG_DIRTY_HISTORY;
    }
    /* 发送面板同理：打完字立刻关窗，那 0.6 秒的去抖等不到了 */
    if (g.send_pending) {
        g.send_pending = false;
        g.dirty |= CFG_DIRTY_SEND;
    }
    if (g.ready && g.dirty) cfg_commit();
    cfg_watch_stop();
    if (g.history) cui_logview_history_destroy(g.history);
    g.history = NULL;
}

void cim_config_attach_window(void *hwnd) {
    cim_config_load();
    g.wake = (HWND)hwnd;
}

const char *cim_config_path(void) {
    cim_config_load();
    return g.path_u8;
}

/* 配置目录本身。串口原始日志落在它下面的 logs\ 里：整机只有一份配置，
 * 日志也就跟着它走，安装到 Program Files 时同样可写。
 * 返回空串表示这台机器连 LOCALAPPDATA 都取不到（内存模式）。 */
const char *cim_config_dir(void) {
    cim_config_load();
    if (!g.dir_u8[0] && g.dir_w[0] &&
        !WideCharToMultiByte(CP_UTF8, 0, g.dir_w, -1, g.dir_u8, (int)sizeof g.dir_u8, NULL, NULL))
        g.dir_u8[0] = 0;
    return g.dir_u8;
}

const wchar_t *cim_config_dir_w(void) {
    cim_config_load();
    return g.dir_w;
}

void cim_config_save(void) {
    cim_config_load();
    g.dirty |= CFG_DIRTY_ALL;
    cfg_commit();
}

cim_config_changes cim_config_tick(void) {
    cim_config_changes chg;
    memset(&chg, 0, sizeof chg);
    cim_config_load();

    /* ① 上一帧没写成的（拿不到锁）：先补写，免得下面吸收外部改动把它顶掉 */
    if (g.dirty) cfg_commit();

    /* ② 组件侧的变化：查找历史由组件在"导航到结果"那一刻写，宿主拿不到回调，
     *    只能每帧比一次版本号（两个整数）。 */
    if (g.history && cui_logview_history_revision(g.history) != g.history_rev) {
        g.history_rev = cui_logview_history_revision(g.history);
        g.dirty |= CFG_DIRTY_HISTORY;
        cfg_commit();
    }

    /* ②' 单条发送面板：界面每帧把当前值推过来，这里只负责"停手了再写" */
    if (g.send_pending && GetTickCount64() - g.send_at >= CFG_SEND_DEBOUNCE_MS) {
        g.send_pending = false;
        g.dirty |= CFG_DIRTY_SEND;
        cfg_commit();
    }

    /* ③ 别的实例（或手工编辑）改了盘上的配置：整份吸收并回报差异 */
    if (cfg_disk_touched()) chg = cfg_reload();
    return chg;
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
    g.dirty |= CFG_DIRTY_THEME;
    cfg_commit();
}

int cim_config_accent(void) {
    cim_config_load();
    return g.accent;
}

void cim_config_set_accent(int accent) {
    cim_config_load();
    if (accent < 0 || accent >= CFG_ACCENT_COUNT || g.accent == accent) return;
    g.accent = accent;
    g.dirty |= CFG_DIRTY_THEME;
    cfg_commit();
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
    g.dirty |= CFG_DIRTY_LEXER;
    cfg_commit();
    return true;
}

bool cim_config_reset_rules(void) {
    return cim_config_set_rules(k_default_rules, CFG_DEFAULT_RULE_COUNT);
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
    g.dirty |= CFG_DIRTY_BAUD;
    cfg_commit();
    return true;
}

/* ---- 默认波特率 ---- */
int cim_config_baud_last(void) {
    cim_config_load();
    return g.baud_last;
}

bool cim_config_set_baud_last(int rate) {
    cim_config_load();
    if (rate < 50 || rate > 4000000 || !g.path_w[0]) return false;
    if (g.baud_last == rate) return false;
    g.baud_last = rate;
    g.dirty |= CFG_DIRTY_DEFBAUD;
    cfg_commit();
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
    g.dirty |= CFG_DIRTY_PORTS;
    cfg_commit();
    return true;
}

/* ---- 单条发送面板 ---- */
const cim_send_state *cim_config_send_single(void) {
    cim_config_load();
    return &g.send;
}

bool cim_config_set_send_single(const cim_send_state *s) {
    cim_config_load();
    if (!s) return false;
    /* 先归一化到合法范围，再比：界面传来的越界值（周期框里删空了）不该反复
     * 触发"变了"，也不该写进文件。 */
    cim_send_state v;
    memset(&v, 0, sizeof v);
    snprintf(v.text, sizeof v.text, "%s", s->text);
    v.cr_index = (s->cr_index >= 0 && s->cr_index <= 3) ? s->cr_index : 0;
    v.period_ms = (s->period_ms >= CFG_SEND_PERIOD_MIN && s->period_ms <= CFG_SEND_PERIOD_MAX)
                      ? s->period_ms : CFG_SEND_PERIOD_DEF;
    v.hex = s->hex; v.esc = s->esc; v.rts = s->rts; v.dtr = s->dtr;

    if (!memcmp(&g.send, &v, sizeof v)) return false;   /* 逐字节比：全是 POD */
    g.send = v;
    g.multi.period_ms = v.period_ms;    /* 周期是一份，见 cfg_apply_send 末尾 */
    g.send_pending = true;
    g.send_at = GetTickCount64();
    return true;
}

/* ---- 多条发送的指令条 ---- */
const cim_send_multi *cim_config_send_multi(void) {
    cim_config_load();
    return &g.multi;
}

bool cim_config_set_send_multi(const cim_send_multi *m) {
    cim_config_load();
    if (!m) return false;
    cim_send_multi v;
    memset(&v, 0, sizeof v);
    v.period_ms = (m->period_ms >= CFG_SEND_PERIOD_MIN && m->period_ms <= CFG_SEND_PERIOD_MAX)
                      ? m->period_ms : CFG_SEND_PERIOD_DEF;
    int n = m->count;
    if (n < 0) n = 0;
    if (n > CIM_CONFIG_SEND_ITEM_MAX) n = CIM_CONFIG_SEND_ITEM_MAX;
    v.count = n;
    for (int i = 0; i < n; i++) {
        const cim_send_item *s = &m->items[i];
        cim_send_item *d = &v.items[i];
        snprintf(d->text, sizeof d->text, "%s", s->text);
        snprintf(d->note, sizeof d->note, "%s", s->note);
        d->enc = (s->enc >= 0 && s->enc <= 2) ? s->enc : 0;
        d->cr = (s->cr >= 0 && s->cr <= 3) ? s->cr : 0;
        d->on = s->on;
    }
    if (!memcmp(&g.multi, &v, sizeof v)) return false;   /* 逐字节比：全是 POD */
    g.multi = v;
    g.send.period_ms = v.period_ms;     /* 周期是一份，见 cfg_apply_send 末尾 */
    g.send_pending = true;
    g.send_at = GetTickCount64();
    return true;
}

bool cim_config_set_send_period(int period_ms) {
    cim_config_load();
    int v = (period_ms >= CFG_SEND_PERIOD_MIN && period_ms <= CFG_SEND_PERIOD_MAX)
                ? period_ms : CFG_SEND_PERIOD_DEF;
    if (g.send.period_ms == v && g.multi.period_ms == v) return false;
    g.send.period_ms = v;
    g.multi.period_ms = v;
    g.send_pending = true;
    g.send_at = GetTickCount64();
    return true;
}

/* ---- 串口参数收藏 ---- */
int cim_config_favorite_count(void) {
    cim_config_load();
    return g.favorite_count;
}

const cim_favorite *cim_config_favorite_at(int index) {
    cim_config_load();
    return (index >= 0 && index < g.favorite_count) ? &g.favorites[index] : NULL;
}

/* 把一段范围外的参数归一化。不合法就整体拒绝——收藏是一组参数，缺一项都不该存。 */
static bool cfg_fav_normalize(const cim_favorite *src, cim_favorite *out) {
    memset(out, 0, sizeof *out);
    if (!src || !src->desc[0]) return false;
    if (src->baud < 50 || src->baud > 4000000) return false;
    if (src->data_bits < 5 || src->data_bits > 8) return false;
    if (src->stop_bits < 0 || src->stop_bits > 2) return false;
    if (src->parity < 0 || src->parity > 4) return false;
    snprintf(out->desc, sizeof out->desc, "%s", src->desc);
    out->baud = src->baud;
    out->data_bits = src->data_bits;
    out->stop_bits = src->stop_bits;
    out->parity = src->parity;
    return true;
}

bool cim_config_favorite_add(const cim_favorite *f) {
    cim_config_load();
    cim_favorite v;
    if (!cfg_fav_normalize(f, &v)) return false;

    /* 同名就是同一张卡：先摘掉旧的，再插到最前（参数顺手更新）。 */
    int at = -1;
    for (int i = 0; i < g.favorite_count; i++)
        if (!strcmp(g.favorites[i].desc, v.desc)) { at = i; break; }
    if (at == 0) {
        /* 已经在最前、内容也一样：不写盘，但对调用方来说是"存好了" */
        if (!memcmp(&g.favorites[0], &v, sizeof v)) return true;
    } else if (at > 0) {
        /* 摘掉旧位置，后面的整体前移一格，再把新值插回 0 位 */
        memmove(g.favorites + 1, g.favorites, sizeof g.favorites[0] * (size_t)at);
    } else {
        int keep = g.favorite_count < CIM_CONFIG_FAVORITE_MAX ? g.favorite_count : CIM_CONFIG_FAVORITE_MAX - 1;
        memmove(g.favorites + 1, g.favorites, sizeof g.favorites[0] * (size_t)keep);
        if (g.favorite_count < CIM_CONFIG_FAVORITE_MAX) g.favorite_count++;
    }
    g.favorites[0] = v;
    g.dirty |= CFG_DIRTY_FAV;
    cfg_commit();
    return true;
}

bool cim_config_favorite_remove(int index) {
    cim_config_load();
    if (index < 0 || index >= g.favorite_count) return false;
    memmove(g.favorites + index, g.favorites + index + 1,
            sizeof g.favorites[0] * (size_t)(g.favorite_count - index - 1));
    g.favorite_count--;
    g.dirty |= CFG_DIRTY_FAV;
    cfg_commit();
    return true;
}

bool cim_config_favorite_promote(int index) {
    cim_config_load();
    if (index <= 0 || index >= g.favorite_count) return false;
    cim_favorite v = g.favorites[index];
    memmove(g.favorites + 1, g.favorites, sizeof g.favorites[0] * (size_t)index);
    g.favorites[0] = v;
    g.dirty |= CFG_DIRTY_FAV;
    cfg_commit();
    return true;
}

int cim_config_favorite_find(int baud, int data_bits, int stop_bits, int parity) {
    cim_config_load();
    for (int i = 0; i < g.favorite_count; i++) {
        const cim_favorite *f = &g.favorites[i];
        if (f->baud == baud && f->data_bits == data_bits &&
            f->stop_bits == stop_bits && f->parity == parity) return i;
    }
    return -1;
}

/* ---- 功能区分栏比例 ---- */
int cim_config_fn_split(void) {
    cim_config_load();
    return g.fn_split;
}

bool cim_config_set_fn_split(int permille) {
    cim_config_load();
    if (permille < 0) permille = 0;
    if (permille > CIM_CONFIG_FN_SPLIT_MAX) permille = CIM_CONFIG_FN_SPLIT_MAX;
    if (!g.path_w[0] || g.fn_split == permille) return false;
    g.fn_split = permille;
    g.dirty |= CFG_DIRTY_FNSPLIT;
    cfg_commit();
    return true;
}

/* ---- Lua 页签上次打开的文件 ---- */
const char *cim_config_lua_script(void) {
    cim_config_load();
    return g.lua_script;
}

bool cim_config_set_lua_script(const char *rel) {
    cim_config_load();
    if (!rel) rel = "";
    if (strlen(rel) >= CIM_CONFIG_LUA_SCRIPT_CAP) return false;
    if (!g.path_w[0] || !strcmp(g.lua_script, rel)) return false;
    snprintf(g.lua_script, sizeof g.lua_script, "%s", rel);
    g.dirty |= CFG_DIRTY_LUASCRIPT;
    cfg_commit();
    return true;
}
