/* ============================================================================
 *  appconfig.h —— 程序配置的唯一存放处
 * ----------------------------------------------------------------------------
 *  配置分成**两份文件**，差别只在多开时要不要互相看见：
 *
 *      config.json   共享设置：多开时自动同步（另一个实例改了，这里跟着变）
 *      state.json    本机状态：只在启动时读一次，之后"谁最后写谁算"
 *
 *  为什么分：主题、规则这些是"用户对这台机器的偏好"，两个窗口看到的必须一样；
 *  而"上次打开哪个串口""输入框里那段命令"只是**上一个动作的残留**，多开时同步它
 *  反而会互相打断（A 窗口正在打字，B 窗口启动把草稿换成它自己的）。
 *
 *  各存了什么（与界面的对应关系）
 * ----------------------------------------------------------------------------
 *  config.json —— 实时同步
 *      主题 / 强调色     cui_app_desc.theme、cui_app_desc.accent
 *      词法规则表        logview 与每个串口面板的高亮规则（全程序共用一套）
 *      查找历史          Ctrl+F 下拉里的历史（全程序共用一套，最多 100 条）
 *      自定义波特率      用户在波特率下拉里输入并成功生效的速率
 *      串口参数收藏      主页下面那排卡片：描述 + 波特率/数据位/停止位/校验位
 *      串口日志目录      原始串口日志写入目录（uart.log_dir，空/缺省 = <配置目录>\logs）
 *      Python 运行环境   选中的 Python DLL 路径（python.dll），虚拟环境按版本建在
 *                        %LOCALAPPDATA%\CIMTools\script\.venv\<版本>\ 下
 *      更新检查          update.auto_check（启动自动检查开关）、
 *                        update.skip_version（被跳过的版本号，src/updater.c 用）
 *
 *  state.json —— 只在本进程启动时读一次
 *      默认波特率        上次真正用过的速率：主页"打开串口"预填它
 *      最近串口设备      上次打开的那一路，下次启动默认选它
 *      功能区分栏比例    串口页中段（单条/多条发送）占整页高度的千分比，0 = 收起
 *      单条发送面板      输入框内容、编码、追加、RTS/DTR（见 cim_send_state）
 *      多条发送的指令表  第二个发送页签的条目（文本/备注/编码/追加/勾选）与周期
 *      Lua 上次选中的脚本 串口页「Lua脚本」页签上次打开的是哪个文件（相对路径）
 *      更新检查时间      update.last_check（上次成功检查的 Unix 秒，自动检查节流用）
 *
 *  周期只有一个数（两个发送页签说的是同一件事），所以它跟着**多条**那条表走，
 *  存在 state.json 的 send.multi.period_ms 里；state.json 的 send.single 里没有
 *  period_ms，内存里那份只是镜像（见 appconfig.c 的 cfg_apply_send_state）。
 *
 *  多条发送的指令表为什么是状态而不是共享设置：它是"我这屏上摆着哪些指令、
 *  勾了哪几条"，跟单条面板那段草稿是同一类东西——多开时同步它，等于把一个窗口
 *  正在重排的列表塞进另一个窗口，还会连带把周期一起改了。
 *
 *  大表用列式存（keys + values）
 * ----------------------------------------------------------------------------
 *  规则表、查找历史、收藏卡、多条发送的指令表都是"键名相同的对象列表"。照
 *  `[{pattern: ..., regex: ...}, ...]` 写，键名要重复几十上百遍——11 条规则就是
 *  一千多字节纯噪音，占整个文件的三分之一。所以统一存成"列名一次 + 值按列排"：
 *
 *      "rules": { "keys": ["pattern", "regex", "foreground", ...],
 *                 "values": [["ERR", false, 4294901760, ...], ...] }
 *
 *  只认这一种形态：解析不到 keys/values 就当这张表不存在，对应配置回默认值
 *  （现阶段不做旧格式兼容）。读写见 appconfig.c 的 cfg_cols_*。
 *
 *  写盘策略
 * ----------------------------------------------------------------------------
 *  "改了就写"：setter 立刻落盘，不等退出。
 *    · config.json 是**读-改-写**：拿锁 → 重新读盘上那份 → 只覆盖本次改过的子树
 *      → 原子替换。别的实例（或用户手工）写的字段不受影响。详见 appconfig.c 文件头。
 *    · state.json 是**整份覆盖**：它就是"上一次的状态"，没有别人的字段要保，
 *      每次把当前状态完整 dump 一遍即可（几百字节，比读盘再合并还省）。
 *
 *  多开（同一台机器跑多个实例）
 * ----------------------------------------------------------------------------
 *  ① 只有 config.json 需要协调：写盘用 `config.lock` 串行化，后台线程盯目录，
 *     别人写了自己吸收，cim_config_tick() 回报"吸收了哪几块"。
 *  ② state.json 不参与任何同步：启动读一次，之后只写不读（`state.lock` 只用来
 *     保证两个实例不同时替换同一个文件，写完就放，不关心对方写了什么）。
 *  ③ 首次升级：state.json 不存在时，从老的 config.json 里把状态字段迁移过来，
 *     再把它们从 config.json 删掉（`CFG_DIRTY_PRUNE`），于是两个文件各管各的。
 *     多条的指令表晚一步才搬到 state.json，所以另有一条"state.json 里没有这张表
 *     就补搬一次"的判断——同样只搬一次。
 *
 *  唯一不能由 setter 直接触发的改动是查找历史：历史由组件在用户导航时维护，
 *  宿主拿不到那个瞬间。所以主循环每帧调一次 cim_config_tick()，它比较历史
 *  对象的 revision，变了就写盘（同一帧内完成，人眼看不出来）。
 * ==========================================================================*/
