/* ============================================================================
 *  uartview.c —— 串口调试器页面
 * ----------------------------------------------------------------------------
 *  页面结构：上（接收）/ 中（功能）/ 下（状态栏）三段，上中之间可拖。
 *
 *      ┌──────────────────────────────────────────────────────────────┐
 *      │ 主页 │ COM3 │ COM5 │   ← 每打开一路串口就多一个标签（接收日志） │
 *      │ ┌──────────────────────────────────────────────────────────┐ │
 *      │ │ ⏻  串口连接  或  这一路的 cui_logview 正文                │ │
 *      │ └──────────────────────────────────────────────────────────┘ │
 *      ─────────────────────────────────────────────────────────────── ← 拖这里（1 点细线，覆盖在两段的分界线上，不占高度）
 *      │ 单条发送 │ 多条发送                    [－]  ← 工具区，可继续挂组件│
 *      │ ┌──────────────────────────────────────────────────────────┐ │
 *      │ │ 待发送文本（等宽多行输入框）                              │ │
 *      │ └──────────────────────────────────────────────────────────┘ │
 *      │ ☐Hex编码 ☐Esc转义 追加[CRLF▾] ┃ ☐定时发送 [1000]ms       │
 *      │ Tx:0 B（撑开、居中）   ┃ ☐RTS ☐DTR ┃ [➤ 发送]            │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │ 串口:COM3 ▾ 已打开 波特率:115200 ▾ 设置:8,1,无 ▾ │☑时间│      │
 *      │ ◉ASCII ○HEX │ ⌫ │ 字节 12.4 KB  803 行                      │
 *      │               ← 串口标签页时的状态栏：左边是这一路的配置，       │
 *      │                 分隔线右边是这一路日志的状态；HEX/ASCII 与      │
 *      │                 ⌫（清理）两侧各一条分隔线                        │
 *      └──────────────────────────────────────────────────────────────┘
 *
 *  停在**主页**标签上时没有中段：
 *
 *      ┌──────────────────────────────────────────────────────────────┐
 *      │ 主页 │ COM3 │        ← 只有上（设备卡片 + 收藏）和下（状态栏）│
 *      │ ┌──────────────────────────────────────────────────────────┐ │
 *      │ │ 设备 / 参数 / [☆][打开串口]                               │ │
 *      │ └──────────────────────────────────────────────────────────┘ │
 *      │ 收藏 3                                        点击卡片载入参数│
 *      │ ┌───────┐┌───────┐┌───────┐  ← 吃满剩下的高度，多了自己滚    │
 *      │ │描述 × ││描述 × ││描述 × │     （星标把当前参数存成一张卡）  │
 *      │ │115200 ││9600   ││19200  │                                  │
 *      │ └───────┘└───────┘└───────┘                                  │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │ 首页状态栏                                                    │
 *      └──────────────────────────────────────────────────────────────┘
 *
 *  三段的分工
 *  ----------
 *   · 上：文档标签页（cui_doc_tabs）。一个串口一个标签，标签下面是它的接收
 *     日志；标签上的 x 关掉这个串口。主页也是其中的一页（选设备与参数、打开
 *     串口），永远关不掉——它是"再打开一路串口"的入口，关掉了就没有地方可去。
 *     与日志页用同一套标签条：点击切换、拖动重排、Ctrl+Tab / Ctrl+W 快捷键，
 *     外观和行为都一致。
 *   · 中：功能面板（`cui_tabs`：单条发送 / 多条发送）。**只属于一路具体的
 *     串口**：每个串口页面各有一套（页签、上下比例都存在 uv_port 里），互相
 *     独立；停在主页时它根本不存在——不画、不占高度、不留分隔条。首页没有
 *     "发送给谁"这个对象，画一块灰掉的发送区只会让人以为哪一步没做。
 *   · 下：状态栏。不参与拖拽——它的高度由内容决定，拖它没有意义。
 *  上中之间按**功能区占整页的千分比**分配（`uv_port::fn_permille`，
 *  `split = 1000 * 功能区 / 串口页总高度`，整数、随配置落盘），拖动由覆盖层做的
 *  分隔条处理（与侧栏拖宽度同一套做法：1 点细线、9 点抓取带、悬停点亮加粗、
 *  光标变上下箭头）。细线是**覆盖**在分界线上的，一点布局高度都不占，加粗也不会
 *  把两段挤开。
 *  往下压到最小高度后**还继续拖**，整块功能面板会收起来（`uv_port::fn_fold`，
 *  配置里记 0），上段吃满；分隔条留在底边、画得粗一点亮一点，当把手用——往上拖
 *  够下段的最小高度（120 点）才从最小高度重新长出来，再往上就与指针 1:1 跟随。
 *  页签条右端的 `[－]` 是同一个动作的按钮版。
 *
 *  规则
 *  ----
 *   · 打开一个串口就新建一个标签页，里面是它的接收日志（cui_logview）；
 *     标签上的 x 关掉这个串口。主页永远在，也永远关不掉——它是"再打开
 *     一路串口"的入口，关掉了就没有地方可去。
 *   · 状态栏描述的是**当前选中的标签页**：那一路串口的设备、波特率、数据位、
 *     停止位、校验位，就地可改（改完立刻写回 DCB，不用关掉重开）；
 *     中间那个开关只是临时松开/接回句柄，标签页和日志都留着；
 *     分隔线右边是这一路日志视图自己的状态（字节、行数、索引进度、丢弃）。
 *     消息（"已打开""已发送"）都带着所属串口，只在说的那一页上显示。
 *   · 接收数据既可以按文本看，也可以按十六进制看，行首还能带上到达时间——
 *     两种格式的做法都取自 NoteSerial 的 notelog.c（TIME_FORMAT 与 16 字节一行
 *     的 XX … | 字符 布局）。格式是每一路串口自己的，切换只影响之后收到的数据。
 *   · 每路串口一套后台读取线程 + 环形缓冲 + 日志视图：一个串口没有数据、
 *     或波特率很低，都不会拖住别的串口，也不会拖住主循环。
 *   · 收藏（主页）：星标把**当前这一组**参数（波特率 + 数据位 / 停止位 / 校验位）
 *     连同用户写的一句描述存进 appconfig（uart.favorites），做成卡片排在设备
 *     卡片下面。点卡片把参数载回去；接着打开串口**成功**之后，这一张被提到最前
 *     （MRU，和"最近打开的串口"同一套直觉）。卡片区吃满窗口剩下的高度，放不下
 *     就在自己的滚动区里滚；x 删掉一张。表本身是唯一真相，界面只读。
 *   · 日志正文的右键菜单与日志查看器一致（复制、查找、滚动到顶部/底部）：
 *     正文是自绘画布，命中判定用上一帧矩形自己做，菜单在标签页正文之外统一画。
 * ==========================================================================*/

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "cui_logview.h"
#include "cui_path_select.h"
#include "cui_status_ext.h"
#include "logview.h"
#include "uartview.h"
#include "appconfig.h"   /* 自定义波特率、最近串口、查找历史都存在配置里 */
#include "lua_ext.h"     /* 脚本虚拟机：每路串口一个，位于 lua/ext */
#include "win_devnotify.h"   /* 系统串口插拔通知：注册/注销/从消息里取设备 ID */
#include "win_listports.h"
#include "win_serial.h"
#include "rawlog.h"      /* 原始字节落盘：数据面不依赖界面 */

#include <math.h>      /* floorf：分割线对齐像素 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>   /* ShellExecuteW：右键菜单里打开原始日志 / 日志目录 */

#ifndef UV_MIN
#  define UV_MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef UV_MAX
#  define UV_MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

/* 同时可以打开几路串口（也是标签页数上限：主页 + 每路一个标签）。 */
#define UV_MAX_PORTS          8
/* 每一路的环形缓冲：日志正文另外落在临时文件里，这里只放“还没交给视图”的数据。 */
#define UV_RX_CAP             (1u * 1024u * 1024u)
#define UV_PENDING_MAX        (1u * 1024u * 1024u)
#define UV_DRAW_RX_LIMIT      (512u * 1024u)
#define UV_RX_CHUNK           65536u
#define UV_LOG_FLUSH_MS       80u
#define UV_LOG_RETRY_MS       20u
#define UV_LOG_FLUSH_BYTES    (128u * 1024u)
/* 收包线程在 EV_RXCHAR 上等"下一批数据"，**无限等**：数据到达是驱动唤醒，与任何
 * 超时都无关；清理/关闭用 wake_evt 直接把它叫醒，所以这里不需要兜底超时，开着
 * 串口静置时收包线程一个唤醒都不产生，CPU 归零。
 * 不要改回 Sleep 轮询，也不要只靠 CancelIoEx 叫醒（那有"取消赶在等待挂起之前"的
 * 竞态，赶上了就要睡满一个超时，表现是点了清理没反应）。 */
#define UV_READ_WAIT_MS       0u
#define UV_PORT_NAME_CAP      64
#define UV_PORT_DESC_CAP      192
#define UV_TITLE_CAP          96
/* 设备实例 ID 的长度（"\\?\USB#VID_..&PID_..#6&..#0000#{guid}"）：
 * 拔掉的那一刻把它记下来，重插后 COM 号可能会变，只能靠它认人。 */
#define UV_DEVICE_ID_CAP      256
#define UV_LOG_PATH_CAP       1024
/* 输出日志（事件流水）的容量：行记录条数与文本池字节数。事件一次操作一两行，
 * 2048 条够一次会话从头翻到尾；文本池 128 KB 对"一行几十字"绰绰有余，
 * 满了组件自己丢最旧的行（环形），不会截断正在写的这一行。 */
#define UV_EVT_LINES          2048
#define UV_EVT_TEXT           (128 * 1024)
#define UV_PORT_CHOICE_CAP    64
#define UV_SEND_CAP           2048

/* 发送内容末尾追加的换行方式。顺序即下拉里的选项顺序，也是 uv_port::cr_index
 * 的取值；UV_CR_NONE 之外都要补字节（"无"就一个也不补）。 */
#define UV_CR_CRLF            0
#define UV_CR_LF              1
#define UV_CR_CR              2
#define UV_CR_NONE            3
#define UV_CR_COUNT           4
/* 多条发送里每条指令自己的编码格式（单条发送用两个互斥勾选框，条目里换成下拉：
 * 一行要放的东西太多，两个勾选框加两个词太占地方）。顺序即下拉顺序。 */
#define UV_ENC_ASCII          0
#define UV_ENC_HEX            1
#define UV_ENC_ESC            2
#define UV_ENC_COUNT          3
/* 多条发送的指令条数上限（与配置里的表一致） */
#define UV_MULTI_ITEM_MAX     CIM_CONFIG_SEND_ITEM_MAX
/* 定时发送的周期（毫秒）。10 是 Windows 定时器分辨率的下限，再小只会空转 */
#define UV_PERIOD_MIN         10
#define UV_PERIOD_MAX         600000
#define UV_PERIOD_DEFAULT     "1000"
/* 发送按钮：高度跟这一行其余的小控件对齐（24：紧凑下拉和压过的周期框都是这个
 * 高度）。UV_SEND_BUSY_MS 是"转一圈"的最短可见时长——写串口只要几毫秒，不兜
 * 底的话用户什么都看不到，还会以为没点上又点一次。 */
#define UV_SEND_BTN_H         24.0f
/* 选项行里小控件的统一高度：周期输入框、追加下拉、发送按钮都是 24 点，一行里
 * 三种控件顶边底边齐平，不会因为各按各的 size（SM 是 30）而高低差几点。 */
#define UV_ROW_CTRL_H         24.0f
/* 勾选框的图标与文字之间的距离：默认 10 在"比正文还轻"的一行里显得空，收到 3。
 * 两条发送设置栏里的勾选框都用它——同一个面板的两行，间距不该一行松一行紧。 */
#define UV_CHECK_GAP          3.0f
#define UV_SEND_BUSY_MS       260u

/* 接收数据的两套显示格式（顺序即状态栏那一格的选项顺序） */
#define UV_FMT_HEX            0
#define UV_FMT_ASCII          1
/* 十六进制一行放几个字节，以及这一行最多多长：16*3 + 1 空格 + 16*2(·占两字节) + 换行 */
#define UV_HEX_BLOCK          16
#define UV_HEX_ROW_CAP        (UV_HEX_BLOCK * 3 + 1 + UV_HEX_BLOCK * 2 + 1)
/* 两次接收之间超过这个间隔，十六进制视图就认为“这是新的一轮”，先空一行 */
#define UV_RX_GAP_MS          200u

/* 上段那条标签条的 id：主页 + 每路一个标签，顺序由 uv_page::tab_order 决定
 * （拖动重排只改这份顺序，标签本身的选中项交给控件自己维护）。 */
#define UV_TABS_ID            "uartview/tabs"
/* 三段布局（上接收 / 中功能 / 下状态）里的上下分栏：
 *   UV_STACK_ID   上半页那个竖向容器的 id：它上一帧的高度就是上下两段能用高度的
 *                 总和（见 uartview_page_draw）
 *   UV_SEP_ID     分隔条覆盖层的 id
 * 比例存在 uv_port::fn_permille 里（功能区占整页高度的千分比，随配置落盘；
 * 每路串口各记一份，首页没有中段也就不需要比例）。 */
#define UV_STACK_ID           "uartview/stack"
/* 两段的 id 只为调试/量尺寸（cui_get_rect）：它们不是可交互节点，不登记命中，
 * 也不参与样式状态，去掉也不会影响布局。 */
#define UV_TOP_ID             "uartview/top"
#define UV_MID_ID             "uartview/mid"
#define UV_SEP_ID             "uartview/split"
/* 状态栏那个外层列（只为量高度）：串口页总高度 = 上半页 + 状态栏，算千分比
 * 时要用到这个分母，见 uv_split_from_px。 */
#define UV_STATUS_ID          "uartview/statusbar"
/* 分隔条本身是**覆盖层**：布局里一点高度都不占（上下两段直接相接），抓取带是压
 * 在分界线上、上下各伸 UV_SEP_BAND/2 点的一条透明带。平时带子里只画 1 点细线，
 * 悬停加粗到 2 点——粗细只是绘制变化，两段的高度一动不动。 */
#define UV_SEP_BAND           9.0f
/* 拖到再小也不许小于。上段 180 还够看几行日志。
 *
 * 下段按"内容真的装得下"来定，而不是拍一个整数：页签行 30 + 内容区上下内边距 6 +
 * 两个间距 6 + 选项行 30 + 输入框一行（约 45，见 cui_input_opts::min_height = -1）
 * ≈ 117；「输出日志」那页要的是页签行 + 日志组件的工具条 + 列表的 80 点下限 ≈ 152，
 * 比发送页还高，所以下限取 156——两个页签都还装得下工具条和一行内容。
 *
 * 这个数只是"拖到这里刚好不裁"的经验值，不是硬保证：字体、缩放变了它就会漂。
 * 真正保证状态栏不被顶出去的是 uartview_page_draw 里的像素定高 + clip。 */
#define UV_MIN_TOP            180.0f
#define UV_MIN_BOTTOM         156.0f
/* 折叠：下段已经压到 UV_MIN_BOTTOM 还继续往下拖这么多点，就把整块功能面板收掉
 * （0 高，上段吃满）。反过来在折叠态下往上拖，线要回到"下段正好是最大高度"那一点
 * 才展开——也就是真的超过最小高度，之后与指针 1:1 跟随。两个阈值都作用在
 * "线该在的位置"上，而那个位置由按下时记的抓取偏移算出来，所以来回拖多少次都不会
 * 攒偏移：越界只是被夹在下限上，手一回界内立刻接着跟。 */
#define UV_FOLD_SLACK         28.0f
/* 主页：设备与参数、打开串口。它是这个页面的落脚点，任何时候都不可关闭
 * （标签的 no_close 就是"没有 x"），一个标签都没有的页面没有意义。 */
#define UV_HOME_NAME          "home"
#define UV_HOME_TITLE         "主页###" UV_HOME_NAME
/* 日志正文右键菜单的浮层 id。菜单在标签页正文之外统一画（见 uv_context_menu），
 * 所以这个 id 不随标签变化，一个页面只有一份。 */
#define UV_CTX_ID             "uartview/context"
/* 收藏描述输入气泡。弹出位置就是星标按钮（打开时它会成为浮层的锚点）。 */
#define UV_FAV_DLG_ID         "uart.setup.favdlg"
#define UV_FAV_TEXT_ID        "uart.setup.favtext"
/* 主页那一列（卡片 + 收藏）的 id：为了拿上一帧的高度切分"卡片区 / 收藏区"。 */
#define UV_SETUP_PAGE_ID      "uart.setup.page"

typedef enum uv_param {
    UV_PARAM_BAUD = 0,
    UV_PARAM_DATA_BITS,
    UV_PARAM_STOP_BITS,
    UV_PARAM_PARITY
} uv_param;

/* ------------------------------------------------------------------------ */
/* 数据结构                                                                 */
/* ------------------------------------------------------------------------ */

/* 波特率。速率是唯一权威值：候选表是全局有序的，下标每帧现算，用户自定义
 * 的值确认后按大小插进表里，下次展开就是列表中的一项，而不是停在"自定义"。*/
typedef struct uv_baud {
    int rate;        /* 实际速率：打开串口、实时调整与格式化都读它 */
    char text[16];   /* 下拉的自定义值缓冲（控件回车时写入） */
} uv_baud;

/* ── Lua 脚本页的状态 ────────────────────────────────────────────────────
 * 功能面板第 4 个页签：顶上是一个路径栏式的文件选择器，下面是代码编辑器。
 *
 *     %LOCALAPPDATA%\CIMTools\script\**\*.lua
 *
 * 为什么不挂在某一路串口上：脚本目录是整机一份，切到 COM5 看到的还是同一批
 * 文件。当前打开的是哪个、缓冲里是什么、有没有没写盘的改动，都只有一份，
 * 所以状态挂在页上（uv_page），而不是 uv_port。
 *
 * 目录是多级的：脚本可以放在子目录里（协议/厂商、按设备分），选择器展开成树。
 * 一个节点数组同时承担两件事——`nodes[]` 是扫盘结果（名字与相对路径，读写文件
 * 都按相对路径拼），`tree[]` 是给 cui_tree_table 的父子/兄弟链。两者下标一一
 * 对应，所以"选中项"就是一个下标，不用在树与列表之间来回换号。
 *
 * 扫描时的两条取舍：
 *   · 目录里**没有 .lua** 的整个子树会被撤掉，选择器里不会出现空目录；
 *   · 链接 / 挂载点（REPARSE_POINT）不钻，深度上限 UV_LUA_DEPTH_MAX，坏链与
 *     自引用不会把扫描卡死。
 *
 * 缓冲是定长 64 KB 的静态数组：cui_code_editor 的约定就是"文本归调用方，
 * 一个以 NUL 结尾的缓冲 + 容量"，超了它自己会拒绝编辑（r.refused），不会
 * 越界。64 KB 足够放几千行脚本，真要更大再调这个宏。 */
#define UV_LUA_NODES_MAX   256
#define UV_LUA_NAME_CAP    96
#define UV_LUA_REL_CAP     192      /* 相对脚本根的路径，'\' 分隔（子目录不止一层） */
#define UV_LUA_DEPTH_MAX   6        /* 再深就不是"脚本目录"了，也防自引用 */
#define UV_LUA_DIR_MAX     64       /* 一个目录下最多列这么多项 */
#define UV_LUA_SRC_CAP     (64 * 1024)
#define UV_LUA_ICON_PX     16       /* 顶栏那排图标按钮的图标边长（codicon 的设计尺寸） */

typedef struct uv_lua_node {
    char name[UV_LUA_NAME_CAP];   /* 显示名：文件名或目录名（UTF-8） */
    char rel[UV_LUA_REL_CAP];     /* 相对脚本根的路径，读、写、编辑器 id 都用它 */
    char size[16];                /* 列表里"大小"那列，已经格式化好 */
    char when[20];                /* "修改时间"，本地时间 */
    char kind[16];                /* "类型" */
    bool folder;
} uv_lua_node;

typedef struct uv_lua_state {
    bool scanned;                              /* 目录扫过了（扫描只在首帧与点刷新时做） */
    int count;                                 /* 节点数（含目录，前序：父在子前） */
    int root;                                  /* 第一个顶层节点，空目录为 -1 */
    uv_lua_node nodes[UV_LUA_NODES_MAX];
    cui_tree_node tree[UV_LUA_NODES_MAX];      /* 父子/兄弟链 + CUI_TREE_* 标志 */
    cui_path_select_item items[UV_LUA_NODES_MAX];   /* 选择器要的名字/图标/是不是目录 */
    int sel;                                   /* 当前打开的**文件**节点下标，-1 = 没选 */
    bool loaded;                               /* src 里确实是这个文件的内容 */
    bool dirty;                                /* 有改动还没写盘（只有保存按钮 / Ctrl+S 清掉） */
    char note[192];                            /* 页内提示：保存成功/失败、截断警告 */
    ULONGLONG note_until;
    char info[160];                            /* 顶栏中间的状态行：行列/行数/字节/存没存 */
    char src[UV_LUA_SRC_CAP];                  /* 编辑缓冲，UTF-8，NUL 结尾 */
} uv_lua_state;

/* 一路串口。缓冲区与临界区跟着槽位走（关掉再开不重新申请 1 MB），
 * 其余字段每次打开时重置。 */
struct uv_page;   /* 收包线程要回指所属页面，先声明 */

typedef struct uv_port {
    bool used;
    int slot;

    char name[UV_PORT_NAME_CAP];     /* "COM3" */
    char description[UV_PORT_DESC_CAP];
    char title[UV_TITLE_CAP];        /* "COM3###uart_p0"：标题会变，身份不变 */

    /* 打开着的时候设备被拔掉：句柄与线程已经收掉（留着只会读到错误），
     * 等同一台设备重新插入就自动接回来。wait_id 是拔掉那一刻的设备实例 ID：
     * 重插后 COM 号可能换，只有它能把"还是那台设备"认出来。 */
    bool wait_insert;
    char wait_id[UV_DEVICE_ID_CAP];

    uv_baud baud, applied_baud;      /* applied_* 是上一次真正写进 DCB 的值 */
    int data_bits_index, stop_bits_index, parity_index;
    int applied_data_bits, applied_stop_bits, applied_parity;

    win_serial_handle serial;
    HANDLE reader;
    volatile LONG stop_reader;
    /* 收包线程"叫醒"事件：线程平时阻塞在"等数据"（EV_RXCHAR）上，清理/关闭时
     * 界面 SetEvent 一次就能把它叫回来，一个超时都不用等。自动复位事件，所以
     * 叫醒只生效一次；没人等的时候置上也不会丢，下次等待立刻返回。 */
    HANDLE wake_evt;

    /* 原始接收流：读线程收到字节后**直接**写这个文件，不经过 UI、不经过日志视图。
     * 硬性要求是串口数据一个字节都不能丢，所以落盘路径上不能有任何"界面画不画"
     * "视图队列满没满"的条件。文件保留到用户自己清理，关串口不删。 */
    rawlog raw;
    /* 状态栏的"清理"：清空界面日志，并换一份新的原始日志文件从 0 接收。
     * rawlog 的线程约定是"open/write 同一个线程"，所以换文件只能由收包线程做。
     * 界面置 raw_reset，收包线程换完置 raw_reset_ack；界面见到 ack 才清视图，
     * 两边共用同一条分界线——既不会漏掉旧数据，也不会把旧字节搬进空日志。 */
    volatile LONG raw_reset;         /* 1 = 收包线程请换新文件 */
    volatile LONG raw_reset_ack;     /* 1 = 换好了 */
    bool clear_pending;              /* UI 线程：清理请求还没落地 */

    CRITICAL_SECTION rx_lock;
    bool rx_lock_ready;
    unsigned char *rx;
    size_t rx_cap, rx_head, rx_tail, rx_used;
    unsigned long long rx_total, rx_dropped, log_dropped;
    unsigned char *pending;
    size_t pending_len, pending_cap;
    ULONGLONG next_log_flush;

    cui_logview_view *view;
    cui_logview_rules *rules;
    char log_path[UV_LOG_PATH_CAP];
    wchar_t log_path_w[1024];

    /* 输出日志（事件流水）：内存里的环形控制台（cui_log_buffer），事件由 uv_evt()
     * 同步追加，页签里用 cui_log_view 画。没有文件、没有后台线程、没有第二个写者：
     * 事件量本来就小（一次操作一行），落在内存里最直接，切页签也不丢。
     * 行记录与文本池在槽位第一次被用到时分配，之后一直复用（uv_slot_alloc 只清空）。 */
    cui_log_buffer evt_log;
    cui_log_line *evt_lines;         /* UV_EVT_LINES 条行记录 */
    char *evt_text;                  /* UV_EVT_TEXT 字节的文本池 */
    unsigned long long evt_find_sig; /* 上次记录的查找条件签名（0 = 还没记录过） */
    bool evt_find_open;              /* 上次查找栏是否展开 */
    ULONGLONG evt_find_check;        /* 下次轮询查找状态的时间（节流用） */

    /* 接收数据的显示格式。默认 ASCII + 行首时间戳，和 NoteSerial 的默认一致 */
    int fmt_index;                   /* UV_FMT_HEX / UV_FMT_ASCII */
    bool show_time;                  /* 每行开头补 [时:分:秒.毫秒] */
    bool line_start;                 /* 下一个字节落在一行开头，该补时间戳了 */
    unsigned char hex_block[UV_HEX_BLOCK];   /* 还没凑满一行的字节 */
    int hex_len;
    bool hex_fresh;                  /* 下一块数据前先空一行（新一轮接收的起点） */
    ULONGLONG last_rx_tick;          /* 上一块数据的到达时刻，用来判断“新一轮” */

    char send[UV_SEND_CAP];
    /* 发送选项。全是这一路自己的：换个标签页、临时关掉再打开，选项都还在。
     *   hex_send    把输入当十六进制字节解释（"AA BB" / "AABB" / "0xAA"）
     *   esc_send    C 风格转义（"\r\n"、"\x41"）；与 hex_send 互斥，置灰的是它
     *   cr_index    末尾追加哪种换行，见 UV_CR_*
     *   timed_send  单条发送的定时开关；period 是两者共用的周期（毫秒文本）
     *   tx_total    这一路累计写进串口的字节数（"Tx:" 那一格）
     *   rts / dtr   输出电平，点一下立刻写 EscapeCommFunction
     *   next_send_tick / next_multi_tick  定时器下一次到期时刻，0 表示没在跑 */
    bool hex_send, esc_send;
    int cr_index;
    bool timed_send;
    char period[16];
    unsigned long long tx_total;
    bool rts, dtr;
    ULONGLONG next_send_tick;
    /* 多条发送：一行的样子由条目自己带（文本、备注、编码、追加、勾选），
     * 表本身就是显示顺序——拖动重排之后整表推回配置，下次启动照着铺。
     * multi_order 是这一帧给 cui_reorder 的显示顺序，正常是恒等置换；松手那一帧
     * 由它把条目真正搬一遍，搬完立刻恢复恒等（见 uv_multi_apply_order）。 */
    cim_send_item multi_items[UV_MULTI_ITEM_MAX];
    int multi_order[UV_MULTI_ITEM_MAX];
    int multi_count;
    bool multi_cycle;                /* 多条发送按周期轮流发 */
    int multi_next;                  /* 轮到第几条（0 起） */
    ULONGLONG next_multi_tick;
    /* 指令文本是"回车或失焦才落盘"的：输入框边打边改缓冲，但只有提交/离开才写
     * 配置。multi_edit 记着"焦点在哪一条的输入框上"（-1 = 不在任何一条上），
     * multi_dirty 表示缓冲里还有没落盘的改动：焦点一离开那一条就把整表写一次。 */
    int multi_edit;
    bool multi_dirty;
    /* 这一路最近一次发送的反馈（"已发送 7 B（CRLF）"、"发送失败（错误 5）"…），
     * 显示在 Tx 后面、几秒后退场。发送是这一路的动作，反馈就贴着它的读数，
     * 不该跑到窗口底部那条公共状态栏上去——那里说的是"设备怎么了"，不是"我刚发了什么"。 */
    char io_note[64];
    ULONGLONG io_note_until;

    /* 三段布局：**功能区**（中段，单条/多条发送）占串口页总高度的千分比，
     * 1000 * 功能区 / 整页，0 = 收起（隐藏）。它跟着**这一路串口**走：每路都记着
     * 自己拖过的比例，切标签不会把别人的布局带过来（首页根本没有中段，见
     * uartview_page_draw）。初值来自配置，退出后下次启动接着用。
     *
     * 存千分比而不是"上段占可用高度的比例"，是因为要落盘：整数写法唯一，
     * 且正好就是配置里的那个数（见 cim_config_set_fn_split）。0 既是"收起"
     * 也是有效值，展开时用一个默认高度兜底，见 CIM_CONFIG_FN_SPLIT_DEF。 */
    int fn_permille;
    int fn_tab;                      /* 功能面板的页签：0 单条发送 / 1 多条发送 / 2 输出日志 */
    /* 功能面板是否收起（0 高）。收起后上段吃满，页签与整块发送区都不建；但分隔条
     * 还在原地，光标放上去仍是上下箭头、往上拖就从最小高度重新长出来。
     * fn_permille 不被清除：再展开时先回到最小高度，接着拖才按新的比例来——从底部
     * 一路弹回原比例会很跳。收起本身也要落盘（split = 0），下次启动就是收着的。 */
    bool fn_fold;

    /* 发送按钮的"转一圈"窗口：串口写是同步的、几毫秒就完，直接拿它当忙碌
     * 时长转不满两帧，用户看不到任何反馈。所以点下之后按钮自己占住一个最短
     * 可见时长，到点才回到空闲；这期间它的点击是无效的（见 uv_draw_single_send）。 */
    bool send_busy;
    ULONGLONG send_busy_until;

    unsigned char drain[UV_RX_CHUNK];

    /* 这一路自己的 Lua 虚拟机（lua/ext）。NULL = 没在跑脚本。每路一份：
     * 脚本里的 sys 主题、协程、serial/rx 订阅都是这一路的，另一路 COM5 不会
     * 收到 COM3 的字节，也不共享任务表。 */
    lua_ext_vm *lua_vm;

    struct uv_page *owner;           /* 所属页面：收包线程借它叫醒界面 */
    ULONGLONG last_wake;             /* 上次叫醒的时刻，用来节流 */
} uv_port;

struct uv_page {
    bool light;

    /* 收包线程叫醒界面用（可以为 NULL）：界面静止时帧循环在无限等待，
     * 没人叫醒它就不会有帧，泵也不会跑，环形缓冲迟早溢出。 */
    void (*wake)(void *user);
    void *wake_user;

    win_serial_port_list *ports;
    /* 设备通知句柄（win_serial_register_device_notify）。插拔事件按设备实例 ID
     * 增量更新列表，所以不再定时重枚举；见 uartview_page_watch_devices。 */
    HDEVNOTIFY dev_notify;
    cui_app *dev_app;                /* watch 时登记的应用：销毁时用来摘回调与句柄 */
    /* 休眠唤醒后通知可能补不齐（睡着时的插拔不会重放）：只置这一位，下一帧
     * 整表重查一次。它不是轮询——平时永远为 false。 */
    bool ports_stale;

    /* 主页上待打开的那一组参数 */
    int setup_port;
    uv_baud setup_baud;
    int setup_data_bits, setup_stop_bits, setup_parity;

    /* 收藏对话框的草稿与焦点：只在星标按下的那一帧把焦点送进输入框，
     * 之后每帧都 autofocus 会把用户主动点出去的位置抢回来。 */
    char fav_desc[CIM_CONFIG_FAVORITE_DESC_CAP];
    bool fav_focus;
    /* 上一次点卡片载入的那一组参数。打开串口成功时拿它去认"是哪张卡"：
     * 参数没被手改过才认得出，于是才把那张提到最前。 */
    bool fav_loaded;
    cim_favorite fav_loaded_cfg;
    int fav_delete;                  /* 本帧被点了 x 的卡片，-1 = 没有 */
    /* 多条发送的"删除这一条？"确认框。它在页这一层画（模态浮层，不该被功能区
     * 那个裁剪盒切掉），所以状态也放在页上：哪一路的哪一条、开没开。 */
    bool multi_del_open;
    int multi_del_slot;
    int multi_del_at;

    /* Lua 脚本页（功能面板第 4 个页签）。整机一份，不跟着串口走。 */
    uv_lua_state lua;

    uv_port slots[UV_MAX_PORTS];
    int active_slot;                 /* 选中的那个标签页：-1 表示停在主页 */

    /* 标签条的顺序：主页与每路串口都在这张表里（-1 是主页，其余是槽位号）。
     * 它只记身份，槽位被关掉时由 uv_tab_sync 摘掉；新开的串口追加在末尾。 */
    int tab_order[UV_MAX_PORTS + 1];
    int tab_count;

    /* 分隔条上一帧是否被指着（决定它亮不亮）。只有一条分隔条、且同一时刻
     * 只有一路串口的面板在画，所以它是页面级的瞬间状态，不像 fn_permille / fn_tab
     * 那样要跟着串口走。 */
    bool sep_hot;
    /* 一次拖拽里"手抓住的是线上哪一点"：按下时记 pointer - boundary，之后每帧
     * 拿 pointer 减它就是线该在的位置。用这个偏移量而不是"起点 + 位移"，是因为
     * 线会在折叠时整条跳到最底下——绝对位置对不上，位移法又会把每次越界拖拽的
     * 超出量攒成固定偏移，来回几次之后线就离手越来越远。偏移法下，越界只是把线
     * 按在下限上，手回到界内立刻接着跟。 */
    bool sep_drag;
    float sep_grab;

    /* 日志正文的右键菜单（照搬 src/logview 的做法）：
     *   ctx_hit_slot  本帧右键落在哪一路正文上，-1 = 没有；每帧开头重置
     *   ctx_view      菜单当前绑定的视图：面板关掉、或换了一路日志时收起来 */
    int ctx_hit_slot;
    cui_logview_view *ctx_view;

    char message[256];
    int msg_slot;                    /* 这条消息属于哪一路串口：-1 表示与具体串口无关 */
    /* 消息的显示期限：到点就不在状态栏里占了。发送成功、编码报错这类事都是
     * "刚才那一下"的反馈，留着不走会让状态栏永远停在一句旧话上。 */
    ULONGLONG msg_until;
    char stat[11][256];
    /* 下拉里显示的是 "COM3:设备描述"：描述有时很长，缓冲按名字 + 描述的最大长度定 */
    char choice_text[UV_PORT_CHOICE_CAP][UV_PORT_NAME_CAP + UV_PORT_DESC_CAP + 4];
    const char *choices[UV_PORT_CHOICE_CAP];
    int choice_index;
    /* 状态栏那一格与主页卡片同格式（"COM3:设备描述"），切换时按冒号取端口号。
     * 单独一份缓冲：两处下拉不在同一帧出现，但分开放省得互相覆盖。 */
    char bar_text[UV_PORT_CHOICE_CAP][UV_PORT_NAME_CAP + UV_PORT_DESC_CAP + 4];
    const char *bar_choices[UV_PORT_CHOICE_CAP];
    int bar_index;
};

static const char *const k_bauds[] = {
    "1200", "2400", "4800", "9600", "19200", "38400",
    "57600", "115200", "230400", "460800", "921600"
};
#define UV_BAUD_COUNT  ((int)(sizeof k_bauds / sizeof k_bauds[0]))
/* 候选表最多存这么多档：11 个常用值 + 十几档自定义，够用了 */
#define UV_BAUD_POOL_MAX 24
/* 校验失败时的说明：格式（整数字符）与范围各说清楚一句 */
#define UV_BAUD_ERROR  "波特率应为 50 – 4000000 之间的整数。"
static const char *const k_data_bits[] = { "5", "6", "7", "8" };
static const char *const k_stop_bits[] = { "1", "1.5", "2" };
static const char *const k_parities[] = { "无", "奇", "偶", "标记", "空格" };
/* 接收显示的两种格式。顺序与 UV_FMT_HEX / UV_FMT_ASCII 一致 */
static const char *const k_formats[] = { "HEX", "ASCII" };
/* 发送内容末尾的换行。顺序与 UV_CR_* 一致 */
static const char *const k_cr_items[] = { "CRLF", "LF", "CR", "无" };

