/* ============================================================================
 *  appconfig.c —— 配置的读、写、默认值、多实例同步
 * ----------------------------------------------------------------------------
 *  一、文件在哪
 * ----------------------------------------------------------------------------
 *      %LOCALAPPDATA%\CIMTools\config.json    共享设置，多开时同步
 *      %LOCALAPPDATA%\CIMTools\state.json     本机状态，只在启动时读一次
 *
 *  为什么拆成两份：前者是"用户对这台机器的偏好"（主题、规则、收藏），两个窗口
 *  看到的必须一样；后者是"上一个动作的残留"（上次开的串口、输入框里的命令），
 *  多开时同步它只会互相打断——A 窗口正在打字，B 窗口启动把草稿换成它自己的。
 *  字段清单见 appconfig.h 文件头。
 *
 *  用 LOCALAPPDATA 而不是程序目录：安装到 Program Files 时那里通常不可写，
 *  而"每个用户一套配置"本来就更合理。目录不存在就建（只建一层）。
 *  调试/自动化验收可以用环境变量 `CIM_CONFIG_DIR` 换成任意目录（比如
 *  同时起两个实例、又不污染用户真实配置时）。
 *
 *  二、为什么用 Jansson
 * ----------------------------------------------------------------------------
 *  配置里嵌套很多（规则表是一层键名 + 一层二维值、收藏卡是几列标量），自己拼
 *  文本既要转义又要处理手改坏的输入，容易写成半吊子解析器。Jansson 已随工程
 *  静态编译，直接用 json_loadb / json_dumpb 就行；它负责转义、类型和错误位置。
 *
 *  大表统一按**列式**存（`{"keys":[...], "values":[[...],...]}`），键名只写一次。
 *  规则表的 11 个键名重复 11 遍就是一千多字节，占整个文件三分之一——这一项
 *  改造把 config.json 从 7.9 KB 压到 5 KB 上下。读写走 cfg_cols_open /
 *  cfg_cols_at / cfg_cols_pack，只认这一种形态，没有双格式兼容层。
 *
 *  三、写盘为什么"临时文件 + 改名"
 * ----------------------------------------------------------------------------
 *  直接覆写正式文件时，如果进程在写到一半崩溃（或断电），留下的是半个 JSON：
 *  下次启动解析失败，用户的主题、历史、波特率全都回到默认值。先写
 *  `xxx.json.tmp`，写完再 MoveFileExW 原子替换，任何时刻正式文件要么是旧的
 *  完整版、要么是新的完整版。
 *
 *  四、多开（同一台机器同时跑多个实例）—— 这是本文件最需小心的地方
 * ----------------------------------------------------------------------------
 *  **只有 config.json 需要协调**，state.json 各写各的：
 *  ① config.json 的写盘不是"把内存里的整份模型倒出去"，而是**读-改-写**：拿锁 →
 *     重新读盘上那份 JSON → 只覆盖本次真正改过的那几个子树（theme/accent、
 *     lexer、find、uart.bauds、uart.favorites）→ 原子替换 → 放锁。
 *     别的实例写的字段原样留在盘上，不会因为我这份内存旧就被抹掉。代价是每次写
 *     多一次读盘 + 解析，配置只有几十 KB，而且写盘是用户操作触发的（点主题、
 *     加波特率），完全值得。
 *  ② 互斥用**锁文件**（独占打开 `config.lock`）而不是命名互斥量：跨会话可用、
 *     进程崩了由系统自动释放、不需要任何权限。等锁最多 200 ms（正常写一次是
 *     毫秒级，等不到就说明撞上了一个很慢的对手），跳过这次写盘、dirty 位留着，
 *     下一帧 tick 再试——配置晚一帧落地没关系，卡住界面才是大事。
 *  ③ 列表型配置（波特率 / 查找历史）写入时做**并集**：本地顺序在前，盘上有而
 *     本地没有的接在后面。并发下 MRU 的精确顺序无法保证，但一条都不能丢。
 *  ④ 监听别人的改动：后台线程 ReadDirectoryChangesW 盯住配置目录，只认
 *     `config.json`（`state.json`、`.tmp`、`.lock` 一律不理）；命中就置标志 +
 *     PostMessage 敲一下主循环（界面静止时它睡在消息循环里，不敲不会出帧，
 *     也就不会有人去同步）。
 *  ⑤ 主循环每帧 tick 一次：盘上内容的哈希与"我自己上次写下的字节"不同，才整份
 *     吸收；相同就说明是自己刚写的，什么都不做（否则自己的写会触发自己重载）。
 *  ⑥ 兜底：ReadDirectoryChangesW 在网络盘、某些安全软件下面会丢通知，所以 tick
 *     里每秒还会 stat 一次（只比 mtime + 尺寸）。丢了通知最迟 1 秒也能同步。
 *  ⑦ state.json 走另一条路：不监听、不吸收、不比对。写的时候拿 `state.lock`
 *     只是防止两个实例同时替换同一个文件（否则可能一个的 tmp 被另一个 rename
 *     掉），写完就放，谁写的算谁的。
 *
 *  五、首次升级（只有老的单文件配置）
 * ----------------------------------------------------------------------------
 *  老版本把状态也写在 config.json 里。启动时如果 state.json 不存在，就把这些
 *  字段从 config.json 读到内存、整份写进 state.json，再把它们从 config.json
 *  删掉（`cfg_patch_shared` 末尾的 prune）。判定条件是"state.json 不存在"而不是
 *  "config.json 里有没有那些键"：用户可能把 state.json 删了想重置状态，这时
 *  重新从老字段迁移一次是符合他预期的。
 *
 *  send.multi（多条的指令表）后来也从 config.json 搬到了 state.json。它不满足
 *  上面那个"state.json 不存在"的条件（用户已经有 state.json 了），所以多一条
 *  针对性的判断：state.json 里没有这张表、config.json 里还留着，就补搬一次并把
 *  config.json 清干净。只搬一次——清完条件就再也不成立，用户手动删掉这张表想
 *  重置也不会被旧值顶回来。
 *
 *  六、字段缺失 / 类型不对怎么办
 * ----------------------------------------------------------------------------
 *  一律"回默认值"（不是"保留上一份"）。这样加字段不需要写迁移代码，用户手改坏了
 *  某个字段也只影响那一个字段。唯一的例外是整份文件解析失败：这时保留当前内存里
 *  的设置不动（多半是用户正在编辑器里改到一半），等他存好下一份干净的再吸收。
 *
 *  七、监听线程里能用什么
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

/* 待写盘的子树。setter 只置位，真正落盘由 cfg_commit_shared() / cfg_commit_state()
 * 统一做：一次用户操作可能同时改好几处，攒在一个事务里只写一次文件。
 *
 * 分两组，对应两个文件——这是本文件里最容易搞混的地方，改字段前先确认它属于
 * 哪一组（字段归属见 appconfig.h 文件头的那张表）。 */
#define CFG_DIRTY_THEME    0x001u   /* config.json */
#define CFG_DIRTY_LEXER    0x002u
#define CFG_DIRTY_HISTORY  0x004u
#define CFG_DIRTY_BAUD     0x008u
#define CFG_DIRTY_FAV      0x010u
#define CFG_DIRTY_PRUNE    0x020u   /* 只是把老的单文件字段从 config.json 里删掉 */
#define CFG_DIRTY_RENDERER 0x040u
#define CFG_DIRTY_PYTHON   0x080u
#define CFG_DIRTY_UARTLOG  0x100u   /* config.json 的 uart.log_dir */
#define CFG_DIRTY_UPDATE   0x200u   /* config.json 的 update.auto_check / skip_version */
#define CFG_DIRTY_ALL      0x03FFu

/* state.json 是整份覆盖写的，所以这几位**只表示"有东西变了、该写一次"**，
 * 具体哪一位并没有分别（不会按位补丁）。留着分开写是为了改代码时一眼看出
 * 是哪个字段在动。 */
#define CFG_SDIRTY_FNSPLIT  0x01u   /* state.json */
#define CFG_SDIRTY_DEFBAUD  0x02u
#define CFG_SDIRTY_PORTS    0x04u
#define CFG_SDIRTY_SEND     0x08u   /* send.single：文本/编码/追加/RTS/DTR */
#define CFG_SDIRTY_MULTI    0x10u   /* send.multi：指令表 + 周期 */
#define CFG_SDIRTY_LUASCRIPT 0x20u
#define CFG_SDIRTY_RP       0x40u   /* uart.regex_plot：正则绘图历史 */
#define CFG_SDIRTY_UPDATE   0x80u   /* update.last_check：上次成功检查更新的时间 */
#define CFG_SDIRTY_ALL      0xFFu

/* 老版本写进 config.json 的状态字段。迁移时从这里搬到 state.json，之后只要
 * config.json 被写一次就把它们删掉（见 cfg_patch_shared 末尾的 prune）。 */