#ifndef CIMTOOLS_APPCONFIG_H
#define CIMTOOLS_APPCONFIG_H

#include <cui/cui.h>

#include <stdbool.h>
#include <stddef.h>

#include "cui_logview.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 应用名：决定配置目录 `%LOCALAPPDATA%\<名字>`。改名（比如做便携版换一套配置）
 * 只需要改这一个宏，路径、目录、文件名都跟着变。 */
#define CIMTOOLS_APP_NAME "CIMTools"

/* 自定义波特率最多记这么多档；自定义串口最多记这么多个。 */
#define CIM_CONFIG_BAUD_MAX 24
#define CIM_CONFIG_PORT_MAX 8
#define CIM_CONFIG_PORT_CAP 64
/* 词法规则条数上限。与 CUI_LOGVIEW_RULE_LIMIT 保持一致（64），多出来的会忽略：
 * 每条规则占一个样式槽，组件那边 1..64 都可用。 */
#define CIM_CONFIG_RULE_MAX 64
#define CIM_CONFIG_PATTERN_CAP 256
/* Python DLL 路径上限（config.json 的 python.dll）。 */
#define CIM_CONFIG_PYTHON_DLL_CAP 768
/* 串口日志目录路径上限（UTF-8 字节）。 */
#define CIM_CONFIG_LOG_DIR_CAP 1024

/* 读取配置。两份文件分别读：不存在、解析失败、字段类型不对都只是"用默认值"，
 * 绝不失败退出。返回 false 表示这次连一份可用文件都没读到（用的全是默认值）。幂等。
 * 顺便启动目录监听线程——所以要在建窗口之前调（attach 窗口可以晚一点）。
 *
 * 首次升级（只有老的单文件配置）会在这里完成拆分：状态字段搬进 state.json，
 * 并从 config.json 删掉。 */
bool cim_config_load(void);

/* 释放内部资源（监听线程、查找历史对象）。进程退出前调用一次。 */
void cim_config_shutdown(void);

/* 告诉监听线程"要唤醒哪个窗口"（Win32 HWND，传 void* 免得头文件依赖 windows.h）。
 * 界面静止时主循环会在消息循环里睡着，别人改了配置也需要有人敲一下才会出帧；
 * 监听线程命中后就是往这个句柄 PostMessage。传 NULL 表示没窗口可用——同步退化
 * 成"下一帧轮询"，功能不丢，只是别人改完要等本窗口下一次出帧才看见。 */