static const win_serial_byte_size k_data_bit_values[] = {
    WIN_SERIAL_FIVE_BITS, WIN_SERIAL_SIX_BITS, WIN_SERIAL_SEVEN_BITS, WIN_SERIAL_EIGHT_BITS
};
static const win_serial_stop_bits k_stop_bit_values[] = {
    WIN_SERIAL_ONE_STOP_BIT, WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS, WIN_SERIAL_TWO_STOP_BITS
};
static const win_serial_parity k_parity_values[] = {
    WIN_SERIAL_NO_PARITY, WIN_SERIAL_ODD_PARITY, WIN_SERIAL_EVEN_PARITY,
    WIN_SERIAL_MARK_PARITY, WIN_SERIAL_SPACE_PARITY
};

/* ------------------------------------------------------------------------ */
/* 参数取值                                                                 */
/* ------------------------------------------------------------------------ */

/* 波特率候选表：常用值起步，用户自定义的值按数值大小插进来，主页卡片与状态栏
 * 两处下拉共用同一张表 —— 在哪边输入过一个速率，另一边也能直接选到。
 *
 * 表里存整数而不是字符串：插入时只需挪动 int，字符串每帧按需格式化到
 * uv_baud_label 里，既不用维护一堆固定长度的文本格，也不会出现指针失效。 */
static int uv_baud_rates[UV_BAUD_POOL_MAX];
static char uv_baud_label[UV_BAUD_POOL_MAX][12];
static const char *uv_baud_items[UV_BAUD_POOL_MAX];
static int uv_baud_n;
static bool uv_baud_pool_ready;

static bool uv_baud_is_builtin(int rate) {
    for (int i = 0; i < UV_BAUD_COUNT; i++)
        if (atoi(k_bauds[i]) == rate) return true;
    return false;
}

/* 前向声明：建表时要插入配置里的自定义速率，而插入函数定义在后面。 */
static int uv_baud_intern(int rate);

static void uv_baud_pool_init(void) {
    if (uv_baud_pool_ready) return;
    /* 先立旗标再填表：uv_baud_intern 也会调本函数，靠它避免递归。 */
    uv_baud_pool_ready = true;
    for (int i = 0; i < UV_BAUD_COUNT && uv_baud_n < UV_BAUD_POOL_MAX; i++)
        uv_baud_rates[uv_baud_n++] = atoi(k_bauds[i]);
    /* 上次用过并成功生效的自定义速率：照样按大小插进表里，下次展开就能直接选 */
    int saved = cim_config_baud_count();
    for (int i = 0; i < saved; i++) {
        int rate = cim_config_baud_at(i);
        if (rate >= 50 && rate <= 4000000) uv_baud_intern(rate);
    }
}

/* 速率在表里的位置；不在表里返回 -1 */
static int uv_baud_find(int rate) {
    uv_baud_pool_init();
    for (int i = 0; i < uv_baud_n; i++) if (uv_baud_rates[i] == rate) return i;
    return -1;
}

/* 按数值大小插入，返回它插入后的下标；已在表里就返回原位。 */
static int uv_baud_intern(int rate) {
    uv_baud_pool_init();
    int pos = 0;
    while (pos < uv_baud_n && uv_baud_rates[pos] < rate) pos++;
    if (pos < uv_baud_n && uv_baud_rates[pos] == rate) return pos;
    if (uv_baud_n >= UV_BAUD_POOL_MAX) {
        /* 表满：挤掉数值最大的那一格——用户刚输入的通常比它更常用 */
        uv_baud_n--;
        if (pos > uv_baud_n) pos = uv_baud_n;
    }
    memmove(uv_baud_rates + pos + 1, uv_baud_rates + pos,
            sizeof uv_baud_rates[0] * (size_t)(uv_baud_n - pos));
    uv_baud_rates[pos] = rate;
    uv_baud_n++;
    return pos;
}

/* 把整数表铺成下拉要的字符串数组，返回项数。每帧调一次，开销可以忽略。 */
static int uv_baud_items_build(const char **items) {
    uv_baud_pool_init();
    for (int i = 0; i < uv_baud_n; i++) {
        snprintf(uv_baud_label[i], sizeof uv_baud_label[i], "%d", uv_baud_rates[i]);
        items[i] = uv_baud_label[i];
    }
    return uv_baud_n;
}

/* 越界或未设值一律退回 115200，与旧的「下标不合法就用默认值」保持一致。 */
static int uv_baud_rate(const uv_baud *b) {
    return b->rate > 0 ? b->rate : 115200;
}

/* 下拉的自定义输入校验：只收纯数字，范围按常见串口驱动能给到的上限与下限。
 * 返回 false 时控件会轻提示（文案见 UV_BAUD_ERROR）并回退到编辑前的值。 */
static bool uv_baud_check(const char *text, void *user) {
    (void)user;
    if (!text || !*text) return false;
    long long v = 0;
    for (const char *c = text; *c; c++) {
        if (*c < '0' || *c > '9') return false;
        v = v * 10 + (*c - '0');
        if (v > 100000000LL) return false;
    }
    return v >= 50 && v <= 4000000;
}

static win_serial_byte_size uv_data_bits_value(int index) {
    int n = (int)(sizeof k_data_bit_values / sizeof k_data_bit_values[0]);
    if (index < 0 || index >= n) index = 3;
    return k_data_bit_values[index];
}

static win_serial_stop_bits uv_stop_bits_value(int index) {
    int n = (int)(sizeof k_stop_bit_values / sizeof k_stop_bit_values[0]);
    if (index < 0 || index >= n) index = 0;
    return k_stop_bit_values[index];
}

static win_serial_parity uv_parity_value(int index) {
    int n = (int)(sizeof k_parity_values / sizeof k_parity_values[0]);
    if (index < 0 || index >= n) index = 0;
    return k_parity_values[index];
}

static char uv_parity_code(win_serial_parity parity) {
    switch (parity) {
        case WIN_SERIAL_ODD_PARITY:   return 'O';
        case WIN_SERIAL_EVEN_PARITY:  return 'E';
        case WIN_SERIAL_MARK_PARITY:  return 'M';
        case WIN_SERIAL_SPACE_PARITY: return 'S';
        case WIN_SERIAL_NO_PARITY:
        default:                      return 'N';
    }
}

/* "115200 8N1"：状态栏和日志里用的是同一串 */
static void uv_format_line(const uv_baud *b, int data_bits_index, int stop_bits_index,
                           int parity_index, char *out, size_t cap) {
    int db = data_bits_index;
    int sb = stop_bits_index;
    if (db < 0 || db >= (int)(sizeof k_data_bits / sizeof k_data_bits[0])) db = 3;
    if (sb < 0 || sb >= (int)(sizeof k_stop_bits / sizeof k_stop_bits[0])) sb = 0;
    snprintf(out, cap, "%d %s%c%s", uv_baud_rate(b), k_data_bits[db],
             uv_parity_code(uv_parity_value(parity_index)), k_stop_bits[sb]);
}

/* 状态栏第一格的那句话。slot 记下它说的是哪一路串口：切到别的面板时
 * 这条消息就不该再显示，否则会看着像面板配错了设备。
 * msg_until 给出它的寿命：这类消息是"刚才那一下"的反馈，几秒后自己退场，
 * 状态栏不会永远停在上一句旧话上。 */
#define UV_MSG_MS 4000u
/* 发送反馈在 Tx 后面显示多久。比状态栏那句短一点：它是"刚发了一条"的确认，
 * 连着发时会被下一条盖掉，不需要留满 4 秒。 */
#define UV_NOTE_MS 3600u
static void uv_msg_at(uv_page *p, int slot, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
    p->msg_slot = slot;
    p->msg_until = GetTickCount64() + UV_MSG_MS;
}

static void uv_msg(uv_page *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
    p->msg_slot = -1;
    p->msg_until = GetTickCount64() + UV_MSG_MS;
}

/* 这一路的发送反馈（成功、失败、内容为空、编码报错…）。显示在功能面板的 Tx
 * 后面，几秒后退场——见 uv_port::io_note。
 *
 * 为什么不上状态栏：状态栏说的是"设备/窗口怎么了"（打开、断开、切换参数），
 * 全窗口共用一条；发送是**这一路**的动作，一个窗口能同时开好几路，混进公共
 * 那条之后，切个页签就分不清是谁发的了。 */
static void uv_note(uv_port *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->io_note, sizeof a->io_note, fmt, ap);
    va_end(ap);
    a->io_note_until = GetTickCount64() + UV_NOTE_MS;
}

/* 这条反馈还在不在保质期内。到期由 tick 清空并预约一次重绘（见 uartview_page_tick），
 * 所以绘制这一侧只读、不改状态。 */
static bool uv_note_shown(const uv_port *a) {
    return a->io_note[0] && GetTickCount64() < a->io_note_until;
}

static void uv_fmt_bytes(unsigned long long v, char *out, size_t cap) {
    if (v < 1024ull) snprintf(out, cap, "%llu B", v);
    else if (v < 1024ull * 1024ull) snprintf(out, cap, "%.1f KB", (double)v / 1024.0);
    else snprintf(out, cap, "%.1f MB", (double)v / (1024.0 * 1024.0));
}

static void uv_fmt_count(unsigned long long v, char *out, size_t cap) {
    if (v < 1000ull) snprintf(out, cap, "%llu", v);
    else if (v < 1000000ull) snprintf(out, cap, "%.1f K", (double)v / 1000.0);
    else snprintf(out, cap, "%.1f M", (double)v / 1000000.0);
}

/* 两个字节数用**同一个单位**写出来（"1.2/45.6 MB"）。单位按较大的那个定：
 * 状态栏这一格的用途就是对比"落盘了多少 / 日志有多长"，左右不同单位就没法看。 */
static void uv_fmt_bytes_pair(unsigned long long a, unsigned long long b, char *out, size_t cap) {
    static const char *const units[] = { "B", "KB", "MB", "GB", "TB" };
    unsigned long long big = a > b ? a : b;
    int u = 0;
    while (big >= 1024ull && u < (int)(sizeof units / sizeof units[0]) - 1) { big /= 1024ull; u++; }
    if (u == 0) {
        snprintf(out, cap, "%llu/%llu B", a, b);   /* 小到几百字节时小数点没有意义 */
    } else {
        double scale = (double)(1ull << (10 * u));
        snprintf(out, cap, "%.1f/%.1f %s", (double)a / scale, (double)b / scale, units[u]);
    }
}

/* 在资源管理器中定位一个文件：打开它所在目录并选中它。
 * 文件已经不在了（还没收到字节就被清掉、被移走）就退化成只打开目录——
 * 点了没反应是最糟的反馈，尤其在这种"数据到底存哪了"的场景里。 */
static void uv_reveal_path(const wchar_t *path) {
    if (!path || !path[0]) return;
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        wchar_t args[1200];
        args[0] = 0;
        args[sizeof args / sizeof args[0] - 1] = 0;
        if (_snwprintf(args, sizeof args / sizeof args[0], L"/select,\"%ls\"", path) > 0) {
            ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
            return;
        }
    }
    wchar_t dir[1024];
    size_t n = 0;
    while (path[n] && n + 1 < sizeof dir / sizeof dir[0]) { dir[n] = path[n]; n++; }
    dir[n] = 0;
    while (n && dir[n - 1] != L'\\') n--;
    if (n) dir[n - 1] = 0;
    ShellExecuteW(NULL, L"open", n ? dir : path, NULL, NULL, SW_SHOWNORMAL);
}

static int uv_open_count(const uv_page *p) {
    int n = 0;
    for (int i = 0; i < UV_MAX_PORTS; i++) if (p->slots[i].used) n++;
    return n;
}

static uv_port *uv_active_port(uv_page *p) {
    if (p->active_slot < 0 || p->active_slot >= UV_MAX_PORTS) return NULL;
    uv_port *a = &p->slots[p->active_slot];
    return a->used ? a : NULL;
}

static int uv_find_slot(const uv_page *p, const char *name) {
    for (int i = 0; i < UV_MAX_PORTS; i++)
        if (p->slots[i].used && !strcmp(p->slots[i].name, name)) return i;
    return -1;
}

static int uv_find_port_name(const uv_page *p, const char *name) {
    if (!p->ports || !name || !name[0]) return -1;
    for (size_t i = 0; i < p->ports->length; i++)
        if (p->ports->items[i] && p->ports->items[i]->port_name &&
            !strcmp(p->ports->items[i]->port_name, name))
            return (int)i;
    return -1;
}

/* ------------------------------------------------------------------------ */
/* 槽位与日志视图                                                            */
/* ------------------------------------------------------------------------ */

/* 进入 / 退出"等设备插回来"的状态（定义在下面，槽位分配要先用到）。 */
static void uv_wait_begin(uv_port *a, const char *device_id);
static void uv_wait_cancel(uv_port *a);

/* 单条发送面板的"上次的样子"从配置里铺回来：输入框内容、Hex/Esc、追加的换行、
 * 周期。定时/循环的**开关**不恢复（见 appconfig.h 的说明：一启动就自动发数据
 * 不是用户想要的），RTS/DTR 的两个勾先按配置摆着，串口一打开就会被线路的真实
 * 电平覆盖（uv_port_open_serial）。 */
static void uv_send_restore(uv_port *a) {
    const cim_send_state *s = cim_config_send_single();
    if (!s) return;
    snprintf(a->send, sizeof a->send, "%s", s->text);
    a->hex_send = s->hex;
    a->esc_send = s->esc;
    a->cr_index = s->cr_index;
    if (s->period_ms >= UV_PERIOD_MIN && s->period_ms <= UV_PERIOD_MAX)
        snprintf(a->period, sizeof a->period, "%d", s->period_ms);
    a->rts = s->rts;
    a->dtr = s->dtr;
}

/* 多条发送的指令条从配置里铺回来。一条都没有时给一条空行：空列表加上一个
 * "追加条目"按钮，第一眼看不出这块是干什么的，也点不准。 */
static void uv_multi_restore(uv_port *a) {
    const cim_send_multi *m = cim_config_send_multi();
    a->multi_count = 0;
    if (m) {
        int n = m->count;
        if (n < 0) n = 0;
        if (n > UV_MULTI_ITEM_MAX) n = UV_MULTI_ITEM_MAX;
        memcpy(a->multi_items, m->items, sizeof(cim_send_item) * (size_t)n);
        a->multi_count = n;
        if (m->period_ms >= UV_PERIOD_MIN && m->period_ms <= UV_PERIOD_MAX)
            snprintf(a->period, sizeof a->period, "%d", m->period_ms);
    }
    if (a->multi_count == 0) {
        memset(&a->multi_items[0], 0, sizeof a->multi_items[0]);
        a->multi_items[0].enc = UV_ENC_ASCII;
        a->multi_items[0].cr = UV_CR_CRLF;
        a->multi_items[0].on = true;
        a->multi_count = 1;
    }
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;
}

/* 找一个空槽位并把要复用的缓冲接上。缓冲和临界区在页面存续期间一直留着，
 * 所以反复开关串口不会反复申请/初始化。 */
static void uv_evt_init(uv_port *a);   /* 输出日志的缓冲，定义见下 */
static uv_port *uv_slot_alloc(uv_page *p) {
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (a->used) continue;
        if (!a->rx_lock_ready) {
            InitializeCriticalSection(&a->rx_lock);
            a->rx_lock_ready = true;
        }
        if (!a->rx) {
            a->rx = (unsigned char *)malloc(UV_RX_CAP);
            if (!a->rx) return NULL;
            a->rx_cap = UV_RX_CAP;
        }
        a->slot = i;
        a->used = true;
        a->owner = p;
        a->name[0] = a->description[0] = a->title[0] = 0;
        uv_wait_cancel(a);              /* 槽位会被复用：别把上一路的等待状态带过来 */
        a->baud = p->setup_baud;
        a->data_bits_index = p->setup_data_bits;
        a->stop_bits_index = p->setup_stop_bits;
        a->parity_index = p->setup_parity;
        a->applied_baud = a->baud;
        a->applied_data_bits = a->data_bits_index;
        a->applied_stop_bits = a->stop_bits_index;
        a->applied_parity = a->parity_index;
        a->serial = NULL;
        a->reader = NULL;
        a->stop_reader = 0;
        if (!a->wake_evt) a->wake_evt = CreateEventW(NULL, FALSE, FALSE, NULL);
        InterlockedExchange(&a->raw_reset, 0);
        InterlockedExchange(&a->raw_reset_ack, 0);
        a->clear_pending = false;
        rawlog_close(&a->raw, false);   /* 槽位上次用过的文件先收干净（buf 保留复用） */
        a->raw.len = 0;
        a->raw.bytes = 0;
        a->raw.failed = 0;
        a->raw.error = 0;
        a->raw.path[0] = 0;
        a->raw.path_w[0] = 0;
        a->rx_head = a->rx_tail = a->rx_used = 0;
        a->rx_total = a->rx_dropped = a->log_dropped = 0;
        a->pending_len = 0;
        a->next_log_flush = 0;
        a->view = NULL;
        a->rules = NULL;
        a->log_path[0] = 0;
        a->log_path_w[0] = 0;
        /* 输出日志：缓冲铺好并清空——同一槽位不该继承上一台设备的事件 */
        uv_evt_init(a);
        a->evt_find_sig = 0;
        a->evt_find_open = false;
        a->evt_find_check = 0;
        a->fmt_index = UV_FMT_ASCII;   /* 默认文本显示 */
        a->show_time = true;           /* 默认带行首时间戳 */
        a->line_start = true;
        a->hex_len = 0;
        a->hex_fresh = true;
        a->last_rx_tick = 0;
        a->send[0] = 0;
        /* 发送选项的初值：文本模式、末尾补 CRLF（改动前的行为）、不定时、
         * 周期 1 秒、两个电平都低（与 win_serial_open 写进 DCB 的 DISABLE 一致，
         * 界面上的勾选状态就等于线路的真实状态）。 */
        a->hex_send = false;
        a->esc_send = false;
        a->cr_index = UV_CR_CRLF;
        a->timed_send = false;
        snprintf(a->period, sizeof a->period, "%s", UV_PERIOD_DEFAULT);
        a->tx_total = 0;
        a->rts = a->dtr = false;
        a->next_send_tick = 0;
        a->multi_count = 0;
        a->multi_cycle = false;
        a->multi_next = 0;
        a->next_multi_tick = 0;
        a->multi_edit = -1;
        a->multi_dirty = false;
        for (int k = 0; k < UV_MULTI_ITEM_MAX; k++) a->multi_order[k] = k;
        memset(a->multi_items, 0, sizeof a->multi_items);
        /* 布局与页签的初值：功能区高度沿用上次退出时的那一份（配置里是千分比，
         * 0 表示当时是收起的，那新开的这一路也先收着），面板停在「单条发送」。
         * 收起时 fn_permille 仍要留一个默认值：往回拖到底展开的那一刻计算要用它
         * 兜底，否则会从 0 高度开始算，钳位得不出一个像样的高度。 */
        a->fn_permille = cim_config_fn_split();
        a->fn_fold = a->fn_permille <= 0;
        if (a->fn_permille <= 0) a->fn_permille = CIM_CONFIG_FN_SPLIT_DEF;
        a->fn_tab = 0;
        a->send_busy = false;
        a->send_busy_until = 0;
        uv_send_restore(a);
        uv_multi_restore(a);
        return a;
    }
    return NULL;
}

static void uv_port_title(uv_port *a) {
    snprintf(a->title, sizeof a->title, "%s###uart_p%d", a->name[0] ? a->name : "串口", a->slot);
}

/* 已经按 snprintf 写好的文本，末尾要是被截在半个 UTF-8 序列上，就把那半个字去掉。
 * 设备描述是 UTF-8，直接按字节截会在轻提示里留一个乱码方块。 */
static void uv_utf8_clip(char *s) {
    size_t n = strlen(s);
    if (!n) return;
    size_t i = n;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0u) == 0x80u) i--;
    if (!i) return;
    unsigned char lead = (unsigned char)s[i - 1];
    size_t need = lead >= 0xF0u ? 4 : lead >= 0xE0u ? 3 : lead >= 0xC0u ? 2 : 1;
    if (n - (i - 1) < need) s[i - 1] = 0;
}

/* 一处设备在界面上的统一说法："COM3:USB-Enhanced-SERIAL-A CH342"。
 * 给不够宽的地方（轻提示标题）留了裁剪：截断后去掉半个字，再接省略号。 */
static void uv_port_label(const char *name, const char *desc, char *out, size_t cap) {
    if (!out || !cap) return;
    if (desc && desc[0]) snprintf(out, cap, "%s:%s", name ? name : "", desc);
    else                 snprintf(out, cap, "%s", name ? name : "");
    if (strlen(out) + 1 >= cap) {
        uv_utf8_clip(out);
        size_t n = strlen(out);
        if (n + 4 <= cap) memcpy(out + n, "…", 4);   /* "…" 是三个字节 + NUL */
    }
}

/* ------------------------------------------------------------------------ */
/* 输出日志（事件流水）                                                       */
/* ------------------------------------------------------------------------ */

/* 事件的级别与类别。级别说"这事成了没有"，类别说"它属于哪一块"。
 * 级别交给组件（它按级别上色、按级别过滤，warn/error 还有一层淡底），
 * 类别写进正文开头——组件不认类别，硬塞进级别只会把过滤搞乱。 */
typedef enum { UV_LVL_INFO, UV_LVL_WARN, UV_LVL_ERROR } uv_evt_level;
typedef enum { UV_CAT_PORT, UV_CAT_CFG, UV_CAT_SEND, UV_CAT_FIND, UV_CAT_APP } uv_evt_cat;

static const char *const k_evt_cats[] = { "PORT", "CFG", "SEND", "FIND", "APP" };

/* 时间戳用"当天已过的秒数"：cui_log_view 的 timestamps 会把秒数按
 * HH:MM:SS.mmm 格式化（内部对 86400 取模），给它本地时间的秒数就正好。 */
static double uv_evt_clock(void) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return (double)t.wHour * 3600.0 + (double)t.wMinute * 60.0 + (double)t.wSecond +
           (double)t.wMilliseconds / 1000.0;
}

/* 记一条事件。a 可能为 NULL（页面刚建、槽位还没分配），调用点不必到处判空。
 * 内存控制台的追加不分配、不失败，写不进去只可能是"槽位还没铺缓冲"，
 * 那时静默跳过——事件是排查用的旁路，不该反过来挡住串口本身的动作。 */
static void uv_evt(uv_port *a, uv_evt_level level, uv_evt_cat cat, const char *fmt, ...) {
    if (!a || !a->evt_text || !fmt) return;
    if ((unsigned)level > (unsigned)UV_LVL_ERROR) level = UV_LVL_INFO;
    if ((unsigned)cat > (unsigned)UV_CAT_APP) cat = UV_CAT_APP;

    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    /* 一条事件一行：消息里带进来的换行（设备描述、系统错误文本）压成空格，
     * 否则"一行一件事"的节奏就断了，搜索也跟着失真。 */
    for (char *s = msg; *s; s++)
        if (*s == '\r' || *s == '\n' || *s == '\t') *s = ' ';

    a->evt_log.now = uv_evt_clock();
    cui_log_append(&a->evt_log,
                   level == UV_LVL_ERROR ? CUI_LOG_ERROR
                                         : level == UV_LVL_WARN ? CUI_LOG_WARN : CUI_LOG_INFO,
                   "%-4s  %s", k_evt_cats[cat], msg);
}

/* 把要发送/要查找的文本压成"一行里能读"的样子：控制字符转义、超长截断。
 * 事件日志要能看出"发了什么"，但不能让一条 1 KB 的指令把整页撑满；CR/LF 不转义
 * 更糟——它们会被 uv_evt 压成空格，"AT\r\n"和"AT"就看不出区别了。 */
static void uv_evt_text(const char *text, char *out, size_t cap) {
    if (!out || !cap) return;
    size_t k = 0;
    const unsigned char *s = (const unsigned char *)(text ? text : "");
    for (; *s && k + 8 < cap; s++) {
        unsigned char c = *s;
        if (c == '\r')      { memcpy(out + k, "\\r", 2); k += 2; }
        else if (c == '\n') { memcpy(out + k, "\\n", 2); k += 2; }
        else if (c == '\t') { memcpy(out + k, "\\t", 2); k += 2; }
        else if (c < 0x20)  { k += (size_t)snprintf(out + k, cap - k, "\\x%02X", (unsigned)c); }
        else                { out[k++] = (char)c; }
    }
    out[k] = 0;
    if (*s) {                        /* 截断了：去掉半个字再接省略号 */
        uv_utf8_clip(out);
        size_t n = strlen(out);
        if (n + 4 <= cap) memcpy(out + n, "…", 4);
    }
}

/* 编码/追加换行在事件里怎么说。用领域里写惯的写法（ASCII / HEX / ESC、
 * CRLF / LF / CR / 无），与面板上的下拉一字不差，用户对照着看不用翻译。 */
static const char *uv_evt_enc_name(int enc) {
    return enc == UV_ENC_HEX ? "HEX" : enc == UV_ENC_ESC ? "ESC" : "ASCII";
}

static const char *uv_evt_cr_name(int cr) {
    static const char *const names[] = { "CRLF", "LF", "CR", "无" };
    return (cr >= 0 && cr < UV_CR_COUNT) ? names[cr] : "CRLF";
}

/* 进入 / 退出"等设备插回来"的状态。 */
static void uv_wait_begin(uv_port *a, const char *device_id) {
    a->wait_insert = true;
    snprintf(a->wait_id, sizeof a->wait_id, "%s", device_id ? device_id : "");
}

static void uv_wait_cancel(uv_port *a) {
    a->wait_insert = false;
    a->wait_id[0] = 0;
}

static void uv_port_theme(uv_port *a, bool light) {
    cui_logview_theme t;
    if (light) cui_logview_theme_light(&t);
    else       cui_logview_theme_default(&t);
    if (a->view) cui_logview_view_set_theme(a->view, &t);
}

/* 铺好这一路的输出日志缓冲。槽位第一次被用到时分配行记录与文本池，之后
 * 一直复用（uv_slot_alloc 只清空，不释放）——反复开关串口不该反复 malloc。
 * 分配失败就退化成"没有输出日志"：事件是排查用的旁路，不挡串口本身。 */
static void uv_evt_init(uv_port *a) {
    if (!a) return;
    if (!a->evt_lines) a->evt_lines = (cui_log_line *)malloc(sizeof(cui_log_line) * UV_EVT_LINES);
    if (!a->evt_text) a->evt_text = (char *)malloc(UV_EVT_TEXT);
    if (!a->evt_lines || !a->evt_text) return;
    cui_log_init(&a->evt_log, a->evt_lines, UV_EVT_LINES, a->evt_text, UV_EVT_TEXT);
    a->evt_log.now = uv_evt_clock();
}

/* 释放（页面销毁时）。 */
static void uv_evt_free(uv_port *a) {
    if (!a) return;
    free(a->evt_lines);
    free(a->evt_text);
    a->evt_lines = NULL;
    a->evt_text = NULL;
    memset(&a->evt_log, 0, sizeof a->evt_log);
}

/* 查找条件变了就记一行。查找完全发生在日志视图内部，宿主拿不到"按了回车"这种
 * 事件，只能轮询它的条件快照：条件文本 + 三个匹配开关算一个签名，变了就是
 * 用户动过查找。**不记命中数**——扫描是异步的，这一刻的计数过一会儿就不对了，
 * 写进日志只会误导；命中数在视图自己的状态栏里实时更新，那里才是看它的地方。 */
static void uv_evt_track_find(uv_port *a) {
    if (!a->view) return;
    cui_logview_find_state st;
    memset(&st, 0, sizeof st);
    bool any = cui_logview_view_find_state_capture(a->view, &st);

    if (st.open != a->evt_find_open) {
        a->evt_find_open = st.open;
        uv_evt(a, UV_LVL_INFO, UV_CAT_FIND, st.open ? "打开查找栏" : "关闭查找栏");
    }
    if (!any || st.cond_count <= 0) { a->evt_find_sig = 0; return; }

    /* FNV-1a：只用来判断"和上次是不是同一组条件"，不需要抗碰撞。 */
    unsigned long long sig = 1469598103934665603ull;
    for (int i = 0; i < st.cond_count; i++) {
        const cui_logview_find_cond *c = &st.conds[i];
        for (const unsigned char *s = (const unsigned char *)c->text; *s; s++) {
            sig ^= *s;
            sig *= 1099511628211ull;
        }
        sig ^= (unsigned long long)(c->case_sensitive | (c->whole_word << 1) | (c->regex << 2));
        sig *= 1099511628211ull;
    }
    if (sig == a->evt_find_sig) return;
    a->evt_find_sig = sig;

    char all[512];
    size_t k = 0;
    all[0] = 0;
    for (int i = 0; i < st.cond_count; i++) {
        const cui_logview_find_cond *c = &st.conds[i];
        int n = snprintf(all + k, sizeof all - k, "%s「%s」%s%s%s", i ? " + " : "", c->text,
                         c->regex ? " 正则" : "", c->case_sensitive ? " 区分大小写" : "",
                         c->whole_word ? " 全词" : "");
        if (n < 0) break;
        k += (size_t)n;
        if (k >= sizeof all) { k = sizeof all - 1; all[k] = 0; break; }
    }
    if (k) uv_evt(a, UV_LVL_INFO, UV_CAT_FIND, "查找 %s", all);
}

/* 每一路日志一个临时文件（logview 的正文落在文件里），关掉串口时删掉。 */
static bool uv_view_create(cui_ctx *ui, uv_port *a) {
    wchar_t dir[1024];
    DWORD n = GetTempPathW((DWORD)(sizeof dir / sizeof dir[0]), dir);
    if (!n || n >= sizeof dir / sizeof dir[0] || !GetTempFileNameW(dir, L"uv", 0, a->log_path_w))
        return false;
    if (!WideCharToMultiByte(CP_UTF8, 0, a->log_path_w, -1, a->log_path, sizeof a->log_path, NULL, NULL))
        return false;

    cui_logview_view_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.path = a->log_path;
    desc.create = false;
    desc.writable = true;
    /* 这份临时日志只有本进程的收包线程在写：关掉每 200 ms 的"外部追加"探测。
     * 不关的话，开着串口、一个字节都没收到，宿主也会每 200 ms 排一次文件探测、
     * 并在探测在飞期间以 20 ms 的节奏醒来重绘（实测静置 0.47% 单核）。 */
    desc.no_probe = true;
    desc.font_size = 14;
    if (cui_logview_view_create(ui, &desc, &a->view) != CUI_LOGVIEW_OK || !a->view) return false;
    cui_logview_view_set_sgr(a->view, true);
    /* 查找历史与日志查看器共用一份：在这一路里搜过的词，标签页那边也能捡回来 */
    cui_logview_view_set_history(a->view, cim_config_history());

    char err[256] = {0};
    if (logview_shared_rules_create(&a->rules, err, sizeof err) == CUI_LOGVIEW_OK) {
        if (cui_logview_rules_attach(a->rules, ui, a->view) != CUI_LOGVIEW_OK) {
            cui_logview_rules_destroy(a->rules);
            a->rules = NULL;
        }
    } else {
        a->rules = NULL;
    }
    return true;
}

/* 待提交缓冲：视图的任务槽满时留到下一帧，不丢数据。 */
static bool uv_grow_pending(uv_port *a, size_t need) {
    if (need <= a->pending_cap) return true;
    size_t cap = a->pending_cap ? a->pending_cap : UV_RX_CHUNK;
    while (cap < need && cap < UV_PENDING_MAX) cap *= 2;
    if (cap > UV_PENDING_MAX) cap = UV_PENDING_MAX;
    if (cap < need) return false;
    unsigned char *next = (unsigned char *)realloc(a->pending, cap);
    if (!next) return false;
    a->pending = next;
    a->pending_cap = cap;
    return true;
}

static void uv_queue_log(uv_port *a, const void *data, size_t length) {
    if (!a || !data || !length) return;
    if (!uv_grow_pending(a, a->pending_len + length)) {
        a->log_dropped += length;
        return;
    }
    memcpy(a->pending + a->pending_len, data, length);
    a->pending_len += length;
}

static void uv_flush_log(uv_port *a) {
    if (!a || !a->view || !a->pending_len) return;
    cui_logview_status st = cui_logview_view_append(a->view, a->pending, a->pending_len);
    if (st == CUI_LOGVIEW_OK || st == CUI_LOGVIEW_PENDING) {
        a->pending_len = 0;
        a->next_log_flush = GetTickCount64() + UV_LOG_FLUSH_MS;
    } else if (st == CUI_LOGVIEW_WOULD_BLOCK) {
        a->next_log_flush = GetTickCount64() + UV_LOG_RETRY_MS;
    } else {
        a->log_dropped += a->pending_len;
        a->pending_len = 0;
        a->next_log_flush = GetTickCount64() + UV_LOG_FLUSH_MS;
    }
}

/* ------------------------------------------------------------------------ */
/* 接收数据的显示格式（参照 NoteSerial 的 notelog.c）                          */
/* ------------------------------------------------------------------------ */

/* 行首时间戳的格式，与 notelog.c 的 TIME_FORMAT 一字不差：时分秒 + 三位毫秒，
 * 定宽所以一列时间戳的左缘是对齐的。 */
static int uv_stamp(char *out, size_t cap) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(out, cap, "[%02d:%02d:%02d.%03d] ",
                     t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    return n > 0 ? n : 0;
}

static size_t uv_hex_byte(char *out, unsigned value) {
    static const char digits[] = "0123456789ABCDEF";
    out[0] = digits[(value >> 4) & 0xF];
    out[1] = digits[value & 0xF];
    out[2] = ' ';
    return 3;
}

/* 一行十六进制："41 42 43 «补齐到 16 个» ··· «空格» ABC····" + 换行。
 * 右边那半是同一批字节的可打印形式，见 notelog.c 的 lexBlock2Hex：
 * 0x20～0x7E 原样，其余用 U+00B7（"·"，两个字节）占位。 */
static size_t uv_hex_row(const unsigned char *block, int len, char *out) {
    /* U+00B7 的 UTF-8 编码，放在变量里再赋给 char：字面量直接转 char 会截断告警 */
    static const unsigned char dot[2] = { 0xC2, 0xB7 };
    size_t o = 0;
    int i;
    for (i = 0; i < len; i++) o += uv_hex_byte(out + o, block[i]);
    for (; i < UV_HEX_BLOCK; i++) {
        out[o++] = ' ';
        out[o++] = ' ';
        out[o++] = ' ';
    }
    out[o++] = ' ';
    for (i = 0; i < len; i++) {
        unsigned ch = block[i];
        if (ch >= 0x20 && ch < 0x7F) {
            out[o++] = (char)ch;
        } else {
            out[o++] = (char)dot[0];
            out[o++] = (char)dot[1];
        }
    }
    out[o++] = '\n';
    return o;
}

/* 把攒着的半行先落下来：换格式、或者中间插一条系统消息之前都要做，
 * 否则那几个字节要等下一轮数据到了才出现在日志里。 */
static void uv_hex_flush(uv_port *a) {
    if (a->hex_len <= 0) return;
    char row[UV_HEX_ROW_CAP];
    size_t o = uv_hex_row(a->hex_block, a->hex_len, row);
    a->hex_len = 0;
    uv_queue_log(a, row, o);
    uv_flush_log(a);
}

/* 把收到的字节按当前格式排好再交给日志视图：
 *  · ASCII：原样；开了时间显示就在每行开头补一个时间戳（行中间被切断的
 *    数据不会补，所以一块数据被拆成几次读进来也只是一行）；
 *  · HEX：每 16 字节一行，不满一行的留到下一批；一轮接收的开头空一行，
 *    开了时间显示时那一行就是这轮数据到达的时刻。 */