static const char *const k_legacy_uart_keys[] = {
    "fn_split", "last_baud", "ports", "lua_script"
};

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
    bool loaded_ok;             /* 这次确实读到了至少一份可用文件 */

    bool light;                 /* false = 深色（与旧版默认一致） */
    int accent;                 /* cui_accent，默认 CUI_ACCENT_BLUE */
    int renderer;               /* 0=OpenGL，1=Direct3D 12 */
    char python_dll[CIM_CONFIG_PYTHON_DLL_CAP];  /* Python DLL 路径（UTF-8） */
    bool update_auto_check;     /* 启动后自动检查更新（默认 true） */
    char update_skip[32];       /* 被跳过的版本号，空串 = 没跳过 */
    long long update_last_check; /* 上次成功检查的 Unix 秒（state.json） */

    wchar_t dir_w[512];
    wchar_t path_w[640];        /* config.json（共享） */
    wchar_t lock_w[700];        /* config.lock */
    wchar_t state_w[640];       /* state.json（状态） */
    wchar_t state_lock_w[700];  /* state.lock */
    char path_u8[1024];
    char state_u8[1024];
    char dir_u8[512];

    /* 词法规则：pattern 深拷贝到下面的二维数组，rules[i].pattern 指过来 */
    size_t rule_count;
    cui_logview_rule rules[CIM_CONFIG_RULE_MAX];
    char pattern[CIM_CONFIG_RULE_MAX][CIM_CONFIG_PATTERN_CAP];

    int baud[CIM_CONFIG_BAUD_MAX];   /* 最近添加的在前 */
    int baud_count;
    /* 待落盘删除的波特率（墓碑）：多实例并集合并写盘时跳过盘上的这些旧项，
     * 成功写入后清空；重新添加同一速率也会从墓碑里撤掉。 */
    int baud_tomb[CIM_CONFIG_BAUD_MAX];
    int baud_tomb_n;
    int baud_last;                   /* 上次真正用过的速率，0 = 还没记录 */
    char uart_log_dir[CIM_CONFIG_LOG_DIR_CAP];  /* 串口日志目录，空串 = 默认 */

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

    /* 串口页「正则绘图」历史（MRU，0 号最近使用）。存 state.json 的
     * uart.regex_plot，见 appconfig.h 的说明。 */
    cim_rp_entry rp_history[CIM_CONFIG_RP_HISTORY_MAX];
    int rp_count;

    cui_logview_history *history;
    unsigned long long history_rev;   /* 已经写进文件的历史版本 */

    /* 单条发送面板：界面每帧把当前值推过来（cim_config_set_send_single），
     * 变了才置 pending，去抖 0.6 秒再落盘——文本框每敲一个字都要写盘的话
     * 磁盘和锁都受不了。落到 state.json。 */
    cim_send_state send;
    /* 多条发送的指令条：与单条共用 period_ms，条目各自带编码/追加/勾选。
     * 也落到 state.json：这张表是"我这一屏上摆着哪些指令"，多开时各摆各的。 */
    cim_send_multi multi;
    bool send_pending;
    unsigned long long send_at;

    /* ---- 多实例同步（只对 config.json）---- */
    unsigned dirty;                      /* 待写 config.json 的 CFG_DIRTY_* 位 */
    unsigned long long disk_hash;        /* 盘上那份内容的哈希（自己写的/刚读的） */
    unsigned long long bad_hash;         /* 解析失败的那份内容，避免每帧重试同一个坏文件 */
    unsigned long long file_sig;         /* stat 兜底用：mtime + 尺寸 */
    unsigned long long poll_at;          /* 上次 stat 的时刻（GetTickCount64） */

    /* ---- 本机状态（state.json）：只写不读、不与别人比对 ---- */
    unsigned sdirty;                     /* 待写 state.json 的 CFG_SDIRTY_* 位 */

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
    _snwprintf(g.state_w, sizeof g.state_w / sizeof g.state_w[0], L"%ls\\state.json", g.dir_w);
    _snwprintf(g.state_lock_w, sizeof g.state_lock_w / sizeof g.state_lock_w[0],
               L"%ls\\state.lock", g.dir_w);
    /* 目录不存在就建；已存在时 CreateDirectory 返回 FALSE + ERROR_ALREADY_EXISTS，
     * 这种情况不需要处理。这里只管一层，与 LOCALAPPDATA 一定存在的前提一致。 */
    CreateDirectoryW(g.dir_w, NULL);

    if (!WideCharToMultiByte(CP_UTF8, 0, g.path_w, -1, g.path_u8, (int)sizeof g.path_u8, NULL, NULL))
        g.path_u8[0] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, g.state_w, -1, g.state_u8, (int)sizeof g.state_u8, NULL, NULL))
        g.state_u8[0] = 0;
}

/* ============================================================================
 *  五、读
 * ==========================================================================*/
/* ---- 对象数组的"列式"存储 ------------------------------------------------
 *
 * 大表（高亮规则、查找历史、收藏卡、多条发送的指令）原来写成
 * `[{键:值, ...}, ...]`，每条都把键名重复一遍：11 条规则 × 11 个键，光键名
 * 就一千多字节；查找历史 100 条 × 4 个键又是一千多。键名在同一张表里是常量，
 * 重复它没有任何信息量，手改时还得一行行对齐。
 *
 * 现在只存列式：键名只出现一次，值按列名顺序逐行排。
 *
 *     "rules": { "keys": ["pattern", "regex", ...],
 *                "values": [["ERR", false, ...], ...] }
 *
 * 只认这一种形态（现阶段不做旧格式迁移）：解析不到 `keys` + `values` 就当这张
 * 表不存在，调用方回默认值。少一条兼容分支，读和写的规则都只有一套。
 * ------------------------------------------------------------------------ */
typedef struct {
    const json_t *keys;   /* 列名数组 */
    const json_t *rows;   /* 行数组 */
    size_t n;             /* 行数 */
} cfg_cols;

/* 打开 holder[key] 这张表。返回 false 表示这个键不是一张可用的表。 */
static bool cfg_cols_open(const json_t *holder, const char *key, cfg_cols *c) {
    memset(c, 0, sizeof *c);
    if (!json_is_object(holder)) return false;
    const json_t *v = json_object_get(holder, key);
    if (!json_is_object(v)) return false;
    const json_t *keys = json_object_get(v, "keys");
    const json_t *rows = json_object_get(v, "values");
    if (!json_is_array(keys) || !json_is_array(rows)) return false;
    c->keys = keys;
    c->rows = rows;
    c->n = json_array_size(rows);
    return true;
}

/* 第 row 行是不是一个数组：手改坏了（写成字符串、数字）就整行跳过，
 * 而不是拿一堆 NULL 拼出个空条目。 */
static bool cfg_cols_row_ok(const cfg_cols *c, size_t row) {
    if (!c || row >= c->n) return false;
    return json_is_array(json_array_get(c->rows, row));
}

/* 取第 row 行、名为 key 的字段。没有（短行、列名没声明、值类型不对）返回 NULL，
 * 调用方按"字段缺失"处理。
 *
 * 列名是线性查找：一张表最多 11 列、最多 100 行，合计也就千把次 strcmp，比起
 * 读盘和解析 JSON 可以忽略，不值得为它维护索引缓存。 */
static json_t *cfg_cols_at(const cfg_cols *c, size_t row, const char *key) {
    if (!c || row >= c->n) return NULL;
    const json_t *vals = json_array_get(c->rows, row);
    if (!json_is_array(vals)) return NULL;
    size_t nk = json_array_size(c->keys);
    for (size_t k = 0; k < nk; k++) {
        const json_t *name = json_array_get(c->keys, k);
        if (json_is_string(name) && !strcmp(json_string_value(name), key))
            return json_array_get(vals, k);   /* 短行取不到就是 NULL，符合预期 */
    }
    return NULL;
}

/* 写：把"列名 + 行值"包成 {"keys": [...], "values": [...]}，两个参数的所有权
 * 都转移进来。 */
static json_t *cfg_cols_pack(json_t *keys, json_t *rows) {
    json_t *o = json_object();
    json_object_set_new(o, "keys", keys);
    json_object_set_new(o, "values", rows);
    return o;
}

static json_t *cfg_keys_json(const char *const *names, size_t n) {
    json_t *a = json_array();
    for (size_t i = 0; i < n; i++) json_array_append_new(a, json_string(names[i]));
    return a;
}

/* 列式版本取整数：第 row 行名为 key 的字段，类型不对或越界就保留原值。 */
static bool cfg_cols_int(const cfg_cols *c, size_t row, const char *key, int *out) {
    json_t *v = cfg_cols_at(c, row, key);
    if (!json_is_integer(v)) return false;
    json_int_t n = json_integer_value(v);
    if (n < INT_MIN || n > INT_MAX) return false;
    *out = (int)n;
    return true;
}

/* 把 lexer.rules 解析成规则表（pattern 指向 Jansson 内部存储，拷贝由调用方做）。
 * 任何一条不合法就整表作废：宁可回到默认规则，也不要一半新一半旧。 */
static bool cfg_parse_rules(const json_t *lexer, cui_logview_rule *out, size_t cap, size_t *count) {
    *count = 0;
    cfg_cols cols;
    if (!cfg_cols_open(lexer, "rules", &cols)) return false;
    size_t n = cols.n;
    if (!n || n > cap) return false;
    for (size_t i = 0; i < n; i++) {
        json_t *pattern = cfg_cols_at(&cols, i, "pattern");
        if (!json_is_string(pattern) || !json_string_length(pattern)) return false;
        if (strlen(json_string_value(pattern)) >= CIM_CONFIG_PATTERN_CAP) return false;
        cui_logview_rule *r = &out[i];
        memset(r, 0, sizeof *r);
        r->pattern = json_string_value(pattern);
        r->regex = json_is_true(cfg_cols_at(&cols, i, "regex"));
        int value = 0;
        if (cfg_cols_int(&cols, i, "foreground", &value)) r->foreground = (unsigned)value;
        if (cfg_cols_int(&cols, i, "background", &value)) r->background = (unsigned)value;
        r->bold = json_is_true(cfg_cols_at(&cols, i, "bold"));
        r->italic = json_is_true(cfg_cols_at(&cols, i, "italic"));
        r->underline = json_is_true(cfg_cols_at(&cols, i, "underline"));
        r->background_set = json_is_true(cfg_cols_at(&cols, i, "background_set"));
        r->fixed_background = json_is_true(cfg_cols_at(&cols, i, "fixed_background"));
        r->case_sensitive = json_is_true(cfg_cols_at(&cols, i, "case_sensitive"));
        r->whole_word = json_is_true(cfg_cols_at(&cols, i, "whole_word"));
        /* 互斥由写入口保证；文件是手改的也可能出现"正则 + 整词"，
         * 这种组合本身不矛盾（正则里包边界），照收。 */
    }
    *count = n;
    return true;
}

/* 规则表：文件是权威的，缺字段/任何一条不合法都整表回默认（不能留半张）。 */
static void cfg_apply_rules(const json_t *root) {
    const json_t *lexer = json_object_get(root, "lexer");
    cui_logview_rule tmp[CIM_CONFIG_RULE_MAX];
    size_t count = 0;
    if (cfg_parse_rules(lexer, tmp, CIM_CONFIG_RULE_MAX, &count) && cfg_copy_rules(tmp, count)) return;
    cfg_copy_rules(k_default_rules, CFG_DEFAULT_RULE_COUNT);
}