void cim_config_attach_window(void *hwnd);

/* 实际使用的共享配置文件路径（UTF-8）。诊断用，界面不显示它。 */
const char *cim_config_path(void);

/* 状态文件的路径（UTF-8），同上。 */
const char *cim_config_state_path(void);

/* 配置目录（UTF-8 / 宽字符，不含结尾反斜杠）。串口原始日志放在它下面的
 * logs\ 里：和配置同生共死，安装到 Program Files 时也可写。
 * 返回空串/NULL 表示这台机器取不到 LOCALAPPDATA（内存模式，不落盘）。 */
const char *cim_config_dir(void);
const wchar_t *cim_config_dir_w(void);

/* 立即把当前内存里的全部配置写盘（共享与状态两份都写）。正常不用调：setter
 * 已经写过了；这是给"批改一堆再一起写"留的口子。 */
void cim_config_save(void);

/* 这一帧吸收了哪些外部改动。字段为 true 表示"内容确实变了"（不是"文件被碰过"），
 * 界面只需要把对应的部分重新推一遍，没变的不用管。
 *
 * 只报 **config.json 里那几块**：state.json 不在同步范围内，别的实例改了它这边
 * 也不会变，所以这里没有"分栏比例""默认波特率""最近串口"的位。 */
typedef struct {
    bool theme;      /* 主题或强调色 */
    bool renderer;   /* 图形渲染器 */
    bool python;     /* Python 运行环境（选中的 DLL 路径） */
    bool lexer;      /* 词法规则表：要重新编译并换到所有视图上 */
    bool history;    /* 查找历史（对象是共享的，一般不用管） */
    bool bauds;      /* 自定义波特率表：要同步进候选表（新增或删除） */
    bool favorites;  /* 收藏卡：别的实例增删/重排了，卡片区要按新顺序铺 */
    bool uart_log;   /* 串口日志写入目录 uart.log_dir */
} cim_config_changes;

/* 每帧调用一次（放在 draw 的最前面，本帧后面用的就是最新值）：
 *   ① 把上一帧没写成的（拿不到锁的）补写一次（两份都补）
 *   ② 检查共享配置有没有别人的改动，有就整份吸收并回报
 *   ③ 把组件侧的变化（查找历史）落到盘上
 *   ④ 把攒着的发送面板去抖到点，写 state.json
 * 开销：正常情况下是几个整数比较 + 每秒一次的 stat。state.json 不 stat——
 * 它只在启动时读一次。 */
cim_config_changes cim_config_tick(void);

/* ---- 主题与强调色 ---- */
bool cim_config_light(void);
void cim_config_set_light(bool light);
int cim_config_accent(void);              /* cui_accent */
void cim_config_set_accent(int accent);
/* 0 = OpenGL，1 = Direct3D 12。默认 OpenGL。 */
int cim_config_renderer(void);
bool cim_config_set_renderer(int renderer);
/* 选中的 Python DLL 路径（UTF-8，空串表示未选择）。写在 config.json 的
 * python.dll，随共享设置同步；虚拟环境由 src/python_env.c 按版本创建。 */
const char *cim_config_python_dll(void);
bool cim_config_set_python_dll(const char *dll);

/* ---- 更新检查（src/updater.c）----
 * auto_check / skip_version 是共享设置（config.json 的 update 子树）；
 * last_check 是本机状态（state.json），只在启动读一次。 */
bool cim_config_update_auto_check(void);          /* 默认 true */
void cim_config_set_update_auto_check(bool on);
const char *cim_config_update_skip(void);         /* 空串 = 没跳过任何版本 */
void cim_config_set_update_skip(const char *ver); /* 空串/NULL = 清除 */
long long cim_config_update_last_check(void);     /* Unix 秒，0 = 从没查过 */
void cim_config_set_update_last_check(long long unix_sec);