static void uv_rx_format(uv_port *a, const unsigned char *data, size_t len) {
    char out[1024];
    size_t o = 0;

    if (a->fmt_index != UV_FMT_HEX) {
        if (!a->show_time) {
            uv_queue_log(a, data, len);
            return;
        }
        for (size_t i = 0; i < len; i++) {
            if (a->line_start) {
                if (o + 16 > sizeof out) { uv_queue_log(a, out, o); o = 0; }
                o += (size_t)uv_stamp(out + o, sizeof out - o);
                a->line_start = false;
            }
            if (o == sizeof out) { uv_queue_log(a, out, o); o = 0; }
            out[o++] = (char)data[i];
            if (data[i] == '\n') a->line_start = true;
        }
        if (o) uv_queue_log(a, out, o);
        return;
    }

    if (a->hex_fresh) {
        a->hex_fresh = false;
        if (a->show_time) {
            o += (size_t)snprintf(out + o, sizeof out - o, "\n");
            o += (size_t)uv_stamp(out + o, sizeof out - o);
        }
        out[o++] = '\n';
    }
    for (size_t i = 0; i < len; i++) {
        a->hex_block[a->hex_len++] = data[i];
        if (a->hex_len == UV_HEX_BLOCK) {
            if (o + UV_HEX_ROW_CAP > sizeof out) { uv_queue_log(a, out, o); o = 0; }
            o += uv_hex_row(a->hex_block, UV_HEX_BLOCK, out + o);
            a->hex_len = 0;
        }
    }
    if (o) uv_queue_log(a, out, o);
}

static void uv_log_text(uv_port *a, const char *text) {
    /* 系统消息总是整行文本：先把攒着的半行十六进制落下来，再写这一行；
     * 之后收到的数据从新的一行、新的一轮开始 */
    uv_hex_flush(a);
    uv_queue_log(a, text, strlen(text));
    uv_flush_log(a);
    a->line_start = true;
    a->hex_fresh = true;
}

static void uv_logf(uv_port *a, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    uv_log_text(a, line);
}

/* ------------------------------------------------------------------------ */
/* 串口：打开 / 关闭 / 实时改参数                                             */
/* ------------------------------------------------------------------------ */

static bool uv_raw_open(uv_port *a);

static DWORD WINAPI uv_reader_main(LPVOID user) {
    uv_port *a = (uv_port *)user;
    unsigned char chunk[4096];

    while (!InterlockedCompareExchange(&a->stop_reader, 0, 0)) {
        /* 状态栏点了"清理"：换一份新的原始日志文件。这里是文件唯一的写者，
         * 也只有在这里换才不用和 rawlog_write 抢（rawlog.h 的线程约定）。
         * 一字节都没收到的话，旧文件顺手删掉，不留 0 字节垃圾。 */
        if (InterlockedExchange(&a->raw_reset, 0)) {
            rawlog_close(&a->raw, true);
            /* 环形缓冲里还躺着的都是"旧文件"的字节：在这里丢掉，界面才不需要
             * 在换完文件后再去清一次缓冲——那样会把已经写进**新文件**的头几
             * 个字节也一起清掉，界面就比文件少一段（少则一行，高速时几十 KB）。 */
            EnterCriticalSection(&a->rx_lock);
            a->rx_head = a->rx_tail = a->rx_used = 0;
            LeaveCriticalSection(&a->rx_lock);
            uv_raw_open(a);            /* 失败时 error 里有码，状态栏会红着报"无文件" */
            InterlockedExchange(&a->raw_reset_ack, 1);
        }

        /* 阻塞等"有数据可读"：驱动在收到首字节时唤醒这个线程，没有数据就一个
         * 唤醒都不产生。**不要改成 Sleep(10) + 轮询 in_waiting**——那样开着串口
         * 一个字节不收，收包线程也每秒醒 100 次（实测静置 0.31% 单核）。
         * 唤醒后按实际排队的字节数读：读的时候不为了"凑满 4 KB"再等一个超时，
         * 否则每批数据会多背 100 ms 的延迟（COMMTIMEOUTS 的 ReadTotalTimeout）。 */
        if (!win_serial_wait_rx(a->serial, a->wake_evt, UV_READ_WAIT_MS)) {
            DWORD err = win_serial_get_last_error(a->serial);
            /* 超时 / 被取消是正常空返回，直接再来一轮。真正的硬错误（拔线、
             * 句柄失效）下等待会立刻失败，不退一步这里就成了 100% CPU 的死循环
             * ——退 10 ms，等设备监视器把这一路收掉。 */
            if (err != WAIT_TIMEOUT && err != ERROR_OPERATION_ABORTED && err != ERROR_SUCCESS)
                Sleep(10);
            continue;
        }
        DWORD available = win_serial_in_waiting(a->serial);
        if (!available) continue;
        DWORD want = UV_MIN(available, (DWORD)sizeof chunk);
        DWORD got = 0;
        if (!win_serial_read(a->serial, chunk, want, &got, 50) || !got) continue;
        /* 先落盘、再进显示环：哪怕后面环溢出、视图队列满、界面一帧都没画，
         * 这一块也已经进了文件。落盘的顺序是"读线程 -> 64 KB 缓冲 -> 文件"，
         * 全程不碰 UI 的任何锁。 */
        rawlog_write(&a->raw, chunk, got);

        EnterCriticalSection(&a->rx_lock);
        if (got >= a->rx_cap) {
            a->rx_dropped += a->rx_used;
            memcpy(a->rx, chunk + got - a->rx_cap, a->rx_cap);
            a->rx_head = 0;
            a->rx_tail = 0;
            a->rx_used = a->rx_cap;
            a->rx_total += got;
        } else {
            size_t overflow = 0;
            if (a->rx_used + got > a->rx_cap) overflow = a->rx_used + got - a->rx_cap;
            if (overflow) {
                a->rx_tail = (a->rx_tail + overflow) % a->rx_cap;
                a->rx_used -= overflow;
                a->rx_dropped += overflow;
            }
            size_t first = UV_MIN((size_t)got, a->rx_cap - a->rx_head);
            memcpy(a->rx + a->rx_head, chunk, first);
            if (first < got) memcpy(a->rx, chunk + first, got - first);
            a->rx_head = (a->rx_head + got) % a->rx_cap;
            a->rx_used += got;
            a->rx_total += got;
        }
        LeaveCriticalSection(&a->rx_lock);
        /* 收到了就敲一下界面：静止时帧循环在无限等待，没有这一下就不会有帧，
         * 泵不跑，这块缓冲迟早溢出丢数据。节流到 ≤60 次/秒，别把消息队列刷满。 */
        struct uv_page *pg = a->owner;
        if (pg && pg->wake) {
            ULONGLONG now = GetTickCount64();
            if (now - a->last_wake >= 16) { a->last_wake = now; pg->wake(pg->wake_user); }
        }
    }
    /* 线程退出前把缓冲落干净：即使 UI 之后没能正常收尾，文件也是完整的 */
    rawlog_flush(&a->raw);
    return 0;
}

/* 只停线程与句柄，保留视图和参数（状态栏里换设备时用）。 */
static void uv_port_stop_serial(uv_port *a) {
    if (!a->serial && !a->reader) { rawlog_close(&a->raw, true); return; }
    InterlockedExchange(&a->stop_reader, 1);
    if (a->wake_evt) SetEvent(a->wake_evt);   /* 线程可能正阻塞在"等数据"上 */
    if (a->serial) win_serial_cancel_read(a->serial);
    if (a->reader) {
        WaitForSingleObject(a->reader, 2000);
        CloseHandle(a->reader);
        a->reader = NULL;
    }
    if (a->serial) {
        win_serial_destroy(a->serial);
        a->serial = NULL;
    }
    /* 读线程已经退出，这里收尾是安全的。文件保留（收到过数据的话）。 */
    rawlog_close(&a->raw, true);
    /* 收尾途中退出的话，那条"换文件"的请求没人接：这里摘掉，别让它留给
     * 下一次打开的收包线程——新的打开本来就会建一份新文件。 */
    InterlockedExchange(&a->raw_reset, 0);
    InterlockedExchange(&a->raw_reset_ack, 0);
    InterlockedExchange(&a->stop_reader, 0);
}

/* 系统错误的可读文本：FormatMessage 给的是本地化句子，末尾带换行，这里去掉，
 * 好放进一句轻提示的描述里。取不到就退化成空串。
 * 走 Wide 版再转 UTF-8：A 版按系统 ANSI 代码页返回，界面是 UTF-8，
 * 中文系统上整句会变成一串问号。 */
static void uv_sys_error_text(DWORD error, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!error) return;
    wchar_t wide[320];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, error, 0, wide,
                             (DWORD)(sizeof wide / sizeof wide[0]), NULL);
    if (!n) return;
    while (n > 0 && (wide[n - 1] == L'\r' || wide[n - 1] == L'\n' || wide[n - 1] == L' ')) wide[--n] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
}

/* 打开失败：主页卡片收起来之后，状态栏那行字很容易被忽略（也可能根本不在
 * 当前标签页上），所以除了状态栏与日志，再弹一个轻提示。 */
static void uv_toast_open_failed(cui_ctx *ui, const uv_port *a, const char *line, DWORD error) {
    if (!ui) return;
    char title[96], detail[256], text[160];
    snprintf(title, sizeof title, "打开 %s 失败", a->name);
    uv_sys_error_text(error, text, sizeof text);
    if (text[0]) snprintf(detail, sizeof detail, "%s · %s（错误 %lu）", line, text, (unsigned long)error);
    else         snprintf(detail, sizeof detail, "%s · 系统错误 %lu", line, (unsigned long)error);
    cui_toast(ui, title, .description = detail, .tone = CUI_TONE_DANGER, .duration = 6);
}

/* 原始日志目录：<配置目录>\logs。和配置同生共死：安装到 Program Files 时
 * 程序目录通常不可写，LOCALAPPDATA 一定可写。 */
static bool uv_raw_open(uv_port *a) {
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) {
        a->raw.error = ERROR_PATH_NOT_FOUND;
        return false;
    }
    wchar_t dir[1024];
    if (_snwprintf(dir, sizeof dir / sizeof dir[0], L"%ls\\logs", base) < 0) {
        a->raw.error = ERROR_BUFFER_OVERFLOW;
        return false;
    }
    return rawlog_open(&a->raw, dir, a->name[0] ? a->name : "port", a->slot);
}

/* ------------------------------------------------------------------------ */
/* 清理：清空界面日志，并从 0 起换一份新的原始日志文件                         */
/* ------------------------------------------------------------------------ */

/* 状态栏点了清理图标：只挂请求，真正的换文件在收包线程里做（见 uv_reader_main）。
 * 视图要等文件换完再清——那条 ack 是两边共同的"从这一刻起算 0"的分界线。
 * 串口关着（没有写者）就不必绕这一圈，下一帧 tick 直接清视图。 */
static void uv_clear_request(uv_port *a) {
    if (a->clear_pending) return;
    a->clear_pending = true;
    if (a->reader) {
        InterlockedExchange(&a->raw_reset_ack, 0);
        InterlockedExchange(&a->raw_reset, 1);
        /* 收包线程正阻塞在"等数据"上：叫醒它。用事件而不是 CancelIoEx——取消
         * 可能赶在 WaitCommEvent 挂起之前到达，那一下就白取消了，线程要睡满
         * 一个超时才会回来看请求（见 win_serial_wait_rx 的说明）。 */
        if (a->wake_evt) SetEvent(a->wake_evt);
    }
}

/* 换一份空的日志视图：正文落在临时文件里，重建视图就是换一份空文件。
 * 调用点必须在**本帧绘制之前**（tick 在帧首）：view 的约定是同一帧只能画一次、
 * 销毁要等这一帧结束之后。
 *
 * 查找栏要跨过这一次重建：清理的是日志内容，不是用户正在找的东西。栏开着就
 * 把**全部条件**（输入框那条 + 历史标签 tags，各自的三个匹配开关）与"栏/结果
 * 面板展开"一起带过去，新文档从 0 开始重扫，数据到了命中自然长出来。 */
static bool uv_view_reset(cui_ctx *ui, uv_port *a, bool light) {
    cui_logview_find_state find;
    bool keep_find = a->view && cui_logview_view_find_state_capture(a->view, &find);
    if (a->view) cui_logview_view_destroy(a->view);
    a->view = NULL;
    if (a->rules) {
        cui_logview_rules_destroy(a->rules);
        a->rules = NULL;
    }
    if (a->log_path_w[0]) {
        DeleteFileW(a->log_path_w);
        a->log_path_w[0] = 0;
    }
    a->log_path[0] = 0;
    if (!uv_view_create(ui, a)) return false;
    uv_port_theme(a, light);
    if (keep_find) cui_logview_view_find_state_restore(a->view, &find);
    cui_logview_view_reveal(a->view, UINT64_MAX, true);
    return true;
}

/* 每帧（绘制前）推进一次清理请求。收包线程最多卡在一次读超时（50 ms）里，
 * 所以正常情况下一两帧就等到 ack；没等到就放着，下一帧再看，不阻塞界面。 */
static void uv_clear_step(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (!a->clear_pending) return;
    bool reader_flushed = false;
    if (a->serial && a->reader) {
        if (!InterlockedCompareExchange(&a->raw_reset_ack, 0, 0)) return;   /* 还没换完 */
        InterlockedExchange(&a->raw_reset_ack, 0);
        /* 收包线程在换文件的那一刻已经把环形缓冲清干净了（见 uv_reader_main），
         * 所以这里不能再清一次：那会把新文件的头几个字节从界面这一侧吃掉。 */
        reader_flushed = true;
    }
    /* 到这里新文件已经就绪（或本来就没在接收）：把界面这份也归零。
     * 顺序是先丢缓冲、再换视图，中间不跑 drain，旧字节不会搬进新日志。 */
    EnterCriticalSection(&a->rx_lock);
    if (!reader_flushed) a->rx_head = a->rx_tail = a->rx_used = 0;
    a->rx_total = a->rx_dropped = 0;
    LeaveCriticalSection(&a->rx_lock);
    a->log_dropped = 0;
    a->pending_len = 0;
    a->hex_len = 0;
    a->line_start = true;
    a->hex_fresh = true;
    a->last_rx_tick = 0;
    a->clear_pending = false;

    /* 右键菜单记的是"上一帧那份正文"：视图马上要换掉，先把它收起来并摘掉指针，
     * 别让菜单下一帧拿它去找一个已经销毁的视图。 */
    if (p->ctx_view == a->view) {
        cui_popover_close(ui, UV_CTX_ID);
        p->ctx_view = NULL;
        p->ctx_hit_slot = -1;
    }
    if (!uv_view_reset(ui, a, p->light)) {
        uv_msg_at(p, a->slot, "日志视图重建失败，接收与落盘未受影响");
        uv_evt(a, UV_LVL_WARN, UV_CAT_APP, "清空接收日志失败：视图重建失败");
        return;
    }
    if (a->serial)
        uv_msg_at(p, a->slot, "已清理接收日志");
    else
        uv_msg_at(p, a->slot, "已清理日志");
    uv_evt(a, UV_LVL_INFO, UV_CAT_APP, "清空接收日志（原始日志换新文件）");
}

static bool uv_port_open_serial(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (a->serial) return true;
    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);

    win_serial_timeout timeout = {100, 1000, 10};
    SetLastError(ERROR_SUCCESS);
    a->serial = win_serial_open(a->name, (DWORD)uv_baud_rate(&a->baud),
                                uv_data_bits_value(a->data_bits_index),
                                uv_stop_bits_value(a->stop_bits_index),
                                uv_parity_value(a->parity_index), &timeout);
    if (!a->serial) {
        DWORD error = GetLastError();
        uv_msg_at(p, a->slot, "无法打开 %s @ %s（系统错误 %lu）", a->name, line, (unsigned long)error);
        uv_evt(a, UV_LVL_ERROR, UV_CAT_PORT, "打开 %s @ %s 失败：系统错误 %lu", a->name, line,
               (unsigned long)error);
        uv_toast_open_failed(ui, a, line, error);
        return false;
    }

    InterlockedExchange(&a->stop_reader, 0);
    /* 原始流落盘先于接收线程：线程一开跑就可能收到数据，必须保证那时文件已就绪。
     * 打不开文件不阻止串口工作（界面上还能看），但状态栏会一直报落盘失败。 */
    if (!uv_raw_open(a)) {
        uv_msg_at(p, a->slot, "%s 的原始日志无法创建（系统错误 %ld），这路数据不会落盘",
                  a->name, (long)a->raw.error);
        uv_evt(a, UV_LVL_WARN, UV_CAT_APP, "原始日志无法创建（系统错误 %ld），数据不会落盘",
               (long)a->raw.error);
        if (ui) cui_toast(ui, "原始日志无法落盘",
                          .description = "串口仍可接收，但数据不会写入文件；请检查日志目录权限。",
                          .tone = CUI_TONE_DANGER, .duration = 8);
    }
    a->reader = CreateThread(NULL, 0, uv_reader_main, a, 0, NULL);
    if (!a->reader) {
        DWORD error = GetLastError();
        rawlog_close(&a->raw, true);
        win_serial_destroy(a->serial);
        a->serial = NULL;
        uv_msg_at(p, a->slot, "无法创建 %s 的接收线程（系统错误 %lu）", a->name, (unsigned long)error);
        uv_evt(a, UV_LVL_ERROR, UV_CAT_PORT, "接收线程创建失败：系统错误 %lu", (unsigned long)error);
        uv_toast_open_failed(ui, a, line, error);
        return false;
    }

    a->applied_baud = a->baud;
    a->applied_data_bits = a->data_bits_index;
    a->applied_stop_bits = a->stop_bits_index;
    a->applied_parity = a->parity_index;

    /* 输出电平以**线路的实际状态**为准：打开（含临时关掉再接回、拔插后自动重连）
     * 之后从串口读一次 RTS/DTR，界面上的勾跟着它走。
     *
     * 以前这里是把界面记住的 a->rts/a->dtr 硬写进线路——DCB 每次打开都是新的，
     * 写下去等于"用上次的界面状态盖掉设备现在的状态"。改成读回来之后，勾选永远
     * 等于真实的电平：别的程序刚把 DTR 拉低、转换器上电默认电平不同，界面都说得对。 */
    a->rts = win_serial_read_rts(a->serial) ? true : false;
    a->dtr = win_serial_read_dtr(a->serial) ? true : false;

    /* 这一路现在真的能用了：设备与（自定义）速率都记进配置。下次启动时
     * 首页会默认选中这个设备，波特率候选表里也直接有这一档。 */
    cim_config_port_add(a->name);
    int rate = uv_baud_rate(&a->baud);
    if (!uv_baud_is_builtin(rate)) cim_config_baud_add(rate);
    /* 打开用的速率就是"上次真正用过的那个"：主页下次预填它，别的实例也跟着它走。
     * 内置档也要记——用户可能就是偏好 9600，而不是因为它是自定义值。 */
    cim_config_set_baud_last(rate);
    /* 一行里放齐"开了哪个设备、什么参数、当时的电平"：复盘时这三样往往就是
     * 答案（参数对不上、DTR 被别的程序拉着）。 */
    {
        char label[128];
        uv_port_label(a->name, a->description, label, sizeof label);
        uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "打开 %s @ %s（RTS=%s DTR=%s）",
               label, line, a->rts ? "高" : "低", a->dtr ? "高" : "低");
    }
    return true;
}

/* 状态栏上的开关：临时松开 / 接回串口句柄。面板、日志、参数都留着，
 * 让出设备或暂停接收之后还能接着看原来的日志。 */
static void uv_port_toggle_power(cui_ctx *ui, uv_page *p, uv_port *a, bool on) {
    if (on) {
        if (!uv_port_open_serial(ui, p, a)) return;   /* 失败原因已写进日志、状态栏与轻提示 */
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "已重新打开 %s @ %s", a->name, line);
        return;
    }
    uv_port_stop_serial(a);
    uv_msg_at(p, a->slot, "已临时关闭 %s", a->name);
    uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "临时关闭 %s（句柄已释放，面板与日志保留）", a->name);
}

/* ------------------------------------------------------------------------ */
/* 脚本宿主的五个能力（lua_ext_host）                                         */
/* ------------------------------------------------------------------------ */
/* 脚本里的 serial/tx、serial/rts/*、print 最终都落到这里。全在界面线程执行：
 * 收包线程只往环形缓冲写，本文件下面的 drain 再把字节投给虚拟机。 */

static int uv_lua_host_write(void *user, const char *data, size_t len) {
    uv_port *a = (uv_port *)user;
    DWORD n = (DWORD)len;
    if (!a->serial) return -1;
    if (!win_serial_write(a->serial, (LPVOID)data, &n)) return -1;
    a->tx_total += n;          /* 状态栏的 Tx 读数：脚本发的也算 */
    return (int)n;
}

static int uv_lua_host_rts_get(void *user) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_read_rts(a->serial) ? 1 : 0;
}

static int uv_lua_host_rts_set(void *user, int on) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_write_rts(a->serial, on ? TRUE : FALSE) ? 0 : -1;
}

static int uv_lua_host_dtr_get(void *user) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_read_dtr(a->serial) ? 1 : 0;
}

static int uv_lua_host_dtr_set(void *user, int on) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_write_dtr(a->serial, on ? TRUE : FALSE) ? 0 : -1;
}

/* 脚本的 print / 运行时错误：按"接收数据"排版（ASCII 视图原样，开了"显示时间"
 * 就在行首补时间戳），所以脚本输出和串口数据看起来是一路的。 */
static void uv_lua_host_print(void *user, const char *text, size_t len) {
    uv_port *a = (uv_port *)user;
    if (!len) return;
    if (!a->view) return;      /* 视图没建起来（内存不足）时静默丢弃，脚本不受影响 */
    uv_rx_format(a, (const unsigned char *)text, len);
    uv_flush_log(a);
}

/* 串口的接收数据往日志视图里灌：每帧搬一块，剩下的留到下一帧。
 * 脚本运行中改走虚拟机（serial/rx 主题），**不刷日志视图**——此时屏幕上只有
 * 脚本自己的 print，这正是"脚本接管这一路"该有的样子。 */
static void uv_port_drain(uv_port *a) {
    if (!a->view && !a->lua_vm) return;

    size_t total = 0;
    ULONGLONG now = 0;
    while (total < UV_DRAW_RX_LIMIT) {
        size_t take = 0;
        EnterCriticalSection(&a->rx_lock);
        take = UV_MIN(a->rx_used, UV_RX_CHUNK);
        if (take) {
            size_t first = UV_MIN(take, a->rx_cap - a->rx_tail);
            memcpy(a->drain, a->rx + a->rx_tail, first);
            if (first < take) memcpy(a->drain + first, a->rx, take - first);
            a->rx_tail = (a->rx_tail + take) % a->rx_cap;
            a->rx_used -= take;
        }
        LeaveCriticalSection(&a->rx_lock);
        if (!take) break;
        now = GetTickCount64();
        if (a->lua_vm) {
            /* 脚本接管：字节进虚拟机的 serial/rx，界面一条都不显示。
             * 没有订阅者时这些字节就丢掉（脚本可以只拿来做别的判断）。 */
            lua_ext_feed_rx(a->lua_vm, (const char *)a->drain, take);
            a->last_rx_tick = now;
            total += take;
            continue;
        }
        /* 停了这么久又来数据：十六进制视图把它当成新的一轮，先空一行，
         * 配上时间戳就能一眼看出每一轮是什么时候到的 */
        if (a->last_rx_tick && now - a->last_rx_tick > UV_RX_GAP_MS) {
            uv_hex_flush(a);          /* 上一轮末尾那半行先落地 */
            a->hex_fresh = true;
        }
        uv_rx_format(a, a->drain, take);
        a->last_rx_tick = now;
        total += take;
        /* 循环里每攒够 128 KB 就提交一次：一帧最多搬 512 KB，而视图一条任务
         * 能吃下的远不止这些，早点交出去就不会把待提交缓冲撑爆（撑爆就是
         * log_dropped，界面缺一段）。WOULD_BLOCK 时 uv_flush_log 会保留缓冲，
         * 下一轮再试，不丢。 */
        if (a->pending_len >= UV_LOG_FLUSH_BYTES) uv_flush_log(a);
    }
    ULONGLONG tick = GetTickCount64();
    /* 十六进制视图攒着的半行：一串数据就这么结束了（后面没有新字节来触发上面的
     * 判断）也要落下来，否则最后那几字节要等到下一轮才出现 */
    if (a->hex_len > 0 && a->last_rx_tick && tick - a->last_rx_tick > UV_RX_GAP_MS)
        uv_hex_flush(a);
    if (a->pending_len >= UV_LOG_FLUSH_BYTES || tick >= a->next_log_flush) uv_flush_log(a);
}

/* 关掉一路串口：线程、句柄、视图、临时文件全部收干净。 */
static void uv_port_stop(uv_page *p, uv_port *a, bool announce) {
    uv_port_stop_serial(a);
    /* 这一路没了，它的脚本虚拟机也一起收掉：协程、订阅、缓存都随它走。
     * 临时关闭（uv_port_stop_serial，比如拔线重连）**不关**虚拟机——脚本常驻，
     * 重连后接着收发，这是"每个串口一个虚拟机"该有的寿命。 */
    if (a->lua_vm) {
        lua_ext_close(a->lua_vm);
        a->lua_vm = NULL;
    }
    /* 关闭这一路会把这个标签一起收掉，事件流水也就没人看了——不再记"关闭"
     * 那一行。缓冲留着，下一个占用这个槽位的串口进来时由 uv_evt_init 清空。 */
    if (a->view) {
        cui_logview_view_destroy(a->view);
        a->view = NULL;
    }
    if (a->rules) {
        cui_logview_rules_destroy(a->rules);
        a->rules = NULL;
    }
    if (a->log_path_w[0]) {
        DeleteFileW(a->log_path_w);
        a->log_path_w[0] = 0;
    }
    a->log_path[0] = 0;
    /* 关闭是「这一路已经不在了」，所以这条消息不再属于某个槽位 */
    if (announce) uv_msg(p, "已关闭 %s", a->name);
    else if (p->msg_slot == a->slot) p->msg_slot = -1;   /* 槽位会被下一路复用，别把旧消息带过去 */
    uv_wait_cancel(a);
    a->used = false;
}

/* 状态栏里的设备下拉选了另一个口：用同样的参数换设备，失败就把原来的开回来。 */
static bool uv_switch_port(cui_ctx *ui, uv_page *p, uv_port *a, const char *name) {
    if (!name || !name[0] || !strcmp(name, a->name)) return false;

    char old[UV_PORT_NAME_CAP];
    snprintf(old, sizeof old, "%s", a->name);
    uv_port_stop_serial(a);
    uv_wait_cancel(a);              /* 用户主动换成别的口：不再等原来那台回来 */

    snprintf(a->name, sizeof a->name, "%s", name);
    int idx = uv_find_port_name(p, name);
    const char *desc = idx >= 0 && p->ports->items[idx]->device_description
                           ? p->ports->items[idx]->device_description : "";
    snprintf(a->description, sizeof a->description, "%s", desc);
    uv_port_title(a);

    if (!uv_port_open_serial(ui, p, a)) {
        /* 新口开不了：回到原来的设备，别把一个能用的串口换成死面板 */
        snprintf(a->name, sizeof a->name, "%s", old);
        idx = uv_find_port_name(p, old);
        desc = idx >= 0 && p->ports->items[idx]->device_description
                   ? p->ports->items[idx]->device_description : "";
        snprintf(a->description, sizeof a->description, "%s", desc);
        uv_port_title(a);
        uv_port_open_serial(ui, p, a);
        uv_msg_at(p, a->slot, "切换到 %s 失败，已退回 %s", name, old);
        uv_evt(a, UV_LVL_WARN, UV_CAT_PORT, "切换到 %s 失败，已退回 %s", name, old);
        return false;
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "已切换到 %s @ %s", a->name, line);
    uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "切换设备 %s → %s @ %s（参数沿用）", old, a->name, line);
    return true;
}

/* 打开后改参数：直接写 DCB，不用关掉重开；失败就把下拉恢复成实际生效的值。 */
static void uv_apply_param(uv_page *p, uv_port *a, uv_param which) {
    if (!a->serial) {
        /* 临时关掉的串口改参数不用报错：新的值记在面板上，重新打开时照它打开，
         * 这里只把这件事写进日志，免得看着像没生效 */
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "串口未打开，参数改为 %s，重新打开时生效", line);
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "串口未打开，参数改为 %s（重新打开时生效）", line);
        return;
    }

    /* 改之前的生效值：事件里要写"从什么变成什么"，只写新值等于没写。 */
    char before[32] = "";
    switch (which) {
        case UV_PARAM_BAUD:      snprintf(before, sizeof before, "%d", uv_baud_rate(&a->applied_baud)); break;
        case UV_PARAM_DATA_BITS: snprintf(before, sizeof before, "%s", k_data_bits[a->applied_data_bits]); break;
        case UV_PARAM_STOP_BITS: snprintf(before, sizeof before, "%s", k_stop_bits[a->applied_stop_bits]); break;
        case UV_PARAM_PARITY:    snprintf(before, sizeof before, "%s", k_parities[a->applied_parity]); break;
    }

    BOOL ok = FALSE;
    const char *name = "串口参数";
    int *shown = NULL, *applied = NULL;
    switch (which) {
        case UV_PARAM_BAUD:
            /* 波特率不是单个下标：自定义时 index 与 rate / text 要一起回退，
             * 所以在下面的失败分支里单独处理 */
            ok = win_serial_set_baud_rate(a->serial, (DWORD)uv_baud_rate(&a->baud));
            name = "波特率";
            break;
        case UV_PARAM_DATA_BITS:
            ok = win_serial_set_byte_size(a->serial, uv_data_bits_value(a->data_bits_index));
            name = "数据位"; shown = &a->data_bits_index; applied = &a->applied_data_bits;
            break;
        case UV_PARAM_STOP_BITS:
            ok = win_serial_set_stop_bits(a->serial, uv_stop_bits_value(a->stop_bits_index));
            name = "停止位"; shown = &a->stop_bits_index; applied = &a->applied_stop_bits;
            break;
        case UV_PARAM_PARITY:
            ok = win_serial_set_parity(a->serial, uv_parity_value(a->parity_index));
            name = "校验位"; shown = &a->parity_index; applied = &a->applied_parity;
            break;
    }

    if (!ok) {
        DWORD error = GetLastError();
        if (shown && applied) *shown = *applied;
        if (which == UV_PARAM_BAUD) {
            /* 驱动不接受这个速率（自定义值常见）：连同文本一起退回上一次生效的 */
            int requested = uv_baud_rate(&a->baud);
            a->baud = a->applied_baud;
            uv_msg_at(p, a->slot, "波特率 %d 不被设备接受，已退回 %d（系统错误 %lu）",
                      requested, uv_baud_rate(&a->baud), (unsigned long)error);
            uv_evt(a, UV_LVL_WARN, UV_CAT_CFG, "波特率 %d 不被设备接受，已退回 %d（系统错误 %lu）",
                   requested, uv_baud_rate(&a->baud), (unsigned long)error);
            return;
        }
        uv_msg_at(p, a->slot, "%s实时调整失败（系统错误 %lu）", name, (unsigned long)error);
        uv_evt(a, UV_LVL_WARN, UV_CAT_CFG, "%s实时调整失败（系统错误 %lu）", name,
               (unsigned long)error);
        return;
    }
    if (applied && shown) *applied = *shown;
    if (which == UV_PARAM_BAUD) {
        a->applied_baud = a->baud;
        /* 设备接受了这个速率（自定义值常见）才值得记住：写进配置，下次启动
         * 波特率下拉里就有它，不用再输一遍；同时它也成为主页的预填值。 */
        int rate = uv_baud_rate(&a->baud);
        if (!uv_baud_is_builtin(rate)) cim_config_baud_add(rate);
        cim_config_set_baud_last(rate);
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "%s已调整为 %s", name, line);
    /* 事件里写"旧 → 新"：只写新值的话，复盘时看不出这次是"从 9600 改到 115200"
     * 还是"本来就是这个值又被点了一下"。后面再跟一份完整参数，省得回头拼。 */
    char after[32] = "";
    switch (which) {
        case UV_PARAM_BAUD:      snprintf(after, sizeof after, "%d", uv_baud_rate(&a->baud)); break;
        case UV_PARAM_DATA_BITS: snprintf(after, sizeof after, "%s", k_data_bits[a->data_bits_index]); break;
        case UV_PARAM_STOP_BITS: snprintf(after, sizeof after, "%s", k_stop_bits[a->stop_bits_index]); break;
        case UV_PARAM_PARITY:    snprintf(after, sizeof after, "%s", k_parities[a->parity_index]); break;
    }
    uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "%s %s → %s（当前 %s）", name, before, after, line);
}

/* ============================================================================
 *  发送：编码 → 补换行 → 写串口
 * ----------------------------------------------------------------------------
 *  一段文本要经过三道才变成字节，每一道都是这一路串口自己的选项：
 *
 *      ① 编码    hex_send 按十六进制解析；否则 esc_send 解转义；都不是就原样
 *      ② 换行    cr_index 决定末尾补 CRLF / LF / CR / 什么都不补
 *      ③ 写口    win_serial_write，成功才累加 tx_total（"Tx:" 那一格）
 *
 *  为什么用栈上的缓冲而不是 malloc：最大也就 1 KB 出头，而发送是点一下才发生一次，
 *  为它维护一块堆内存只会多一个"谁释放"的问题。缓冲按一条指令的文本上限
 *  （CIM_CONFIG_SEND_ITEM_TEXT_CAP）+ 2 定，多出来的 2 是 CRLF。
 *
 *  编码失败（十六进制写错、内容超长）**一个字节都不发**：只把原因写到状态栏，
 *  让用户改完再点。半条发出去比不发更糟——对面收到的是残帧。
 * ==========================================================================*/

static int uv_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 十六进制文本 → 字节。空格、制表、换行、逗号、分号、冒号、横线、下划线都算
 * 分隔符，也可以带 0x / 0X 前缀：`AA BB`、`AABB`、`0xAA,0xBB`、`AA-BB` 等价。
 * 位数必须是偶数——半个字节没法发，这里直接报错而不是悄悄补 0。 */
static bool uv_parse_hex(const char *text, unsigned char *out, size_t cap,
                         size_t *out_len, char *err, size_t err_cap) {
    size_t n = 0, at = 0;
    int hi = -1;
    for (const char *s = text; *s; s++, at++) {
        unsigned char c = (unsigned char)*s;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == ',' || c == ';' || c == ':' || c == '-' || c == '_') {
            if (hi >= 0) {
                snprintf(err, err_cap, "第 %zu 个字符处只有一个十六进制位，字节不完整", at);
                return false;
            }
            continue;
        }
        /* 0x 只在"还没攒到半个字节"时才当前缀：`A0x1` 里的 0 是数字 */
        if (c == '0' && (s[1] == 'x' || s[1] == 'X') && hi < 0) { s++; at++; continue; }
        int v = uv_hex_val((char)c);
        if (v < 0) {
            snprintf(err, err_cap, "第 %zu 个字符不是十六进制数字", at + 1);
            return false;
        }
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap) { snprintf(err, err_cap, "编码后超过 %zu 字节上限", cap); return false; }
            out[n++] = (unsigned char)(hi * 16 + v);
            hi = -1;
        }
    }
    if (hi >= 0) {
        snprintf(err, err_cap, "十六进制位数为奇数，最后半个字节不完整");
        return false;
    }
    *out_len = n;
    return true;
}