/* 查找历史：先清空再按文件重建。对象是共享的（视图借用了指针），所以只能用
 * replace 就地改内容，不能新建对象。 */
static void cfg_apply_history(const json_t *root) {
    if (!g.history) return;
    cfg_cols cols;
    bool have = cfg_cols_open(json_object_get(root, "find"), "history", &cols);
    cui_logview_history_replace(g.history, NULL, 0);
    if (!have) return;
    size_t n = cols.n;
    if (n > CUI_LOGVIEW_HISTORY_MAX) n = CUI_LOGVIEW_HISTORY_MAX;
    /* 文件里 0 号是"最近使用"。倒着 push，先压最旧的，最后压最新的，
     * 于是它正好落在 0 位——和 MRU 的构造顺序一致。 */
    for (size_t i = n; i > 0; i--) {
        json_t *text = cfg_cols_at(&cols, i - 1, "text");
        if (!json_is_string(text) || !json_string_length(text)) continue;
        cui_logview_search_rule rule;
        memset(&rule, 0, sizeof rule);
        rule.text = json_string_value(text);
        rule.case_sensitive = json_is_true(cfg_cols_at(&cols, i - 1, "case"));
        rule.whole_word = json_is_true(cfg_cols_at(&cols, i - 1, "whole"));
        rule.regex = json_is_true(cfg_cols_at(&cols, i - 1, "regex"));
        rule.enabled = true;
        cui_logview_history_push(g.history, &rule);
    }
}

/* 自定义波特率表（共享设置）。状态那几项在同目录的 cfg_apply_uart_state 里——
 * 拆两半是因为它们写进两个不同的文件，重载时也只该动属于自己的那一份。 */
static void cfg_apply_uart_shared(const json_t *root) {
    g.baud_count = 0;
    g.uart_log_dir[0] = 0;
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) return;

    json_t *ldir = json_object_get(uart, "log_dir");
    if (json_is_string(ldir)) {
        const char *v = json_string_value(ldir);
        if (v) {
            size_t n = json_string_length(ldir);
            if (n < sizeof g.uart_log_dir)
                memcpy(g.uart_log_dir, v, n + 1);   /* n 不含结尾 NUL，已从 jansson 验证 */
        }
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
}

/* 串口相关的本机状态：分栏比例、默认波特率、最近串口、Lua 上次打开的脚本。
 * 布局与老的单文件配置完全一致（同一个 uart 子树），所以迁移时把老 root 直接
 * 传进来就能读出来。 */
static void cfg_apply_uart_state(const json_t *root) {
    g.port_count = 0;
    g.baud_last = 0;
    g.fn_split = CIM_CONFIG_FN_SPLIT_DEF;
    g.lua_script[0] = 0;
    g.rp_count = 0;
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

    /* 正则绘图历史：每项独立对象；缺 pattern 的跳过，重复的只留第一条（靠前即更新）。
     * 未知字段忽略；x_mode/flags 钳到合法范围，组字符串按容量截断。 */
    json_t *rpl = json_object_get(uart, "regex_plot");
    if (json_is_array(rpl)) {
        size_t n = json_array_size(rpl);
        for (size_t i = 0; i < n && g.rp_count < CIM_CONFIG_RP_HISTORY_MAX; i++) {
            json_t *item = json_array_get(rpl, i);
            if (!json_is_object(item)) continue;
            json_t *pat = json_object_get(item, "pattern");
            if (!json_is_string(pat) || !json_string_length(pat)) continue;
            const char *ps = json_string_value(pat);
            size_t plen = json_string_length(pat);
            if (!ps || plen >= CIM_CONFIG_RP_PATTERN_CAP || strlen(ps) != plen) continue;
            bool dup = false;
            for (int k = 0; k < g.rp_count; k++)
                if (!strcmp(g.rp_history[k].pattern, ps)) { dup = true; break; }
            if (dup) continue;
            cim_rp_entry *e = &g.rp_history[g.rp_count];
            memset(e, 0, sizeof *e);
            snprintf(e->pattern, sizeof e->pattern, "%s", ps);
            json_t *xm = json_object_get(item, "x_mode");
            if (json_is_integer(xm)) e->x_mode = json_integer_value(xm) == 1 ? 1 : 0;
            json_t *fl = json_object_get(item, "flags");
            if (json_is_integer(fl))
                e->flags = (int)json_integer_value(fl)
                         & (CUI_REGEX_ICASE | CUI_REGEX_MULTILINE | CUI_REGEX_DOTALL);
            json_t *gr = json_object_get(item, "groups");
            if (json_is_array(gr)) {
                size_t gn = json_array_size(gr);
                if (gn > CIM_CONFIG_RP_GROUPS) gn = CIM_CONFIG_RP_GROUPS;
                for (size_t k = 0; k < gn; k++) {
                    json_t *gj = json_array_get(gr, k);
                    if (!json_is_object(gj)) continue;
                    cim_rp_group *dst = &e->groups[e->group_count++];
                    json_t *on = json_object_get(gj, "on");
                    dst->enabled = on ? json_is_true(on) : true;
                    json_t *nm = json_object_get(gj, "name");
                    if (json_is_string(nm)) {
                        const char *v = json_string_value(nm);
                        snprintf(dst->name, sizeof dst->name, "%s", v ? v : "");
                    }
                    json_t *un = json_object_get(gj, "unit");
                    if (json_is_string(un)) {
                        const char *v = json_string_value(un);
                        snprintf(dst->unit, sizeof dst->unit, "%s", v ? v : "");
                    }
                }
            }
            g.rp_count++;
        }
    }
}

/* 收藏卡：整表按文件顺序铺开（0 号在最前）。缺字段、越界、描述为空的一律跳过——
 * 卡片是"点一下就能用"的东西，宁可少一张，也不要放一张点了会写出非法 DCB 的卡。 */