/* ---- 词法渲染规则（全局共用一套）----
 * 返回的表在进程生命周期内有效，`pattern` 指向模块内部存储；没有配置时是
 * 内置的 11 条默认规则。count 不为 NULL 时写入条数。 */
const cui_logview_rule *cim_config_rules(size_t *count);
/* 整体替换（深拷贝 pattern）。count 为 0 或规则非法时忽略并返回 false。 */
bool cim_config_set_rules(const cui_logview_rule *rules, size_t count);
/* 换回内置的那 11 条并写盘（规则面板的"恢复默认"）。 */
bool cim_config_reset_rules(void);

/* ---- 查找历史（全局共用一套）----
 * 对象由本模块持有，交给各视图用 cui_logview_view_set_history 接上即可。
 * 外部改动是**就地**替换内容的（replace），所以视图手里的指针一直有效。 */
cui_logview_history *cim_config_history(void);

/* ---- 自定义波特率（最近添加的在前）---- */
int cim_config_baud_count(void);
int cim_config_baud_at(int index);        /* 越界返回 0 */
/* 记一条速率：已在表里就提前，表满挤掉最久不用的那条。返回是否真的变过。
 * 合法范围 50..4000000。 */
bool cim_config_baud_add(int rate);
/* 从自定义波特率表删除一条（不影响内置波特率）。若它正好是默认波特率
 * last_baud，则把 last_baud 回退到 115200。多实例并集合并会用墓碑排除它。
 * 返回是否确实删掉了条目。 */
bool cim_config_baud_remove(int rate);
/* 清空全部自定义波特率（内置波特率不受影响）；返回清掉的条数。若默认
 * last_baud 在被清的自定义项中，回退到 115200。 */
int cim_config_baud_clear(void);
/* 串口原始日志的自定义写入目录（UTF-8，空串 = 默认 <配置目录>\logs）。
 * 写在 config.json 的 uart.log_dir，多实例共享同步。 */
const char *cim_config_uart_log_dir(void);
bool cim_config_set_uart_log_dir(const char *dir);

/* ---- 默认波特率 ----
 * "上次真正用过的速率"。与上面的表不是一回事：表是候选（可能有一二十档），
 * 这个只有一个值，是主页"打开串口"预填、以及新开一路串口时沿用的那个。
 * 每次成功打开/调整到某个速率都记一次，所以它永远跟着最新值走。
 * 属于**状态**（state.json）：多开时不同步，各窗口记各自的。 */
int cim_config_baud_last(void);           /* 没记录过返回 0 */
bool cim_config_set_baud_last(int rate);  /* 越界或没变返回 false */

/* ---- 最近打开的串口设备（MRU，最多 CIM_CONFIG_PORT_MAX 个）----
 * 属于**状态**（state.json）：它是"我上次开的是哪一路"，不是共享偏好。 */
int cim_config_port_count(void);
const char *cim_config_port_at(int index);   /* index 0 = 最近打开的 */
const char *cim_config_last_port(void);      /* 没有记录时返回空串 */
bool cim_config_port_add(const char *name);

/* ---- 单条发送面板的状态 ----
 * 面板上的每个输入型组件在这里留一份：输入框内容、Hex 编码、Esc 转义、末尾追加
 * 的换行、RTS/DTR。软件下次启动时面板直接铺开这一份，用户不用
 * 重打上次那段命令。
 *
 * 属于**状态**（state.json）：多开时各窗口记各的草稿，不会互相顶掉。
 *
 * 周期不在这里：两个发送页签共用一个周期，它属于多条那张表（send.multi），
 * 所以 cim_send_state.period_ms 只是内存里跟着它走的镜像，不写进文件。
 *
 * 「定时发送 / 循环发送」的**开关**不存：一启动就往串口上自动发数据太危险，
 * 存了就得在打开时替你按下发送，不存才符合直觉。周期本身照存——开关关着的时候
 * 那个数字仍然是用户填的。
 *
 * RTS/DTR 存在这里只是为了"面板关着时也知道上次是什么"，真正打开串口（含重连）
 * 之后一律以**线路实际电平**为准，见 uartview 的 uv_port_open_serial。 */