/* C 风格转义 → 字节，按参考实现（NoteSerial/coding/escape.c）那一套来：
 *
 *   \r \n \t \b \f \v \a \\ \' \"     单字符
 *   \0 .. \377                        八进制（1~3 位，超过 \377 报错）
 *   \xHH                              十六进制 1 字节
 *   \uXXXX / \UXXXXXXXX               码位，按大端 UTF-16 / UTF-32 落字节
 *   反斜杠 + 换行                      续行，什么都不发
 *
 * 与"把不认识的转义原样发出去"相比，这里选择**报错并指出位置**：`\q` 到底想发
 * 什么，只有用户自己知道；悄悄发一个 `q` 出去，等到设备不响应才回头查，比当场
 * 拦下来难查得多。末尾孤零零一个反斜杠不算错，原样发（用户可能就想发个 `\`）。
 *
 * 两个细节照参考实现：\u/\U 输出的是**大端**字节（\u4E2D → 4E 2D），不是 UTF-8；
 * 报错的索引是转义序列起点（从 1 数）。 */
static bool uv_parse_esc(const char *text, unsigned char *out, size_t cap,
                         size_t *out_len, char *err, size_t err_cap) {
    size_t n = 0;
    size_t at = 0;                       /* 当前字符的序号（从 1 数，报错用） */
    for (const char *s = text; *s;) {
        if (*s != '\\') {
            if (n >= cap) { snprintf(err, err_cap, "编码后超过 %zu 字节上限", cap); return false; }
            out[n++] = (unsigned char)*s++;
            at++;
            continue;
        }
        size_t esc_at = at + 1;          /* 反斜杠本身的位置 */
        s++; at++;
        if (!*s) {                       /* 末尾只剩一个反斜杠：原样发 */
            if (n >= cap) { snprintf(err, err_cap, "编码后超过 %zu 字节上限", cap); return false; }
            out[n++] = '\\';
            break;
        }
        unsigned char e = (unsigned char)*s++;
        at++;

        unsigned char b = 0;
        switch (e) {
            case '\r':                   /* 反斜杠 + CRLF：续行，不发 */
                if (*s == '\n') { s++; at++; }
                continue;
            case '\n':
                continue;
            case '\\': b = '\\'; break;
            case '\'': b = '\''; break;
            case '"':  b = '"';  break;
            case 'b':  b = 8;    break;
            case 'f':  b = 12;   break;
            case 't':  b = '\t'; break;
            case 'n':  b = '\n'; break;
            case 'r':  b = '\r'; break;
            case 'v':  b = 11;   break;
            case 'a':  b = 7;    break;
            case 'e':  b = 27;   break;   /* 非标准，但串口发 ESC 太常见，留着 */
            case '0': case '1': case '2': case '3':
            case '4': case '5': case '6': case '7': {
                unsigned v = (unsigned)(e - '0');
                for (int k = 0; k < 2 && *s >= '0' && *s <= '7'; k++) { v = v * 8 + (unsigned)(*s++ - '0'); at++; }
                if (v > 0377u) {
                    snprintf(err, err_cap, "第 %zu 个字符：八进制转义 \\%o 超过 \\377", esc_at, v);
                    return false;
                }
                b = (unsigned char)v;
                break;
            }
            case 'x': case 'X': case 'u': case 'U': {
                int digits = (e == 'x' || e == 'X') ? 2 : e == 'u' ? 4 : 8;
                unsigned long ch = 0;
                for (int k = 0; k < digits; k++) {
                    int hv = uv_hex_val(s[k]);
                    if (hv < 0) {
                        snprintf(err, err_cap, "第 %zu 个字符：\\%c 后面要跟 %d 位十六进制数",
                                 esc_at, (char)e, digits);
                        return false;
                    }
                    ch = (ch << 4) | (unsigned long)hv;
                }
                if (digits > 2 && ch > 0x10FFFFul) {
                    snprintf(err, err_cap, "第 %zu 个字符：\\%c 的码位 %lu 超出 Unicode 范围",
                             esc_at, (char)e, ch);
                    return false;
                }
                /* 每两位一个字节，高位先写：\x 一个，\u 两个（大端 UTF-16），
                 * \U 四个（大端 UTF-32）——顺序照参考实现 */
                for (int k = digits / 2 - 1; k >= 0; k--) {
                    if (n >= cap) { snprintf(err, err_cap, "编码后超过 %zu 字节上限", cap); return false; }
                    out[n++] = (unsigned char)((ch >> (k * 8)) & 0xFFul);
                }
                for (int k = 0; k < digits; k++) { s++; at++; }
                continue;                /* 字节已经落好了 */
            }
            default:
                snprintf(err, err_cap, "第 %zu 个字符：不认识的转义 \\%c", esc_at, (char)e);
                return false;
        }
        if (n >= cap) { snprintf(err, err_cap, "编码后超过 %zu 字节上限", cap); return false; }
        out[n++] = b;
    }
    *out_len = n;
    return true;
}

/* 末尾的换行。返回补了几个字节。 */
static size_t uv_append_cr(unsigned char *out, int cr_index) {
    switch (cr_index) {
        case UV_CR_CRLF: out[0] = '\r'; out[1] = '\n'; return 2;
        case UV_CR_LF:   out[0] = '\n'; return 1;
        case UV_CR_CR:   out[0] = '\r'; return 1;
        default:         return 0;
    }
}

/* 编码 + 追加换行。enc / cr 显式给：多条发送里每条指令各带一套，不能读
 * uv_port 上那两个全局勾选（那是单条发送面板的状态）。 */
static bool uv_encode_ex(const char *text, int enc, int cr, unsigned char *out, size_t cap,
                         size_t *len, char *err, size_t err_cap) {
    size_t n = 0;
    size_t room = cap > 2 ? cap - 2 : 0;      /* 留出 CRLF 的位置 */
    if (enc == UV_ENC_HEX) {
        if (!uv_parse_hex(text, out, room, &n, err, err_cap)) return false;
    } else if (enc == UV_ENC_ESC) {
        if (!uv_parse_esc(text, out, room, &n, err, err_cap)) return false;
    } else {
        n = strlen(text);
        if (n > room) { snprintf(err, err_cap, "内容超过 %zu 字节上限", room); return false; }
        memcpy(out, text, n);
    }
    n += uv_append_cr(out + n, cr);
    *len = n;
    return true;
}

static bool uv_encode(const uv_port *a, const char *text, unsigned char *out, size_t cap,
                      size_t *len, char *err, size_t err_cap) {
    int enc = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    return uv_encode_ex(text, enc, a->cr_index, out, cap, len, err, err_cap);
}

/* 发一段文本。返回是否真的写出去了；label 是反馈里那句"为什么发"的注脚
 * （多条发送用来标是第几条），传 NULL 就只说字节数。
 * 反馈一律写进这一路的 io_note（显示在 Tx 后面），不上公共状态栏。
 *
 * auto_tick 表示这一发是定时/循环发送自己触发的：它每周期都来一次，逐条写进
 * 输出日志会把真正值得看的事件（改参数、开关、失败）淹掉，所以成功时**不记**
 * 事件；失败照记——那是定时器停下来的原因，最该留下的一条。 */
static bool uv_send_ex(uv_page *p, uv_port *a, const char *text, int enc, int cr,
                       const char *label, bool auto_tick) {
    (void)p;
    if (!a->serial) {
        uv_note(a, "串口已关闭，没有发出");
        uv_evt(a, UV_LVL_WARN, UV_CAT_SEND, "发送未执行：串口已关闭");
        return false;
    }
    unsigned char buf[CIM_CONFIG_SEND_ITEM_TEXT_CAP + 2];
    size_t len = 0;
    char err[128];
    if (!uv_encode_ex(text ? text : "", enc, cr, buf, sizeof buf, &len, err, sizeof err)) {
        uv_note(a, "%s", err);
        uv_evt(a, UV_LVL_WARN, UV_CAT_SEND, "发送未执行：%s", err);
        return false;
    }
    if (!len) {
        uv_note(a, "内容为空，没有发出");
        uv_evt(a, UV_LVL_WARN, UV_CAT_SEND, "发送未执行：内容为空");
        return false;
    }
    DWORD n = (DWORD)len;
    if (!win_serial_write(a->serial, buf, &n)) {
        unsigned long error = (unsigned long)win_serial_get_last_error(a->serial);
        uv_note(a, "发送失败（错误 %lu）", error);
        uv_evt(a, UV_LVL_ERROR, UV_CAT_SEND, "发送失败：系统错误 %lu", error);
        return false;
    }
    a->tx_total += n;
    if (label && label[0]) uv_note(a, "已发送 %lu B（%s）", (unsigned long)n, label);
    else                   uv_note(a, "已发送 %lu B", (unsigned long)n);
    if (!auto_tick) {
        char what[160];
        uv_evt_text(text, what, sizeof what);
        if (label && label[0])
            uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "发送 %lu B · %s+%s · %s（%s）",
                   (unsigned long)n, uv_evt_enc_name(enc), uv_evt_cr_name(cr), what, label);
        else
            uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "发送 %lu B · %s+%s · %s",
                   (unsigned long)n, uv_evt_enc_name(enc), uv_evt_cr_name(cr), what);
    }
    return true;
}

/* 单条发送：发输入框里那份文本。返回是否真的写出去了——发送按钮拿它决定
 * 要不要转那一圈（编码报错、内容为空、写失败都不转）。 */
static bool uv_send(uv_page *p, uv_port *a) {
    int enc = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    return uv_send_ex(p, a, a->send, enc, a->cr_index, NULL, false);
}

/* 定时发送的一发：与手动发送同一条编码/写口路径，区别只在"成功不写事件"——
 * 每周期一条会把输出日志刷成发送流水，真正该看的（改参数、开关、失败）就沉底了。
 * 失败照记，见 uv_send_ex。 */
static bool uv_send_tick(uv_page *p, uv_port *a) {
    int enc = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    return uv_send_ex(p, a, a->send, enc, a->cr_index, NULL, true);
}

/* 用户点了一次发送（按钮或 Ctrl+Enter）：发出去了才开始"转一圈"。
 * 串口写是同步的、几毫秒就返回，直接把命中当忙碌时长的话，按钮根本来不及被
 * 看到在转——所以给它一个最短可见时长，到点由 uartview_page_tick 收回。 */
static void uv_send_now(uv_page *p, uv_port *a) {
    if (!uv_send(p, a)) return;
    a->send_busy = true;
    a->send_busy_until = GetTickCount64() + UV_SEND_BUSY_MS;
}

/* ── 多条发送的指令表 ────────────────────────────────────────────────────
 * 一条指令 = 一行：文本 + 备注 + 编码 + 追加 + "参与循环"的勾选。表本身就是
 * 显示顺序（0 号在最上面），拖动重排之后整表推回配置。 */

/* 参与循环的条数：勾上了、而且真有内容。空条目勾着也不该占一个发送周期。 */
static int uv_multi_checked_count(const uv_port *a) {
    int n = 0;
    for (int i = 0; i < a->multi_count; i++)
        if (a->multi_items[i].on && a->multi_items[i].text[0]) n++;
    return n;
}

/* 第 i 条在"参与循环的那几条"里排第几个（1 起）。不参与返回 0。 */
static int uv_multi_ordinal(const uv_port *a, int index) {
    int n = 0;
    for (int i = 0; i <= index && i < a->multi_count; i++)
        if (a->multi_items[i].on && a->multi_items[i].text[0]) n++;
    return (index < a->multi_count && a->multi_items[index].on
            && a->multi_items[index].text[0]) ? n : 0;
}

/* 周期的毫秒数（实现在下面"功能区"那一节；这里先声明，是因为把整表推回配置时
 * 要顺带写周期）。 */
static int uv_period_ms(const uv_port *a);

/* 整表推回配置。没变就是一次 memcmp（配置那边自己去抖）。 */
static void uv_multi_persist(const uv_port *a) {
    cim_send_multi m;
    memset(&m, 0, sizeof m);
    m.period_ms = uv_period_ms(a);
    int n = a->multi_count;
    if (n < 0) n = 0;
    if (n > UV_MULTI_ITEM_MAX) n = UV_MULTI_ITEM_MAX;
    m.count = n;
    memcpy(m.items, a->multi_items, sizeof(cim_send_item) * (size_t)n);
    cim_config_set_send_multi(&m);
}

/* 拖动结束后把顺序落到条目上。cui_reorder 改的是 multi_order（显示顺序），
 * 搬完之后立刻恢复恒等置换——表的顺序就是显示顺序，只有一份真相，配置和
 * 发送都直接用它。 */
static void uv_multi_apply_order(uv_port *a) {
    static cim_send_item tmp[UV_MULTI_ITEM_MAX];
    int n = a->multi_count;
    for (int i = 0; i < n; i++) tmp[i] = a->multi_items[a->multi_order[i]];
    memcpy(a->multi_items, tmp, sizeof(cim_send_item) * (size_t)n);
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;                 /* 顺序变了，循环从头开始，别接着旧下标 */
    a->multi_edit = -1;
    a->multi_dirty = false;
}

/* 追加一条到最上面：刚加的这条通常就是要马上填的那条，放在顶端不用翻。
 * 勾选默认打开（用户点"追加条目"就是想发它），编码 ASCII、追加 CRLF 与单条
 * 面板的默认一致。 */
static void uv_multi_add(uv_port *a) {
    if (a->multi_count >= UV_MULTI_ITEM_MAX) {
        uv_note(a, "最多 %d 条指令", UV_MULTI_ITEM_MAX);
        return;
    }
    memmove(&a->multi_items[1], &a->multi_items[0],
            sizeof(cim_send_item) * (size_t)a->multi_count);
    memset(&a->multi_items[0], 0, sizeof a->multi_items[0]);
    a->multi_items[0].enc = UV_ENC_ASCII;
    a->multi_items[0].cr = UV_CR_CRLF;
    a->multi_items[0].on = true;
    a->multi_count++;
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;
    a->multi_edit = -1;
    a->multi_dirty = false;
    uv_multi_persist(a);
    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "追加一条指令（共 %d 条）", a->multi_count);
}

static void uv_multi_remove(uv_port *a, int index) {
    if (index < 0 || index >= a->multi_count) return;
    /* 删之前把被删的那条说清楚：只剩序号的话，事后根本不知道删掉的是哪条指令。 */
    char what[128], text[96];
    uv_evt_text(a->multi_items[index].text, text, sizeof text);
    if (a->multi_items[index].note[0])
        snprintf(what, sizeof what, "「%s」", a->multi_items[index].note);
    else
        snprintf(what, sizeof what, "「%s」", text[0] ? text : "空条目");
    memmove(&a->multi_items[index], &a->multi_items[index + 1],
            sizeof(cim_send_item) * (size_t)(a->multi_count - index - 1));
    a->multi_count--;
    memset(&a->multi_items[a->multi_count], 0, sizeof a->multi_items[0]);
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    if (a->multi_next > index) a->multi_next--;
    if (a->multi_next >= a->multi_count) a->multi_next = 0;
    a->multi_edit = -1;
    a->multi_dirty = false;
    uv_multi_persist(a);
    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "删除第 %d 条 %s（剩 %d 条）", index + 1, what,
           a->multi_count);
}

/* 发第 index 条。反馈里的注脚优先用备注（"已发送 7 B（复位）"比"第 3 条"
 * 好认），没写备注才退回序号。auto_tick 的含义见 uv_send_ex。 */
static bool uv_send_multi_item(uv_page *p, uv_port *a, int index, bool auto_tick) {
    if (index < 0 || index >= a->multi_count) return false;
    const cim_send_item *it = &a->multi_items[index];
    char label[80];
    if (it->note[0]) snprintf(label, sizeof label, "%s", it->note);
    else             snprintf(label, sizeof label, "第 %d 条", index + 1);
    return uv_send_ex(p, a, it->text, it->enc, it->cr, label, auto_tick);
}

/* 多条发送 · 循环：每次只发下一条"勾着的、有内容的"，轮到谁由 multi_next
 * 记着。返回这一条是否真的写出去了——没写出去（编码错、空条目、写失败）就该
 * 把循环停掉。 */
static bool uv_send_multi_next(uv_page *p, uv_port *a) {
    int total = a->multi_count;
    if (total <= 0) return false;
    if (a->multi_next < 0 || a->multi_next >= total) a->multi_next = 0;
    for (int step = 0; step < total; step++) {
        int i = (a->multi_next + step) % total;
        const cim_send_item *it = &a->multi_items[i];
        if (!it->on || !it->text[0]) continue;
        bool ok = uv_send_multi_item(p, a, i, true);
        a->multi_next = (i + 1) % total;
        return ok;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* 设备枚举                                                                  */
/* ------------------------------------------------------------------------ */

static void uv_refresh_ports(uv_page *p, bool announce) {
    char keep[UV_PORT_NAME_CAP] = "";
    if (p->ports && p->setup_port >= 0 && (size_t)p->setup_port < p->ports->length) {
        const char *name = p->ports->items[p->setup_port]->port_name;
        if (name) snprintf(keep, sizeof keep, "%s", name);
    }
    /* 还没有选中项（刚启动）时优先选上次打开过的设备：用户上次用的那个口
     * 往往这次还要用，省得每次都在列表里找。它不在了就退回最前面的一台。 */
    if (!keep[0]) snprintf(keep, sizeof keep, "%s", cim_config_last_port());

    win_serial_list_ports_free(p->ports);
    p->ports = win_serial_list_ports_get();
    if (p->ports) win_serial_list_ports_sort(p->ports);

    int selected = uv_find_port_name(p, keep);
    if (selected < 0 && p->ports && p->ports->length) selected = 0;
    p->setup_port = selected;

    if (announce) {
        uv_msg(p, "设备列表已刷新：%llu 个串口",
               (unsigned long long)(p->ports ? p->ports->length : 0));
    }
}

/* ------------------------------------------------------------------------ */
/* 设备通知：插拔即时增删，平时不轮询                                        */
/* ------------------------------------------------------------------------ */
/* 列表里按设备实例 ID 找一台。两侧都做过大写规范化（见 win_listports.c 与
 * win_devnotify.c），所以直接比较字符串。 */
static int uv_find_port_id(const uv_page *p, const char *device_id) {
    if (!p->ports || !device_id || !device_id[0]) return -1;
    for (size_t i = 0; i < p->ports->length; i++) {
        const win_serial_port_info *item = p->ports->items[i];
        if (item && item->device_id && !strcmp(item->device_id, device_id)) return (int)i;
    }
    return -1;
}

/* 从列表里摘掉一项并释放。设备数是个位数，前移比维护链表省事。 */
static void uv_ports_remove_at(uv_page *p, int index) {
    if (!p->ports || index < 0 || (size_t)index >= p->ports->length) return;
    win_serial_port_info *item = p->ports->items[index];
    for (size_t i = (size_t)index; i + 1 < p->ports->length; i++)
        p->ports->items[i] = p->ports->items[i + 1];
    p->ports->length--;
    p->ports->items[p->ports->length] = NULL;
    win_serial_port_info_free(item);
}

/* 让选中项落在 name 上。增删都会挪下标，不能继续用旧下标——那是另一台设备。 */
static void uv_ports_reselect(uv_page *p, const char *name) {
    int selected = uv_find_port_name(p, name);
    if (selected < 0 && p->ports && p->ports->length) selected = 0;
    p->setup_port = selected;
}

/* 等重插的那一路回来了：按实例 ID 认人，名字换成新的（重插可能换 COM 号）后
 * 自动打开。打不开就留在等待态——原因已经写进日志并弹了轻提示，设备下次再
 * 插进来还会再试。 */
static void uv_wait_resume(cui_ctx *ui, uv_page *p, const char *device_id,
                           const char *name, const char *desc) {
    if (!name || !name[0]) return;
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (!a->used || !a->wait_insert) continue;
        /* 认人优先用设备实例 ID；老记录里没有 ID（理论上不会有）才退回端口名 */
        bool same = a->wait_id[0] && device_id && device_id[0]
                        ? !strcmp(a->wait_id, device_id)
                        : !strcmp(a->name, name);
        if (!same) continue;

        const char *d = desc ? desc : "";
        if (strcmp(a->name, name) || strcmp(a->description, d)) {
            snprintf(a->name, sizeof a->name, "%s", name);
            snprintf(a->description, sizeof a->description, "%s", d);
            uv_port_title(a);
        }
        if (!uv_port_open_serial(ui, p, a)) return;

        uv_wait_cancel(a);
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "已自动重新连接 %s @ %s", a->name, line);
        uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "设备重新接入，已自动重连 @ %s", line);
        if (ui) {
            /* 与"设备被拔除"同一个版式：第一行 设备 + 结果，第二行 眼下的连接参数 */
            char label[104], title[128], detail[80];
            uv_port_label(a->name, a->description, label, sizeof label);
            snprintf(title, sizeof title, "%s 已重新接入", label);
            snprintf(detail, sizeof detail, "已自动连接 %s", line);
            cui_toast(ui, title, .description = detail,
                      .tone = CUI_TONE_SUCCESS, .duration = 6);
        }
    }
}

/* 整表重查之后（睡眠唤醒）再扫一遍：睡着时的插拔不会补发通知，等待中的那几路
 * 可能已经回来了。 */
static void uv_wait_resume_scan(cui_ctx *ui, uv_page *p) {
    if (!p->ports) return;
    for (size_t i = 0; i < p->ports->length; i++) {
        const win_serial_port_info *it = p->ports->items[i];
        if (!it || !it->port_name) continue;
        uv_wait_resume(ui, p, it->device_id, it->port_name, it->device_description);
    }
}

void uartview_page_device_changed(uv_page *p, bool arrived, const char *device_id) {
    if (!p || !device_id || !device_id[0]) return;

    /* 选中项按名字记住：后面无论插入还是删除，都把选中的那台找回来 */
    char keep[UV_PORT_NAME_CAP] = "";
    if (p->ports && p->setup_port >= 0 && (size_t)p->setup_port < p->ports->length)
        snprintf(keep, sizeof keep, "%s", p->ports->items[p->setup_port]->port_name);

    int at = uv_find_port_id(p, device_id);
    char name[UV_PORT_NAME_CAP] = "";
    char desc[UV_PORT_DESC_CAP] = "";

    if (arrived) {
        /* 实例 ID → 端口名/描述：只查这一台，不重枚举整张表。查询失败说明它不是
         * 串口（U 盘、打印机、网卡…），与这一页无关，静默忽略。 */
        win_serial_port_info *info = win_serial_port_info_from_id(device_id);
        if (!info) return;
        if (info->port_name) snprintf(name, sizeof name, "%s", info->port_name);
        if (info->device_description) snprintf(desc, sizeof desc, "%s", info->device_description);
        uint64_t file_time = info->file_time;
        win_serial_port_info_free(info);
        if (!name[0]) return;

        /* 同一台设备重新接入可能换了 COM 号：旧项作废，再按新的到达时间排序 */
        if (at >= 0) uv_ports_remove_at(p, at);
        p->ports = win_serial_list_ports_append(p->ports, name, desc, device_id, file_time);
        if (p->ports) win_serial_list_ports_sort(p->ports);
        uv_ports_reselect(p, keep);
        /* 列表里原本没有才是"新接入"；重新接入（换了端口号）也报，因为用户看到的
         * 端口号变了 */
        uv_msg(p, at < 0 ? "已接入 %s" : "%s 已重新接入", name);
        /* 等重插的那一路：同一台设备回来了就自动接上，失败会自己写日志与轻提示 */
        uv_wait_resume(p->dev_app ? cui_app_ui(p->dev_app) : NULL, p, device_id, name, desc);
    } else {
        if (at < 0) return;               /* 不在列表里：本来就不显示它 */
        const win_serial_port_info *item = p->ports->items[at];
        if (item->port_name) snprintf(name, sizeof name, "%s", item->port_name);
        uv_ports_remove_at(p, at);
        uv_ports_reselect(p, keep);
        if (!name[0]) return;

        int slot = uv_find_slot(p, name);
        if (slot < 0) {
            uv_msg(p, "%s 已移除", name);
            return;
        }

        uv_port *a = &p->slots[slot];
        /* 轻提示标题、状态栏都放不下完整描述：截到 104 字节，留出"… 设备被拔除" */
        char label[104];
        uv_port_label(a->name, a->description, label, sizeof label);
        bool was_open = a->serial != NULL;
        if (was_open) {
            /* 打开着的那一路：句柄已经没用了（再读只会是错误），收掉线程与句柄，
             * 面板、日志、参数都留着，进入"等它插回来"的状态。 */
            uv_port_stop_serial(a);
            uv_wait_begin(a, device_id);

            /* 消息回调在帧与帧之间执行，ui 可以正常用（没有正在构建的帧）。
             * 两条轻提示（拔掉 / 插回来）用同一个版式：第一行"哪个设备 + 怎么了"，
             * 第二行是下一步。不给时间戳——它只是让两条提示长得不一样，而"什么时候
             * 拔的"对用户没有用（日志里有每一路自己的时间）。 */
            cui_ctx *ui = p->dev_app ? cui_app_ui(p->dev_app) : NULL;
            if (ui) {
                char title[128];
                snprintf(title, sizeof title, "%s 设备被拔除", label);
                cui_toast(ui, title, .description = "等待设备重新插入，插入后自动重连",
                          .tone = CUI_TONE_WARNING, .duration = 6);
            }
        }
        uv_msg(p, was_open ? "%s 已拔除，等待重新插入" : "%s 已移除", label);
        if (was_open)
            uv_evt(a, UV_LVL_WARN, UV_CAT_PORT,
                   "%s 已拔除：句柄已释放，等待同一设备重新插入", label);
    }
}

/* 窗口消息回调：只挑串口的到达/移除，其余原样交回后端。 */
static bool uv_device_msg(void *user, unsigned int msg, uintptr_t wp, uintptr_t lp, intptr_t *result) {
    uv_page *p = (uv_page *)user;
    (void)result;
    if (!p) return false;
    if (msg == WM_DEVICECHANGE) {
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) {
            const char *id = win_serial_device_id_from_notify((LPARAM)lp);
            if (id && id[0]) uartview_page_device_changed(p, wp == DBT_DEVICEARRIVAL, id);
            /* 列表和状态栏都变了：让这一帧之后立刻再出一帧。设备插拔经常发生在
             * 窗口闲着（没有输入、没有动画）的时候，不主动请求就只在下次鼠标
             * 移动时才看见变化。 */
            if (p->dev_app) cui_request_redraw(cui_app_ui(p->dev_app));
        }
        /* 插拔消息对界面没有别的含义，吃掉；注意返回 true 时 result 为 0，与
         * DefWindowProc 对该消息的返回值一致 */
        return true;
    }
    if (msg == WM_POWERBROADCAST) {
        /* 睡眠期间的插拔不会被补发，醒后整表重查一次（下一帧，不在这里枚举：
         * 消息回调保持最短，且枚举结果由帧内的代码统一使用）。 */
        p->ports_stale = true;
        return false;                     /* 电源消息继续交给系统默认处理 */
    }
    return false;
}

void uartview_page_watch_devices(uv_page *p, cui_app *app) {
    if (!p || !app) return;
    p->dev_app = app;
    if (!p->dev_notify) {
        HWND hwnd = (HWND)cui_app_native_window(app);
        if (hwnd) p->dev_notify = win_serial_register_device_notify(hwnd);
        /* 注册失败不致命：主页还有刷新按钮，启动时也枚举过一次 */
    }
    /* 消息回调无论通知句柄是否拿到都登记：WM_POWERBROADCAST 只置一位标记，不依赖
     * 设备句柄。重复登记同一回调在 CUI 里是幂等的。 */
    cui_app_register_msg(app, WM_DEVICECHANGE, uv_device_msg, p);
    cui_app_register_msg(app, WM_POWERBROADCAST, uv_device_msg, p);
}

void uartview_page_unwatch_devices(uv_page *p, cui_app *app) {
    if (!p || !app) return;
    cui_app_unregister_msg(app, WM_DEVICECHANGE, uv_device_msg);
    cui_app_unregister_msg(app, WM_POWERBROADCAST, uv_device_msg);
    if (p->dev_notify) {
        win_serial_unregister_device_notify(p->dev_notify);
        p->dev_notify = NULL;
    }
    p->dev_app = NULL;
}

/* 主页卡片上的候选列表，文字是 "COM3:设备描述"：设备一多，光看端口号分不清
 * 是哪个设备，描述跟在冒号后面。当前打开的设备如果已经拔掉，仍然放在最前面：
 * 否则下拉会显示成别的端口，看着像悄悄换过设备。 */
static int uv_port_choices(uv_page *p, const uv_port *a) {
    int n = 0;
    p->choice_index = -1;
    if (p->ports) {
        for (size_t i = 0; i < p->ports->length && n < UV_PORT_CHOICE_CAP - 1; i++) {
            const win_serial_port_info *item = p->ports->items[i];
            const char *name = item ? item->port_name : NULL;
            if (!name) continue;
            const char *desc = item->device_description;
            if (desc && desc[0])
                snprintf(p->choice_text[n], sizeof p->choice_text[n], "%s:%s", name, desc);
            else
                snprintf(p->choice_text[n], sizeof p->choice_text[n], "%s", name);
            p->choices[n] = p->choice_text[n];
            if (a && !strcmp(name, a->name)) p->choice_index = n;
            n++;
        }
    }
    if (a && p->choice_index < 0) {
        /* 拔掉的设备放在最前面。文字借最后一格缓冲：那一格不参与枚举
         * （循环只用到 UV_PORT_CHOICE_CAP - 1） */
        memmove(p->choices + 1, p->choices, sizeof p->choices[0] * (size_t)n);
        char *text = p->choice_text[UV_PORT_CHOICE_CAP - 1];
        if (a->description[0]) snprintf(text, sizeof p->choice_text[0], "%s:%s", a->name, a->description);
        else snprintf(text, sizeof p->choice_text[0], "%s", a->name);
        p->choices[0] = text;
        p->choice_index = 0;
        n++;
    }
    return n;
}

/* 从 "COM3:设备描述" 里取出端口号。冒号是固定分隔符，没有冒号就是整串。 */
static void uv_choice_port_name(const char *choice, char *out, size_t cap) {
    size_t i = 0;
    if (!choice) { out[0] = 0; return; }
    while (choice[i] && choice[i] != ':' && i + 1 < cap) { out[i] = choice[i]; i++; }
    out[i] = 0;
}

/* 状态栏那一格用的候选：与主页卡片同格式（"COM3:设备描述"），切换时按冒号取
 * 端口号。当前打开的设备如果已经拔掉，同样放在最前面，免得看起来像悄悄换了端口。 */
static int uv_bar_choices(uv_page *p, const uv_port *a) {
    int n = 0;
    p->bar_index = -1;
    if (p->ports) {
        for (size_t i = 0; i < p->ports->length && n < UV_PORT_CHOICE_CAP - 1; i++) {
            const win_serial_port_info *item = p->ports->items[i];
            const char *name = item ? item->port_name : NULL;
            if (!name) continue;
            const char *desc = item->device_description;
            if (desc && desc[0])
                snprintf(p->bar_text[n], sizeof p->bar_text[n], "%s:%s", name, desc);
            else
                snprintf(p->bar_text[n], sizeof p->bar_text[n], "%s", name);
            p->bar_choices[n] = p->bar_text[n];
            if (a && !strcmp(name, a->name)) p->bar_index = n;
            n++;
        }
    }
    if (a && p->bar_index < 0) {
        /* 拔掉的设备放在最前面。文字借最后一格缓冲：那一格不参与枚举 */
        memmove(p->bar_choices + 1, p->bar_choices, sizeof p->bar_choices[0] * (size_t)n);
        char *text = p->bar_text[UV_PORT_CHOICE_CAP - 1];
        if (a->description[0]) snprintf(text, sizeof p->bar_text[0], "%s:%s", a->name, a->description);
        else snprintf(text, sizeof p->bar_text[0], "%s", a->name);
        p->bar_choices[0] = text;
        p->bar_index = 0;
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------------ */
/* 默认波特率                                                                */
/* ------------------------------------------------------------------------ */

/* 主页那个波特率下拉的 id。焦点判断要用同一个字符串算 id，所以抽成宏：改 id
 * 时这里和 uv_draw_setup 里的调用点一起改（两处写同一串字面量太容易漏一处）。 */
#define UV_SETUP_BAUD_ID "uart.setup.baud"

/* 主页预填的波特率跟着"上次真正用过的速率"走：启动时取一次，之后每次串口
 * 开成功 / 速率调成功都会写进配置，别的实例改了也会同步过来。
 *
 * 正在编辑这个下拉时不动它：用户输到一半被改成别的值（可能是另一个实例刚连上
 * 设备）会很难受。控件在编辑时只读 custom_value（b->text），rate 改了不影响
 * 已经输入的文字，但列表高亮会跳，所以还是让它先安心编辑完。 */
static void uv_setup_baud_sync(cui_ctx *ui, uv_page *p) {
    int last = cim_config_baud_last();
    if (last < 50 || last > 4000000) return;
    if (ui && cui_focused_id(ui) == cui_make_id(ui, UV_SETUP_BAUD_ID)) return;
    p->setup_baud.rate = last;
    uv_baud_intern(last);   /* 表里有这一档，下拉才不会显示成"自定义…" */
}

/* ------------------------------------------------------------------------ */
/* 标签条：顺序与选中                                                        */
/* ------------------------------------------------------------------------ */

/* 标签条的顺序（tab_order）里存的是"标签的身份"：
 *      -1        主页（永远有，且只有一份）
 *      0..7      某一路串口的槽位号
 * 把主页也放进顺序表（而不是钉在第一个），是因为标签条允许拖动重排：用户把
 * COM5 拖到主页前面是完全合理的，顺序表不支持的话，控件那边挪了位置、我们这
 * 边没挪，下一帧就会弹回去，选中项还会跟着错一位。
 *
 * 对齐规则：
 *   ① 摘掉已经关掉的槽位（标签上的 x、拔线、换设备都走 uv_port_stop）；
 *   ② 主页缺失时补回第 0 位（首帧就是这个情况）；
 *   ③ 新开的槽位按槽位号顺序补在末尾（打开一路串口就多一个标签，排在最后）。
 * 重建而不只是改，是因为槽位号会被复用：关掉 COM3 再打开 COM5 可能拿到同一个
 * 槽位，老顺序里那个位置必须先被摘掉，否则新标签会"插队"到原来那一位。
 * 用户的拖动重排不动它：顺序在 uv_tab_move 里改，这里只做存在性对齐。 */
static void uv_tab_sync(uv_page *p) {
    int n = 0;
    bool home = false;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s == -1) {
            if (home) continue;
            home = true;
            p->tab_order[n++] = -1;
        } else if (s >= 0 && s < UV_MAX_PORTS && p->slots[s].used) {
            p->tab_order[n++] = s;
        }
    }
    if (!home) {
        /* 首帧（或者主页被谁从表里弄丢了）：补回最前面 */
        for (int i = n; i > 0; i--) p->tab_order[i] = p->tab_order[i - 1];
        p->tab_order[0] = -1;
        n++;
    }
    p->tab_count = n;
    for (int s = 0; s < UV_MAX_PORTS; s++) {
        if (!p->slots[s].used) continue;
        bool have = false;
        for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == s) { have = true; break; }
        if (!have && p->tab_count < UV_MAX_PORTS + 1) p->tab_order[p->tab_count++] = s;
    }
}

/* 槽位 / 主页（slot = -1）在标签条上的下标；不在条上返回 -1。 */
static int uv_tab_index(const uv_page *p, int slot) {
    for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == slot) return i;
    return -1;
}

/* 拖动重排：把 from 处的标签挪到 to 处。选中项不用管——cui_doc_tabs 已经
 * 把"选中项跟随移动"算好写回来了，这里只挪自己的顺序表。 */
static void uv_tab_move(uv_page *p, int from, int to) {
    if (from < 0 || to < 0 || from >= p->tab_count || to >= p->tab_count || from == to) return;
    int tmp = p->tab_order[from];
    if (from < to) {
        for (int i = from; i < to; i++) p->tab_order[i] = p->tab_order[i + 1];
    } else {
        for (int i = from; i > to; i--) p->tab_order[i] = p->tab_order[i - 1];
    }
    p->tab_order[to] = tmp;
}