static void cfg_apply_favorites(const json_t *root) {
    g.favorite_count = 0;
    cfg_cols cols;
    if (!cfg_cols_open(json_object_get(root, "uart"), "favorites", &cols)) return;
    size_t n = cols.n;
    for (size_t i = 0; i < n && g.favorite_count < CIM_CONFIG_FAVORITE_MAX; i++) {
        json_t *desc = cfg_cols_at(&cols, i, "desc");
        json_t *baud = cfg_cols_at(&cols, i, "baud");
        if (!json_is_string(desc) || !json_string_length(desc)) continue;
        if (!json_is_integer(baud)) continue;
        json_int_t rate = json_integer_value(baud);
        json_int_t db = json_integer_value(cfg_cols_at(&cols, i, "data_bits"));
        json_int_t sb = json_integer_value(cfg_cols_at(&cols, i, "stop_bits"));
        json_int_t par = json_integer_value(cfg_cols_at(&cols, i, "parity"));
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

/* 多条发送（本机状态）。整表 + 周期都在这儿。周期是"一份"——两个页签说的是
 * 同一个"每隔多久发一次"，所以单条面板那份只是内存镜像，由 cfg_apply_send_state
 * 末尾同步过去（两个函数必须按"先多条、后单条"的顺序调用）。 */
static void cfg_apply_send_multi(const json_t *root) {
    memset(&g.multi, 0, sizeof g.multi);
    g.multi.period_ms = CFG_SEND_PERIOD_DEF;

    json_t *send = json_object_get(root, "send");
    json_t *multi = json_object_get(send, "multi");
    if (json_is_object(multi)) {
        json_t *period = json_object_get(multi, "period_ms");
        if (json_is_integer(period)) {
            json_int_t v = json_integer_value(period);
            if (v >= CFG_SEND_PERIOD_MIN && v <= CFG_SEND_PERIOD_MAX) g.multi.period_ms = (int)v;
        }
        cfg_cols cols;
        if (cfg_cols_open(multi, "items", &cols)) {
            size_t n = cols.n;
            if (n > CIM_CONFIG_SEND_ITEM_MAX) n = CIM_CONFIG_SEND_ITEM_MAX;
            for (size_t i = 0; i < n; i++) {
                if (!cfg_cols_row_ok(&cols, i)) continue;
                cim_send_item *d = &g.multi.items[g.multi.count];
                memset(d, 0, sizeof *d);
                json_t *text = cfg_cols_at(&cols, i, "text");
                if (json_is_string(text)) {
                    const char *v = json_string_value(text);
                    snprintf(d->text, sizeof d->text, "%s", v ? v : "");
                }
                json_t *note = cfg_cols_at(&cols, i, "note");
                if (json_is_string(note)) {
                    const char *v = json_string_value(note);
                    snprintf(d->note, sizeof d->note, "%s", v ? v : "");
                }
                json_t *enc = cfg_cols_at(&cols, i, "enc");
                if (json_is_integer(enc)) {
                    json_int_t v = json_integer_value(enc);
                    if (v >= 0 && v <= 2) d->enc = (int)v;
                }
                json_t *cr = cfg_cols_at(&cols, i, "append");
                if (json_is_integer(cr)) {
                    json_int_t v = json_integer_value(cr);
                    if (v >= 0 && v <= 3) d->cr = (int)v;
                }
                d->on = json_is_true(cfg_cols_at(&cols, i, "on"));
                g.multi.count++;
            }
        }
    }
}

/* 单条发送面板（本机状态）：文本、编码、追加、RTS/DTR。
 * period_ms 在文件里**没有**（它跟着多条的周期走），所以这里不读它，只在最后
 * 把多条那份的值同步过来。 */
static void cfg_apply_send_state(const json_t *root) {
    memset(&g.send, 0, sizeof g.send);
    g.send.cr_index = 0;                       /* CRLF */
    g.send.period_ms = g.multi.period_ms;

    json_t *single = json_object_get(json_object_get(root, "send"), "single");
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
        g.send.hex = json_is_true(json_object_get(single, "hex"));
        g.send.esc = json_is_true(json_object_get(single, "esc"));
        g.send.rts = json_is_true(json_object_get(single, "rts"));
        g.send.dtr = json_is_true(json_object_get(single, "dtr"));
    }
}

/* 整份应用共享设置（root 为 NULL 就是"全用默认值"）。文件是权威的：缺什么就回
 * 什么默认，不保留上一份的残值——否则用户把某个字段删掉之后界面不会有任何变化。 */
static void cfg_apply_shared(const json_t *root) {
    g.light = false;                         /* 深色优先，见 main.c 的注释 */
    g.accent = CUI_ACCENT_BLUE;
    g.renderer = 0;
    g.python_dll[0] = 0;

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
    json_t *renderer = json_object_get(root, "renderer");
    if (json_is_string(renderer)) {
        const char *v = json_string_value(renderer);
        if (v && (!strcmp(v, "d3d12") || !strcmp(v, "d3d"))) g.renderer = 1;
    }
    json_t *py = json_object_get(root, "python");
    if (json_is_object(py)) {
        json_t *dll = json_object_get(py, "dll");
        if (json_is_string(dll)) {
            const char *v = json_string_value(dll);
            if (v) snprintf(g.python_dll, sizeof g.python_dll, "%s", v);
        }
    }
    g.update_auto_check = true;
    g.update_skip[0] = 0;
    json_t *upd = json_object_get(root, "update");
    if (json_is_object(upd)) {
        json_t *ac = json_object_get(upd, "auto_check");
        if (json_is_boolean(ac)) g.update_auto_check = json_is_true(ac);
        json_t *sk = json_object_get(upd, "skip_version");
        if (json_is_string(sk)) {
            const char *v = json_string_value(sk);
            if (v && json_string_length(sk) < sizeof g.update_skip)
                snprintf(g.update_skip, sizeof g.update_skip, "%s", v);
        }
    }
    cfg_apply_rules(root);
    cfg_apply_history(root);
    cfg_apply_uart_shared(root);
    cfg_apply_favorites(root);
}

/* 整份应用本机状态。**只在启动时调一次**（以及迁移时）；运行期不吸收——
 * state.json 不参与多实例同步。root 传老的单文件配置也能读（布局一致）。
 * 顺序不能反：多条先读，单条的 period_ms 镜像才有值可取。 */
static void cfg_apply_state(const json_t *root) {
    cfg_apply_uart_state(root);
    cfg_apply_send_multi(root);
    cfg_apply_send_state(root);
    /* 更新检查时间：本机状态，启动读一次（自动检查的 24h 节流用）。 */
    g.update_last_check = 0;
    json_t *upd = json_object_get(root, "update");
    if (json_is_object(upd)) {
        json_t *lc = json_object_get(upd, "last_check");
        if (json_is_integer(lc)) {
            json_int_t v = json_integer_value(lc);
            if (v > 0) g.update_last_check = (long long)v;
        }
    }
}

/* root 的 send 子树里有没有那张指令表。多条的指令表原先存在 config.json
 * （共享设置），现在改存 state.json：老用户的 state.json 里没有这张表、而
 * config.json 里还留着，启动时据此补搬一次。搬完 cfg_patch_shared 的 prune
 * 会把它从 config.json 删掉，这个条件就再也不成立了。 */
static bool cfg_has_send_multi(const json_t *root) {
    const json_t *send = json_object_get(root, "send");
    return json_is_object(send) && json_is_object(json_object_get(send, "multi"));
}

/* ============================================================================
 *  六、内容指纹（判断"外部改动到底改了哪部分"）
 * ----------------------------------------------------------------------------
 *  吸收外部改动时，界面只该被推"真的变了"的那几块：主题变了才切主题，规则变了
 *  才重编规则。逐字段比对太啰嗦，这里给每块算一个 64 位指纹，应用前后各算一次，
 *  不相等就是变了。碰撞概率 2^-64，对"要不要刷新界面"这种判断完全够用。
 *
 *  只有**共享设置**需要指纹：state.json 压根不重载，没有"变没变"可问。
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

static unsigned long long cfg_sig_renderer(void) {
    return (unsigned long long)(unsigned)g.renderer;
}

static unsigned long long cfg_sig_uart_log(void) {
    unsigned long long h = 1469598103934665603ULL;
    for (const char *c = g.uart_log_dir; *c; c++) {
        h ^= (unsigned char)*c;
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned long long cfg_sig_python(void) {
    unsigned long long h = 1469598103934665603ULL;
    for (const char *c = g.python_dll; *c; c++) {
        h ^= (unsigned char)*c;
        h *= 1099511628211ULL;
    }
    return h;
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
static char *cfg_read_file(const wchar_t *path, size_t *out_len) {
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
static json_t *cfg_read_root(const wchar_t *path) {
    size_t len = 0;
    char *bytes = cfg_read_file(path, &len);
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

/* 文件的 stat 指纹（mtime + 尺寸）。读不到（文件不存在）返回 0。
 * 只有 config.json 用得到：state.json 不靠 stat 判断任何事。 */
static unsigned long long cfg_stat_now(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!path || !path[0]) return 0;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &attr)) return 0;
    unsigned long long t = ((unsigned long long)attr.ftLastWriteTime.dwHighDateTime << 32)
                         | attr.ftLastWriteTime.dwLowDateTime;
    return t ^ ((unsigned long long)attr.nFileSizeLow << 1);
}

/* ---- 序列化：自己排版，让"一行标量"的数组保持单行 ------------------------
 *
 * Jansson 的 JSON_INDENT(2) 对所有数组一视同仁：每个元素占一行。列式存储的
 * values 是"行 × 列"的二维数组，一个元素一行的话，光缩进就比省下的键名还贵
 * （实测只省 16%，等于白改）。所以这里自己做一遍排版，规则只有两条：
 *
 *   ① 元素全是标量的数组写成一行：["ERR", false, 4294901760, ...]
 *      —— keys、values 的每一行、bauds、ports 都属于这种；
 *   ② 其余结构照 JSON_INDENT(2) 的样子换行缩进。
 *
 * 转义、数字格式、非 ASCII 的 \u 处理仍然全部交给 Jansson（对子树做紧凑 dump
 * 再嵌进来），这里只决定"在哪儿换行"，不碰任何字符串内容。自己写转义是这条
 * 路径上唯一真正危险的事，所以一行都不写。
 * ------------------------------------------------------------------------ */
typedef struct {
    char *p;
    size_t n, cap;
} cfg_buf;