#define CIM_CONFIG_SEND_TEXT_CAP 2048   /* 与 uartview 的 UV_SEND_CAP 一致 */

typedef struct {
    char text[CIM_CONFIG_SEND_TEXT_CAP];
    int cr_index;            /* 0=CRLF 1=LF 2=CR 3=无（与 uartview 的 UV_CR_* 同序） */
    int period_ms;           /* 10..600000，越界按 1000 处理 */
    bool hex, esc, rts, dtr;
} cim_send_state;

/* 当前保存的那一份（进程内有效，别改它）。没配置过时是"空文本 + CRLF + 1000ms"。 */
const cim_send_state *cim_config_send_single(void);
/* 覆盖保存。内容没变就什么都不做、返回 false。写盘有 ~0.6 秒的去抖：
 * 输入框每敲一个字都调它也不会把磁盘写爆（见 cim_config_tick）。 */
bool cim_config_set_send_single(const cim_send_state *s);

/* ---- 多条发送的指令条 ----
 * 面板上每一行是一条可单独配置的指令：待发送文本、备注、编码格式、末尾追加的
 * 换行、以及"参与自动循环发送"的勾选。顺序即数组顺序（0 号在最上面），拖动重排
 * 之后界面把整表推回来，所以这张表本身就是显示顺序。
 *
 * 与单条发送共用同一个周期字段（period_ms）：两个页签说的都是"每隔多久发一次"，
 * 分开存只会让用户在两个页签之间看到两个不一样的数字。所以**周期只在这一张表里
 * 落盘**（state.json 的 send.multi.period_ms），单条面板那份只是内存镜像。
 *
 * 这张表属于**本机状态**（state.json）：多开时各摆各的指令条，不互相顶掉。
 * 另一个实例改了它，这边不会跟着变（启动时才读一次），这正是想要的。
 *
 * 循环/定时的**开关**同样不存（见上面那段说明），勾选是条目自身的属性，存。 */
#define CIM_CONFIG_SEND_ITEM_MAX 32
#define CIM_CONFIG_SEND_ITEM_TEXT_CAP 1024
#define CIM_CONFIG_SEND_ITEM_NOTE_CAP 64

typedef struct {
    char text[CIM_CONFIG_SEND_ITEM_TEXT_CAP];
    char note[CIM_CONFIG_SEND_ITEM_NOTE_CAP];
    int enc;                 /* 0=ASCII 1=HEX 2=ESC */
    int cr;                  /* 0=CRLF 1=LF 2=CR 3=无（与 uartview 的 UV_CR_* 同序） */
    bool on;                 /* 勾选：自动循环发送时发这一条 */
} cim_send_item;

typedef struct {
    int period_ms;           /* 与单条发送共用，见上 */
    int count;               /* 0..CIM_CONFIG_SEND_ITEM_MAX */
    cim_send_item items[CIM_CONFIG_SEND_ITEM_MAX];
} cim_send_multi;

/* 当前那一份（进程内有效，别改它）。没配置过时是空表。 */
const cim_send_multi *cim_config_send_multi(void);
/* 覆盖保存（越界字段会被归一化，多余条目被丢弃）。没变返回 false。 */
bool cim_config_set_send_multi(const cim_send_multi *m);
/* 只改周期。两个页签共用一个数（见 cim_send_multi.period_ms），所以单独给一个
 * 入口：设置栏里的周期是逐帧读的，不该顺带把整张指令表（含正在编辑的文本）
 * 每帧写一遍。越界按默认值处理，没变返回 false。 */
bool cim_config_set_send_period(int period_ms);