/* 主页：设备与参数，外加“打开串口”。开出来的串口会成为新的标签页。 */
static bool uv_field(cui_ctx *ui, const char *label, const char *id,
                     const char *const *items, int count, int *index, bool disabled) {
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .width = CUI_PX(58), .size = 12, .nowrap = true,
                 .color = CUI_COLOR_TEXT_SECONDARY);
        changed = cui_select(ui, id, items, count, index, .width = CUI_FILL, .disabled = disabled);
    }
    return changed;
}

/* 波特率一行：下拉末尾带「自定义…」，双击也能直接进编辑。校验与回退由控件
 * 负责（失败会弹轻提示并把文本还原）；确认的自定义值按大小插进候选表，所以
 * 之后展开列表能看到它排在应有的位置，而不是停在「自定义…」那一项上。 */
static bool uv_baud_field(cui_ctx *ui, const char *label, const char *id, uv_baud *b, bool disabled) {
    bool changed = false;
    /* 当前速率不在表里就先补进去（例如初始化给的默认值被改过），再铺字符串 */
    int idx = uv_baud_find(uv_baud_rate(b));
    if (idx < 0) idx = uv_baud_intern(uv_baud_rate(b));
    const char *items[UV_BAUD_POOL_MAX];
    int n = uv_baud_items_build(items);
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .width = CUI_PX(58), .size = 12, .nowrap = true,
                 .color = CUI_COLOR_TEXT_SECONDARY);
        changed = cui_select(ui, id, items, n, &idx,
                             .width = CUI_FILL, .disabled = disabled,
                             .editable = true, .custom_label = "自定义…",
                             .custom_value = b->text, .custom_value_cap = sizeof b->text,
                             .custom_check = uv_baud_check, .custom_error = UV_BAUD_ERROR);
    }
    if (changed) {
        /* idx 落在表内就是选了那一项；等于 n 表示刚提交了自定义值（控件把原文
         * 写进了 b->text），把它插进表里，下标下次现算就能对上 */
        if (idx >= 0 && idx < n) b->rate = atoi(items[idx]);
        else if (b->text[0]) b->rate = atoi(b->text);
        if (b->rate > 0) uv_baud_intern(b->rate);
    }
    return changed;
}

static bool uv_port_start(cui_ctx *ui, uv_page *p) {
    if (!p->ports || p->setup_port < 0 || (size_t)p->setup_port >= p->ports->length) {
        uv_msg(p, "请先选择一个串口设备");
        return false;
    }
    const char *name = p->ports->items[p->setup_port]->port_name;
    int existing = uv_find_slot(p, name);
    if (existing >= 0) {
        /* 已经有一路开着同一个设备了：这不是错误，只是重复操作，用轻提示说一声，
         * 别往状态栏里塞——那里说的是设备怎么了，不是"你点重了"。 */
        char detail[192];
        if (p->slots[existing].wait_insert)
            snprintf(detail, sizeof detail, "%s 已拔除，正在等它重新插入", name);
        else
            snprintf(detail, sizeof detail, "%s 已经在标签页里打开了，切到那个标签就行", name);
        cui_toast(ui, "串口已经打开", .description = detail,
                  .tone = CUI_TONE_WARNING, .duration = 4);
        return false;
    }

    uv_port *a = uv_slot_alloc(p);
    if (!a) {
        uv_msg(p, "最多同时打开 %d 个串口", UV_MAX_PORTS);
        return false;
    }
    snprintf(a->name, sizeof a->name, "%s", name ? name : "");
    const char *desc = p->ports->items[p->setup_port]->device_description;
    snprintf(a->description, sizeof a->description, "%s", desc ? desc : "");
    uv_port_title(a);

    if (!uv_view_create(ui, a)) {
        uv_msg(p, "%s 的日志视图创建失败", a->name);
        a->used = false;
        return false;
    }
    uv_port_theme(a, p->light);

    if (!uv_port_open_serial(ui, p, a)) {
        /* 错误已经写进日志、状态栏并弹了轻提示；把这一路收掉 */
        uv_port_stop(p, a, false);
        return false;
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "已打开 %s @ %s", a->name, line);
    cui_logview_view_reveal(a->view, UINT64_MAX, true);

    /* 这一组参数是点收藏卡载入的、而且中间没被手改：把那张卡提到最前。常用的
     * 配置从此浮在卡片区第一个——和"最近打开的串口"同一套 MRU 直觉。
     * 参数对不上就不动：用户改过速率还照原卡置顶，顺序会骗人。 */
    if (p->fav_loaded) {
        const cim_favorite *f = &p->fav_loaded_cfg;
        /* data_bits 存的是**位数**（7/8），界面里的下标要转一道再比 */
        int db = atoi(k_data_bits[a->data_bits_index]);
        if (uv_baud_rate(&a->baud) == f->baud && db == f->data_bits &&
            a->stop_bits_index == f->stop_bits && a->parity_index == f->parity) {
            int at = cim_config_favorite_find(f->baud, f->data_bits, f->stop_bits, f->parity);
            cim_config_favorite_promote(at);   /* 已在最前 / 找不到都返回 false，无需管 */
        }
        p->fav_loaded = false;
    }

    /* 新标签排到条带末尾（uv_tab_sync 下一帧补进来），并停在新开的那一页上 */
    p->active_slot = a->slot;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 标签页：主页                                                              */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* 收藏：参数摘要、载入、卡片                                                */
/* ------------------------------------------------------------------------ */

/* 收藏区至少留这么高（约一行卡片）：卡片区先让位，剩下的都给收藏。
 * 两者都带滚动，所以被压到很矮时只是各自滚一下，不会有内容被裁没。 */
#define UV_FAV_MIN_H     132.0f
/* 串口连接卡片的自然高度（标题 40 + 分割线 + 4 行字段 + 按钮行 + 内外边距）。
 * 卡片区按它定高，多出来的高度全给收藏区——收藏越多越该占地方。 */
#define UV_SETUP_CARD_H  404.0f

/* 卡片第二行："115200 · 8N1"。波特率 + 数据位 + 校验位字母 + 停止位，
 * 与串口领域写惯的 8N1 / 7E2 一致；1.5 停止位写作 "1.5"（偶尔四个字符，
 * 但仍比"8 位数据 / 1.5 位停止 / 无校验"短得多）。 */
static void uv_fav_summary(const cim_favorite *f, char *out, size_t cap) {
    int db = (f->data_bits >= 5 && f->data_bits <= 8) ? f->data_bits : 8;
    int sb = (f->stop_bits >= 0 && f->stop_bits <= 2) ? f->stop_bits : 0;
    snprintf(out, cap, "%d · %d%c%s", f->baud, db,
             uv_parity_code(uv_parity_value(f->parity)), k_stop_bits[sb]);
}

/* 描述里有多少个字符（UTF-8 码点，不是字节）。只用来判断"会不会被省略号截掉"，
 * 不需要精确，所以不引 ICU、不做归一化。 */
static int uv_text_chars(const char *s) {
    int n = 0;
    for (; s && *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

/* 描述里有没有实际内容（全空白等于没写）。保存按钮的可用状态与回车提交共用。 */
static bool uv_has_word(const char *s) {
    for (; s && *s; s++) if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return true;
    return false;
}

/* 把一张卡载入主页的四个字段。波特率顺手补进候选表，下拉才不会显示成"自定义…"。
 *
 * 同时记下"载入的就是这一组"：打开串口成功后据此把它提到最前（见 uv_port_start）。
 * 只记参数不记下标——下标会因为别处的增删而漂移，参数不会。 */
static void uv_fav_apply(cui_ctx *ui, uv_page *p, const cim_favorite *f) {
    int db = 3;
    for (int i = 0; i < (int)(sizeof k_data_bits / sizeof k_data_bits[0]); i++)
        if (atoi(k_data_bits[i]) == f->data_bits) { db = i; break; }
    p->setup_baud.rate = f->baud;
    p->setup_baud.text[0] = 0;          /* 别让上次的自定义草稿盖住新速率 */
    uv_baud_intern(f->baud);
    /* 同步写"上次用过的速率"：主页每帧都会把预填值对齐到它（uv_setup_baud_sync），
     * 不写的话下一帧就被换回去了——载入收藏等于没载入。这和在下拉里亲手挑一档
     * 是同一件事（那里也是立刻写），语义一致。 */
    cim_config_set_baud_last(f->baud);
    p->setup_data_bits = db;
    p->setup_stop_bits = f->stop_bits;
    p->setup_parity = f->parity;
    p->fav_loaded = true;
    p->fav_loaded_cfg = *f;
    cui_toast(ui, "已载入收藏", .description = f->desc, .duration = 3);
}

/* 保存对话框里的"保存"：去掉首尾空白再存——回车提交常常顺手带一个空格，
 * 只有空格的名字也不该存成一张点不开名的卡。成功返回 true（描述留在 fav_desc
 * 里，给调用点的轻提示用；下次打开对话框时统一清空）。 */
static bool uv_fav_save(uv_page *p) {
    char desc[CIM_CONFIG_FAVORITE_DESC_CAP];
    snprintf(desc, sizeof desc, "%s", p->fav_desc);
    char *s = desc;
    while (*s == ' ' || *s == '\t') s++;
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t')) s[--len] = 0;
    if (!len) return false;

    cim_favorite f;
    memset(&f, 0, sizeof f);
    snprintf(f.desc, sizeof f.desc, "%s", s);
    f.baud = uv_baud_rate(&p->setup_baud);
    f.data_bits = atoi(k_data_bits[p->setup_data_bits]);
    f.stop_bits = p->setup_stop_bits;
    f.parity = p->setup_parity;
    if (!cim_config_favorite_add(&f)) return false;
    snprintf(p->fav_desc, sizeof p->fav_desc, "%s", f.desc);   /* 提示里用去空白后的版本 */
    return true;
}

/* 描述输入气泡。**必须紧跟星标按钮构建**：cui_popover 的锚点是"上一个组件"，
 * 隔到收藏区之后调用就会锚到卡片上，弹出位置跑到下面去。
 *
 * 气泡内容是浮层根节点，不受外面滚动区的裁剪影响；回车等同"保存"。
 *
 * 返回值：0 = 没动作，1 = 已保存，2 = 取消。**关气泡与轻提示都留给调用点**：
 * 气泡内部已经把自己的 id 压进了作用域，在里面 cui_popover_close 同一个字符串
 * 会算成另一个 id，气泡就关不掉了（实测点了保存还留在原地）。 */
static int uv_fav_dialog(cui_ctx *ui, uv_page *p) {
    int act = 0;
    char line[64];
    uv_format_line(&p->setup_baud, p->setup_data_bits, p->setup_stop_bits,
                   p->setup_parity, line, sizeof line);
    cui_popover(ui, UV_FAV_DLG_ID, .placement = CUI_PLACE_BOTTOM_START, .width = 300) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                cui_text(ui, "收藏当前配置", .size = 13, .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            int r = cui_input(ui, UV_FAV_TEXT_ID, p->fav_desc, sizeof p->fav_desc,
                              .placeholder = "写一句描述，例如「设备 A 调试口」",
                              .autofocus = p->fav_focus, .clearable = true);
            p->fav_focus = false;       /* 只在打开那一帧抢焦点 */
            bool ok = uv_has_word(p->fav_desc);
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT,
                    .justify = CUI_JUSTIFY_END, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "取消", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM))
                    act = 2;
                if (cui_button(ui, "保存", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = !ok) ||
                    ((r & CUI_SUBMITTED) && ok)) {
                    if (uv_fav_save(p)) act = 1;
                }
            }
        }
    }
    return act;
}

/* 一张收藏卡：两行文字 + 右上角的 x。
 *
 * 版式照 cui_ai.c 的 cui_prompt_suggestions_ex：去掉了左边的图标，中间两行
 * （描述 / 参数摘要），右上角一个只带提示的 x（删除）。悬停上浮、按下回弹由
 * cui_card 的 hoverable 负责——和那些建议卡是同一套手感。
 *
 * x 的点击判定交给按钮自己：卡片在拿到 pressed 之前就返回了 clicked，
 * 按在 x 上时 pressed 是按钮，卡片这一帧不算被点（实测两件事不会同时发生，
 * 这里仍加一道 fav_delete 守卫，避免万一删掉又载入）。 */
static void uv_fav_card(cui_ctx *ui, uv_page *p, int index, const cim_favorite *f) {
    char summary[48];
    uv_fav_summary(f, summary, sizeof summary);
    char cid[40];
    snprintf(cid, sizeof cid, "uart.setup.fav.%d", index);

    cui_card_opts co;
    memset(&co, 0, sizeof co);
    co.id = cid;
    co.width = CUI_FILL;
    co.dir = CUI_ROW;
    co.align = CUI_ALIGN_START;
    co.gap = 6;
    co.pad_x = 6;
    co.pad_y = 3;
    co.radius = 8;               /* 紧凑网格：比主题的 18 收一大圈，别让圆角吃掉内容 */
    co.hoverable = true;
    /* 卡片在滚动区里：上浮 2 点会被裁剪，看起来像上边框被切了一刀。
     * 悬停反馈改由阴影与边框承担（elevation_alpha 仍随 hover 走）。 */
    co.no_lift = true;
    bool clicked = cui_card_begin(ui, &co);
    /* 每张卡一个作用域：x 的 id 是「图标 + 提示」，不隔开的话五张卡的 x 算同一个
     * 控件（实测点第一张的 x，删掉的是最后一张——点击被最后绘制的那个消费了）。 */
    cui_push_id(ui, cid);
    /* 卡片宽度随窗口变，长描述会被省略号截掉——被截掉的可能正是区分两张卡的那半句。
     * 挂一条完整提示（短描述不挂，免得每次悬停都弹出与卡上一模一样的字）。 */
    if (uv_text_chars(f->desc) > 18) {
        char tip[CIM_CONFIG_FAVORITE_DESC_CAP + 56];
        snprintf(tip, sizeof tip, "%s\n%s", f->desc, summary);
        cui_tooltip(ui, tip);
    }
    {
        /* 两行文字的行高默认 1.45，12/11 号在卡片里各占 22 点——上下留白全靠行框
         * 撑着，卡片看上去很"松"。收到 1.15：字形本身约 1.0，还有一点呼吸。 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 0) {
            cui_text(ui, f->desc, .width = CUI_FILL, .size = 12, .line_height = 1.15f,
                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);
            cui_text(ui, summary, .width = CUI_FILL, .size = 11, .line_height = 1.15f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
        if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .pad = 2,
                            .variant = CUI_BUTTON_GHOST, .tooltip = "删除"))
            p->fav_delete = index;
    }
    cui_pop_id(ui);
    cui_card_end(ui);

    if (clicked && p->fav_delete != index) uv_fav_apply(ui, p, f);
}

/* 卡片区：标题行 + 自适应网格（放不下就换行，超出高度自己滚）。
 * 点 x 的删除推迟到整片画完之后：一边遍历一边改表，下标的含义会当场变掉。 */
static void uv_favorites(cui_ctx *ui, uv_page *p) {
    int n = cim_config_favorite_count();

    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, "收藏", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        if (n > 0) {
            char cnt[16];
            snprintf(cnt, sizeof cnt, "%d", n);
            cui_text(ui, cnt, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
        cui_spacer(ui);
        if (n > 0)
            cui_text(ui, "点击卡片载入参数", .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    }

    p->fav_delete = -1;
    cui_scroll(ui, .id = "uart.setup.favs", .width = CUI_FILL, .height = CUI_FILL) {
        if (n <= 0) {
            cui_text(ui, "还没有收藏。点「打开串口」左边的星标，可以把当前参数存成一张卡片。",
                     .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
        } else {
            /* min_column_width：窄窗口一列、宽窗口最多五列；卡片自己填满列宽 */
            cui_box(ui, .width = CUI_FILL, .dir = CUI_GRID, .columns = 5,
                    .min_column_width = 180, .gap = 6) {
                for (int i = 0; i < n; i++) {
                    const cim_favorite *f = cim_config_favorite_at(i);
                    if (f) uv_fav_card(ui, p, i, f);
                }
            }
        }
    }

    if (p->fav_delete >= 0) {
        if (cim_config_favorite_remove(p->fav_delete))
            cui_toast(ui, "已删除收藏", .duration = 2);
        p->fav_delete = -1;
    }
}

static void uv_draw_setup(cui_ctx *ui, uv_page *p) {
    /* 先对齐预填的波特率：别的实例可能刚连上设备/改了速率，本帧就要显示新值。
     * 每帧一次是两次字段读 + 一次哈希，比"记一个标志等谁清"简单也不出错。 */
    uv_setup_baud_sync(ui, p);

    int n = uv_port_choices(p, NULL);
    if (p->setup_port < 0 && n > 0) p->setup_port = 0;
    if (p->setup_port >= n) p->setup_port = n > 0 ? 0 : -1;
    bool no_port = n <= 0;
    int free_slot = -1;
    for (int i = 0; i < UV_MAX_PORTS; i++) if (!p->slots[i].used) { free_slot = i; break; }

    /* 主页是标签条上的第一页，标签上没有 x（no_close）：任何时候都关不掉，
     * Ctrl+W 也不会把它收起来——它是"再打开一路串口"的唯一入口。
     *
     * 纵向分两段：卡片按自然高度、收藏吃剩下。上段被拖矮（或窗口只有最小高度）
     * 时两段都放不下，所以各自套一层滚动区：宁可滚一下，也要让"打开串口"够得着
     * ——那是这一页唯一的入口，被裁掉就等于没法用。
     *
     * 高度用**上一帧**的容器矩形算（和分隔条同一套做法）：容器高度由外层给，
     * 比"卡片高 + 收藏高"推算稳；首帧拿不到就按视口估一次，下一帧即修正。 */
    float avail = cui_get_rect(ui, cui_make_id(ui, UV_SETUP_PAGE_ID)).h;
    if (avail <= 0) avail = cui_viewport_size(ui).y - 80.0f;
    float inner = avail - 40.0f;                 /* 上下各 20 点内边距 */
    float top_h = inner - UV_FAV_MIN_H - 12.0f;  /* 12 是两段之间的间距 */
    if (top_h > UV_SETUP_CARD_H) top_h = UV_SETUP_CARD_H;
    if (top_h < 96.0f) top_h = 96.0f;            /* 卡片区再挤也留一行半 */

    cui_column(ui, .id = UV_SETUP_PAGE_ID, .width = CUI_FILL, .height = CUI_FILL,
               .pad = 20, .gap = 12) {
        cui_scroll(ui, .id = "uart.setup.card", .width = CUI_FILL, .height = CUI_PX(top_h)) {
            cui_column(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                cui_card(ui, .width = CUI_FILL, .max_width = 380, .pad = 18, .gap = 12) {
                    /* 标题行：图标 + 两行文字 + 右侧刷新 */
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_PX(40), .height = CUI_PX(40),
                                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER,
                                   .bg = CUI_COLOR_ACCENT_SUBTLE, .radius = 10) {
                            cui_icon(ui, CUI_CODICON_PLUG, 20, CUI_COLOR_ACCENT);
                        }
                        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                            cui_text(ui, "串口连接", .size = 15, .color = CUI_COLOR_FOREGROUND);
                            cui_text(ui, "选择设备与通信参数后打开", .size = 12,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                        }
                        if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                            .tooltip = "重新枚举串口设备")) {
                            uv_refresh_ports(p, true);
                        }
                    }

                    cui_separator(ui);

                    if (no_port) {
                        cui_text(ui, "未发现串口设备", .width = CUI_FILL, .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_text(ui, "接上设备后会自动出现在这里；也可以点右上角的刷新重新枚举。",
                                 .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                    } else {
                        uv_field(ui, "串口设备", "uart.setup.port", p->choices, n, &p->setup_port, false);
                        /* 首页改波特率也算"用了一次这个速率"：下次打开（哪怕换了设备）就照它来，
                         * 别的实例的主页也跟着变。只有真提交了才记，展开又收起不会写盘。 */
                        if (uv_baud_field(ui, "波特率", UV_SETUP_BAUD_ID, &p->setup_baud, false))
                            cim_config_set_baud_last(uv_baud_rate(&p->setup_baud));
                        uv_field(ui, "数据位", "uart.setup.data_bits", k_data_bits,
                                 (int)(sizeof k_data_bits / sizeof k_data_bits[0]), &p->setup_data_bits, false);
                        uv_field(ui, "停止位", "uart.setup.stop_bits", k_stop_bits,
                                 (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]), &p->setup_stop_bits, false);
                        uv_field(ui, "校验位", "uart.setup.parity", k_parities,
                                 (int)(sizeof k_parities / sizeof k_parities[0]), &p->setup_parity, false);
                    }

                    /* 星标 + 打开串口：收藏是"打开"的辅助动作，摆在它左边、
                     * 同一行里，不抢主按钮的宽度。 */
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        if (cui_icon_button(ui, CUI_ICON_STAR, .size = CUI_SIZE_MD,
                                            .variant = CUI_BUTTON_OUTLINE,
                                            .tooltip = "收藏当前参数\n把这一组速率与格式存成卡片")) {
                            p->fav_desc[0] = 0;
                            p->fav_focus = true;
                            cui_popover_toggle(ui, UV_FAV_DLG_ID);
                        }
                        /* 紧跟着星标：气泡的锚点就是它。关闭与提示写在这里——
                         * 气泡自己的 id 作用域里 close 不到它。 */
                        int fav_act = uv_fav_dialog(ui, p);
                        if (fav_act) {
                            cui_popover_close(ui, UV_FAV_DLG_ID);
                            if (fav_act == 1)
                                cui_toast(ui, "已收藏", .description = p->fav_desc, .duration = 3);
                        }

                        if (cui_button(ui, "打开串口", .variant = CUI_BUTTON_PRIMARY,
                                       .icon = CUI_CODICON_PLUG, .width = CUI_FILL,
                                       .disabled = no_port || free_slot < 0)) {
                            uv_port_start(ui, p);
                        }
                    }
                }
            }
        }

        uv_favorites(ui, p);
    }
}

/* ------------------------------------------------------------------------ */
/* 标签页：一路串口的接收日志                                                 */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* 日志正文的右键菜单                                                        */
/* ----------------------------------------------------------------------------
 *  逻辑照搬 src/logview 的 lv_context_menu：正文是自绘画布（cui_canvas），内部
 *  没有子控件可以命中，所以不能用 cui_context_menu 的"右键落在上一个组件上"
 *  判定。做法是：
 *
 *      ① 用正文组件的**上一帧矩形**（cui_get_rect）当命中区域，由 uv_draw_port
 *         记录本帧右键落在哪一路（p->ctx_hit_slot）；
 *      ② 本帧刚按下右键且指针在里面 → cui_context_menu_open_at 定位到鼠标；
 *      ③ 之后每帧 cui_context_menu_begin_at 填项（点外面、Esc、选完一项都
 *         由 CUI 自己收起菜单）。
 *
 *  菜单必须在标签页正文**之外**画：浮动层的 id 会带上当前 id 作用域，如果放在
 *  正文里，每换一页就各有一份菜单，切走之后就收不掉了。所以这里在页面作用域
 *  统一定位、填充、分派一次。
 *
 *  菜单项与日志页一致：复制（无选区时禁用）、查找、展开查找结果（无命中时禁用）、
 *  分隔线、打开原始日志/在资源管理器里定位、分隔线、滚动到顶部、滚动到底部。
 *  滚动两项固定放在最下面：它们属于"看"的收尾动作，夹在打开入口中间会把
 *  常用项推得更远。 */
static void uv_context_menu(cui_ctx *ui, uv_page *p) {
    /* 绑定的视图已经销毁（标签页被 × 关掉）：菜单里的"复制/滚动"没有对象了 */
    if (p->ctx_view) {
        bool alive = false;
        for (int i = 0; i < UV_MAX_PORTS; i++)
            if (p->slots[i].used && p->slots[i].view == p->ctx_view) alive = true;
        if (!alive) {
            cui_popover_close(ui, UV_CTX_ID);
            p->ctx_view = NULL;
        }
    }

    if (p->ctx_hit_slot >= 0) {
        uv_port *hit = &p->slots[p->ctx_hit_slot];
        if (hit->used && hit->view) {
            /* 在另一路日志上右键：菜单讲的已经是另一份正文，收掉旧的再定位 */
            if (p->ctx_view && p->ctx_view != hit->view) cui_popover_close(ui, UV_CTX_ID);
            cui_vec2 m = cui_mouse_pos(ui);
            cui_context_menu_open_at(ui, UV_CTX_ID, m.x, m.y);
            p->ctx_view = hit->view;
        }
    }
    if (!cui_context_menu_begin_at(ui, UV_CTX_ID)) return;

    uv_port *a = NULL;
    if (p->ctx_view)
        for (int i = 0; i < UV_MAX_PORTS; i++)
            if (p->slots[i].used && p->slots[i].view == p->ctx_view) a = &p->slots[i];
    if (!a) { cui_context_menu_end(ui); return; }

    /* 选区判定：anchor 与 caret 都来自组件，交互产生的选区一定落在字素边界上，
     * 这里只比较两个值，不需要知道边界在哪 */
    cui_logview_view_state st;
    memset(&st, 0, sizeof st);
    cui_logview_view_get_state(a->view, &st);
    bool has_selection = st.anchor != st.caret;

    if (cui_menu_item(ui, "复制", .icon = CUI_CODICON_COPY, .shortcut = "Ctrl+C",
                      .disabled = !has_selection)) {
        cui_logview_status cs = cui_logview_view_copy(a->view);
        if (cs == CUI_LOGVIEW_OK || cs == CUI_LOGVIEW_PENDING) uv_msg_at(p, a->slot, "已复制选中内容");
        else if (cs == CUI_LOGVIEW_LIMIT)                      uv_msg_at(p, a->slot, "选区超过单次复制上限");
        else                                                   uv_msg_at(p, a->slot, "复制失败（%d）", (int)cs);
    }
    if (cui_menu_item(ui, "查找", .icon = CUI_CODICON_SEARCH, .shortcut = "Ctrl+F")) {
        /* 与 Ctrl+F 同一条路径：有选区时后台读入选区填进查询框并开始搜索，
         * 没有选区时只展开查找栏 */
        cui_logview_view_search_open_selection(a->view);
        uv_msg_at(p, a->slot, "查找");
    }
    /* 展开结果面板：与"在命中上 Ctrl+点击"完全同一效果，只是锚点取最近匹配，
     * 不需要用户先把鼠标移到某条命中上。没有有效条件/还没命中时置灰。
     * 快捷键栏写"Ctrl+单击"：它组合的是鼠标不是按键，所以不进 cui_shortcut，
     * 只在菜单里把这个手势说明白。 */
    if (cui_menu_item(ui, "展开查找结果", .icon = CUI_CODICON_LIST_UNORDERED,
                      .shortcut = "Ctrl+单击",
                      .disabled = !cui_logview_view_search_peek_ready(a->view))) {
        if (cui_logview_view_search_peek(a->view) == CUI_LOGVIEW_OK)
            uv_msg_at(p, a->slot, "已展开最近匹配附近的结果");
        else
            uv_msg_at(p, a->slot, "没有可展开的查找结果");
    }

    cui_menu_separator(ui);

    /* 显示可以跟不上，但原始字节一定在文件里。给用户两个直达入口：
     * 打开这份原始日志本身，或在资源管理器里定位它（选中文件，方便复制/删除）。
     * 这两项放中间：滚动是浏览动作，翻到菜单最下面当"收尾"，与阅读顺序一致。 */
    if (cui_menu_item(ui, "使用默认文件编辑器打开", .icon = CUI_CODICON_FILE,
                      .disabled = !a->raw.path_w[0])) {
        ShellExecuteW(NULL, L"open", a->raw.path_w, NULL, NULL, SW_SHOWNORMAL);
    }
    if (cui_menu_item(ui, "在文件资源管理器中显示", .icon = CUI_CODICON_FOLDER,
                      .disabled = !a->raw.path_w[0])) {
        uv_reveal_path(a->raw.path_w);
    }

    cui_menu_separator(ui);

    /* 顶部：reveal(0) 让后台从文件头重排；底部：reveal(末尾, tail) 直接切到
     * "持续跟随末尾"，两处都不依赖已缓存的范围，大文件同样一步到位 */
    if (cui_menu_item(ui, "滚动到顶部", .icon = CUI_CODICON_ARROW_UP)) {
        cui_logview_view_reveal(a->view, 0, false);
        uv_msg_at(p, a->slot, "已滚动到顶部");
    }
    if (cui_menu_item(ui, "滚动到底部", .icon = CUI_CODICON_ARROW_DOWN)) {
        cui_logview_view_reveal(a->view, UINT64_MAX, true);
        uv_msg_at(p, a->slot, "已滚动到底部");
    }

    cui_context_menu_end(ui);
}

static void uv_draw_port(cui_ctx *ui, uv_page *p, uv_port *a) {
    /* 标签页的正文里只放接收日志：发送区已经搬到页面中段的功能面板（一路串口
     * 只有一份发送选项，跟着标签跑比每个标签各带一条发送条更省地方，也不会出现
     * "在 A 标签输入、点 B 标签的发送"这种错位）。 */
    if (a->view) {
        char lid[48];
        snprintf(lid, sizeof lid, "uart.log.%d", a->slot);
        /* 右键命中用**上一帧**矩形判定（与 CUI 内部命中测试同一套规则），
         * 本帧矩形要等绘制提交之后才拿得到。菜单本身在正文之外画，
         * 这里只记下"落在哪一路"。 */
        cui_rect body = cui_get_rect(ui, cui_make_id(ui, lid));
        cui_vec2 m = cui_mouse_pos(ui);
        if (cui_mouse_clicked(ui, CUI_MOUSE_RIGHT) &&
            m.x >= body.x && m.x < body.x + body.w &&
            m.y >= body.y && m.y < body.y + body.h)
            p->ctx_hit_slot = a->slot;
        cui_logview_view_draw(ui, lid, a->view, CUI_FILL, CUI_FILL);
    } else {
        cui_text(ui, "日志视图不可用", .width = CUI_FILL,
                 .color = CUI_COLOR_TEXT_SECONDARY);
    }
}

/* ============================================================================
 *  功能面板：单条发送 / 多条发送
 * ----------------------------------------------------------------------------
 *  这一段是页面中段那块（上下分栏的下半段），**只在某一路上打开时才存在**。
 *  它像"工具栏 + 编辑区"：
 *
 *      单条发送 │ 多条发送                    ← cui_tabs（页签 0 / 1）
 *      ┌──────────────────────────────────┐
 *      │ 待发送文本（等宽多行，Ctrl+Enter）│   ← 填满剩余高度
 *      └──────────────────────────────────┘
 *      ☐Hex编码 ☐Esc转义 追加[CRLF▾] ┃ ☐定时发送 [1000]ms ┃
 *             Tx:0 B（撑开、居中）      ┃ ☐RTS ☐DTR ┃ [➤ 发送]
 *
 *  为什么发送选项是**每一路串口一份**、而不是全局一份：同一个程序里 COM3 接的是
 *  单片机（要 HEX + CRLF），COM5 接的是 GPS（要 ASCII + LF）。选项跟着面板走，
 *  切换标签就是切换那一路的发送习惯，不需要每次重新勾。页签与上下比例同理——
 *  每个串口页面各有一套，互相独立。
 *
 *  谁在画由 uartview_page_draw 决定：只有 uv_active_port() 拿到具体那一路时，
 *  中段（连同分隔条）才会被建出来。停在首页时这里根本没有调用点。
 * ==========================================================================*/

/* 周期的毫秒数：输入框是自由文本，只认 10..600000，写坏了按 1 秒算。
 * 不在这里回写输入框——用户还在打字（"100" 后面还要补个 0）时改他的文本会把
 * 光标顶走；真正生效的永远是夹过范围的值。 */
static int uv_period_ms(const uv_port *a) {
    char *end = NULL;
    long v = strtol(a->period, &end, 10);
    if (end == a->period || v <= 0) return 1000;
    if (v < UV_PERIOD_MIN) v = UV_PERIOD_MIN;
    if (v > UV_PERIOD_MAX) v = UV_PERIOD_MAX;
    return (int)v;
}

/* 用户刚勾上"定时发送"时把周期当回事地校验一次：空 / 0 落成默认 1 秒（并回写，
 * 下一次打开看到的就是它）；越界直接拒绝——勾不上去，状态栏说明范围。与
 * uv_period_ms 的"宽容夹取"不同：那里是计时器每帧读的，不能因为用户正打到一半
 * 就停掉发送；这里是用户按下的那一下，该拦就拦。 */
static bool uv_period_accept(uv_page *p, uv_port *a) {
    char *end = NULL;
    long v = strtol(a->period, &end, 10);
    if (end == a->period || v <= 0) {
        snprintf(a->period, sizeof a->period, "%s", UV_PERIOD_DEFAULT);
        return true;
    }
    if (v < UV_PERIOD_MIN || v > UV_PERIOD_MAX) {
        uv_note(a, "周期必须在 %d – %d ms 之间（现在是 %ld）",
                  UV_PERIOD_MIN, UV_PERIOD_MAX, v);
        return false;
    }
    return true;
}

/* 把这一帧面板上的值推给配置。cim_config_set_send_single 自己逐字节比对，
 * 没变就什么都不做，所以每帧调没有代价；真正的写盘由配置模块去抖（0.6 秒）。
 * 放在 uv_draw_single_send 的末尾：那时这一帧的输入都已经处理完了。 */
static void uv_send_persist(const uv_port *a) {
    cim_send_state s;
    memset(&s, 0, sizeof s);
    snprintf(s.text, sizeof s.text, "%s", a->send);
    s.cr_index = a->cr_index;
    s.period_ms = uv_period_ms(a);
    s.hex = a->hex_send;
    s.esc = a->esc_send;
    s.rts = a->rts;
    s.dtr = a->dtr;
    cim_config_set_send_single(&s);
}

/* RTS / DTR：点一下立刻写线路。写失败就不改 a->rts/a->dtr，下一帧那个勾自己
 * 退回去——界面上的勾永远等于线路的真实电平，不会"看起来置了其实没置"。
 *
 * 反馈走 uv_note（面板里 Tx 后面那一段），不上状态栏：它是这一路串口的操作，
 * 与"已发送 N B"是同一类话，混进全窗口共用的状态栏就分不清是谁的了。 */
static void uv_set_line(uv_port *a, bool rts, bool on) {
    if (!a->serial) return;         /* 调用前已用 disabled 拦住，这里只兜底 */
    BOOL ok = rts ? win_serial_write_rts(a->serial, on ? TRUE : FALSE)
                  : win_serial_write_dtr(a->serial, on ? TRUE : FALSE);
    if (!ok) {
        uv_note(a, "设置 %s 失败（系统错误 %lu）", rts ? "RTS" : "DTR",
                (unsigned long)win_serial_get_last_error(a->serial));
        uv_evt(a, UV_LVL_WARN, UV_CAT_CFG, "设置 %s=%d 失败：系统错误 %lu",
               rts ? "RTS" : "DTR", on ? 1 : 0,
               (unsigned long)win_serial_get_last_error(a->serial));
        return;
    }
    if (rts) a->rts = on; else a->dtr = on;
    uv_note(a, "%s 已置 %d", rts ? "RTS" : "DTR", on ? 1 : 0);
    /* 电平变更是排查"对面怎么突然发不了"的常见线索（DTR 掉了，有的板子会复位），
     * 值得单独留一行。 */
    uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "%s → %s", rts ? "RTS" : "DTR", on ? "高" : "低");
}

/* ── 文本 ⇄ 十六进制 ─────────────────────────────────────────────────────
 * Hex 勾选框不只是"发送时怎么解释"，它同时也是一次转换：勾上就把输入框里的
 * 文本按字节换成 "41 42"，取消就换回文本。所以两个方向都要能失败——文本太长
 * 塞不下、十六进制串写得不成样子、字节不是可打印字符，这些都弹一条提示并保持
 * 原状（勾选框读的是 a->hex_send，没改它界面就自己退回去了）。
 *
 * 原地转换，不用临时缓冲：转 hex 是变长，从后往前写就不会盖到还没读的字节。 */

static const char k_hex_digits[] = "0123456789ABCDEF";