static bool cfg_buf_reserve(cfg_buf *b, size_t extra) {
    if (b->n + extra + 1 <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 1024;
    while (cap < b->n + extra + 1) cap *= 2;
    char *p = (char *)realloc(b->p, cap);
    if (!p) return false;
    b->p = p;
    b->cap = cap;
    return true;
}

static bool cfg_buf_put(cfg_buf *b, const char *s, size_t n) {
    if (!cfg_buf_reserve(b, n)) return false;
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return true;
}

static bool cfg_buf_str(cfg_buf *b, const char *s) {
    return cfg_buf_put(b, s, strlen(s));
}

static bool cfg_buf_ch(cfg_buf *b, char c) {
    return cfg_buf_put(b, &c, 1);
}

static bool cfg_buf_indent(cfg_buf *b, int depth) {
    for (int i = 0; i < depth * 2; i++) if (!cfg_buf_ch(b, ' ')) return false;
    return true;
}

/* 交给 Jansson 紧凑输出一个子树（转义、数字、嵌套全归它管）。
 * JSON_ENCODE_ANY 是必须的：Jansson 默认只肯把对象/数组当成一整份文档，
 * 单独 dump 一个字符串（键名）或一个数字（数组里的值）会直接返回 0。 */
static bool cfg_buf_compact(cfg_buf *b, const json_t *v) {
    const size_t flags = JSON_COMPACT | JSON_ENSURE_ASCII | JSON_ENCODE_ANY;
    size_t need = json_dumpb(v, NULL, 0, flags);
    if (!need || !cfg_buf_reserve(b, need)) return false;
    size_t got = json_dumpb(v, b->p + b->n, b->cap - b->n, flags);
    if (!got) return false;
    b->n += got;
    b->p[b->n] = 0;
    return true;
}

static bool cfg_buf_json(cfg_buf *b, const json_t *v, int depth) {
    if (json_is_object(v)) {
        size_t n = json_object_size(v);
        if (!n) return cfg_buf_str(b, "{}");
        if (!cfg_buf_str(b, "{\n")) return false;
        const char *key;
        json_t *val;
        size_t i = 0;
        json_object_foreach((json_t *)v, key, val) {
            if (!cfg_buf_indent(b, depth + 1)) return false;
            /* 键名也走 Jansson：键是手改的，可能带引号或反斜杠 */
            json_t *kj = json_string(key);
            bool ok = kj && cfg_buf_compact(b, kj);
            if (kj) json_decref(kj);
            if (!ok || !cfg_buf_str(b, ": ") || !cfg_buf_json(b, val, depth + 1)) return false;
            if (++i < n && !cfg_buf_ch(b, ',')) return false;
            if (!cfg_buf_ch(b, '\n')) return false;
        }
        if (!cfg_buf_indent(b, depth)) return false;
        return cfg_buf_ch(b, '}');
    }
    if (json_is_array(v)) {
        size_t n = json_array_size(v);
        if (!n) return cfg_buf_str(b, "[]");
        bool flat = true;
        for (size_t i = 0; i < n; i++) {
            const json_t *item = json_array_get(v, i);
            if (json_is_object(item) || json_is_array(item)) { flat = false; break; }
        }
        if (flat) return cfg_buf_compact(b, v);
        if (!cfg_buf_str(b, "[\n")) return false;
        for (size_t i = 0; i < n; i++) {
            if (!cfg_buf_indent(b, depth + 1)) return false;
            if (!cfg_buf_json(b, json_array_get(v, i), depth + 1)) return false;
            if (i + 1 < n && !cfg_buf_ch(b, ',')) return false;
            if (!cfg_buf_ch(b, '\n')) return false;
        }
        if (!cfg_buf_indent(b, depth)) return false;
        return cfg_buf_ch(b, ']');
    }
    return cfg_buf_compact(b, v);
}

/* 序列化整棵 root 并原子落盘。out_hash / out_sig 不为 NULL 时写入"这次写下的
 * 字节哈希"与"写完后的文件 stat"——监听线程看到自己这次写入时，靠它认出
 * "是我写的"，不至于自己触发自己重载（state.json 不监听，所以传 NULL）。 */
static bool cfg_write_json(const json_t *root, const wchar_t *path,
                           unsigned long long *out_hash, unsigned long long *out_sig) {
    if (!path || !path[0]) return false;
    /* JSON_ENSURE_ASCII：非 ASCII 一律 \u 转义，文件本身永远是纯 ASCII，
     * 用什么编码打开都不会乱码。换行由 cfg_buf_json 决定，只为手改时看得懂。 */
    cfg_buf b;
    memset(&b, 0, sizeof b);
    if (!cfg_buf_json(&b, root, 0) || !cfg_buf_ch(&b, '\n')) {
        free(b.p);
        cfg_warn("dump failed", path);
        return false;
    }

    wchar_t tmp[720];
    _snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", path);
    bool ok = false;
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) {
        cfg_warn("open temp failed", tmp);
        free(b.p);
        return false;
    }
    ok = fwrite(b.p, 1, b.n, f) == b.n;
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (ok) {
        /* 原子替换：要么旧文件完整，要么新文件完整，不存在半截 JSON。 */
        ok = cfg_replace_file(tmp, path);
        if (!ok) cfg_warn("replace failed", path);
    }
    if (!ok) _wremove(tmp);
    else {
        if (out_hash) *out_hash = cfg_hash(b.p, b.n);
        if (out_sig) *out_sig = cfg_stat_now(path);
    }
    free(b.p);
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

static HANDLE cfg_lock_acquire(const wchar_t *path) {
    if (!path || !path[0]) return NULL;
    for (int i = 0; i < CFG_LOCK_TRIES; i++) {
        HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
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
/* 规则表的列顺序。**改了这里就必须同步改 cfg_rules_json 里 append 的顺序**，
 * 两者是一张表的两半，对不上就会把 foreground 读成 bold。 */
static const char *const k_rule_keys[] = {
    "pattern", "regex", "foreground", "background", "bold", "italic",
    "underline", "background_set", "fixed_background", "case_sensitive", "whole_word",
};

static json_t *cfg_rules_json(void) {
    json_t *rows = json_array();
    for (size_t i = 0; i < g.rule_count; i++) {
        const cui_logview_rule *r = &g.rules[i];
        json_t *row = json_array();
        json_array_append_new(row, json_string(r->pattern ? r->pattern : ""));
        json_array_append_new(row, json_boolean(r->regex));
        json_array_append_new(row, json_integer((json_int_t)r->foreground));
        json_array_append_new(row, json_integer((json_int_t)r->background));
        json_array_append_new(row, json_boolean(r->bold));
        json_array_append_new(row, json_boolean(r->italic));
        json_array_append_new(row, json_boolean(r->underline));
        json_array_append_new(row, json_boolean(r->background_set));
        json_array_append_new(row, json_boolean(r->fixed_background));
        json_array_append_new(row, json_boolean(r->case_sensitive));
        json_array_append_new(row, json_boolean(r->whole_word));
        json_array_append_new(rows, row);
    }
    return cfg_cols_pack(cfg_keys_json(k_rule_keys, sizeof k_rule_keys / sizeof k_rule_keys[0]), rows);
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
    cfg_cols cols;
    if (cfg_cols_open(json_object_get(root, "find"), "history", &cols)) {
        size_t n = cols.n;
        for (size_t i = 0; i < n && count < CUI_LOGVIEW_HISTORY_MAX; i++) {
            json_t *text = cfg_cols_at(&cols, i, "text");
            if (!json_is_string(text) || !json_string_length(text)) continue;
            const char *s = json_string_value(text);
            if (strlen(s) >= sizeof items[0].text) continue;
            bool cs = json_is_true(cfg_cols_at(&cols, i, "case"));
            bool ww = json_is_true(cfg_cols_at(&cols, i, "whole"));
            bool re = json_is_true(cfg_cols_at(&cols, i, "regex"));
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

    /* ③ 写回 JSON 的 find.history（列式：text / case / whole / regex） */
    static const char *const k_hist_keys[] = { "text", "case", "whole", "regex" };
    json_t *rows = json_array();
    cui_logview_search_rule merged[CUI_LOGVIEW_HISTORY_MAX];
    for (int i = 0; i < count; i++) {
        json_t *row = json_array();
        json_array_append_new(row, json_string(items[i].text));
        json_array_append_new(row, json_boolean(items[i].case_sensitive));
        json_array_append_new(row, json_boolean(items[i].whole_word));
        json_array_append_new(row, json_boolean(items[i].regex));
        json_array_append_new(rows, row);
        memset(&merged[i], 0, sizeof merged[i]);
        merged[i].text = items[i].text;
        merged[i].case_sensitive = items[i].case_sensitive;
        merged[i].whole_word = items[i].whole_word;
        merged[i].regex = items[i].regex;
        merged[i].enabled = true;
    }
    json_t *out = cfg_cols_pack(cfg_keys_json(k_hist_keys, 4), rows);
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
            /* 跳过本次尚未落盘的删除项（否则并集合并会把刚删的项复活） */
            bool tomb = false;
            for (int k = 0; k < g.baud_tomb_n; k++)
                if (g.baud_tomb[k] == (int)v) { tomb = true; break; }
            if (tomb) continue;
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

/* ---- 以下这批 patch 写的都是 state.json（本机状态）----
 * 布局刻意与老的单文件配置保持一致（同样的 uart / send 子树），于是迁移时
 * 把老 config.json 的 root 直接交给 cfg_apply_state 就能读出来，不用第二套解析。 */

/* 功能区分栏比例：标量，后写的就是最新的（谁刚拖过就是谁的）。 */
static void cfg_patch_fnsplit(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "fn_split", json_integer(g.fn_split));
}

/* Lua 页签上次打开的文件：标量，后写的就是最新的——它记录的是**这台机器上
 * 最近一次在这里打开的文件**。空串就写空串，不删键：字段存在与否不该成为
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

/* 最近打开的串口：整表覆盖。它是"我上次开的是哪一路"，没有跟别人并集的必要
 * （并集只在共享设置里有意义；这里多开本来就各记各的）。 */
static void cfg_patch_ports(json_t *root) {
    json_t *out = json_array();
    for (int i = 0; i < g.port_count; i++) json_array_append_new(out, json_string(g.ports[i]));
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "ports", out);
}

/* 多条发送的指令表 + 周期（本机状态）。整表覆盖（顺序即语义，没有"并集"）。
 * 周期只在这一处落盘：单条面板那份是内存镜像，不写第二份。 */
static void cfg_patch_send_multi(json_t *root) {
    static const char *const k_item_keys[] = { "text", "note", "enc", "append", "on" };
    json_t *send = json_object_get(root, "send");
    if (!json_is_object(send)) {
        send = json_object();
        json_object_set_new(root, "send", send);
    }
    json_t *multi = json_object();
    json_object_set_new(multi, "period_ms", json_integer(g.multi.period_ms));
    json_t *rows = json_array();
    for (int i = 0; i < g.multi.count; i++) {
        const cim_send_item *it = &g.multi.items[i];
        json_t *row = json_array();
        json_array_append_new(row, json_string(it->text));
        json_array_append_new(row, json_string(it->note));
        json_array_append_new(row, json_integer(it->enc));
        json_array_append_new(row, json_integer(it->cr));
        json_array_append_new(row, json_boolean(it->on));
        json_array_append_new(rows, row);
    }
    json_object_set_new(multi, "items", cfg_cols_pack(cfg_keys_json(k_item_keys, 5), rows));
    json_object_set_new(send, "multi", multi);
}

/* 单条发送面板：整棵 "send.single" 覆盖（这是"最后一次用过的样子"）。
 * period_ms 不写：周期只有一份，属于多条的指令表（send.multi.period_ms），
 * 这里再存一份就是两个真相。 */
static void cfg_patch_send_single(json_t *root) {
    json_t *send = json_object_get(root, "send");
    if (!json_is_object(send)) {
        send = json_object();
        json_object_set_new(root, "send", send);
    }
    json_t *single = json_object();
    json_object_set_new(single, "text", json_string(g.send.text));
    json_object_set_new(single, "append", json_integer(g.send.cr_index));
    json_object_set_new(single, "hex", json_boolean(g.send.hex));
    json_object_set_new(single, "esc", json_boolean(g.send.esc));
    json_object_set_new(single, "rts", json_boolean(g.send.rts));
    json_object_set_new(single, "dtr", json_boolean(g.send.dtr));
    json_object_set_new(send, "single", single);
}

/* 正则绘图历史（本机状态）：整表按 MRU 顺序覆盖写（顺序即语义，没有并集）。
 * 每个条目带 X 轴模式、正则标志与捕获组名称/单位，选历史时一并恢复。 */
static void cfg_patch_regex_plot(json_t *root) {
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_t *arr = json_array();
    for (int i = 0; i < g.rp_count; i++) {
        const cim_rp_entry *e = &g.rp_history[i];
        json_t *o = json_object();
        json_object_set_new(o, "pattern", json_string(e->pattern));
        json_object_set_new(o, "x_mode", json_integer(e->x_mode == 1 ? 1 : 0));
        json_object_set_new(o, "flags", json_integer(e->flags & 7));
        json_t *groups = json_array();
        int gn = e->group_count;
        if (gn < 0) gn = 0;
        if (gn > CIM_CONFIG_RP_GROUPS) gn = CIM_CONFIG_RP_GROUPS;
        for (int k = 0; k < gn; k++) {
            const cim_rp_group *gr = &e->groups[k];
            json_t *go = json_object();
            json_object_set_new(go, "on", json_boolean(gr->enabled));
            json_object_set_new(go, "name", json_string(gr->name));
            json_object_set_new(go, "unit", json_string(gr->unit));
            json_array_append_new(groups, go);
        }
        json_object_set_new(o, "groups", groups);
        json_array_append_new(arr, o);
    }
    json_object_set_new(uart, "regex_plot", arr);
}

/* state.json 是整份覆盖写的，所以这里不看 sdirty：把当前状态全部摆一遍。
 * 字段总量固定（几个整数 + 一段文本 + 一张指令表），dump 出来一两千字节，
 * 比读盘再合并省事。 */
static void cfg_patch_state(json_t *root) {
    if (!json_is_integer(json_object_get(root, "version")))
        json_object_set_new(root, "version", json_integer(1));
    cfg_patch_fnsplit(root);
    cfg_patch_luascript(root);
    cfg_patch_defbaud(root);
    cfg_patch_ports(root);
    cfg_patch_send_multi(root);
    cfg_patch_send_single(root);
    cfg_patch_regex_plot(root);
    json_t *upd = json_object();
    json_object_set_new(upd, "last_check", json_integer((json_int_t)g.update_last_check));
    json_object_set_new(root, "update", upd);
}

/* 收藏卡：整表覆盖（顺序即语义，没有"并集"可言）。写在 uart 下面：
 * 它和 bauds 一样属于串口参数，放一起看顺。 */
static void cfg_patch_favorites(json_t *root) {
    static const char *const k_fav_keys[] = { "desc", "baud", "data_bits", "stop_bits", "parity" };
    json_t *rows = json_array();
    for (int i = 0; i < g.favorite_count; i++) {
        const cim_favorite *f = &g.favorites[i];
        json_t *row = json_array();
        json_array_append_new(row, json_string(f->desc));
        json_array_append_new(row, json_integer(f->baud));
        json_array_append_new(row, json_integer(f->data_bits));
        json_array_append_new(row, json_integer(f->stop_bits));
        json_array_append_new(row, json_integer(f->parity));
        json_array_append_new(rows, row);
    }
    json_t *uart = json_object_get(root, "uart");
    if (!json_is_object(uart)) {
        uart = json_object();
        json_object_set_new(root, "uart", uart);
    }
    json_object_set_new(uart, "favorites", cfg_cols_pack(cfg_keys_json(k_fav_keys, 5), rows));
}

/* 把本次 dirty 的那几块覆盖到盘上那份 JSON 上。没改的部分（包括别的实例刚写的、
 * 以及将来版本新增的字段）一个字节都不动。
 *
 * 末尾那段 prune 是无条件的（不看 dirty 位）：老版本往这棵树上写过状态字段，
 * 只要这份文件被写一次就顺手清掉，免得用户打开 config.json 看到
 * "uart.fn_split" 还在、以为自己改它有作用。删不存在的键是空操作。 */
static void cfg_patch_shared(json_t *root, unsigned dirty) {
    if (!json_is_integer(json_object_get(root, "version")))
        json_object_set_new(root, "version", json_integer(1));

    if (dirty & CFG_DIRTY_THEME) {
        json_object_set_new(root, "theme", json_string(g.light ? "light" : "dark"));
        int accent = (g.accent >= 0 && g.accent < CFG_ACCENT_COUNT) ? g.accent : CUI_ACCENT_BLUE;
        json_object_set_new(root, "accent", json_string(k_accent_names[accent]));
    }
    if (dirty & CFG_DIRTY_RENDERER)
        json_object_set_new(root, "renderer", json_string(g.renderer ? "d3d12" : "opengl"));
    if (dirty & CFG_DIRTY_PYTHON) {
        json_t *py = json_object_get(root, "python");
        if (!json_is_object(py)) {
            py = json_object();
            json_object_set_new(root, "python", py);
        }
        json_object_set_new(py, "dll", json_string(g.python_dll));
    }
    if (dirty & CFG_DIRTY_LEXER) {
        /* lexer 目前只有 rules 一个字段，整棵替换即可；将来加字段时改成逐键覆盖。 */
        json_t *lexer = json_object();
        json_object_set_new(lexer, "rules", cfg_rules_json());
        json_object_set_new(root, "lexer", lexer);
    }
    if (dirty & CFG_DIRTY_HISTORY) cfg_patch_history(root);
    if (dirty & CFG_DIRTY_BAUD) cfg_patch_bauds(root);
    if (dirty & CFG_DIRTY_FAV) cfg_patch_favorites(root);
    if (dirty & CFG_DIRTY_UARTLOG) {
        json_t *uart = json_object_get(root, "uart");
        if (!json_is_object(uart)) {
            uart = json_object();
            json_object_set_new(root, "uart", uart);
        }
        if (g.uart_log_dir[0])
            json_object_set_new(uart, "log_dir", json_string(g.uart_log_dir));
        else
            json_object_del(uart, "log_dir");
    }
    if (dirty & CFG_DIRTY_UPDATE) {
        json_t *upd = json_object_get(root, "update");
        if (!json_is_object(upd)) {
            upd = json_object();
            json_object_set_new(root, "update", upd);
        }
        json_object_set_new(upd, "auto_check", json_boolean(g.update_auto_check));
        if (g.update_skip[0])
            json_object_set_new(upd, "skip_version", json_string(g.update_skip));
        else
            json_object_del(upd, "skip_version");
    }

    /* 老字段清理（见函数头）。state.json 里已有这些值时它们是多余的；
     * 没有时（用户刚升级、还没迁移）迁移那一步会先把值搬走再调这里。
     * send.single / send.multi 都在 state.json 里，这里一并删掉——只删这一次，
     * 删完 send 空了就把整棵子树去掉，不留 `"send": {}` 给人猜。 */
    json_t *uart = json_object_get(root, "uart");
    if (json_is_object(uart)) {
        for (size_t i = 0; i < sizeof k_legacy_uart_keys / sizeof k_legacy_uart_keys[0]; i++)
            json_object_del(uart, k_legacy_uart_keys[i]);
    }
    json_t *send = json_object_get(root, "send");
    if (json_is_object(send)) {
        json_object_del(send, "single");
        json_object_del(send, "multi");
        if (!json_object_size(send)) json_object_del(root, "send");
    }
}

/* 拿锁 → 读盘 → 打补丁 → 原子落盘 → 放锁（共享配置）。
 * 拿不到锁就什么都不动，dirty 留着下一次 tick 再试（最多等 200 ms，不会把界面冻住）。 */
static void cfg_commit_shared(void) {
    if (!g.dirty || !g.path_w[0]) return;
    HANDLE lock = cfg_lock_acquire(g.lock_w);
    if (!lock) {
        cfg_warn("lock timeout, retry next frame", g.lock_w);
        return;
    }
    unsigned dirty = g.dirty;
    json_t *root = cfg_read_root(g.path_w);
    if (!root) root = json_object();
    if (root) {
        cfg_patch_shared(root, dirty);
        if (cfg_write_json(root, g.path_w, &g.disk_hash, &g.file_sig)) {
            g.dirty &= ~dirty;
            if (dirty & CFG_DIRTY_BAUD) g.baud_tomb_n = 0;
            g.poll_at = GetTickCount64();
        }
        json_decref(root);
    }
    cfg_lock_release(lock);
}

/* state.json：整份覆盖写。**不读盘、不合并、不比对**——它就是"上一次的状态"，
 * 没有别的实例的字段需要保住，两个实例各写各的、最后写的那个算。
 * 拿 `state.lock` 只是为了不让两个进程同时替换同一个文件（否则可能一个的
 * `.tmp` 被另一个 rename 掉、或者替换撞上共享冲突）。 */
static void cfg_commit_state(void) {
    if (!g.sdirty || !g.state_w[0]) return;
    HANDLE lock = cfg_lock_acquire(g.state_lock_w);
    if (!lock) {
        cfg_warn("state lock timeout, retry next frame", g.state_lock_w);
        return;
    }
    json_t *root = json_object();
    cfg_patch_state(root);
    if (cfg_write_json(root, g.state_w, NULL, NULL)) g.sdirty = 0;
    json_decref(root);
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

/* 目录监听线程的重叠 I/O 上下文（堆分配）：若取消失败进入异常兜底路径，内核可能仍会
 * 写这份缓冲区/OVERLAPPED，所以它不能是线程栈上的局部变量（线程返回即失效）。 */
typedef struct {
    OVERLAPPED ov;
    BYTE buffer[4096];
} cfg_watch_io;

/* 取消挂起的 ReadDirectoryChangesW 并有界等待它真正收尾。
 * 返回 true 表示操作已结束（取消成功/出错都算结束）；false 表示超过 wait_ms 仍未完成，
 * 此时该 OVERLAPPED、事件与目录句柄都不能关闭/释放（避免内核完成时写已释放内存）。 */
static bool cfg_reap_overlapped(HANDLE dir, OVERLAPPED *ov, DWORD wait_ms) {
    CancelIoEx(dir, ov);
    ULONGLONG deadline = GetTickCount64() + wait_ms;
    for (;;) {
        DWORD got = 0;
        if (GetOverlappedResult(dir, ov, &got, FALSE)) return true;
        DWORD err = GetLastError();
        if (err != ERROR_IO_INCOMPLETE) return true;   /* 以取消/出错完成：已收尾 */
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        DWORD slice = (DWORD)(deadline - now);
        if (slice > 15) slice = 15;
        WaitForSingleObject(ov->hEvent, slice);
    }
}

/* 目录监听线程。参考 `D:\Hupo\NoteSerial\storage\watchdog.c` 的做法，改了三处：
 *   ① 用重叠 I/O + 停止事件，进程退出时线程能立刻走（原版是死循环，只能靠进程结束）；
 *   ② 监听 LAST_WRITE / FILE_NAME / SIZE（原版监听的是 ATTRIBUTES，写文件内容不触发）；
 *   ③ 缓冲区溢出（dwBytesReturned == 0）当成"有变化"，不能当没看见。
 * 停止时不能直接 CloseHandle 走人：挂在 ReadDirectoryChangesW 上的重叠 I/O 还引用着
 * 事件与缓冲区，必须先 CancelIoEx 并等待它真正收尾（有界等待，防止过滤驱动卡死退出）。 */
static DWORD WINAPI cfg_watch_proc(LPVOID param) {
    (void)param;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE dir = CreateFileW(g.dir_w, FILE_LIST_DIRECTORY, share, NULL, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (dir == INVALID_HANDLE_VALUE) return 1;

    cfg_watch_io *io = (cfg_watch_io *)calloc(1, sizeof *io);
    if (!io) { CloseHandle(dir); return 2; }
    io->ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!io->ov.hEvent) { free(io); CloseHandle(dir); return 2; }

    for (;;) {
        DWORD got = 0;
        ResetEvent(io->ov.hEvent);
        if (!ReadDirectoryChangesW(dir, io->buffer, sizeof io->buffer, FALSE,
                                   FILE_NOTIFY_CHANGE_LAST_WRITE
                                       | FILE_NOTIFY_CHANGE_FILE_NAME
                                       | FILE_NOTIFY_CHANGE_SIZE,
                                   NULL, &io->ov, NULL)) {
            /* 返回 FALSE 且不是 ERROR_IO_PENDING 说明没有挂起的重叠操作，可直接退出 */
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        HANDLE waits[2] = { g.watch_stop, io->ov.hEvent };
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wr != WAIT_OBJECT_0 + 1) {
            /* 停止事件到达或等待失败：取消挂起的重叠 I/O 并等它真正收尾 */
            if (!cfg_reap_overlapped(dir, &io->ov, 500)) {
                /* 过滤驱动迟迟不完成取消：保留 io / 事件 / 目录句柄不关（故意不释放，
                 * 进程退出时由系统回收），避免内核随后写入已释放内存或复用句柄。 */
                fprintf(stderr, "[config] directory watch cancel timed out; keeping watcher handles\n");
                return 3;
            }
            break;
        }
        if (!GetOverlappedResult(dir, &io->ov, &got, FALSE)) break;   /* 已完成但查询失败 */

        bool hit = (got == 0);   /* 0 = 内核缓冲被塞爆，内容不可信：当成"有变化" */
        BYTE *p = io->buffer;
        BYTE *end = io->buffer + got;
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

    CloseHandle(io->ov.hEvent);
    CloseHandle(dir);
    free(io);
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
    /* 先断开窗口回指：停止过程中即使还有一次在途的 PostMessageW，也只会落在窗口仍存活
     * 的时段（main 已在 cui_app_destroy 之前调用 cim_config_shutdown）。 */
    g.wake = NULL;
    if (g.watch_stop) SetEvent(g.watch_stop);
    bool joined = true;
    if (g.watch_thread) {
        DWORD wr = WaitForSingleObject(g.watch_thread, 1000);
        if (wr == WAIT_OBJECT_0) {
            CloseHandle(g.watch_thread);
            g.watch_thread = NULL;
        } else {
            /* 等待超时：线程仍可能访问停止事件，不能关闭它；线程句柄也保留不关，
             * 避免后续重复停止时丢跟踪（进程退出时由系统回收）。 */
            fprintf(stderr, "[config] directory watch thread did not exit in time\n");
            joined = false;
        }
    }
    if (g.watch_stop && joined) {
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
    return cfg_stat_now(g.path_w) != g.file_sig;
}

/* 吸收盘上共享配置的内容。返回"哪些部分真的变了"，界面据此增量刷新。
 *
 * 只处理 config.json：state.json 不在同步范围内（那是"我这台、我这次"的状态，
 * 别人的不该覆盖我的），所以这里没有分栏比例/默认波特率/最近串口的变化位。 */
static cim_config_changes cfg_reload_shared(void) {
    cim_config_changes chg;
    memset(&chg, 0, sizeof chg);

    size_t len = 0;
    char *bytes = cfg_read_file(g.path_w, &len);
    g.file_sig = cfg_stat_now(g.path_w);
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

    unsigned long long t0 = cfg_sig_theme(), l0 = cfg_sig_lexer(), h0 = cfg_sig_history(), r0 = cfg_sig_renderer();
    unsigned long long b0 = cfg_sig_bauds(), f0 = cfg_sig_favorites(), p0 = cfg_sig_python();
    unsigned long long u0 = cfg_sig_uart_log();
    cfg_apply_shared(root);
    chg.theme   = cfg_sig_theme() != t0;
    chg.renderer = cfg_sig_renderer() != r0;
    chg.python  = cfg_sig_python() != p0;
    chg.uart_log = cfg_sig_uart_log() != u0;
    chg.lexer   = cfg_sig_lexer() != l0;
    chg.history = cfg_sig_history() != h0;
    chg.bauds   = cfg_sig_bauds() != b0;
    chg.favorites = cfg_sig_favorites() != f0;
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
    cfg_apply_shared(NULL);
    cfg_apply_state(NULL);

    /* ---- ① 共享配置（config.json）---- */
    bool have_shared = false;
    json_t *shared = NULL;          /* 迁移时还要用，所以留到状态读完再释放 */
    if (g.path_w[0]) {
        size_t len = 0;
        char *bytes = cfg_read_file(g.path_w, &len);
        if (bytes) {
            json_error_t error;
            shared = json_loadb(bytes, len, 0, &error);
            if (json_is_object(shared)) {
                cfg_apply_shared(shared);
                have_shared = true;
                g.disk_hash = cfg_hash(bytes, len);
                g.file_sig = cfg_stat_now(g.path_w);
            } else {
                /* 解析失败：保留默认值。下一次写盘会把这份坏文件覆盖掉，
                 * 这里只报位置，方便排查手改错误。 */
                fprintf(stderr, "[config] parse error at line %d column %d: %s\n",
                        error.line, error.column, error.text);
                json_decref(shared);
                shared = NULL;
            }
            free(bytes);
        }
    }

    /* ---- ② 本机状态（state.json）----
     * 有就读它；没有而共享配置在，就把老的单文件配置当状态来源迁移一次
     * （两边的子树布局完全一致，直接复用同一套解析）。 */
    bool have_state = false;
    bool migrate = false;
    if (g.state_w[0]) {
        json_t *state = cfg_read_root(g.state_w);
        if (state) {
            cfg_apply_state(state);
            have_state = true;
            /* 老版本把指令表放在 config.json：state.json 里没有就补搬一次，
             * 并且写一次 config.json 把它清掉（CFG_DIRTY_PRUNE 只为触发这次写）。 */
            if (!cfg_has_send_multi(state) && have_shared && cfg_has_send_multi(shared)) {
                cfg_apply_send_multi(shared);
                cfg_apply_send_state(state);
                g.sdirty |= CFG_SDIRTY_MULTI;
                g.dirty |= CFG_DIRTY_PRUNE;
            }
            json_decref(state);
        } else if (have_shared) {
            cfg_apply_state(shared);
            migrate = true;
        }
    }

    g.loaded_ok = have_shared || have_state;
    /* 历史是组件侧维护的，初始版本号以加载完为准，避免启动第一帧就写一次盘。 */
    g.history_rev = cui_logview_history_revision(g.history);
    g.poll_at = GetTickCount64();

    /* ---- ③ 补齐缺的那份 ----
     * 不做这一步的话，第一次运行（或只删了其中一个文件）会留着一个"半个配置"
     * 的状态，用户打开目录看不到文件、也不知道默认值长什么样。 */
    if (!have_shared) g.dirty |= CFG_DIRTY_ALL;
    if (!have_state) g.sdirty |= CFG_SDIRTY_ALL;
    if (migrate) {
        /* 值已经搬进内存了：整份写进 state.json，再把老字段从 config.json 删掉
         * （CFG_DIRTY_PRUNE 只为一个目的存在——让下面那次提交发生）。 */
        g.sdirty |= CFG_SDIRTY_ALL;
        g.dirty |= CFG_DIRTY_PRUNE;
    }
    if (g.dirty) cfg_commit_shared();
    if (g.sdirty) cfg_commit_state();
    if (shared) json_decref(shared);

    /* 监听线程放在最后：它只认"盘上变了"，启动期间的写盘不用它管。 */
    cfg_watch_start();
    return g.loaded_ok;
}

void cim_config_shutdown(void) {
    /* 先停监听线程：关窗/退出期间不再让后台线程看盘、PostMessageW 或触碰共享状态 */
    cfg_watch_stop();
    /* 退出前补一次：用户可能"搜完立刻关窗"，那一帧的 tick 还没跑到，历史会丢。
     * 正常情况这里什么都不写。 */
    if (g.ready && g.history
        && cui_logview_history_revision(g.history) != g.history_rev) {
        g.history_rev = cui_logview_history_revision(g.history);
        g.dirty |= CFG_DIRTY_HISTORY;
    }
    /* 发送面板同理：打完字立刻关窗，那 0.6 秒的去抖等不到了。
     * 文本与周期都在 state.json，一次写完。 */
    if (g.send_pending) {
        g.send_pending = false;
        g.sdirty |= CFG_SDIRTY_SEND;
    }
    if (g.ready && g.dirty) cfg_commit_shared();
    if (g.ready && g.sdirty) cfg_commit_state();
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

const char *cim_config_state_path(void) {
    cim_config_load();
    return g.state_u8;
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
    g.sdirty |= CFG_SDIRTY_ALL;
    cfg_commit_shared();
    cfg_commit_state();
}

cim_config_changes cim_config_tick(void) {
    cim_config_changes chg;
    memset(&chg, 0, sizeof chg);
    cim_config_load();

    /* ① 上一帧没写成的（拿不到锁）：先补写，免得下面吸收外部改动把它顶掉。
     *    state.json 也补：它可能卡在 state.lock 上。 */
    if (g.dirty) cfg_commit_shared();
    if (g.sdirty) cfg_commit_state();

    /* ② 组件侧的变化：查找历史由组件在"导航到结果"那一刻写，宿主拿不到回调，
     *    只能每帧比一次版本号（两个整数）。 */
    if (g.history && cui_logview_history_revision(g.history) != g.history_rev) {
        g.history_rev = cui_logview_history_revision(g.history);
        g.dirty |= CFG_DIRTY_HISTORY;
        cfg_commit_shared();
    }

    /* ②' 发送面板：界面每帧把当前值推过来，这里只负责"停手了再写"。
     *    单条的文本与共用的周期都在 state.json。 */
    if (g.send_pending && GetTickCount64() - g.send_at >= CFG_SEND_DEBOUNCE_MS) {
        g.send_pending = false;
        if (g.dirty) cfg_commit_shared();
        if (g.sdirty) cfg_commit_state();
    }

    /* ③ 别的实例（或手工编辑）改了盘上的共享配置：整份吸收并回报差异 */
    if (cfg_disk_touched()) chg = cfg_reload_shared();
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
    cfg_commit_shared();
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
    cfg_commit_shared();
}

int cim_config_renderer(void) {
    cim_config_load();
    return g.renderer == 1 ? 1 : 0;
}

bool cim_config_set_renderer(int renderer) {
    cim_config_load();
    renderer = renderer == 1 ? 1 : 0;
    if (g.renderer == renderer) return false;
    g.renderer = renderer;
    g.dirty |= CFG_DIRTY_RENDERER;
    cfg_commit_shared();
    return true;
}

const char *cim_config_python_dll(void) {
    cim_config_load();
    return g.python_dll;
}

bool cim_config_set_python_dll(const char *dll) {
    cim_config_load();
    const char *v = dll ? dll : "";
    if (strlen(v) >= sizeof g.python_dll) return false;
    if (strcmp(g.python_dll, v) == 0) return false;
    snprintf(g.python_dll, sizeof g.python_dll, "%s", v);
    g.dirty |= CFG_DIRTY_PYTHON;
    cfg_commit_shared();
    return true;
}

/* ---- 更新检查 ---- */

bool cim_config_update_auto_check(void) {
    cim_config_load();
    return g.update_auto_check;
}

void cim_config_set_update_auto_check(bool on) {
    cim_config_load();
    if (g.update_auto_check == on) return;
    g.update_auto_check = on;
    g.dirty |= CFG_DIRTY_UPDATE;
    cfg_commit_shared();
}

const char *cim_config_update_skip(void) {
    cim_config_load();
    return g.update_skip;
}

void cim_config_set_update_skip(const char *ver) {
    cim_config_load();
    const char *v = ver ? ver : "";
    if (strlen(v) >= sizeof g.update_skip) return;
    if (strcmp(g.update_skip, v) == 0) return;
    snprintf(g.update_skip, sizeof g.update_skip, "%s", v);
    g.dirty |= CFG_DIRTY_UPDATE;
    cfg_commit_shared();
}

long long cim_config_update_last_check(void) {
    cim_config_load();
    return g.update_last_check;
}

void cim_config_set_update_last_check(long long unix_sec) {
    cim_config_load();
    if (unix_sec < 0 || g.update_last_check == unix_sec) return;
    g.update_last_check = unix_sec;
    g.sdirty |= CFG_SDIRTY_UPDATE;
    cfg_commit_state();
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
    cfg_commit_shared();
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

/* 把 rate 从墓碑列表撤掉（重新添加时调用）。 */
static void cfg_baud_untomb(int rate) {
    for (int i = 0; i < g.baud_tomb_n; i++) {
        if (g.baud_tomb[i] == rate) {
            memmove(g.baud_tomb + i, g.baud_tomb + i + 1,
                    sizeof g.baud_tomb[0] * (size_t)(g.baud_tomb_n - i - 1));
            g.baud_tomb_n--;
            return;
        }
    }
}

static void cfg_baud_tomb(int rate) {
    for (int i = 0; i < g.baud_tomb_n; i++) if (g.baud_tomb[i] == rate) return;
    if (g.baud_tomb_n < CIM_CONFIG_BAUD_MAX)
        g.baud_tomb[g.baud_tomb_n++] = rate;
}

bool cim_config_baud_add(int rate) {
    cim_config_load();
    if (rate < 50 || rate > 4000000 || !g.path_w[0]) return false;
    cfg_baud_untomb(rate);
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
    cfg_commit_shared();
    return true;
}

bool cim_config_baud_remove(int rate) {
    cim_config_load();
    int at = -1;
    for (int i = 0; i < g.baud_count; i++) if (g.baud[i] == rate) { at = i; break; }
    if (at < 0) return false;
    memmove(g.baud + at, g.baud + at + 1, sizeof g.baud[0] * (size_t)(g.baud_count - at - 1));
    g.baud_count--;
    cfg_baud_tomb(rate);
    g.dirty |= CFG_DIRTY_BAUD;
    cfg_commit_shared();
    if (g.baud_last == rate) {
        g.baud_last = 115200;
        g.sdirty |= CFG_SDIRTY_DEFBAUD;
        cfg_commit_state();
    }
    return true;
}

int cim_config_baud_clear(void) {
    cim_config_load();
    int n = g.baud_count;
    if (n <= 0) return 0;
    bool last_hit = false;
    for (int i = 0; i < n; i++) {
        if (g.baud[i] == g.baud_last) last_hit = true;
        cfg_baud_tomb(g.baud[i]);
    }
    g.baud_count = 0;
    g.dirty |= CFG_DIRTY_BAUD;
    cfg_commit_shared();
    if (last_hit) {
        g.baud_last = 115200;
        g.sdirty |= CFG_SDIRTY_DEFBAUD;
        cfg_commit_state();
    }
    return n;
}

const char *cim_config_uart_log_dir(void) {
    cim_config_load();
    return g.uart_log_dir;
}

bool cim_config_set_uart_log_dir(const char *dir) {
    cim_config_load();
    const char *v = dir ? dir : "";
    if (strlen(v) >= sizeof g.uart_log_dir) return false;
    if (strcmp(g.uart_log_dir, v) == 0) return false;
    snprintf(g.uart_log_dir, sizeof g.uart_log_dir, "%s", v);
    g.dirty |= CFG_DIRTY_UARTLOG;
    cfg_commit_shared();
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
    g.sdirty |= CFG_SDIRTY_DEFBAUD;
    cfg_commit_state();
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
    g.sdirty |= CFG_SDIRTY_PORTS;
    cfg_commit_state();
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
    /* 周期是共用的一份（存在多条的指令表里，见 cfg_apply_send_multi）：这里顺手
     * 把镜像也更新掉，两张表说的永远是同一个数。两者都在 state.json，一次写完。 */
    g.send = v;
    g.multi.period_ms = v.period_ms;
    g.sdirty |= CFG_SDIRTY_SEND;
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
    /* 这张表在 state.json 里；单条面板的周期镜像跟着它走（周期只有一份）。 */
    g.multi = v;
    g.send.period_ms = v.period_ms;
    g.sdirty |= CFG_SDIRTY_MULTI;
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
    /* 周期落在 state.json（send.multi.period_ms）。两个镜像同属一个文件，
     * 一次 dump 就够，所以只置一个位。 */
    g.sdirty |= CFG_SDIRTY_MULTI;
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
    cfg_commit_shared();
    return true;
}

bool cim_config_favorite_remove(int index) {
    cim_config_load();
    if (index < 0 || index >= g.favorite_count) return false;
    memmove(g.favorites + index, g.favorites + index + 1,
            sizeof g.favorites[0] * (size_t)(g.favorite_count - index - 1));
    g.favorite_count--;
    g.dirty |= CFG_DIRTY_FAV;
    cfg_commit_shared();
    return true;
}

bool cim_config_favorite_promote(int index) {
    cim_config_load();
    if (index <= 0 || index >= g.favorite_count) return false;
    cim_favorite v = g.favorites[index];
    memmove(g.favorites + 1, g.favorites, sizeof g.favorites[0] * (size_t)index);
    g.favorites[0] = v;
    g.dirty |= CFG_DIRTY_FAV;
    cfg_commit_shared();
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
    g.sdirty |= CFG_SDIRTY_FNSPLIT;
    cfg_commit_state();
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
    g.sdirty |= CFG_SDIRTY_LUASCRIPT;
    cfg_commit_state();
    return true;
}

/* ---- 正则绘图历史（MRU） ---- */
int cim_config_rp_history_count(void) {
    cim_config_load();
    return g.rp_count;
}

const cim_rp_entry *cim_config_rp_history_at(int index) {
    cim_config_load();
    if (index < 0 || index >= g.rp_count) return NULL;
    return &g.rp_history[index];
}

bool cim_config_rp_history_upsert(const cim_rp_entry *entry) {
    cim_config_load();
    if (!entry) return false;
    size_t plen = strlen(entry->pattern);
    if (!plen || plen >= CIM_CONFIG_RP_PATTERN_CAP) return false;
    if (!g.path_w[0]) return false;

    cim_rp_entry e;
    memset(&e, 0, sizeof e);
    memcpy(e.pattern, entry->pattern, plen + 1);
    e.x_mode = entry->x_mode == 1 ? 1 : 0;
    e.flags = entry->flags & (CUI_REGEX_ICASE | CUI_REGEX_MULTILINE | CUI_REGEX_DOTALL);
    int gn = entry->group_count;
    if (gn < 0) gn = 0;
    if (gn > CIM_CONFIG_RP_GROUPS) gn = CIM_CONFIG_RP_GROUPS;
    e.group_count = gn;
    for (int k = 0; k < gn; k++) {
        e.groups[k].enabled = entry->groups[k].enabled;
        snprintf(e.groups[k].name, sizeof e.groups[k].name, "%s", entry->groups[k].name);
        snprintf(e.groups[k].unit, sizeof e.groups[k].unit, "%s", entry->groups[k].unit);
    }

    int found = -1;
    for (int i = 0; i < g.rp_count; i++)
        if (!strcmp(g.rp_history[i].pattern, e.pattern)) { found = i; break; }
    if (found == 0 && !memcmp(&g.rp_history[0], &e, sizeof e)) return false;

    if (found >= 0) {
        memmove(&g.rp_history[found], &g.rp_history[found + 1],
                sizeof g.rp_history[0] * (size_t)(g.rp_count - found - 1));
        g.rp_count--;
    }
    if (g.rp_count < CIM_CONFIG_RP_HISTORY_MAX) g.rp_count++;
    if (g.rp_count > 1)
        memmove(&g.rp_history[1], &g.rp_history[0],
                sizeof g.rp_history[0] * (size_t)(g.rp_count - 1));
    g.rp_history[0] = e;
    g.sdirty |= CFG_SDIRTY_RP;
    cfg_commit_state();
    return true;
}