/* ---- 串口参数收藏 ----
 * 主页"打开串口"左边的星标把当前的一组参数存成一张卡片，卡片排在卡片下面。
 * 表本身就是显示顺序：0 号在最前。打开串口成功后，刚载入的那一组会被提到最前
 * （cim_config_favorite_promote），于是常用的配置自然浮上来——和"最近打开的
 * 串口"是同一套 MRU 直觉。
 *
 * 字段存的是**界面的下标**而不是枚举：stop_bits 与 uartview 的 k_stop_bits 同序
 * （0=1 位、1=1.5 位、2=2 位），parity 与 k_parities 同序（无/奇/偶/标记/空格）。
 * 这两张表的顺序是串口领域的固定习惯，不会重排；存下标比存"1.5"这种字符串省事，
 * 读的时候也只要范围校验。 */
#define CIM_CONFIG_FAVORITE_MAX 32
#define CIM_CONFIG_FAVORITE_DESC_CAP 64   /* 描述的最长字节数：一行卡片放得下 30 来个汉字 */

typedef struct {
    char desc[CIM_CONFIG_FAVORITE_DESC_CAP];
    int baud;          /* 实际速率，50..4000000 */
    int data_bits;     /* 5..8 */
    int stop_bits;     /* 0=1 位 / 1=1.5 位 / 2=2 位 */
    int parity;        /* 0 无 / 1 奇 / 2 偶 / 3 标记 / 4 空格 */
} cim_favorite;

int cim_config_favorite_count(void);
/* 越界返回 NULL（不是空结构体：调用方据此判断"这张卡没了"）。 */
const cim_favorite *cim_config_favorite_at(int index);
/* 加到 0 号位。同名（描述逐字节相同）的旧条目会被替换并一起提到最前，
 * 于是"改个参数再存一次同一个名字"就是更新，而不是堆两张同名的卡。
 * 返回 true 表示"这张卡现在就在最前"：内容与原来一致时也算成功（不写盘），
 * 只有参数不合法（速率越界、描述为空）才返回 false。表满时挤掉最后一张。 */
bool cim_config_favorite_add(const cim_favorite *f);
/* 删掉一张。越界返回 false。 */
bool cim_config_favorite_remove(int index);
/* 提到 0 号位。已经在最前、下标越界都返回 false（避免无意义地写盘）。 */
bool cim_config_favorite_promote(int index);
/* 按参数找第一张匹配的卡（速率 + 三个参数完全一致），找不到返回 -1。
 * 打开串口成功后用它把"刚载入的那张"认出来——用户中途手改过参数就认不出，
 * 也就不该把它提到最前。 */
int cim_config_favorite_find(int baud, int data_bits, int stop_bits, int parity);

/* ---- 功能区分栏比例（串口页中段的高度）----
 * 记的是**功能区占串口页总高度的千分比**：
 *
 *      split = 1000 * 功能区高度 / 串口页总高度      （int，不记小数点）
 *
 * 存千分比而不是比例本身，是因为 JSON 里的浮点数写法不统一（0.38 / 3.8e-1 /
 * 0.380），写盘时还要担心精度；整数一千档在 900 点高的页面上也有亚像素分辨率，
 * 拖动看不出台阶。0 是特例：功能区收起（隐藏），再拖回来才恢复——所以它同时
 * 表达"比例"和"在不在"。
 *
 * 为什么按**整页**而不是按上半页算：窗口大小一变，整页与上半页是两个不同的倍数，
 * 拿哪个当分母决定"缩放时功能区跟着缩多少"。取整页更符合"这块占页面的几成"，
 * 也是用户看到的那个数。
 *
 * 属于**状态**（state.json）：窗口大小、用户习惯都是"这一台、这一次"的事，
 * 多开时同步它只会让两个窗口互相拽线。 */
#define CIM_CONFIG_FN_SPLIT_MAX 1000
/* 没配置过时的默认值：38%（800 高的窗口里功能区约 290 点，够放两行输入框）。 */
#define CIM_CONFIG_FN_SPLIT_DEF 380

/* 当前值，0 表示收起。没配置过时返回 CIM_CONFIG_FN_SPLIT_DEF。 */
int cim_config_fn_split(void);
/* 写一个。越界一律夹到 0..1000；值没变返回 false（不写盘）。
 * 拖动是逐帧调它的，靠"没变就不写"把磁盘动作压到"松手 / 收起"那几下。 */