/* 文本本身已经是一串十六进制字节了吗（"41 42" / "AABB" / "0x41,0x42"）。
 *
 * 勾选时先问这一句：用户手打了一串十六进制、再点"Hex编码"表示"按字节发"，
 * 这时候把 "41 42" 再转一遍成 "34 31 20 34 32" 显然不是他要的。判不出来
 * （有非十六进制字符、位数为奇数…）就当普通文本，照常转换。 */
static bool uv_text_looks_hex(const char *text) {
    static unsigned char scratch[UV_SEND_CAP / 2];
    size_t n = 0;
    char err[64];
    while (*text == ' ' || *text == '\t') text++;
    if (!*text) return false;
    if (!uv_parse_hex(text, scratch, sizeof scratch, &n, err, sizeof err)) return false;
    return n > 0;
}

/* 文本 → "41 42 43"。空文本算成功（没什么可转的）。 */
static bool uv_text_to_hex(char *buf, size_t cap, char *err, size_t err_cap) {
    size_t n = strlen(buf);
    if (n == 0) return true;
    if (n * 3 - 1 + 1 > cap) {
        snprintf(err, err_cap, "文本有 %zu 字节，转成十六进制放不下（上限 %zu 字节）",
                 n, (cap - 1) / 3);
        return false;
    }
    size_t out = n * 3 - 1;          /* "AA BB"：每字节 3 个字符，末尾不带空格 */
    buf[out] = 0;
    for (size_t i = n; i-- > 0;) {
        unsigned char b = (unsigned char)buf[i];
        buf[i * 3] = k_hex_digits[b >> 4];
        buf[i * 3 + 1] = k_hex_digits[b & 0x0F];
        if (i + 1 < n) buf[i * 3 + 2] = ' ';
    }
    return true;
}

/* "41 42 43" → 文本。只接受可打印的 ASCII 与 \t\r\n：其余字节转回文本要么看不见，
 * 要么会被当成控制字符再发一遍，不如直接说"转不了"。 */
static bool uv_hex_to_text(char *buf, size_t cap, char *err, size_t err_cap) {
    unsigned char bytes[UV_SEND_CAP / 2];
    size_t n = 0;
    if (!uv_parse_hex(buf, bytes, sizeof bytes, &n, err, err_cap)) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = bytes[i];
        if (b != '\t' && b != '\r' && b != '\n' && (b < 0x20 || b > 0x7E)) {
            snprintf(err, err_cap, "第 %zu 个字节是 %02X，不是可打印字符", i + 1, b);
            return false;
        }
    }
    if (n + 1 > cap) {
        snprintf(err, err_cap, "转回文本后超过 %zu 字节上限", cap - 1);
        return false;
    }
    memcpy(buf, bytes, n);
    buf[n] = 0;
    return true;
}

/* 编码与追加：两个页签共用（它们描述的是"这段文本怎么变成字节"，与单条还是
 * 多条无关）。Hex 与 Esc 是**互斥**的：勾一个就把另一个取消——同时勾上没法解释
 * （十六进制串里再解 `\r`？），互斥比置灰更好懂，点一下就能换过去。 */
static void uv_draw_encoding(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
    (void)p;
    /* 进入时的编码/换行：两个勾选框与下拉都可能改它，末尾统一比一次，只在真的
     * 变了时记一行——中途失败（转不成十六进制）本来就没改，不该留痕。 */
    int enc_before = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    int cr_before = a->cr_index;
    bool hex = a->hex_send;
    if (cui_checkbox(ui, "Hex编码", &hex, .disabled = !live,
                     .description = NULL, .gap = UV_CHECK_GAP)) {
        char err[128];
        if (hex && !a->hex_send) {
            /* 勾上：文本 → 十六进制。已经是一串十六进制就不动它（见 uv_text_looks_hex） */
            if (uv_text_looks_hex(a->send)) {
                a->hex_send = true;
                a->esc_send = false;
                uv_note(a, "输入框里已经是十六进制，没有改写");
            } else if (uv_text_to_hex(a->send, sizeof a->send, err, sizeof err)) {
                a->hex_send = true;
                a->esc_send = false;
                uv_note(a, "已把文本转成十六进制");
            } else {
                cui_toast(ui, "转不成十六进制", .description = err,
                          .tone = CUI_TONE_DANGER, .duration = 4);
            }
        } else if (!hex && a->hex_send) {
            /* 取消：十六进制 → 文本。失败就留在 hex 态，文本不动 */
            if (uv_hex_to_text(a->send, sizeof a->send, err, sizeof err)) {
                a->hex_send = false;
            } else {
                cui_toast(ui, "十六进制格式有误", .description = err,
                          .tone = CUI_TONE_DANGER, .duration = 4);
            }
        } else {
            a->hex_send = hex;
        }
    }
    cui_tooltip(ui, "把输入框里的文本换成十六进制；再点一次换回文本");

    bool esc = a->esc_send;
    if (cui_checkbox(ui, "Esc转义", &esc, .disabled = !live,
                     .description = NULL, .gap = UV_CHECK_GAP)) {
        a->esc_send = esc;
        if (esc) a->hex_send = false;
    }

    /* 「追加」用面板里的紧凑下拉（cui_compact_select）：底色、边框、字号都跟着
     * 普通控件走，26 点高，和旁边的小控件齐平。不用 .width：让它按当前值
     * （"CRLF"/"无"）自己量，几项之间最多差十来个点，右边的 Tx 是撑开的，
     * 这点变化被它吃掉，不会推着整行跳。 */
    char sid[48];
    snprintf(sid, sizeof sid, "uart.send.cr.%d", a->slot);
    int cr = a->cr_index;
    if (cui_compact_select(ui, sid, k_cr_items, UV_CR_COUNT, &cr,
                           .label = "追加", .disabled = !live, .height = UV_ROW_CTRL_H,
                           .tooltip = "发送内容末尾追加的换行方式"))
        a->cr_index = cr;

    int enc_after = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    if (enc_after != enc_before)
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "编码方式 %s → %s",
               uv_evt_enc_name(enc_before), uv_evt_enc_name(enc_after));
    if (a->cr_index != cr_before)
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "追加换行 %s → %s",
               uv_evt_cr_name(cr_before), uv_evt_cr_name(a->cr_index));
}

/* 单条发送：上面一个大输入框，下面一行选项 + 发送按钮。
 *
 * 输入框是**无框**的：四周那道圆角边框在这里只会把它切成一张卡片，和上方的日志
 * 区、下方的一排小控件都不搭；下限也只给一行字的高度，面板被拖矮时它跟着缩，不
 * 会硬占着三行不动（min_height = -1，见 cui_input_opts）。 */
static void uv_draw_single_send(cui_ctx *ui, uv_page *p, uv_port *a) {
    bool live = a->serial != NULL;
    char tid[48], pid[48], tx[64];
    snprintf(tid, sizeof tid, "uart.send.single.%d", a->slot);
    snprintf(pid, sizeof pid, "uart.send.period.%d", a->slot);

    cui_textarea(ui, tid, a->send, sizeof a->send,
                 .height = -1, .font = CUI_FONT_MONO,
                 .borderless = true, .min_height = -1,
                 .placeholder = live ? "输入要发送的内容，Ctrl+Enter 发送"
                                     : "串口已关闭，打开后可在这里输入",
                 .disabled = !live);
    /* 输入框里的回车是换行，所以发送单独占一个组合键：焦点在它身上才认，
     * 免得在别处按 Ctrl+Enter 也发一条。 */
    if (live && cui_focused_id(ui) == cui_make_id(ui, tid) &&
        cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_ENTER))
        uv_send_now(p, a);

    /* 一行的分工：左边是「怎么发」（编码、追加、定时），右边是「线怎么摆」和
     * 发送按钮，中间的 Tx 撑开并居中——它是这一路的读数，不属于任何一边。
     * 两边的东西各靠各的边，读数就落在中间那段空白里，也不会因为左右控件
     * 长短不同而左右乱跳。间距收到 8：这一行控件多，10 点攒下来能省出半格。 */
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
            .align = CUI_ALIGN_CENTER) {
        uv_draw_encoding(ui, p, a, live);
        cui_separator(ui);

        /* 定时发送：勾上就把第一次排到下一帧（立刻发一遍，用户马上看到结果），
         * 之后按周期重复。真正的计时在 uartview_page_tick 里，与这一页画不画
         * 无关——切到日志页照样在发。
         * 勾不上去的只有一种：周期越界。那时 a->timed_send 不动，这个勾下一帧
         * 自己退回去，状态栏说清范围——与"点了没反应"比起来，用户至少知道原因。 */
        bool timed = a->timed_send;
        if (cui_checkbox(ui, "定时发送", &timed, .disabled = !live,
                         .gap = UV_CHECK_GAP)) {
            if (timed && !uv_period_accept(p, a)) {
                /* 周期不合法：保持停止 */
            } else {
                a->timed_send = timed;
                a->next_send_tick = timed ? 1 : 0;
                uv_note(a, timed ? "开始定时发送：%d ms" : "已停止定时发送",
                          uv_period_ms(a));
                /* 定时发送逐条写事件会把日志刷成流水（见 uv_send_ex），所以开始/
                 * 停止这两条边界必须记：事后要能从日志里看出"那段时间在自动发"。 */
                uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, timed ? "开始定时发送：%d ms" : "停止定时发送",
                       uv_period_ms(a));
            }
        }
        /* 周期：跑起来就锁住。定时发送开着的时候改周期没有意义——下一次是几毫秒
         * 后已经在计时了；要换节奏先停、改、再开，跟参考实现一致。 */
        int pr = cui_input(ui, pid, a->period, sizeof a->period,
                           .suffix = "ms", .size = CUI_SIZE_SM, .width = CUI_PX(74),
                           .height = UV_ROW_CTRL_H, .digits_only = true, .pad_x = 6,
                           .read_only = a->timed_send,
                           .disabled = !live);
        if ((pr & CUI_SUBMITTED) && !a->timed_send) uv_period_accept(p, a);
        cui_tooltip(ui, "定时发送的周期：10 – 600000 毫秒（只能是数字，发送中不可改）");

        cui_separator(ui);
        snprintf(tx, sizeof tx, "Tx:%llu B", a->tx_total);
        /* 撑开 + 居中：CUI_GROW(1) 吃掉这一行剩下的宽度，两边的组被挤到两端。
         * 发送的反馈紧跟在读数后面（"Tx:7 B · 已发送 7 B"），整组一起居中——
         * 它是"这一路刚发了什么"，属于这一格，不该跑到窗口底部的公共状态栏去。 */
        cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_text(ui, tx, .size = 12, .nowrap = true, .tabular = true,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            if (uv_note_shown(a)) {
                cui_text(ui, "·", .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_MUTED);
                cui_text(ui, a->io_note, .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }

        cui_separator(ui);
        bool rts = a->rts;
        if (cui_checkbox(ui, "RTS", &rts, .disabled = !live,
                         .description = NULL))
            uv_set_line(a, true, rts);
        bool dtr = a->dtr;
        if (cui_checkbox(ui, "DTR", &dtr, .disabled = !live,
                         .description = NULL))
            uv_set_line(a, false, dtr);

        cui_separator(ui);
        /* 发送：带状态的按钮。写串口是同步的、几毫秒就完，所以按钮自己占住
         * 一个最短可见时长转那一圈（见 uv_send_now）；转的时候点它无效——
         * cui_status_button 只在 IDLE 状态下返回 true。
         * 忙碌期只换图标（转圈的环），文字仍是"发送"：换字会让按钮宽度变、
         * 整行跟着跳，而且"发送中"四个字也不比一个转圈说得更清楚。 */
        cui_status st = CUI_STATUS_IDLE;
        ULONGLONG now = GetTickCount64();
        if (a->send_busy) {
            if (now >= a->send_busy_until) a->send_busy = false;
            else st = CUI_STATUS_BUSY;
        }
        if (cui_status_button(ui, "发送", st,
                              .icon = CUI_CODICON_SEND,
                              .variant = CUI_BUTTON_PRIMARY,
                              .size = CUI_SIZE_SM,
                              .height = UV_SEND_BTN_H,
                              .busy_label = "发送",
                              .disabled = !live))
            uv_send_now(p, a);
    }
    /* 这一帧的值全部到齐了：推给配置（没变就是一次 memcmp）。 */
    uv_send_persist(a);
}

/* 指令条的尺寸。一行里塞了七个控件，任何一处留白都会被放大成"空"：行内间距 4、
 * 行间 3、上下 2、左右 6/4——比组件默认（10/6/10/14/8）紧一档。一行 30 点高
 * （24 点控件 + 上下各 2 点 + 边框），加上行间 3 点，四条才占 130 点。 */
#define UV_MULTI_GAP      4.0f
#define UV_MULTI_ROW_GAP  3.0f
#define UV_MULTI_PAD_Y    2.0f
#define UV_MULTI_PAD_L    6.0f
#define UV_MULTI_PAD_R    4.0f
/* 备注列宽：**按文字量算**，不是固定值。空的时候只留"备注"两个字加内边距那么宽
 * （40 点）——它现在是一段灰字、没有底色，撑到 72 会在右边空出一大截，看着像
 * 和后面的下拉断开了。有字之后按文字自己长，上限 300 点：备注字段本身只有 64
 * 字节，21 个汉字约 280 点，到这儿都能整句显示；再长就省略号（那已经是段落了）。 */
#define UV_MULTI_NOTE_MIN_W  40.0f
#define UV_MULTI_NOTE_MAX_W  300.0f
/* 备注的字号与左右内边距。字号要和行内其它控件一致（12），内边距比输入框的 6
 * 略窄——它是一段说明文字，不该像字段那样缩进。 */
#define UV_MULTI_NOTE_SIZE   12.0f
#define UV_MULTI_NOTE_PAD    5.0f
/* 量出来的宽度多留 4 点：光标停在末尾时那一竖要有地方站，不然最后一笔会被框沿
 * 压住；字体 hinting 也可能让实测宽度比排版宽度差一点点。 */
#define UV_MULTI_NOTE_EXTRA  4.0f
/* 这一行控件的圆角：和同排的紧凑下拉（6）齐平。默认的 10 在 24 点高的控件上
 * 就是半个胶囊，一排里几个胶囊连着看很像一整条。 */
#define UV_MULTI_RADIUS      6.0f

static const char *const k_enc_items[] = { "ASCII", "HEX", "ESC" };

/* 备注的宽度：静息态与编辑态用**同一个**公式算——文字宽 + 左右内边距 + 光标位，
 * 夹在 72..300 之间。两态宽度必须一样，否则点进编辑的那一帧整行都会挪一下
 * （备注变宽 → 撑开的指令输入框被压窄 → 后面的下拉全跟着动）。空的时候按占位
 * 文字"备注"量，保证还有一块能点的地方面。 */
static float uv_multi_note_width(cui_ctx *ui, const char *note) {
    const char *t = (note && note[0]) ? note : "备注";
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM,
                                          UV_MULTI_NOTE_SIZE * cui_dpi_scale(ui), t, -1);
    float w = m.width + UV_MULTI_NOTE_PAD * 2.0f + UV_MULTI_NOTE_EXTRA;
    if (w < UV_MULTI_NOTE_MIN_W) w = UV_MULTI_NOTE_MIN_W;
    if (w > UV_MULTI_NOTE_MAX_W) w = UV_MULTI_NOTE_MAX_W;
    return w;
}

/* 一条指令条。pos 是**显示位置**，条目下标从 multi_order 里取——拖动过程中两者
 * 不同；按 pos 建行、按 order 取内容，cui_reorder 才认得出被拖的是哪一条。 */
static void uv_multi_row(cui_ctx *ui, uv_page *p, uv_port *a, int pos, bool live) {
    int idx = a->multi_order[pos];
    if (idx < 0 || idx >= a->multi_count) return;
    cim_send_item *it = &a->multi_items[idx];
    char id[64];

    cui_reorder_item(ui, pos) {
        /* ① 勾选：只画方框不写字——这一列回答的是"这条参不参与自动循环发送"，
         * 标题已经在下面的设置栏里说过了，行里再写一遍就是七列文字挤一行。 */
        bool on = it->on;
        if (cui_checkbox(ui, "", &on, .gap = 0)) {
            it->on = on;
            uv_multi_persist(a);
        }
        cui_tooltip(ui, "勾选：自动循环发送时发这一条");

        /* ② 指令文本。撑开吃剩下的宽度，等宽字体——十六进制串按列对齐才好核对。
         * quiet：静息态就是一行字，聚焦时才长出边框。一行里还有备注、两个下拉、
         * 两个按钮，每个都挂一块常亮的方框，整行会变成一张表格。 */
        snprintf(id, sizeof id, "uart.multi.text.%d.%d", a->slot, idx);
        cui_id fid = cui_make_id(ui, id);
        int r = cui_input(ui, id, it->text, sizeof it->text,
                          .size = CUI_SIZE_SM, .height = UV_ROW_CTRL_H,
                          .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                          .pad_x = 6, .radius = UV_MULTI_RADIUS, .quiet = true,
                          .placeholder = "待发送的指令");
        bool focused = cui_focused_id(ui) == fid;
        if (r & CUI_SUBMITTED) {
            /* 回车 = 确认这一条：立刻落盘，光标留在原地可以接着改 */
            a->multi_dirty = false;
            a->multi_edit = idx;
            uv_multi_persist(a);
        } else if (r & CUI_CHANGED) {
            /* 边打边改的只是缓冲；落盘等回车或失焦（下一条分支） */
            a->multi_dirty = true;
            a->multi_edit = idx;
        }
        /* 焦点刚离开上一条、或者刚点到这一条：上一条还没落盘的改动趁现在写掉。
         * 缓冲就是表本身，所以整表写一次不会漏——但要**只在离开的那一刻**写，
         * 不然每敲一个字都落一次盘（见 appconfig 的去抖说明）。 */
        if (focused) {
            if (a->multi_edit != idx && a->multi_dirty) {
                uv_multi_persist(a);
                a->multi_dirty = false;
            }
            a->multi_edit = idx;
        } else if (a->multi_edit == idx && a->multi_dirty) {
            uv_multi_persist(a);
            a->multi_dirty = false;
        }
        /* ③ 备注：一个自绘的"文本 ↔ 输入框"。静息态就是一段灰字（没有底色、
         * 没有边框、没有铅笔图标），点一下才变成带边框的字段，回车或点别处保存。
         * 宽度按文字量算好、显式传给组件：进出编辑态都不变，整行不会因为"点进去
         * 了"而抖一下。boxed 让内边距画在框里，不与左右相邻的控件重叠。
         * 颜色用 TEXT_SECONDARY：它是"说明"，比指令正文轻一档，又比 placeholder
         * 重；传令牌而不是实色，换主题时自己会跟着变。 */

        /* 指令与备注之间一条竖虚线。两段都是没有框的字，中间不划线就是一句话
         * 读到底，看不出"发什么"到"为什么发"的分界。
         * 颜色跟指令条自己的边框一个色（CUI_COLOR_BORDER，`cui_reorder` 的行壳
         * 用的也是它）：这条线属于"这一行的结构"，不该比行框更显眼。
         * 3 实 3 虚、两端各内缩 4 点：24 点高的行缩完剩 16 点，正好 3 段；线宽在
         * 组件里按物理像素算（1 像素，不随 DPI 变粗），不会糊成两列。 */
        cui_separator_dashed(ui, CUI_COLOR_BORDER, 3.0f, 3.0f, 4.0f);
        snprintf(id, sizeof id, "uart.multi.note.%d.%d", a->slot, idx);
        if (cui_inline_edit(ui, id, it->note, sizeof it->note,
                            .size = UV_MULTI_NOTE_SIZE,
                            .width = CUI_PX(uv_multi_note_width(ui, it->note)),
                            .radius = UV_MULTI_RADIUS, .boxed = true, .plain = true,
                            .height = UV_ROW_CTRL_H, .color = CUI_COLOR_TEXT_SECONDARY,
                            .placeholder = "备注") & CUI_CHANGED)
            uv_multi_persist(a);

        /* ④ 编码格式。三条指令可以各用各的：一条 ASCII、一条 HEX、一条带转义，
         * 这正是这一页比单条发送强的地方。 */
        snprintf(id, sizeof id, "uart.multi.enc.%d.%d", a->slot, idx);
        int enc = it->enc;
        if (cui_compact_select(ui, id, k_enc_items, UV_ENC_COUNT, &enc,
                               .height = UV_ROW_CTRL_H, .borderless = true,
                               .tooltip = "这条指令的编码：ASCII 原样发、HEX 按十六进制字节、ESC 解转义")) {
            it->enc = enc;
            uv_multi_persist(a);
        }

        /* ⑤ 末尾追加的换行 */
        snprintf(id, sizeof id, "uart.multi.cr.%d.%d", a->slot, idx);
        int cr = it->cr;
        if (cui_compact_select(ui, id, k_cr_items, UV_CR_COUNT, &cr,
                               .height = UV_ROW_CTRL_H, .borderless = true,
                               .tooltip = "发送内容末尾追加的换行方式")) {
            it->cr = cr;
            uv_multi_persist(a);
        }

        /* ⑥ 单独发这一条 */
        if (cui_status_button(ui, "发送", CUI_STATUS_IDLE,
                              .icon = CUI_CODICON_SEND,
                              .variant = CUI_BUTTON_GHOST,
                              .size = CUI_SIZE_SM,
                              .height = UV_ROW_CTRL_H,
                              .busy_label = "发送",
                              .disabled = !live))
            uv_send_multi_item(p, a, idx, false);

        /* ⑦ 删除：弹确认框。真正的删除在页那一层做——模态浮层不该被功能区
         * 这个裁剪盒切掉（见 uv_multi_delete_dialog）。 */
        if (cui_icon_button(ui, CUI_ICON_TRASH_2,
                            .size = CUI_SIZE_SM,
                            .pad = 2,
                            .tooltip = "删除这条指令（会先问一次）")) {
            p->multi_del_open = true;
            p->multi_del_slot = a->slot;
            p->multi_del_at = idx;
        }
    }
}

/* 列表：可滚动 + 可拖动重排。行数超过面板高度时靠滚轮看下面的条目，拖拽只在
 * 可见范围内生效——和侧栏、设置页里的可重排列表是同一套手感。 */
static void uv_multi_list(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
    char sid[48];
    snprintf(sid, sizeof sid, "uart.multi.list.%d", a->slot);
    char oid[48];
    snprintf(oid, sizeof oid, "uart.multi.order.%d", a->slot);
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_GROW(1),
               .pad = 0, .gap = 0) {
        cui_reorder_opts ro;
        memset(&ro, 0, sizeof ro);
        ro.gap = UV_MULTI_GAP;
        ro.row_gap = UV_MULTI_ROW_GAP;
        ro.pad = UV_MULTI_PAD_Y;
        ro.pad_left = UV_MULTI_PAD_L;
        ro.pad_right = UV_MULTI_PAD_R;
        cui_reorder_begin_ex(ui, oid, a->multi_order, a->multi_count, &ro);
        for (int i = 0; i < a->multi_count; i++) uv_multi_row(ui, p, a, i, live);
        if (cui_reorder_end(ui)) {
            uv_multi_apply_order(a);
            uv_multi_persist(a);
            uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "拖动调整指令顺序（%d 条）", a->multi_count);
        }
    }
}

/* 设置栏：固定在列表下面（不跟着滚），说的都是"怎么循环发"。
 * 左边开关与周期、中间撑开的读数、右边追加条目——与单条发送那一行同一个排法。 */
static void uv_multi_settings(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
    char pid[48], tx[64], pos[64];
    snprintf(pid, sizeof pid, "uart.send.period.%d", a->slot);

    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
            .align = CUI_ALIGN_CENTER) {
        /* 自动循环发送：每个周期发下一条勾选的指令，走到末尾绕回第一条。
         * 与单条那边的定时发送同一套规矩：周期越界就勾不上去，跑起来之后周期
         * 锁住。一条勾选的都没有也勾不上去——开了也只是每个周期报一次错。 */
        bool cyc = a->multi_cycle;
        if (cui_checkbox(ui, "自动循环发送", &cyc, .disabled = !live,
                         .gap = UV_CHECK_GAP, .description = NULL)) {
            int n = uv_multi_checked_count(a);
            if (cyc && n <= 0) {
                uv_note(a, "没有勾选可发的指令");
                cui_toast(ui, "没有勾选可发的指令",
                          .description = "先在左侧勾选要循环发送的条目",
                          .tone = CUI_TONE_DANGER, .duration = 3);
            } else if (cyc && !uv_period_accept(p, a)) {
                /* 周期不合法：保持停止 */
            } else {
                a->multi_cycle = cyc;
                a->next_multi_tick = cyc ? 1 : 0;
                if (cyc) a->multi_next = 0;
                uv_note(a, cyc ? "开始循环发送：%d ms（%d 条）" : "已停止循环发送",
                        uv_period_ms(a), n);
                if (cyc)
                    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "开始循环发送：%d ms（%d 条参与）",
                           uv_period_ms(a), n);
                else
                    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "停止循环发送");
            }
        }
        int pr = cui_input(ui, pid, a->period, sizeof a->period,
                           .suffix = "ms", .size = CUI_SIZE_SM, .width = CUI_PX(74),
                           .height = UV_ROW_CTRL_H, .digits_only = true, .pad_x = 6,
                           .read_only = a->multi_cycle);
        if ((pr & CUI_SUBMITTED) && !a->multi_cycle) uv_period_accept(p, a);
        cui_tooltip(ui, "自动循环发送的周期：10 – 600000 毫秒（只能是数字，循环中不可改）");
        /* 周期只有一个整数，逐帧写它不会带来文本那种"半个词"的问题 */
        cim_config_set_send_period(uv_period_ms(a));

        cui_separator(ui);

        /* Tx 与反馈：撑开并整组居中，两边的控件各靠各的边，读数落在中间那段空白里，
         * 不会因为左右长短不同而左右跳。循环跑着的时候前面多一格进度。 */
        cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            int n = uv_multi_checked_count(a);
            if (a->multi_cycle && n > 0) {
                int at = (a->multi_next >= 0 && a->multi_next < a->multi_count)
                             ? a->multi_next : 0;
                int ord = uv_multi_ordinal(a, at);
                snprintf(pos, sizeof pos, "第 %d/%d 条", ord > 0 ? ord : 1, n);
                cui_text(ui, pos, .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "·", .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_MUTED);
            }
            snprintf(tx, sizeof tx, "Tx:%llu B", a->tx_total);
            cui_text(ui, tx, .size = 12, .nowrap = true, .tabular = true,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            if (uv_note_shown(a)) {
                cui_text(ui, "·", .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_MUTED);
                cui_text(ui, a->io_note, .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }

        /* 追加条目：加到最上面（刚加的这条通常就是要马上填的），见 uv_multi_add。
         * 高度压到 24，和单条发送那颗"发送"按钮一样高——同一块面板的两条设置栏，
         * 按钮不该一个 30 一个 24。 */
        if (cui_button(ui, "追加条目", .variant = CUI_BUTTON_SECONDARY,
                       .size = CUI_SIZE_SM, .icon = CUI_ICON_PLUS,
                       .height = UV_SEND_BTN_H,
                       .tooltip = "在最上面加一条指令"))
            uv_multi_add(a);
    }
}

/* 多条发送：上面是可重排的指令条，下面一行固定的设置栏。 */
static void uv_draw_multi_send(cui_ctx *ui, uv_page *p, uv_port *a) {
    bool live = a->serial != NULL;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        uv_multi_list(ui, p, a, live);
        uv_multi_settings(ui, p, a, live);
    }
}

/* ============================================================================
 *  上下分栏的分隔条
 * ----------------------------------------------------------------------------
 *  它是一条**覆盖层**，不是布局里的一行：
 *
 *    ┌────────────── 上段（日志）──────────────┐
 *    ├ ─ ─ ─ ─ ─ ─ 1 点细线，压在分界线上 ─ ─ ─ ┤ ← 上下两段在这里直接相接
 *    └────────────── 中段（功能区）─────────────┘
 *
 *  大小由 uv_draw_split 交给 cui_overlay_canvas：绝对定位、不占兄弟节点的空间，
 *  所以细线本身 0 高度——"1 px 的分割线"就该是两段之间那条缝，而不是一段留白；
 *  悬停时线加粗到 2 点、折叠时换成更亮更粗的把手，也都只是覆盖层的绘制变化，
 *  上下两段的位置一动不动（这正是"变粗不挤占布局"的意思）。
 *
 *  为什么不用 cui_split：它的拖拽条同样是绝对节点，但没挂 OVERLAY，于是在同一父
 *  节点里先于普通子节点绘制、也先登记命中；停靠空间的面板正文铺满整个窗格、本身
 *  可交互，正文下缘正好压住拖拽带的上半截（实测 9 点带子里有 4 点被吃掉），鼠标
 *  放在分割线上根本抓不住。覆盖层挂上 OVERLAY 后排在最后一轮绘制/命中，压得住
 *  两侧窗格，这也是 uartview 自己画而不用 cui_split 的原因。
 *
 *  样式照侧栏那根拖拽条：平时是 1 点宽的 BORDER 色分割线，指针压上来就转强调色、
 *  加粗到 2 点，光标换成上下箭头——"这里能拖"不用猜。
 * ==========================================================================*/

/* user 指向 float[3]：{ 强调程度 0..1, 是否处于折叠态 0/1, 线心在抓取带里的偏移 }。
 * 折叠时线要更显眼一点——它此时是"把面板拖回来"的唯一把手，混在状态栏的上边框里
 * 就没人找得到。 */
static void uv_paint_separator(cui_ctx *ui, cui_rect r, void *user) {
    const float *v = user ? (const float *)user : NULL;
    float t = v ? v[0] : 0.0f;
    bool folded = v && v[1] > 0.5f;
    float off = v ? v[2] : r.h * 0.5f;               /* 带子被往上收过（收起态）：线心跟着走 */
    float h = folded ? 2.0f : 1.0f + t;              /* 折叠 2 点，平时 1→2 点 */
    float y = floorf(r.y + off - h * 0.5f);          /* 对齐像素：线落在半像素上会糊成两行 */
    cui_color col = cui_mix(cui_color_of(ui, CUI_COLOR_BORDER),
                            cui_color_of(ui, CUI_COLOR_ACCENT), t);
    /* 覆盖层不受自身矩形裁剪，加粗的那一点可以自然地压到上下两段上；宽度仍按带子
     * 的矩形走，免得越过停靠空间的右边缘 */
    cui_draw_rect(ui, (cui_rect){ r.x, y, r.w, h }, CUI_CORNERS(0), col);
}

/* 像素 -> 千分比：split = 1000 * 功能区 / 整页。整页 = 上半页 + 状态栏（两者直接
 * 相接，外层列 gap 为 0），page_h 由调用点按上一帧的矩形量好传进来。钳到
 * 0..1000：窗口极小时算出来可能越界，配置里存一个越界值没有意义。 */
static int uv_split_from_px(float fn_px, float page_h) {
    if (page_h <= 1.0f || fn_px <= 0.0f) return 0;
    float v = 1000.0f * fn_px / page_h;
    if (v >= (float)CIM_CONFIG_FN_SPLIT_MAX) return CIM_CONFIG_FN_SPLIT_MAX;
    return (int)lroundf(v);
}

/* 千分比 -> 这一帧功能区该有多高（像素）。上下限按"上段至少留 UV_MIN_TOP、
 * 面板至少装得下一行"来夹；**配置里的千分比不动**——窗口小的时候只是画不下，
 * 拉大窗口还是原来的比例，不会因为拖小一次窗口就把用户存的比例改掉。 */
static float uv_fn_px_from_split(int permille, float page_h, float avail) {
    float fn_px = (float)permille * page_h / 1000.0f;
    float max_px = avail - UV_MIN_TOP;
    if (max_px < UV_MIN_BOTTOM) max_px = UV_MIN_BOTTOM;
    if (fn_px < UV_MIN_BOTTOM) fn_px = UV_MIN_BOTTOM;
    if (fn_px > max_px) fn_px = max_px;
    return fn_px;
}

/* 把这一路当前的分栏写进配置：收起写 0（0 就是"隐藏"），展开写千分比。
 * 只在松手 / 收起 / 展开这几个时刻调——拖动过程中比例每帧都在变，逐帧写盘
 * 会让磁盘亮一整个拖拽过程（setter 的"没变就不写"挡不住"确实在变"）。 */
static void uv_split_save(const uv_port *a) {
    cim_config_set_fn_split(a->fn_fold ? 0 : a->fn_permille);
}

/* 画分隔条并处理拖拽。avail 是上下两段能用的总高度，page_h 是整个串口页的高度
 * （千分比的分母），boundary 是分界线相对上半页容器的高度（也就是上段的目标
 * 高度）；比例写回 a->fn_permille，下一帧的窗格按它分配。压到下段最小高度之后
 * 还继续往下拖 UV_FOLD_SLACK 点，整块收起（a->fn_fold），分隔条留在底边当把手。
 *
 * 上段的高度是**像素**（CUI_PX）而不是 GROW 权重：引擎分 GROW 时会先给每个
 * 子项它的 min_height、剩下的才按比例分，于是"权重比"和"实际像素"差一个截距
 * （实测 62% 的权重只画出 60% 的高度），拖动就会出现"手到了线还没到"。给固定
 * 像素、让中段 CUI_FILL 吃剩下的，比例就是纯粹的"功能区占整页的几成"。
 * ==========================================================================*/
static void uv_draw_split(cui_ctx *ui, uv_page *p, uv_port *a, float avail,
                          float page_h, float boundary, float width) {
    /* 高亮用上一帧的悬停状态：canvas 的 hovered/pressed 是上一帧命中的结果，
     * 拿它来配本帧的绘制正好是同一帧的一条线（先画后更新会闪一下）。 */
    /* 抓取带以分界线为中心，上下各伸半条；收起时它贴着上半页的底边，硬把它居中
     * 会有一半伸进状态栏、被状态栏的命中抢走，所以往上收进来。线心跟着分界线走
     * （而不是跟带子中心），收起态再往上让 1 点，好压住状态栏的上边框。 */
    float band_y = boundary - UV_SEP_BAND * 0.5f;
    if (band_y + UV_SEP_BAND > avail) band_y = avail - UV_SEP_BAND;
    if (band_y < 0) band_y = 0;
    float v[3] = { p->sep_hot ? 1.0f : (a->fn_fold ? 0.45f : 0.0f),
                   a->fn_fold ? 1.0f : 0.0f,
                   boundary - band_y - (a->fn_fold ? 1.0f : 0.0f) };
    cui_canvas_result r = cui_overlay_canvas(ui, UV_SEP_ID,
                                             (cui_rect){ 0, band_y, width, UV_SEP_BAND },
                                             uv_paint_separator, v, sizeof v);
    /* hovered/pressed 是上一帧命中表的结果；按住时指针即使离开带子（折叠会让线
     * 整条跳到最底下），pressed 也仍然是真——所以拖拽期间不靠命中表，直接看
     * 左键还按着没有。 */
    bool down = cui_mouse_down(ui, CUI_MOUSE_LEFT);
    p->sep_hot = r.hovered || r.pressed || (p->sep_drag && down);
    if (p->sep_hot) cui_set_cursor(ui, CUI_CURSOR_RESIZE_NS);
    if (!down) {
        /* 松开：这次拖拽结束。落点写进配置——拖拽期间一帧一个值，只在这里落一次。 */
        if (p->sep_drag) {
            p->sep_drag = false;
            uv_split_save(a);
        }
        return;
    }
    if (!r.hovered && !p->sep_drag) return;            /* 没指着也没在拖：光标交给别人 */
    if (avail <= 0) return;

    float max_top = avail - UV_MIN_BOTTOM;      /* 上段最大：下段压到最小高度 */
    if (max_top < UV_MIN_TOP) max_top = UV_MIN_TOP;

    float my = cui_mouse_pos(ui).y;
    if (!p->sep_drag) {
        /* 按下：记下"手抓住了线上的哪一点"。折叠时线画在最底下（boundary = avail），
         * 之后抬手同一位移就算回来，所以这里存的偏移是自洽的。 */
        p->sep_drag = true;
        p->sep_grab = my - boundary;
    }
    float want = my - p->sep_grab;             /* 线该待的位置：始终跟着手上那一点 */

    bool unfolded = false;
    if (a->fn_fold) {
        /* 收起态：线贴在底边，要往上拖到"下段正好是最大高度"那一点才展开——也就是
         * 得真的超过最小高度，攒够的那一帧面板以最小高度现身，之后 1:1 跟随。 */
        if (want > max_top) return;
        a->fn_fold = false;
        unfolded = true;
    } else if (want > max_top + UV_FOLD_SLACK) {
        /* 已经压到最小高度还继续往下拖够 UV_FOLD_SLACK：整块收起。这里不改偏移量，
         * 所以往回一拖就自然越回界内、面板立刻出现（不需要再攒一次）。
         * 收起后的"记忆比例"记成最小高度那一档：等会儿拖回来时先从这个高度长出来。 */
        a->fn_fold = true;
        a->fn_permille = uv_split_from_px(UV_MIN_BOTTOM, page_h);
        uv_split_save(a);                       /* 0：下次启动也是收着的 */
        return;
    }
    if (want < UV_MIN_TOP) want = UV_MIN_TOP;
    if (want > max_top) want = max_top;
    a->fn_permille = uv_split_from_px(avail - want, page_h);
    /* 展开的这一帧就落盘：用户可能拖出来就松手，落点就是最小高度那一档；
     * 松手那次 save 会再算一遍同样的值，setter 见没变就不写。 */
    if (unfolded) uv_split_save(a);
}

/* 中段整体的骨架：页签 + 右侧工具 + 当前页的内容。只在有激活串口时画——首页
 * 没有功能面板（见 uartview_page_draw），这里拿到的一定是具体的那一路。
 *
 * 页签条走**紧凑**一档（CUI_SIZE_SM + 收窄的内边距与间距），也不画那条下缘基线：
 * 它上不接日志区、下就是内容区，基线在这里只是凭空多一道灰线，还让标题条比正文
 * 更"重"。分界交给面板自己的边框去说。 */
/* ------------------------------------------------------------------------ */
/* Lua 脚本页                                                                */
/* ------------------------------------------------------------------------
 *      ┌ 📄 protocols\modbus.lua ⌄ ┐ ⟳ 📂 第 3 行, 第 5 列 · 12 行 … [保存] [▶]
 *      ├─────────────────────────────────────────────────────────────────┤
 *      │  1  local t = {}                                                │
 *      │  2  function t.f()                                              │  ← cui_code_editor
 *      │  3    return 1                                                  │     .lang = "lua"
 *      └─────────────────────────────────────────────────────────────────┘
 *
 *  顶栏中间那一格是这一页唯一的提示区：光标行列/行数/字节/存没存（每帧由编辑器
 *  回报，存进 info 供下一帧顶栏用），以及刚做完某个动作的那句 note。编辑框下面
 *  不再挂一行灰字——那条会挤掉正文一行、还要和滚动条抢视线。
 *
 *  文件来自 %LOCALAPPDATA%\CIMTools\script\**\*.lua（和 config.json 同一个目录，
 *  安装到 Program Files 时也可写）。扫描只在首帧与点刷新时做一次：脚本是用户
 *  拿外部编辑器改的，程序没必要每帧去问文件系统。
 *
 *  写盘时机：**只由用户显式触发**——顶栏的保存按钮，或焦点在页内时按 Ctrl+S。
 *  编辑器每敲一个字符都会 changed，这里只标脏，绝不自己 CreateFile：脚本是用户
 *  的源码，什么时候落盘应该由他说了算（改了又想撤回、拿外部编辑器对着改，都
 *  不该被后台的自动保存抢先写掉）。
 *  代价是"脏着切文件/关窗口"要有个说法，见 uv_lua_open 与 uartview_page_destroy。
 * ==========================================================================*/

/* 脚本目录（宽字符，不含结尾反斜杠）。取不到 LOCALAPPDATA 时返回 false。 */
static bool uv_lua_dir(wchar_t *out, size_t cap) {
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) { out[0] = 0; return false; }
    if (_snwprintf(out, cap, L"%ls\\script", base) < 0) { out[0] = 0; return false; }
    return true;
}

static void uv_lua_note(uv_lua_state *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->note, sizeof s->note, fmt, ap);
    va_end(ap);
    s->note_until = GetTickCount64() + 2000;   /* 顶栏只有一格：别让 note 占着行列不还 */
}

/* 一个目录下的条目，先收集再排序：目录在前、名字不区分大小写，和资源管理器
 * 一个顺序。收集时就要定下来，否则一边 FindNextFile 一边插节点，兄弟链的顺序
 * 就跟着文件系统返回顺序走了。 */
typedef struct uv_lua_ename {
    wchar_t name[UV_LUA_NAME_CAP];
    ULONGLONG size;
    FILETIME mtime;
    bool folder;
} uv_lua_ename;

static int uv_lua_ename_cmp(const void *a, const void *b) {
    const uv_lua_ename *x = a, *y = b;
    if (x->folder != y->folder) return x->folder ? -1 : 1;
    return _wcsicmp(x->name, y->name);
}

/* 字节数 → "812 B" / "1.4 KB" / "12.3 MB"。 */
static void uv_lua_fmt_size(ULONGLONG n, char *out, size_t cap) {
    if (n < 1024) snprintf(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024ull * 1024) snprintf(out, cap, "%.1f KB", (double)n / 1024.0);
    else snprintf(out, cap, "%.1f MB", (double)n / (1024.0 * 1024.0));
}

/* FILETIME → 本地 "YYYY-MM-DD HH:MM"。时区交给系统：用户看到的是自己钟上的时间。 */
static void uv_lua_fmt_time(const FILETIME *ft, char *out, size_t cap) {
    FILETIME loc;
    SYSTEMTIME st;
    out[0] = 0;
    if (!FileTimeToLocalFileTime(ft, &loc) || !FileTimeToSystemTime(&loc, &st)) return;
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

/* 追加一个节点（不带链接）。满了返回 -1，调用方据此停下。
 * parent 必须填对：tree_table 展开完子节点是靠 parent 回到上一层的，留 -1 会让
 * 一个目录的第一个子节点之后整棵树"到此为止"。 */
static int uv_lua_add(uv_lua_state *s, const char *name, const char *rel, int parent, bool folder) {
    if (s->count >= UV_LUA_NODES_MAX) return -1;
    int i = s->count++;
    snprintf(s->nodes[i].name, sizeof s->nodes[i].name, "%s", name);
    snprintf(s->nodes[i].rel, sizeof s->nodes[i].rel, "%s", rel);
    s->nodes[i].size[0] = s->nodes[i].when[0] = s->nodes[i].kind[0] = 0;
    s->nodes[i].folder = folder;
    s->tree[i].parent = parent;
    s->tree[i].first_child = -1;
    s->tree[i].next_sibling = -1;
    /* 目录先按"有子节点"标上：没有 .lua 的子树稍后整段撤销，留下的目录一定有子 */
    s->tree[i].flags = folder ? CUI_TREE_OPEN | CUI_TREE_HAS_CHILDREN : 0;
    return i;
}

/* 列一个目录并递归。full 是宽字符全路径；rel 是相对脚本根的 UTF-8 路径（顶层
 * 空串）；parent 是这些节点的父下标（顶层 -1）；first/last 是该父下兄弟链的头尾。
 * 返回这个目录（含其子目录）里有没有 .lua —— 没有的目录整个不要。 */
static bool uv_lua_walk(uv_lua_state *s, const wchar_t *full, const char *rel,
                        int parent, int *first, int *last, int depth) {
    wchar_t pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    uv_lua_ename *ents = NULL;
    int n = 0, cap = 0;
    bool added_file = false;

    if (depth > UV_LUA_DEPTH_MAX) return false;
    if (_snwprintf(pat, MAX_PATH, L"%ls\\*", full) < 0) return false;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.cFileName[0] == L'.') continue;                      /* . / .. / .git */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* 链接、挂载点：不钻 */
        bool dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!dir) {
            size_t len = wcslen(fd.cFileName);
            if (len < 4 || _wcsicmp(fd.cFileName + len - 4, L".lua")) continue;
        }
        if (n == cap) {
            int nc = cap ? cap * 2 : 32;
            if (nc > UV_LUA_DIR_MAX) nc = UV_LUA_DIR_MAX;
            if (nc <= cap) break;                                   /* 一个目录项太多，其余不要了 */
            uv_lua_ename *np = realloc(ents, sizeof *np * (size_t)nc);
            if (!np) break;
            ents = np;
            cap = nc;
        }
        wcsncpy(ents[n].name, fd.cFileName, UV_LUA_NAME_CAP - 1);
        ents[n].name[UV_LUA_NAME_CAP - 1] = 0;
        ents[n].size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        ents[n].mtime = fd.ftLastWriteTime;
        ents[n].folder = dir;
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (n > 1) qsort(ents, (size_t)n, sizeof *ents, uv_lua_ename_cmp);

    for (int k = 0; k < n; k++) {
        char name[UV_LUA_NAME_CAP * 3], crel[UV_LUA_REL_CAP];
        if (!WideCharToMultiByte(CP_UTF8, 0, ents[k].name, -1, name, sizeof name, NULL, NULL)) continue;
        if (rel[0]) snprintf(crel, sizeof crel, "%s\\%s", rel, name);
        else snprintf(crel, sizeof crel, "%s", name);

        int idx = uv_lua_add(s, name, crel, parent, ents[k].folder);
        if (idx < 0) break;                                         /* 节点满了 */

        /* 列表里那三列：目录空着大小与时间（和资源管理器一样），类型写字不给数字 */
        if (ents[k].folder) {
            snprintf(s->nodes[idx].kind, sizeof s->nodes[idx].kind, "文件夹");
        } else {
            uv_lua_fmt_size(ents[k].size, s->nodes[idx].size, sizeof s->nodes[idx].size);
            uv_lua_fmt_time(&ents[k].mtime, s->nodes[idx].when, sizeof s->nodes[idx].when);
            snprintf(s->nodes[idx].kind, sizeof s->nodes[idx].kind, "Lua 脚本");
        }

        if (ents[k].folder) {
            wchar_t sub[MAX_PATH];
            int cfirst = -1, clast = -1;
            if (_snwprintf(sub, MAX_PATH, L"%ls\\%ls", full, ents[k].name) >= 0 &&
                uv_lua_walk(s, sub, crel, idx, &cfirst, &clast, depth + 1) && cfirst >= 0) {
                s->tree[idx].first_child = cfirst;
            } else {
                s->count = idx;                                     /* 空目录：连同子孙一起撤掉 */
                continue;
            }
        } else {
            added_file = true;
        }

        if (*last >= 0) s->tree[*last].next_sibling = idx;
        else *first = idx;
        *last = idx;
    }
    free(ents);
    return added_file;
}

/* 第一个文件节点（前序第一个非目录），没有返回 -1。首屏自动打开它。 */
static int uv_lua_first_file(const uv_lua_state *s) {
    if (s->root < 0) return -1;
    for (int i = 0; i < s->count; i++)
        if (!s->nodes[i].folder) return i;
    return -1;
}

/* 重扫目录。尽量停在原来那个文件上：刷新不该把正在编辑的文件切走。
 * 目录默认全展开——选择器是用来挑文件的，一进来就能看到全部脚本比逐个点开省事；
 * 折起来的状态用户自己点，重扫会重置。 */
static void uv_lua_scan(uv_lua_state *s) {
    wchar_t dir[MAX_PATH];
    char keep[UV_LUA_REL_CAP];
    int first = -1, last = -1;

    keep[0] = 0;
    if (s->sel >= 0 && s->sel < s->count) snprintf(keep, sizeof keep, "%s", s->nodes[s->sel].rel);

    s->scanned = true;
    s->count = 0;
    s->root = -1;
    s->sel = -1;

    if (!uv_lua_dir(dir, MAX_PATH)) {
        uv_lua_note(s, "取不到 LOCALAPPDATA，脚本目录不可用");
        return;
    }
    CreateDirectoryW(dir, NULL);   /* 已存在返回 ERROR_ALREADY_EXISTS，不算错 */

    uv_lua_walk(s, dir, "", -1, &first, &last, 0);
    s->root = first;

    /* 选择器要的几样：名字（树里的）、相对路径（胶囊上显示的）、是不是目录，
     * 以及列表右侧那三列（大小 / 修改时间 / 类型） */
    for (int i = 0; i < s->count; i++) {
        s->items[i].name = s->nodes[i].name;
        s->items[i].path = s->nodes[i].rel;
        s->items[i].icon = NULL;
        s->items[i].size = s->nodes[i].size;
        s->items[i].modified = s->nodes[i].when;
        s->items[i].kind = s->nodes[i].kind;
        s->items[i].folder = s->nodes[i].folder;
    }

    if (keep[0])
        for (int i = 0; i < s->count; i++)
            if (!s->nodes[i].folder && !strcmp(s->nodes[i].rel, keep)) { s->sel = i; break; }

    if (s->count == 0) uv_lua_note(s, "目录里还没有 .lua 文件（%s\\script）", cim_config_dir());
    /* 重扫把 sel 清了、又没按路径找回来：说明正在编的文件被外部删/改名了。
     * 改动还在内存里，但已经没有了写盘的目标，只能如实说一句。 */
    else if (s->dirty && s->sel < 0)
        uv_lua_note(s, "有未保存的改动，但对应文件已不在目录里（改动只留在内存）");
}

/* 读一个脚本进缓冲。rel 是相对脚本根的路径。返回 false 表示这次打开失败
 * （note 里已有原因）。 */
static bool uv_lua_read(uv_lua_state *s, const char *rel) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];
    HANDLE h;
    LARGE_INTEGER sz;
    DWORD got = 0;
    size_t n;
    bool clipped = false;

    s->src[0] = 0;
    if (!uv_lua_dir(dir, MAX_PATH)) return false;
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, UV_LUA_REL_CAP)) return false;
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) return false;

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        uv_lua_note(s, "打不开 %s（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); uv_lua_note(s, "读不到 %s 的大小", rel); return false; }
    n = (size_t)sz.QuadPart;
    if (n > UV_LUA_SRC_CAP - 1) { n = UV_LUA_SRC_CAP - 1; clipped = true; }
    if (n && !ReadFile(h, s->src, (DWORD)n, &got, NULL)) {
        CloseHandle(h);
        uv_lua_note(s, "读 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(h);
    s->src[got] = 0;

    /* 去 UTF-8 BOM：编辑器里看到 BOM 会当成正文的第一个字符，光标停位就错了 */
    if (got >= 3 && (unsigned char)s->src[0] == 0xEF && (unsigned char)s->src[1] == 0xBB &&
        (unsigned char)s->src[2] == 0xBF) {
        memmove(s->src, s->src + 3, got - 3 + 1);
        got -= 3;
    }
    if (clipped)
        uv_lua_note(s, "%s 超过 %d KB，只载入了前 %d KB —— 此时保存会截断原文件，先备份",
                    rel, UV_LUA_SRC_CAP / 1024, UV_LUA_SRC_CAP / 1024);
    return true;
}

static bool uv_lua_write(uv_lua_state *s, const char *rel) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];
    HANDLE h;
    DWORD put = 0;
    size_t len = strlen(s->src);

    if (!uv_lua_dir(dir, MAX_PATH)) return false;
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, UV_LUA_REL_CAP)) return false;
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) return false;

    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        uv_lua_note(s, "保存 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    if (len && !WriteFile(h, s->src, (DWORD)len, &put, NULL)) {
        CloseHandle(h);
        uv_lua_note(s, "写 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(h);
    return true;
}

/* 存盘。返回是否已经落盘（没脏也算成功）。这是**唯一**的写盘出口，只由保存
 * 按钮与 Ctrl+S 调用；失败时脏位留着，等用户再按一次——不排定时重试，否则就
 * 又变回了用户没要求的自动保存。 */
static bool uv_lua_save(uv_lua_state *s) {
    if (s->sel < 0 || s->sel >= s->count) { s->dirty = false; return true; }
    if (uv_lua_write(s, s->nodes[s->sel].rel)) {
        s->dirty = false;
        uv_lua_note(s, "已保存 %s", s->nodes[s->sel].rel);
        return true;
    }
    s->dirty = true;
    return false;
}

/* 在资源管理器中定位当前脚本。**不顺手存盘**：定位是查看动作，不是提交动作，
 * 拿它当保存的副作用会让人以为"只要没跳资源管理器，改动就还在草稿里"。脏着
 * 的时候在提示里说清楚：那边看到的是磁盘上的旧版本。存失败也照样跳，点了没
 * 反应是最糟的反馈；没选文件就打开脚本根目录。 */
static void uv_lua_reveal(uv_lua_state *s) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];

    if (!uv_lua_dir(dir, MAX_PATH)) { uv_lua_note(s, "取不到脚本目录，无法定位文件"); return; }
    CreateDirectoryW(dir, NULL);   /* 第一次点的时候目录可能还没建 */

    if (s->sel < 0 || s->sel >= s->count || s->nodes[s->sel].folder) {
        uv_reveal_path(dir);
        uv_lua_note(s, "已打开脚本目录");
        return;
    }
    if (!MultiByteToWideChar(CP_UTF8, 0, s->nodes[s->sel].rel, -1, wrel, UV_LUA_REL_CAP)) {
        uv_reveal_path(dir);
        return;
    }
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) {
        uv_reveal_path(dir);
        return;
    }
    uv_reveal_path(path);
    if (s->dirty)
        uv_lua_note(s, "已定位 %s（有未保存的改动，磁盘上还是旧版本）", s->nodes[s->sel].rel);
    else
        uv_lua_note(s, "已在资源管理器中定位 %s", s->nodes[s->sel].rel);
}

/* 打开第 idx 个**文件**节点。当前有未保存的改动就**拒绝切换**并说清楚原因：
 * 自动保存已经取消了，能选的只有"丢掉"或"不给换"，而把这个文件的改动悄悄
 * 丢掉、换成另一个文件的内容，是最不能接受的一种"成功"。 */
static void uv_lua_open(uv_lua_state *s, int idx) {
    if (idx < 0 || idx >= s->count || s->nodes[idx].folder) return;
    if (idx == s->sel && s->loaded) return;
    if (s->dirty) {
        uv_lua_note(s, "%s 有未保存的改动：先按 Ctrl+S 或点保存按钮再换文件",
                    (s->sel >= 0 && s->sel < s->count) ? s->nodes[s->sel].rel : "当前脚本");
        return;
    }
    s->sel = idx;
    s->loaded = uv_lua_read(s, s->nodes[idx].rel);
}

/* 运行 / 停止这一路串口的脚本。
 *
 * 跑的是**编辑器缓冲里的内容**（不是磁盘上那份）：改了马上就能试，符合脚本页
 * 的用法；保存与否由 Ctrl+S 决定，与这里无关。
 * 虚拟机挂在串口上，所以"运行"永远是"在当前这一路串口上运行"——同样的脚本在
 * COM3 与 COM5 上各跑一份，串口主题、协程、订阅互不相干。 */
static void uv_lua_run_toggle(uv_page *p, uv_port *a) {
    uv_lua_state *s = &p->lua;

    if (a->lua_vm) {
        lua_ext_close(a->lua_vm);
        a->lua_vm = NULL;
        uv_lua_note(s, "已停止 %s 上的脚本", a->name);
        return;
    }
    if (s->sel < 0 || s->sel >= s->count) {
        uv_lua_note(s, "先选一个脚本再运行");
        return;
    }

    lua_ext_host h;
    memset(&h, 0, sizeof h);
    h.user = a;
    h.write = uv_lua_host_write;
    h.rts_get = uv_lua_host_rts_get;
    h.rts_set = uv_lua_host_rts_set;
    h.dtr_get = uv_lua_host_dtr_get;
    h.dtr_set = uv_lua_host_dtr_set;
    h.print = uv_lua_host_print;
    h.port_name = a->name;

    lua_ext_vm *vm = lua_ext_open(&h);
    if (!vm) {
        uv_lua_note(s, "创建 Lua 虚拟机失败（内存不足）");
        return;
    }
    /* 先给虚拟机一个时间基准，脚本顶层的 sys.wait 才算得出到期时刻 */
    lua_ext_pump(vm, GetTickCount64());

    char err[512];
    if (!lua_ext_run(vm, s->nodes[s->sel].rel, s->src, err, sizeof err)) {
        lua_ext_close(vm);
        uv_lua_note(s, "脚本启动失败：%s", err);
        return;
    }
    a->lua_vm = vm;
    uv_lua_note(s, "已在 %s 上运行 %s（接收数据不再刷屏，只显示脚本输出）",
                a->name, s->nodes[s->sel].rel);
}

static void uv_draw_lua(cui_ctx *ui, uv_page *p, uv_port *a) {
    uv_lua_state *s = &p->lua;
    bool running = a && a->lua_vm != NULL;

    if (!s->scanned) {
        uv_lua_scan(s);
        /* 一进来就摆上第一个文件：空着右边一片黑反而是更差的首屏 */
        if (s->sel < 0) uv_lua_open(s, uv_lua_first_file(s));
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        /* ── 顶栏：[选择器] [重扫] [定位] 提示… [保存] [运行] ── */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                .align = CUI_ALIGN_CENTER) {
            /* 传进去的是副本：保存失败时 uv_lua_open 会拒绝切换，而组件早已把选中项
             * 写进了下标——用副本，界面下一帧仍显示真正打开着的那个文件。 */
            int shown = s->sel;
            cui_path_select_result ps =
                cui_path_select_tree(ui, "uart.lua.pick", s->tree, s->count, s->root,
                                     s->items, &shown,
                                     .width = CUI_PX(268), .size = CUI_SIZE_SM,
                                     .icon = CUI_CODICON_FILE_CODE,
                                     .title = "脚本文件",
                                     .details = true,
                                     .placeholder = s->count ? "选择脚本" : "没有 .lua 文件");
            if (ps.picked >= 0) {
                /* 正在跑的脚本已经编译进虚拟机了，这时换文件只会让"顶栏写 b.lua、
                 * 跑的却是 a.lua"——先停止再换，别制造这种错觉。 */
                if (running && ps.picked != s->sel)
                    uv_lua_note(s, "当前脚本正在运行：先点 ❚❚ 停止再切换文件");
                else
                    uv_lua_open(s, ps.picked);
            }

            /* 这一排图标按钮统一 16 点图标 + sm 的外框（30 见方）：codicon 在 16
             * 点是它自己的设计尺寸，比 sm 默认的 14 更清楚；外框不跟着变，顶栏
             * 高度才和选择器一致。 */
            if (cui_icon_button(ui, CUI_CODICON_SYNC, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX,
                                .tooltip = "重新扫描 %LOCALAPPDATA%\\CIMTools\\script（含子目录）")) {
                uv_lua_scan(s);
                if (s->sel < 0) uv_lua_open(s, uv_lua_first_file(s));
            }
            if (cui_icon_button(ui, CUI_CODICON_FOLDER_OPENED, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX,
                                .tooltip = "在文件资源管理器中显示"))
                uv_lua_reveal(s);

            /* 顶栏中间是这一页唯一的提示区：光标位置/行数/字节/存没存，以及刚
             * 做完某个动作的那句 note（保存成功、失败原因、定位结果…）。note 优先，
             * 到期后回落到状态行，两者不叠着显示，字都往同一处看。 */
            bool noting = s->note[0] && GetTickCount64() < s->note_until;
            cui_text(ui, noting ? s->note : s->info, .width = CUI_GROW(1), .size = 11,
                     .color = (!noting && s->dirty) ? CUI_COLOR_ACCENT
                                                    : CUI_COLOR_TEXT_SECONDARY);

            /* 右端两个动作按钮都用纯图标，和左边那排工具图标一致；保存要能一眼
             * 看出"还有没有没存的东西"，所以脏的时候用强调色，存完变回常态。 */
            if (cui_icon_button(ui, CUI_ICON_SAVE, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX,
                                .tooltip = "保存到磁盘（Ctrl+S）",
                                .disabled = (s->sel < 0 || !s->dirty),
                                .color = s->dirty ? CUI_COLOR_ACCENT : CUI_COLOR_FOREGROUND))
                uv_lua_save(s);

            /* 运行 / 停止是同一个按钮来回翻：没跑显示 Play，跑着显示 Pause。
             * 跑的是**当前这一路串口**上的虚拟机（见 uv_lua_run_toggle）。 */
            if (cui_icon_button(ui, running ? CUI_ICON_PAUSE : CUI_ICON_PLAY,
                                .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX,
                                .tooltip = running ? "停止脚本" : "在串口上运行脚本",
                                .variant = running ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                .disabled = (!running && s->sel < 0))) {
                uv_lua_run_toggle(p, a);
            }
        }

        if (s->sel < 0) {
            s->info[0] = 0;   /* 没有打开的文件就没有状态行，别让旧读数留在顶栏 */
            cui_text(ui, s->count ? "从左上角选一个脚本"
                                  : "把 .lua 放进 %LOCALAPPDATA%\\CIMTools\\script 后点刷新",
                     .width = CUI_FILL, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        } else {
            /* id 带上相对路径：换文件就是换一套编辑器状态（撤销栈、滚动位置、
             * 光标），否则在 a.lua 里撤销两下会把 b.lua 的内容一起吃掉。子目录里
             * 的同名文件靠路径区分。 */
            char eid[UV_LUA_REL_CAP + 32];
            snprintf(eid, sizeof eid, "uart.lua.edit.%s", s->nodes[s->sel].rel);
            cui_code_editor_result r =
                cui_code_editor(ui, eid, s->src, sizeof s->src,
                                .lang = "lua", .height = -1, .size = 12,
                                .tab_size = 4,
                                .placeholder = "这个脚本是空的");
            if (r.changed) s->dirty = true;

            /* 快捷键放在编辑器之后：这一帧的输入已经进了缓冲，按 Ctrl+S 存下来
             * 的就是眼前看到的内容。编辑器不吞 Ctrl+S（它只管自己的编辑键），
             * 焦点在正文里也能收到。 */
            if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_S)) uv_lua_save(s);

            /* 状态行不画在编辑框下面，只把文本备好：下一帧由顶栏中间那一格显示。
             * 顶栏这一帧已经排过了，读数晚一帧（16 ms）比在正文下面再压一条
             * 灰字（挤高度、和滚动条抢视线）划算。 */
            snprintf(s->info, sizeof s->info, "第 %d 行, 第 %d 列 · %d 行 · %d 字节 · %s",
                     r.line, r.column, r.line_count, r.length,
                     s->dirty ? "有未保存的改动（Ctrl+S 保存）" : "已保存");
        }
    }
}

/* 输出日志：这一路的事件流水。正文是内存控制台（cui_log_buffer + cui_log_view），
 * 与接收区那个文件背书的日志视图不是一回事：事件量小、要的是一眼扫过去，
 * 不需要索引、搜索线程与磁盘。
 *
 * 时间戳与级别都由组件负责（HH:MM:SS.mmm、按级别上色、按级别过滤、warn/error
 * 带淡底），这里只把类别写在正文开头。 */
static void uv_draw_events(cui_ctx *ui, uv_page *p, uv_port *a) {
    (void)p;
    if (!a->evt_text) {
        cui_text(ui, "输出日志不可用：内存缓冲没有铺开（串口本身不受影响）",
                 .width = CUI_FILL, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        return;
    }
    /* 时间戳由组件画（HH:MM:SS.mmm），级别也由它上色与过滤；正文里只留类别与事件，
     * 于是每行读起来是「时间 级别 类别 正文」四列。 */
    char lid[48];
    snprintf(lid, sizeof lid, "uart.evt.%d", a->slot);
    cui_log_view(ui, lid, &a->evt_log,
                 .height = -1,          /* 填满功能面板剩下的高度 */
                 .timestamps = true,
                 .size = 12);
}

static void uv_draw_functions(cui_ctx *ui, uv_page *p, uv_port *a) {
    static const char *const tabs[4] = { "单条发送", "多条发送", "输出日志", "Lua脚本" };
    static const char *const icons[4] = { CUI_CODICON_SEND, CUI_CODICON_LIST_UNORDERED,
                                          CUI_CODICON_OUTPUT, CUI_CODICON_CODE };
    if (a->fn_tab < 0 || a->fn_tab > 3) a->fn_tab = 0;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        /* 页签条这一行：左边页签、右边工具按钮。 */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 0,
                .align = CUI_ALIGN_CENTER) {
            /* 页签吃掉剩余宽度，工具区才被挤到右端 */
            cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 0) {
                cui_tabs(ui, "uart.fn.tabs", tabs, 4, &a->fn_tab, .icons = icons,
                         .size = CUI_SIZE_SM, .pad = 8, .gap = 2, .no_rule = true);
            }
            /* 右侧工具区。以后要加的（清屏、复制、更多…）都往这个 row 里排，
             * 靠右成组；别塞进页签条内部——那会把两个页签的宽度挤掉。 */
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 2,
                    .pad_x = 4, .align = CUI_ALIGN_CENTER) {
                /* 收起：整块功能面板折到 0 高，页签也跟着走；恢复靠拖分隔条
                 * （那条线在折叠态下会变粗变亮，当把手用）。图标用 x：它表达的
                 * 是"关掉这块面板"，与窗口的关闭是同一个动作。收起也要落盘
                 * （split = 0），下次启动就停在收起来的样子。 */
                if (cui_icon_button(ui, CUI_CODICON_CHROME_CLOSE,
                                    .size = CUI_SIZE_SM,
                                    .tooltip = "关闭功能区（拖回分隔条可展开）")) {
                    a->fn_fold = true;
                    uv_split_save(a);
                }
            }
        }
        /* 内容区：上下左右各留 4 点、行间 2 点——功能面板本来就矮，边距再宽就
         * 只剩框了。 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad_x = 4, .pad_y = 2,
                   .gap = 2) {
            if (a->fn_tab == 3) uv_draw_lua(ui, p, a);
            else if (a->fn_tab == 2) uv_draw_events(ui, p, a);
            else if (a->fn_tab == 1) uv_draw_multi_send(ui, p, a);
            else uv_draw_single_send(ui, p, a);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 状态栏                                                                    */
/* ------------------------------------------------------------------------ */

/* 左边：这一路串口的设备与参数，就地可改。每格前面带一行小字说明它是什么：
 * 状态栏比表单矮，标签比悬停提示更直接。 */