bool cim_config_set_fn_split(int permille);

/* ---- 串口页 Lua 脚本页签：上次打开的是哪个文件 ----
 * 存**相对脚本根**（`%LOCALAPPDATA%\CIMTools\script`）的路径，'\' 分隔、可带
 * 子目录，所以换机器/换盘符都不会失效。存相对路径而不是绝对路径还有个好处：
 * 用户把整个 script 目录挪走、或者改了 CIMTOOLS_APP_NAME 做便携版，字段照样
 * 读得懂（读不懂的只是"这个文件现在不在"，见下）。
 *
 * 谁在用：串口页首帧扫描目录时，先按它把上次那个文件选回来；文件已经被删/
 * 改名就回落到第一个脚本。**只有扫描时读**，运行中别的实例改了它不会把正在
 * 编辑的缓冲切走。
 *
 * 写：uv_lua_open 读盘成功后调一次；同一个值不会重复写盘。
 *
 * 属于**状态**（state.json）：它就是"我上次在这儿看的是哪个脚本"，同步给别的
 * 实例只会把人家正在编辑的缓冲切走。 */
#define CIM_CONFIG_LUA_SCRIPT_CAP 192   /* 与 uartview 的 UV_LUA_REL_CAP 一致 */

/* 没记录过返回空串。 */
const char *cim_config_lua_script(void);
/* 记一条相对路径。空串或 NULL 表示清除记录；越界（>= CIM_CONFIG_LUA_SCRIPT_CAP）
 * 或没变返回 false。 */
bool cim_config_set_lua_script(const char *rel);

/* ---- 串口页「正则绘图」页签：历史正则与绘图设置 ----
 * 每条历史条目保存：正则表达式、X 轴模式（index / time）、正则标志（i/m/s）以及
 * 最多 8 个捕获组的启用状态、图例名称与单位。历史按 MRU 排列（0 号最近使用），
 * 点击「运行」成功时把当前设置写回该表并置顶；重复的表达式只更新内容不新增。
 *
 * 属于**状态**（state.json 的 uart.regex_plot）：谁最近在这台机器上画过什么图，
 * 多开时各记各的，不需要跨实例同步。 */
#define CIM_CONFIG_RP_HISTORY_MAX 16
#define CIM_CONFIG_RP_PATTERN_CAP 256
#define CIM_CONFIG_RP_GROUPS      8      /* 与 CUI_LINE_PLOT_MAX_SERIES 一致 */
#define CIM_CONFIG_RP_NAME_CAP    32
#define CIM_CONFIG_RP_UNIT_CAP    16

typedef struct {
    bool enabled;                         /* 是否绘制这条曲线 */
    char name[CIM_CONFIG_RP_NAME_CAP];    /* 图例名称（空则用「组 N」） */
    char unit[CIM_CONFIG_RP_UNIT_CAP];    /* 单位，图例里附在名字后面 */
} cim_rp_group;

typedef struct {
    char pattern[CIM_CONFIG_RP_PATTERN_CAP];
    int x_mode;                           /* 0 = index，1 = time（见 cui_line_plot_x_mode） */
    int flags;                            /* CUI_REGEX_ICASE / MULTILINE / DOTALL 的位或 */
    int group_count;                      /* groups 里有效的条数，0..CIM_CONFIG_RP_GROUPS */
    cim_rp_group groups[CIM_CONFIG_RP_GROUPS];
} cim_rp_entry;

/* 历史条目数量与按 MRU 顺序读取（0 = 最近使用）。越界返回 NULL。 */
int cim_config_rp_history_count(void);
const cim_rp_entry *cim_config_rp_history_at(int index);
/* 新增或更新一条并置顶（同 pattern 的旧条目会被替换并提到最前）。pattern 为空
 * 或过长返回 false。 */
bool cim_config_rp_history_upsert(const cim_rp_entry *entry);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_APPCONFIG_H */