static void uv_status_config(cui_ctx *ui, uv_page *p, uv_port *a) {
    int n = uv_bar_choices(p, a);
    /* 串口这一路的状态：只松/接句柄，面板、日志、参数都留着。
     * 三态电源开关：
     *   已打开  开：轨道绿、滑块靠右（点它 = 关闭串口）
     *   待插入  开的样子，但滑块停在正中、变成三个点（打开着被拔掉，等同一台设备
     *           回来；点它 = 放弃等待，落到关闭态）
     *   已关闭  关：轨道灰、滑块靠左（点它 = 打开串口）
     * id 是固定的 "uart.bar.power"：文字变、状态变，动画与悬停底都不会跟着丢。 */
    {
        cui_status_power_state st = a->serial ? CUI_STATUS_POWER_ON
                                   : a->wait_insert ? CUI_STATUS_POWER_WAIT
                                                    : CUI_STATUS_POWER_OFF;
        const char *word = st == CUI_STATUS_POWER_ON   ? "已打开"
                         : st == CUI_STATUS_POWER_WAIT ? "待插入"
                                                       : "已关闭";
        const char *tip = st == CUI_STATUS_POWER_ON   ? "关闭串口"
                        : st == CUI_STATUS_POWER_WAIT ? "设备已拔除，等待同一台设备重新插入；点击放弃等待"
                                                      : "打开串口";
        if (cui_status_bar_power(ui, "uart.bar.power", word, &st, .tooltip = tip)) {
            if (a->wait_insert) {
                /* 串口本来就断了，这一下只是"不再等了"：面板与日志原样保留 */
                uv_wait_cancel(a);
                uv_msg_at(p, a->slot, "已放弃等待 %s 重新插入", a->name);
                uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "放弃等待 %s 重新插入", a->name);
            } else {
                uv_port_toggle_power(ui, p, a, st == CUI_STATUS_POWER_ON);
            }
        }
    }

    int sel = p->bar_index < 0 ? 0 : p->bar_index;
    /* 和主页卡片同格式（"COM4:设备描述"），所以这一格要比只写端口号时宽：
     * 描述长的时候仍会被省略号截断，但"COM4:USB-Enhanc…"已经能分清是哪个设备。
     * 栏真的放不下时由宽度预算整条省掉，不会挤掉后面的格。 */
    if (cui_status_bar_select(ui, "uart.bar.port", p->bar_choices, n, &sel,
                              .label = "串口:", .width = 128,
                              .tooltip = a->description[0] ? a->description : a->name)) {
        if (sel >= 0 && sel < n) {
            /* 候选写的是 "COM3:设备描述"，切换只认冒号前面那截 */
            char name[UV_PORT_NAME_CAP];
            uv_choice_port_name(p->bar_choices[sel], name, sizeof name);
            uv_switch_port(ui, p, a, name);
        }
    }

    {
        int idx = uv_baud_find(uv_baud_rate(&a->baud));
        if (idx < 0) idx = uv_baud_intern(uv_baud_rate(&a->baud));
        const char *items[UV_BAUD_POOL_MAX];
        int bn = uv_baud_items_build(items);
        if (cui_status_bar_select(ui, "uart.bar.baud", items, bn, &idx, .label = "波特率:",
                                  .editable = true, .custom_label = "自定义…",
                                  .custom_value = a->baud.text,
                                  .custom_value_cap = sizeof a->baud.text,
                                  .custom_check = uv_baud_check,
                                  .custom_error = UV_BAUD_ERROR,
                                  .tooltip = "下拉选常用值；双击可直接输入自定义波特率")) {
            /* 自定义值同样按大小插回候选表，展开时它就在该在的位置上 */
            if (idx >= 0 && idx < bn) a->baud.rate = atoi(items[idx]);
            else if (a->baud.text[0]) a->baud.rate = atoi(a->baud.text);
            if (a->baud.rate > 0) uv_baud_intern(a->baud.rate);
            uv_apply_param(p, a, UV_PARAM_BAUD);
        }
    }

    /* 数据位 / 停止位 / 校验位合成一格：一行塞三个下拉太挤，而这三项总是一起调。
     * 点开是一张浮层，每项一行、各一排选项，改完一项还能接着改下一项。 */
    {
        static const char *const names[3] = { "数据位", "停止位", "校验位" };
        static const char *const *const groups[3] = { k_data_bits, k_stop_bits, k_parities };
        const int counts[3] = {
            (int)(sizeof k_data_bits / sizeof k_data_bits[0]),
            (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]),
            (int)(sizeof k_parities / sizeof k_parities[0])
        };
        int *vals[3] = { &a->data_bits_index, &a->stop_bits_index, &a->parity_index };
        int db = a->data_bits_index, sb = a->stop_bits_index, par = a->parity_index;
        /* 提示里把那三项读全（"8 数据位、1 停止位、无校验"）：触发器上只有
         * "8,1,无"三个数字，悬停能补上单位就不必点开浮层去确认 */
        int di = a->data_bits_index, si = a->stop_bits_index, pi = a->parity_index;
        if (di < 0 || di >= (int)(sizeof k_data_bits / sizeof k_data_bits[0])) di = 3;
        if (si < 0 || si >= (int)(sizeof k_stop_bits / sizeof k_stop_bits[0])) si = 0;
        if (pi < 0 || pi >= (int)(sizeof k_parities / sizeof k_parities[0])) pi = 0;
        snprintf(p->stat[8], sizeof p->stat[8], "%s数据位、%s停止位、%s校验",
                 k_data_bits[di], k_stop_bits[si], k_parities[pi]);

        /* 宽度按内容走：校验位选“标记”时这一格会变宽，宁可整格挪一点，
         * 也不要把末尾截掉——那正好是要读的那一项 */
        if (cui_status_bar_settings(ui, "uart.bar.frame", names, groups, counts, vals, 3,
                                    .tooltip = p->stat[8])) {
            if (db != a->data_bits_index) uv_apply_param(p, a, UV_PARAM_DATA_BITS);
            if (sb != a->stop_bits_index) uv_apply_param(p, a, UV_PARAM_STOP_BITS);
            if (par != a->parity_index) uv_apply_param(p, a, UV_PARAM_PARITY);
        }
    }

    /* 分割线：左边是「这一路的配置」，右边是「这一路日志的状态」 */
    cui_separator(ui);

    /* 时间显示：每行开头补 [时:分:秒.毫秒]，做法同 notelog.c 的 lexAppendTs——
     * 只补在行首，一块数据被拆成几次读进来也不会多出时间戳 */
    {
        bool show_time = a->show_time;
        if (cui_status_bar_checkbox(ui, "uart.bar.time", "显示时间", &show_time,
                                    .tooltip = a->show_time ? "关掉行首时间戳"
                                                            : "在每行开头显示数据到达的时间")) {
            a->show_time = show_time;
            uv_msg_at(p, a->slot, "行首时间戳已%s", show_time ? "打开" : "关闭");
            uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "行首时间戳%s", show_time ? "打开" : "关闭");
        }
    }

    cui_separator(ui);

    /* 接收数据的显示格式：HEX / ASCII。换格式只影响之后收到的数据，
     * 已经写进日志的内容保持原样 */
    if (cui_status_bar_radio_group(ui, "uart.bar.format", k_formats,
                                   (int)(sizeof k_formats / sizeof k_formats[0]),
                                   &a->fmt_index, .tooltip = "接收数据的显示格式")) {
        uv_hex_flush(a);            /* 攒着的半行还是按旧格式收尾 */
        a->line_start = true;
        a->hex_fresh = true;
        a->last_rx_tick = 0;
        uv_msg_at(p, a->slot, "接收显示已切换为 %s", k_formats[a->fmt_index]);
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "接收显示切换为 %s（只影响之后收到的数据）",
               k_formats[a->fmt_index]);
    }

    cui_separator(ui);

    /* 清理：清空当前这一路的日志内容，并新建一份原始日志文件从 0 接收。
     * 图标用 codicon 的 clear-all（VS Code 终端里"清屏"就是它）。纯图标条目，
     * 文案靠悬停提示；id 里带稳定 key，提示换字也不会丢悬停态。
     * 图标按 16×16 画、左右 pad 收到 3：条目行高固定 22 点（状态栏高度由它定，
     * 不会因为图标变大而变高），16 + 上下各 3 正好顶满，整块是 22×22 的方形；
     * 12 号字形的笔画落在半个像素上会发虚，16 是这套图标字体的整数栅格点。 */
    if (cui_status_bar_item(ui, "###uart.bar.clear", .icon = CUI_CODICON_CLEAR_ALL,
                            .icon_size = 16, .pad = 3,
                            .tooltip = "清空当前接收，并重新开始"))
        uv_clear_request(a);

    /* 用户要的两条线：HEX/ASCII 与清理图标之间一条，清理图标之后再来一条，
     * 把它和右侧的光标/文件这些"读数"分开 */
    cui_separator(ui);
    cui_status_bar_spacer(ui);

    /* 这一路的最后一条消息：编码报错、写失败、开关切换……都是"刚才那一下"的
     * 反馈，得让人看见——功能面板里没有地方放提示条，状态栏中段这块留白正好。
     * 夹在两段弹性留白之间居中，出现与退场都不会把左边的配置、右边的读数推来
     * 推去；点它一下可以提前收起。 */
    if (p->message[0] && p->msg_slot == a->slot && GetTickCount64() < p->msg_until) {
        snprintf(p->stat[10], sizeof p->stat[10], "%s###uart.bar.msg", p->message);
        cui_status_bar_text(ui, p->stat[10], .icon = CUI_CODICON_INFO,
                            .tooltip = p->message);
        cui_status_bar_spacer(ui);
    }

    if (!a->view) return;
    cui_logview_view_state st;
    memset(&st, 0, sizeof st);
    cui_logview_view_get_state(a->view, &st);

    /* 与 src/logview 的状态栏同一套说法。两处细节：
     *
     *  1) 顺序按"宽度变化频率"排，且宽度会涨的项一律排在光标位置右边。
     *     光标一动行列就得跟着变，它右侧又有同词/丢弃/文件在涨，把它放右边
     *     会被反复左右推；放最左则左边只有留白，谁也推不动它。
     *  2) 文字会变的格都带 "###稳定 key"。状态栏控件的 id 取自标签文字
     *     （见 cui_make_id 的约定），不带 key 的话每来一批数据 id 就换一个，
     *     悬停态与提示气泡的计时全部从头开始，表现为气泡"一闪一闪"。 */

    /* 光标位置：点击把光标所在行居中显示（不动光标、不改选区）。
     * 用 caret_hint 而不是 st.caret_line：滚出视口后那一格必须还在，
     * 否则"把光标找回来"的入口正好在需要它的时候消失。 */
    {
        uint64_t line = 0, col = 0;
        if (cui_logview_view_caret_hint(a->view, &line, &col)) {
            /* 已选择按原文字节计，与 src/logview 的说法一致：同一个数在
             * 两个页面里不能一个按字节、一个按字符，否则复制上限看着对不上。
             * 行尾 CR 由 view 减掉（它是零宽字素，用户眼里没有这个字）。 */
            uint64_t sel_bytes = st.selection_bytes;
            if (sel_bytes)
                snprintf(p->stat[9], sizeof p->stat[9], "行%llu, 列%llu (已选择%llu)###uart.bar.caret",
                         (unsigned long long)line, (unsigned long long)col,
                         (unsigned long long)sel_bytes);
            else
                snprintf(p->stat[9], sizeof p->stat[9], "行%llu, 列%llu###uart.bar.caret",
                         (unsigned long long)line, (unsigned long long)col);
            if (cui_status_bar_item(ui, p->stat[9],
                                    .tooltip = "光标位置\n点击把光标所在行居中显示"))
                cui_logview_view_reveal_center(a->view, st.caret);
        }
    }

    cui_logview_search_state occ;
    memset(&occ, 0, sizeof occ);
    cui_logview_view_occurrence_state(a->view, &occ);
    if (occ.count > 0) {
        char num[32];
        uv_fmt_count((unsigned long long)occ.count, num, sizeof num);
        snprintf(p->stat[7], sizeof p->stat[7], "%s 处同词###uart.bar.occ", num);
        cui_status_bar_item(ui, p->stat[7], .tooltip = "当前搜索词在日志里的出现次数");
    }

    unsigned long long lost = a->rx_dropped + a->log_dropped;
    if (lost) {
        uv_fmt_bytes(lost, p->stat[4], sizeof p->stat[4]);
        snprintf(p->stat[5], sizeof p->stat[5], "显示丢弃 %s###uart.bar.lost", p->stat[4]);
        cui_status_bar_item(ui, p->stat[5], .tone = CUI_TONE_DANGER,
                            .tooltip = "显示链路来不及处理而少显示的字节。"
                                       "原始字节已单独落盘，文件里是完整的");
    }

    /* 落盘是硬性要求，但"落盘多少 / 界面这份日志多长"本来就是同一个问题，
     * 拆成两格既占地方又容易读错，所以合并成一格：`文件: 落盘/字节 单位`。
     * 两个数用同一单位（按较大的那个定），才能一眼看出差多少。
     * 点击这一格在资源管理器里定位这份原始日志。 */
    {
        long long raw_failed = (long long)a->raw.failed;
        char pair[64];
        uv_fmt_bytes_pair((unsigned long long)a->raw.bytes, (unsigned long long)st.size,
                          pair, sizeof pair);
        snprintf(p->stat[6], sizeof p->stat[6], "文件: %s###uart.bar.file", pair);
        if (raw_failed > 0) {
            /* 写失败必须一眼看见：红字 + 提示里给出失败字节与错误码 */
            snprintf(p->stat[1], sizeof p->stat[1],
                     "写盘失败 %lld 字节（系统错误 %ld），未写入的部分只在界面缓冲里",
                     raw_failed, (long)a->raw.error);
            if (cui_status_bar_item(ui, p->stat[6], .tone = CUI_TONE_DANGER,
                                    .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else if (a->raw.file) {
            snprintf(p->stat[1], sizeof p->stat[1], "%s\n点击在资源管理器中显示",
                     a->raw.path[0] ? a->raw.path : "原始字节已写入日志文件");
            if (cui_status_bar_item(ui, p->stat[6], .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else if (a->serial) {
            /* 串口开着却没有文件：rawlog_open 失败，硬性要求没做到，必须红着 */
            uv_fmt_bytes_pair(0, (unsigned long long)st.size, pair, sizeof pair);
            snprintf(p->stat[6], sizeof p->stat[6], "无文件 %s###uart.bar.file", pair);
            if (cui_status_bar_item(ui, p->stat[6], .tone = CUI_TONE_DANGER,
                                    .tooltip = "原始日志文件创建失败，这路数据只存在于界面缓冲中"))
                uv_reveal_path(a->raw.path_w);
        } else if (a->raw.path[0]) {
            /* 串口临时关掉了：rawlog 已经收尾（句柄关了，字节数定格在关闭那一刻），
             * 但这一格是"这一路数据去哪儿了"的交代，不能跟着串口一起消失 ——
             * 日志、面板都还在，读数凭什么没了。文件还在盘上，点开照样能定位。 */
            snprintf(p->stat[1], sizeof p->stat[1],
                     "%s\n串口已关闭，文件已收尾保存\n点击在资源管理器中显示", a->raw.path);
            if (cui_status_bar_item(ui, p->stat[6], .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else {
            /* 关着、而且从来没有文件（一个字节都没收到，空文件按约定删掉了）：
             * 仍然留着这一格，用 0 和说明交代清楚。整条消失会让人以为界面漏了
             * 东西，也不知道这一路到底有没有落盘。 */
            uv_fmt_bytes_pair(0, (unsigned long long)st.size, pair, sizeof pair);
            snprintf(p->stat[6], sizeof p->stat[6], "文件: %s###uart.bar.file", pair);
            cui_status_bar_item(ui, p->stat[6],
                                .tooltip = "本次没有收到数据，未生成原始日志文件");
        }
    }
}

static void uv_status(cui_ctx *ui, uv_page *p) {
    uv_port *a = uv_active_port(p);
    int open_count = uv_open_count(p);
    cui_color bg_color = cui_get_theme_mode(ui) == CUI_THEME_LIGHT ? CUI_RGB(0xf5f7fa) : CUI_RGB(0x090c11);
    /* id 是给上层量高度用的（串口页总高度 = 上半页 + 这一块），不是给命中用的：
     * 状态栏自己的命中 id 还是里面那条 cui_status_bar 的 "uartview/status"。 */
    cui_column(ui, .id = UV_STATUS_ID, .width = CUI_FILL, .height = CUI_FIT, .bg = bg_color) {
        cui_status_bar(ui, "uartview/status", .no_border = false) {
            if (a) {
                /* 有激活的串口面板：左边第一格就是它的设备，后面是参数 */
                uv_status_config(ui, p, a);
            } else {
                /* 主页：只显示与具体串口无关的那句话；打开失败时槽位已经
                 * 回收，消息也随之退回成通用提示，所以失败原因还看得见 */
                const char *hint = (p->message[0] && p->msg_slot < 0 &&
                                    GetTickCount64() < p->msg_until) ? p->message : "就绪";
                cui_status_bar_text(ui, hint, .icon = CUI_CODICON_INFO);
                cui_status_bar_spacer(ui);
                if (open_count > 0)
                    snprintf(p->stat[0], sizeof p->stat[0], "%d 个串口已打开", open_count);
                else
                    snprintf(p->stat[0], sizeof p->stat[0], "%d 个串口可用",
                             (int)(p->ports ? p->ports->length : 0));
                cui_status_bar_item(ui, p->stat[0],
                                    .tooltip = open_count > 0 ? "切到串口标签页查看它的状态"
                                                              : "当前没有打开的串口");
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 每帧                                                                      */
/* ------------------------------------------------------------------------ */

/* 收包线程 → 界面：数据到了就把帧循环叫醒一次（回调必须线程安全，内部自己节流）。 */
void uartview_page_set_waker(uv_page *p, void (*wake)(void *user), void *user) {
    if (!p) return;
    p->wake = wake;
    p->wake_user = user;
}

uv_page *uartview_page_create(cui_ctx *ui, bool light) {    if (!ui) return NULL;
    uv_page *p = (uv_page *)calloc(1, sizeof *p);
    if (!p) return NULL;

    p->light = light;
    p->setup_port = -1;
    /* 主页预填的波特率：上次真正用过的那个（没记录过才退回 115200）。
     * 候选表里有没有这一档不用管，uv_baud_field 会补进去。 */
    int last = cim_config_baud_last();
    p->setup_baud.rate = (last >= 50 && last <= 4000000) ? last : 115200;
    p->setup_data_bits = 3;     /* 8 */
    p->setup_stop_bits = 0;     /* 1 */
    p->setup_parity = 0;        /* 无 */
    p->active_slot = -1;
    p->msg_slot = -1;
    p->ctx_hit_slot = -1;

    uv_refresh_ports(p, false);
    if (!p->ports || !p->ports->length)
        uv_msg(p, "未发现串口设备，可点刷新重试");
    else
        uv_msg(p, "选择串口与参数后打开");
    return p;
}

/* 每帧"泵"：把接收环形缓冲搬进日志视图，与这一页画不画无关。
 *
 * 为什么不能放在 uartview_page_draw 里：接收线程只往 1 MB 环形缓冲里写，满了就
 * **丢数据**（uv_reader_main 的 rx_dropped）。以前这段泵在绘制路径里，用户切到
 * 「日志」页、或者窗口最小化时这一页根本不画，缓冲最多撑约 1 分钟（115200）就
 * 开始静默丢包。数据通路不该依赖可见性，所以把它抬到帧循环里、由宿主每帧调用。
 *
 * 有数据待搬时顺便请求一次唤醒：否则界面闲着（没有输入、没有动画）时帧循环会
 * 一直睡，泵也跟着停。 */
void uartview_page_tick(cui_ctx *ui, uv_page *p) {
    if (!p) return;

    /* 这里**没有**Lua 脚本的落盘：写盘只由保存按钮 / Ctrl+S 触发，见 uv_lua_save。
     * 以前这里有个去抖自动保存，用户在外部编辑器里对着改的时候会被程序抢先写掉。 */

    /* 设备列表不再定时重枚举：插拔由系统通知直接改（见 uv_device_msg），
     * 只有"睡眠期间可能错过通知"这一种情况才整表重查一次。 */
    if (p->ports_stale) {
        p->ports_stale = false;
        uv_refresh_ports(p, false);
        /* 睡着时的插拔不会补发通知：重查完顺手看看等待中的那几路回来没有 */
        uv_wait_resume_scan(ui, p);
    }
    unsigned pending = 0;
    ULONGLONG now = GetTickCount64();
    /* 定时/循环发送的下一次到期时间，0 表示没有在跑的定时器。取最小值去请求
     * 唤醒：两个都开着时按先到的那个排，不会漏发也不会空转。 */
    ULONGLONG next_due = 0;
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (!a->used) continue;
        /* 清理请求：换文件/清视图都要在这里做（帧首、绘制之前），不阻塞界面 */
        uv_clear_step(ui, p, a);
        /* 后台标签也要推进视图的 IO 队列：它不绘制，append 的完成项就没人取，
         * 32 个写槽一满，后面收到的显示数据只能丢。原始流落盘不受影响，但界面
         * 会缺一段，用户看到的就是"后台串口丢了很多"。 */
        if (ui && a->view) cui_logview_view_pump(ui, a->view);
        /* 查找条件轮询：300 ms 一次，够跟上用户改条件的节奏，又不会每帧去读
         * 那份快照（里面是一串字符串拷贝）。 */
        if (a->view && now >= a->evt_find_check) {
            a->evt_find_check = now + 300;
            uv_evt_track_find(a);
        }
        if (a->rx_used) pending = 1;
        if (a->pending_len) pending = 1;
        uv_port_drain(a);

        /* 这一路的脚本：先 drain 把字节投进 serial/rx，再推进协程。
         * sys.wait 的到期时刻并进 next_due——界面静止时帧循环会睡，不排醒，
         * 脚本里的 wait 就会拖到下一次鼠标动才回来。 */
        if (a->lua_vm) {
            lua_ext_pump(a->lua_vm, now);
            uint64_t due = lua_ext_next_due(a->lua_vm);
            if (due && (!next_due || due < next_due)) next_due = (ULONGLONG)due;
        }

        /* ---- 发送按钮的"转一圈" ----
         * 期间这一路不会有别的事件来催帧，不在这里预约的话，帧循环一睡，按钮
         * 会一直停在"发送中"直到下次鼠标动。到期时刻并进 next_due 一起排。 */
        if (a->send_busy) {
            if (now >= a->send_busy_until) a->send_busy = false;
            else if (!next_due || a->send_busy_until < next_due) next_due = a->send_busy_until;
        }

        /* ---- 发送反馈的退场 ----
         * 到点就清空，并预约那一刻的帧：否则这句话会一直停在 Tx 后面，直到下一次
         * 鼠标动才消失（界面是事件驱动的，没有输入就不会重画）。 */
        if (a->io_note_until) {
            if (now >= a->io_note_until) {
                a->io_note[0] = 0;
                a->io_note_until = 0;
            } else if (!next_due || a->io_note_until < next_due) {
                next_due = a->io_note_until;
            }
        }

        /* ---- 定时发送 ----
         * 放在 tick 里而不是画的时候：切到日志页、窗口最小化时这一页不画，
         * 定时器却该照常走。这也是"数据通路不能挂在可见性上"的同一条规矩。
         * 串口关着时不发，但也不清开关——面板还在，等它接回来继续走。 */
        if (!a->serial) {
            a->next_send_tick = 0;
            a->next_multi_tick = 0;
            continue;
        }
        int period = uv_period_ms(a);
        if (a->timed_send) {
            if (!a->next_send_tick) a->next_send_tick = now + (ULONGLONG)period;
            else if (now >= a->next_send_tick) {
                if (uv_send_tick(p, a)) {
                    a->next_send_tick = now + (ULONGLONG)period;
                } else {
                    /* 编码报错、内容为空、写失败：停掉定时，别让同一个错误每个
                     * 周期都往状态栏刷一遍（与参考实现一致：定时器动作失败就
                     * 关掉定时开关）。开关回到界面上是关的，用户改好再开。 */
                    a->timed_send = false;
                    a->next_send_tick = 0;
                    uv_note(a, "定时发送已停止：上一条没发出去");
                    uv_evt(a, UV_LVL_WARN, UV_CAT_SEND, "定时发送已停止：上一条没发出去（周期 %d ms）", period);
                }
            }
            if (a->next_send_tick && (!next_due || a->next_send_tick < next_due))
                next_due = a->next_send_tick;
        } else {
            a->next_send_tick = 0;
        }
        if (a->multi_cycle) {
            if (!a->next_multi_tick) a->next_multi_tick = now + (ULONGLONG)period;
            else if (now >= a->next_multi_tick) {
                if (uv_send_multi_next(p, a)) {
                    a->next_multi_tick = now + (ULONGLONG)period;
                } else {
                    /* 同上：发不出去就停，循环没有"下一条"可等 */
                    a->multi_cycle = false;
                    a->next_multi_tick = 0;
                    uv_note(a, "循环发送已停止：上一条没发出去");
                    uv_evt(a, UV_LVL_WARN, UV_CAT_SEND, "循环发送已停止：上一条没发出去（周期 %d ms）", period);
                }
            }
            if (a->next_multi_tick && (!next_due || a->next_multi_tick < next_due))
                next_due = a->next_multi_tick;
        } else {
            a->next_multi_tick = 0;
        }
    }
    if (pending && ui) cui_request_wakeup(ui, 0.02f);
    /* 定时器要到点了：让帧循环别睡过头。上限 1 秒（配置/插拔那些兜底检查也就
     * 这个粒度，顺带保持界面"活着"），下限 5 ms 免得空转。 */
    if (next_due && ui) {
        float wait = next_due > now ? (float)(next_due - now) / 1000.0f : 0.005f;
        if (wait < 0.005f) wait = 0.005f;
        if (wait > 1.0f) wait = 1.0f;
        cui_request_wakeup(ui, wait);
    }
}

/* 上段：标签条 + 选中的那一页。
 *
 * 标签条与正文共用一列：条带坐在 SURFACE_MUTED 上、正文是 SURFACE，选中的那一
 * 页和下面的正文连成一片——和日志页、停靠面板的层次是同一套。
 *
 * 本帧的点击结果当场生效：点了哪一页，下面的正文这一帧就换成哪一页（引擎的
 * 标签条自己晚一帧才把高亮挪过去，这一帧高亮还是旧页——与日志页一致）。 */
static void uv_tabs_draw(cui_ctx *ui, uv_page *p) {
    /* 先对齐顺序：关掉的槽位摘掉、缺的主页补回来、新开的补在末尾，然后才铺标签 */
    uv_tab_sync(p);

    cui_doc_tab tabs[UV_MAX_PORTS + 1];
    memset(tabs, 0, sizeof tabs);
    int n = 0;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s < 0) {
            tabs[n].title = UV_HOME_TITLE;
            tabs[n].icon = CUI_CODICON_HOME;
            tabs[n].tooltip = "设备与参数：选择串口并打开";
            tabs[n].no_close = true;    /* 主页常驻：它是"再开一路"的唯一入口 */
        } else {
            uv_port *a = &p->slots[s];
            tabs[n].title = a->title;
            tabs[n].icon = CUI_CODICON_PLUG;
            tabs[n].tooltip = a->description[0] ? a->description : a->name;
        }
        n++;
    }

    /* 选中项每帧从 active_slot 现算：页面状态只有这一份，标签条不另存一份，
     * 免得两边对不上（例如串口是被状态栏/设备插拔关掉的）。 */
    int sel = uv_tab_index(p, p->active_slot >= 0 ? p->active_slot : -1);
    if (sel < 0) sel = 0;
    /* shortcuts：Ctrl+Tab / Ctrl+Shift+Tab / Ctrl+W 在窗口任意位置生效，
     * 与日志页保持一致 */
    cui_doc_tabs_result r = cui_doc_tabs(ui, UV_TABS_ID, tabs, n, &sel,
                                        .shortcuts = true);

    /* 先移动再关闭：同一帧里两件事都发生时，关闭的下标才指在移动后的位置上
     * （与日志页同一套次序）。 */
    if (r.move_from >= 0 && r.move_to >= 0) uv_tab_move(p, r.move_from, r.move_to);
    if (r.close >= 0 && r.close < n && p->tab_order[r.close] >= 0) {
        /* 主页那张标签没有 x（no_close），走到这里的一定是某一路串口 */
        uv_port *a = &p->slots[p->tab_order[r.close]];
        uv_port_stop(p, a, true);       /* 关标签 = 关串口：线程、句柄、视图一起收 */
        uv_tab_sync(p);
        /* 关掉的是选中项：停在同一位置上（也就是原来的后一页）；关掉的是它
         * 前面那一页：选中项跟着左移一位。 */
        if (sel > r.close) sel--;
        else if (sel == r.close) sel = UV_MIN(r.close, p->tab_count - 1);
    }
    if (sel < 0) sel = 0;
    if (sel >= p->tab_count) sel = p->tab_count - 1;
    p->active_slot = sel >= 0 ? p->tab_order[sel] : -1;
}

/* 上段整块：条带在上，正文在下。 */
static void uv_tabs_and_body(cui_ctx *ui, uv_page *p) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0,
               .bg = CUI_COLOR_SURFACE_MUTED) {
        uv_tabs_draw(ui, p);
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                .bg = CUI_COLOR_SURFACE) {
            if (p->active_slot < 0) uv_draw_setup(ui, p);
            else uv_draw_port(ui, p, &p->slots[p->active_slot]);
        }
    }
}

/* 多条发送的"删除这一条？"确认框。画在页这一层：它是模态浮层，不该被功能区那个
 * 裁剪盒切掉（列表在 cui_scroll 里，裁剪更狠），而且必须压在所有面板之上。
 * 删除是破坏性的、又没有撤销，所以一律先问一次——这是这一页唯一会丢数据的动作。 */
static void uv_multi_delete_dialog(cui_ctx *ui, uv_page *p) {
    if (!p->multi_del_open) return;
    if (p->multi_del_slot < 0 || p->multi_del_slot >= UV_MAX_PORTS) {
        p->multi_del_open = false;
        return;
    }
    uv_port *a = &p->slots[p->multi_del_slot];
    /* 描述里带上那条指令本身：一屏七八条长得很像，只说"这条"没法确认删的是哪条。
     * 备注优先（用户写备注就是为了认它），没有就退回指令文本。 */
    const char *what = "这条指令";
    if (p->multi_del_at >= 0 && p->multi_del_at < a->multi_count) {
        const cim_send_item *it = &a->multi_items[p->multi_del_at];
        if (it->note[0]) what = it->note;
        else if (it->text[0]) what = it->text;
    }
    char desc[200];
    snprintf(desc, sizeof desc, "「%.70s」将从列表里移除，不能撤销。", what);
    uv_utf8_clip(desc);
    cui_dialog(ui, "删除这条指令？", &p->multi_del_open,
               .description = desc, .width = 400) {
        cui_dialog_footer(ui) {
            if (cui_button(ui, "取消")) p->multi_del_open = false;
            if (cui_button(ui, "删除", .variant = CUI_BUTTON_DANGER)) {
                uv_multi_remove(a, p->multi_del_at);
                p->multi_del_open = false;
                p->multi_del_at = -1;
            }
        }
    }
}

void uartview_page_draw(cui_ctx *ui, uv_page *p) {
    if (!ui || !p) return;

    p->ctx_hit_slot = -1;

    /* 中段只属于"某一路串口"：停在首页时它既不存在也不参与布局，上段直接吃满
     * 状态栏以上的全部高度，分隔条也不画——没有下半段可拖，拖什么？
     * 每路的比例与页签都记在 uv_port 里，所以切标签回来还是原来那份布局。 */
    uv_port *act = uv_active_port(p);

    /* 上半页（两段 + 菜单）与状态栏是**兄弟**：这一块走 GROW(1) 吃掉状态栏以外
     * 的全部高度。 */
    cui_column(ui, .id = UV_STACK_ID, .width = CUI_FILL, .height = CUI_GROW(1),
               .gap = 0) {
        /* 上下两段能用的总高度、分隔条要横跨的宽度，都从**视口**算（见下）。 */
        bool folded = act && act->fn_fold;
        cui_rect st = cui_get_rect(ui, cui_make_id(ui, UV_STACK_ID));
        cui_rect sr = cui_get_rect(ui, cui_make_id(ui, UV_STATUS_ID));
        /* 可用高度**不能**从 stack 自己上一帧的矩形拿。两段都是像素定高，而像素
         * 高度在测量里就是子项的 minc（`CUI_SIZE_FIXED` 的 pref = minc = 值），
         * 于是 stack 的 minc 恰好等于上一帧两段之和。窗口缩小那一帧，父列按 GROW
         * 只肯给新高度，但 GROW 子项被自己的 minc（旧的大值）顶住——这一列比
         * 页面高出一截，后面的状态栏整条被挤出窗口；下一帧再从被顶大的 stack
         * 矩形算 avail，值又回到旧的大小，永远退不回来（实测缩到 900x560 后
         * stack 仍是 922 高，状态栏 y=922）。
         *
         * 改成从视口算：视口高 - stack 的 y（页面列在导航右边，y 恒 0，留着这个
         * 减项是给以后可能加在页头上方的东西）- 状态栏高。avail 每帧只取决于
         * 窗口本身，与上一帧画成什么样无关，缩放当帧就收敛。 */
        float status_h = sr.h > 0 ? sr.h : 28.0f;
        cui_vec2 vp = cui_viewport_size(ui);
        float avail = vp.y - st.y - status_h;
        if (avail <= 0) avail = UV_MAX(UV_MIN_TOP + UV_MIN_BOTTOM, vp.y - 40.0f);
        /* 分隔条横跨整列：宽度同样从视口算，缩放那一帧才不会用上一帧的旧宽度。 */
        float stack_w = vp.x - st.x;
        /* 串口页总高度 = 上半页 + 状态栏：两者是同一层的兄弟、直接相接（外层列
         * gap 为 0），加起来就是这一页的高度，也是千分比的分母。 */
        float page_h = avail + status_h;
        /* 两段都用**像素**定高，谁也别用 CUI_FILL。两个理由：
         *
         *  1. 引擎分 GROW 时会先给每个子项 min_height、剩下的才按权重分，权重比
         *     与实际像素差一个截距（实测 62% 的权重只画出 60% 的高度），拖动就成
         *     了"手到了、线还没到"。给像素，比例就是纯粹的"功能区占整页的几成"。
         *  2. CUI_FILL 的子项收缩的下限是它自己的**最小内容高度**。功能面板最小
         *     内容高度比 UV_MIN_BOTTOM 大（输出日志那页 = 工具条 + 列表的 80 点
         *     下限 ≈ 152 点），拖到下限时中段缩不到 120，这一列于是比容器高出一
         *     截——被顶出去的是同一列后面的状态栏，它整条掉到窗口外面。中段改成
         *     像素高度、加 clip：分给它多少就占多少，装不下的内容裁掉，状态栏
         *     永远在窗口里。
         *
         * 收起时上段直接 CUI_FILL，吃满状态栏以上的全部高度，分界线也就落在
         * 底边——那正是折叠态把手的落点。 */
        float top_min = UV_MIN(UV_MIN_TOP, avail);   /* 窗口矮到放不下 180 时以窗口为准 */
        float fn_px = 0;
        if (act && !folded) fn_px = uv_fn_px_from_split(act->fn_permille, page_h, avail);
        float top_px = avail - fn_px;
        if (top_px < top_min) top_px = top_min;
        if (top_px > avail) top_px = avail;
        /* 中段拿到的不是"想要多少"而是"剩下多少"：上段被 min_height 顶回去时，
         * 中段必须跟着让，否则又是同一列溢出。 */
        fn_px = avail - top_px;

        /* 上：接收区（标签条 + 选中的那一页；页里只有这一路的接收日志） */
        cui_box(ui, .id = UV_TOP_ID, .width = CUI_FILL,
                .height = (act && !folded) ? CUI_PX(top_px) : CUI_FILL,
                .min_height = top_min) {
            uv_tabs_and_body(ui, p);
            /* 刚刚可能点了别的标签：中段与分隔条这一帧就跟着换到新选中的那一路
             * （上段的像素高度还是按旧比例算的，下一帧自己会对齐）。 */
            act = uv_active_port(p);
        }

        if (act) {
            /* 中：这一路串口的功能面板（单条发送 / 多条发送 / 输出日志）。收起时整块
             * 不建，分界线上那条把手还在——它是把面板拖回来的唯一入口。 */
            if (!act->fn_fold) {
                cui_box(ui, .id = UV_MID_ID, .width = CUI_FILL, .height = CUI_PX(fn_px), .clip = true) {
                    uv_draw_functions(ui, p, act);
                }
            }
            /* 分隔条最后画：它是覆盖层，不占高度也不需要跟谁抢位置，但要压在两侧
             * 窗格之上（命中优先），详见 uv_draw_split 上面的说明。 */
            uv_draw_split(ui, p, act, avail, page_h, top_px, stack_w);
        }
        /* 右键菜单是浮动层（进出不受窗格裁剪），留在 stack 里与前半页一起画 */
        uv_context_menu(ui, p);
    }
    /* 状态栏：固定高度的第三段，不跟着上面的比例动，也不参与拖拽 */
    uv_status(ui, p);
    /* 模态浮层最后画（它是浮动层，位置与调用点无关；放这里只是让"谁压谁"一眼可读） */
    uv_multi_delete_dialog(ui, p);
}

/* 别的实例改了功能区分栏比例（`uart.fn_split`）：把已经在的那几路调过去。
 * 收起态（0）在内存里换成默认比例 + fn_fold，与"新开一路"的落法一致。 */
void uartview_page_apply_fn_split(uv_page *p) {
    if (!p || p->sep_drag) return;   /* 手底下的线不动：拖完松手会自己写回去 */
    int v = cim_config_fn_split();
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (!a->used) continue;
        a->fn_fold = v <= 0;
        a->fn_permille = v > 0 ? v : CIM_CONFIG_FN_SPLIT_DEF;
    }
}

void uartview_page_set_light(uv_page *p, bool light) {
    if (!p || p->light == light) return;
    p->light = light;
    for (int i = 0; i < UV_MAX_PORTS; i++)
        if (p->slots[i].used) uv_port_theme(&p->slots[i], light);
}

void uartview_page_destroy(uv_page *p) {
    if (!p) return;
    /* 未保存的脚本改动直接丢掉，不在关窗口时替用户按下保存：这里静默写盘等于
     * 又把自动保存装了回来，而且是在用户最看不到的时候。uv_lua_state 是纯内存
     * 草稿，丢掉没有别的副作用（磁盘上那份文件原样保留）。 */
    /* 设备通知挂在窗口上：窗口还在（销毁顺序里页面先于 cui_app），先摘干净，
     * 免得句柄随页面一起消失。宿主显式调过 unwatch 也没关系，函数是幂等的。 */
    uartview_page_unwatch_devices(p, p->dev_app);
    /* 先摘掉叫醒回调，再停线程：线程那边会在持有回指指针的情况下调用它，
     * 而这个回调背后是 cui_app，销毁顺序不容出错。 */
    p->wake = NULL;
    p->wake_user = NULL;
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (a->used) uv_port_stop(p, a, false);
        if (a->rx_lock_ready) DeleteCriticalSection(&a->rx_lock);
        if (a->wake_evt) CloseHandle(a->wake_evt);
        free(a->pending);
        free(a->rx);
        rawlog_free(&a->raw);
        uv_evt_free(a);
    }
    win_serial_list_ports_free(p->ports);
    free(p);
}

/* ============================================================================
 *  跨实例同步：配置被别人改了
 * ----------------------------------------------------------------------------
 *  两个入口，都由 main 在 cim_config_tick() 报出"哪一块变了"之后调用：
 *      reload_rules  词法规则表换了 → 每个打开的面板重编一份
 *      sync_bauds    自定义波特率表换了 → 补进全局候选表
 *
 *  候选表（uv_baud_rates）是排好序的静态表，下拉每帧按速率现算下标，所以
 *  中途往里插值不会让已有选择错位——插进去就多一个能选的档位。
 * ==========================================================================*/
void uartview_page_sync_bauds(void) {
    int saved = cim_config_baud_count();
    for (int i = 0; i < saved; i++) {
        int rate = cim_config_baud_at(i);
        if (rate < 50 || rate > 4000000) continue;
        if (uv_baud_find(rate) < 0) uv_baud_intern(rate);
    }
}

void uartview_page_reload_rules(cui_ctx *ui, uv_page *p) {
    if (!p || !ui) return;
    char error[256] = {0};
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (!a->used || !a->view) continue;
        /* 每个面板各持一份规则对象，所以逐个换；先接新表再放旧表
         * （视图里存的是规则对象的裸指针，顺序反了就是 use-after-free）。 */
        cui_logview_rules *fresh = NULL;
        if (logview_shared_rules_create(&fresh, error, sizeof error) != CUI_LOGVIEW_OK || !fresh) {
            fprintf(stderr, u8"高亮规则编译失败，%s 继续用旧规则：%s\n", a->name, error);
            continue;
        }
        if (cui_logview_rules_attach(fresh, ui, a->view) != CUI_LOGVIEW_OK) {
            /* 接不上就留着旧表、也不释放新表：宁可泄漏几 KB，不要留悬垂指针 */
            fprintf(stderr, u8"%s 换规则失败，沿用旧规则\n", a->name);
            continue;
        }
        if (a->rules) cui_logview_rules_destroy(a->rules);
        a->rules = fresh;
    }
}
