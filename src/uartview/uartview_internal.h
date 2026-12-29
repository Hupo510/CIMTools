/* ============================================================================
 *  uartview_internal.h —— 串口调试器页面的内部共享头
 * ----------------------------------------------------------------------------
 *  只有 src/uartview/ 下的 .c 才 include 它：页面结构（uv_page / uv_port）、
 *  内部常量、以及跨文件函数原型都在这里。外部（main.c 等）只 include
 *  uartview.h —— 那是这个模块对外的全部接口。
 * ----------------------------------------------------------------------------
 *  为什么原型全放这里：切分之后各文件互相调用，C 不允许调用未声明的函数；
 *  让每个 .c 都在同一份原型表下编译，比在文件顶上各写一遍可靠（改签名只
 *  改一处）。函数名都带 uv_ 前缀，跨文件不会重名。
 * ============================================================================*/
#ifndef CIMTOOLS_UARTVIEW_INTERNAL_H
#define CIMTOOLS_UARTVIEW_INTERNAL_H

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "cui_logview.h"
#include "cui_path_select.h"
#include "cui_status_ext.h"
#include "logview.h"
#include "uartview.h"
#include "annotate.h"    /* 标注菜单/对话框/插件会话（串口页与日志页共用） */
#include "appconfig.h"   /* 自定义波特率、最近串口、查找历史都存在配置里 */
#include "lua_ext.h"     /* 脚本虚拟机：每路串口一个，位于 lua/ext */
#include "win_devnotify.h"   /* 系统串口插拔通知：注册/注销/从消息里取设备 ID */
#include "win_listports.h"
#include "win_serial.h"
#include "rawlog.h"      /* 原始字节落盘：数据面不依赖界面 */
#include "uv_regexplot.h"/* 正则绘图页签的状态与接口（uv_port::rp） */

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
 * 缓冲是定长 1 MB 的静态数组：cui_code_editor 的约定就是"文本归调用方，
 * 一个以 NUL 结尾的缓冲 + 容量"，超了它自己会拒绝编辑（r.refused），不会
 * 越界。**编辑器本身没有容量上限**——它的行列、分词、滚动全按 int 算，也只
 * 对视图内的行做分词，所以"能编多大"完全由这个宏决定。原来的 64 KB 是一次
 * 保守选择（那时只打算放几千行脚本），实际写起来协议表一长就顶到边；现在按
 * "整机一份缓冲"给到 1 MB，上万行的脚本也够用。
 *
 * 代价只在两处，都是线性的：① 每个串口页面多占 1 MB（uv_page 是 calloc 的，
 * 进程里通常只有一页）；② 撤销栈每一步都存整份文本快照（cui_textedit 的
 * CUI__UNDO_MAX = 48），顶格时最多 48 MB——只在真的编到那么大时才会发生，
 * 平时几百 KB 的脚本可以忽略。攒到几 MB 以上再考虑改成"按需扩容"，那时
 * 编辑器这一侧不用动，只改这里和 uv_lua_read 的读盘上限。
 *
 * 文件比这个大时**不截断编辑**：uv_lua_read 只读前 1 MB 作预览，同时置
 * oversize，编辑器转只读、保存被拒绝（详见 uv_lua_state::oversize）。脚本在
 * 外部编辑器里改完存盘，uv_lua_sync 会按修改时间自动重新载入——只读不是"打不
 * 开"，而是"这里只负责看"。 */
#define UV_LUA_NODES_MAX   256
#define UV_LUA_NAME_CAP    96
#define UV_LUA_REL_CAP     192      /* 相对脚本根的路径，'\' 分隔（子目录不止一层） */
#define UV_LUA_DEPTH_MAX   6        /* 再深就不是"脚本目录"了，也防自引用 */
#define UV_LUA_DIR_MAX     64       /* 一个目录下最多列这么多项 */
#define UV_LUA_SRC_CAP     (1024 * 1024)
#define UV_LUA_ICON_PX     16       /* 顶栏那排图标按钮的图标边长（codicon 的设计尺寸） */
#define UV_LUA_ICON_PAD    3        /* 图标四周留白：16 + 2×3 = 22 见方的外框 */
/* 外框的圆角。主题的 radius_control 是 10，放在 22 见方的方框上已经等于半个
 * 边长，悬浮底色会变成一个圆；传 6 才是"矩形圆角底"（图标按钮的常规样子）。 */
#define UV_LUA_ICON_RADIUS 6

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
    /* 磁盘上的脚本比缓冲还大：**不截断编辑**，改成只读预览（前 UV_LUA_SRC_CAP-1
     * 字节），保存按钮与 Ctrl+S 一并拒绝。之前是截断载入 + 允许编辑，一旦按保存
     * 就把原文件的后半截抹掉了——"能看不能改"比"改一下就毁"诚实。
     * 这个标志跟着"当前文件"走，重新载入时按磁盘大小重算；脚本运行与否都能
     * 再与 running 取或，所以停止运行后仍然只读。 */
    bool oversize;
    bool ext_notice;                           /* 外部已改动但本地有草稿：只提示一次，别每 400ms 刷一遍 */
    ULONGLONG disk_size;                       /* 载入那一刻磁盘上的字节数（只读态显示真实大小） */
    FILETIME disk_mtime;                       /* 载入那一刻的写入时间：判断"外部改过没有" */
    ULONGLONG next_probe;                      /* 下一次 stat 的时刻；每帧问文件系统太浪费 */
    char note[192];                            /* 页内提示：保存成功/失败、超容量只读 */
    ULONGLONG note_until;
    /* 新建脚本的对话框（uv_lua_new_dialog）。状态放页上而不是函数里的 static：
     * 界面每帧重画，输入框要拿得到上一次敲的字，关掉再打开还得清干净。
     * new_err 是校验/创建失败的那一句，显示在输入框下方，一改名字就清掉。 */
    bool new_open;
    char new_name[UV_LUA_NAME_CAP];
    char new_err[128];
    char info[176];                            /* 顶栏中间的状态行：行列/行数/字节/存没存 */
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
    /* 停止收尾：reader 线程未在超时内退出时，绝不能销毁它仍在读写的 serial / rawlog /
     * wake_evt / rx_lock / rx / uv_port；保留一切资源并让 stop_reader 保持 1，由
     * uartview_page_tick 里的 uv_port_stop_step 用 0 等待轮询，确认线程退出后再补完清理。 */
    bool reader_pending_stop;        /* 已发停止信号，reader 线程尚未确认退出 */
    bool stop_deferred_full;         /* uv_port_stop 因超时挂起：线程退出后补完关闭并置 used=false */
    bool stop_deferred_announce;     /* 补完 uv_port_stop 时是否输出"已关闭"消息 */
    bool stop_deferred_power_off;    /* 临时断电因超时挂起：线程退出后补公告与事件 */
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

    /* 状态栏「文件 → 日志文件另存为」：与「清理」不同，**保留界面日志与显示环**，
     * 只让收包线程把当前原始文件 flush/close 并换开一份新文件继续落盘，置
     * raw_reopen_ack 后由界面线程把旧文件移动/重命名到用户选的保存路径。 */
    volatile LONG raw_reopen;        /* 1 = 收包线程请换原始文件（不动显示） */
    volatile LONG raw_reopen_ack;    /* 1 = 已换完并关掉旧句柄 */
    bool save_move_pending;          /* UI 线程：有一笔另存为在等换句柄/完成 */
    unsigned long long save_move_since; /* GetTickCount64()，5 秒超时保护 */
    wchar_t save_move_src_w[1024];   /* 请求时备份的旧文件路径 */
    wchar_t save_move_dst_w[1024];   /* 用户在保存对话框里选的完整目标路径 */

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
    int fn_tab;                      /* 功能面板的页签：0 单条发送 / 1 多条发送 / 2 输出日志 / 3 Lua脚本 / 4 正则绘图 */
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
    /* 这一路正在跑哪个脚本（相对脚本根的路径）。运行按钮、日志里的"脚本退出"
     * 都要说得清是哪一个；虚拟机一关就清空，留着会让下一条消息认错人。 */
    char lua_script[UV_LUA_REL_CAP];

    /* 功能面板第 5 个页签「正则绘图」：每路串口一份（匹配的是这一路自己的原始
     * 接收流，图表数据也归这一路）。见 uv_regexplot.h。 */
    uv_rp_state rp;

    struct uv_page *owner;           /* 所属页面：收包线程借它叫醒界面 */
    ULONGLONG last_wake;             /* 上次叫醒的时刻，用来节流 */
} uv_port;

struct uv_page {
    bool light;
    /* 页面正在销毁 = 程序退出。uv_port_stop 借此把"脚本为什么没了"分成两种说法：
     * 关掉标签是"串口已关闭"，退程序是"程序退出"。只影响日志措辞。 */
    bool exiting;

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
    uv_port *file_menu_port;             /* 状态栏「文件」右键菜单当前绑定的那一路（槽位指针固定） */

    /* 标注会话（菜单/参数或手写输入对话框/异步调用）。view 指向当前绑定视图，
     * 视图销毁前必须 annot_session_detach。 */
    annot_session annot;

    char message[256];
    int msg_slot;                    /* 这条消息属于哪一路串口：-1 表示与具体串口无关 */
    /* 消息的显示期限：到点就不在状态栏里占了。发送成功、编码报错这类事都是
     * "刚才那一下"的反馈，留着不走会让状态栏永远停在一句旧话上。 */
    ULONGLONG msg_until;
    char stat[11][1024];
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

/* 波特率候选表的容量：11 档内置 + 最多 24 档自定义波特率都要放得下，
 * 不能再用 24（否则自定义多了会把最大的内置档 921600 挤掉）。 */
#define UV_BAUD_POOL_MAX 64
/* 自定义波特率校验失败时的说明（主页卡片与状态栏两个下拉共用）。 */
#define UV_BAUD_ERROR  "波特率应为 50 – 4000000 之间的整数。"

/* 事件的级别与类别：uv_event.c 生产，uv_port / uv_status 等都在用。 */
typedef enum { UV_LVL_INFO, UV_LVL_WARN, UV_LVL_ERROR } uv_evt_level;
typedef enum { UV_CAT_PORT, UV_CAT_CFG, UV_CAT_SEND, UV_CAT_FIND, UV_CAT_APP } uv_evt_cat;

/* ----------------------------------------------------------------------------
 *  跨文件的静态表
 * ----------------------------------------------------------------------------
 *  定义仍留在各自的 .c 里（只有一份），这里只是让别的文件能看见。
 * ---------------------------------------------------------------------------- */

/* 表长写在声明里：别的文件要用 sizeof(...)/sizeof(...[0]) 当下拉项数，不完整
 * 类型算出来是 0（C4034）。长度与定义不一致时编译器会直接报类型冲突，
 * 所以这里的数字是安全的——它自己会校验。 */
extern const char *const k_bauds[11];
extern const char *const k_data_bits[4];
extern const char *const k_stop_bits[3];
extern const char *const k_parities[5];
extern const char *const k_formats[2];
extern const char *const k_cr_items[4];
extern const win_serial_byte_size k_data_bit_values[4];
extern const win_serial_stop_bits k_stop_bit_values[3];
extern const win_serial_parity k_parity_values[5];
extern int uv_baud_rates[UV_BAUD_POOL_MAX];
extern char uv_baud_label[UV_BAUD_POOL_MAX][12];
extern const char *uv_baud_items[UV_BAUD_POOL_MAX];
extern int uv_baud_n;
extern bool uv_baud_pool_ready;
extern const char k_hex_digits[];
extern const char *const k_enc_items[3];
extern const char *const k_evt_cats[5];

/* ----------------------------------------------------------------------------
 *  跨文件函数原型
 * ----------------------------------------------------------------------------
 *  定义按功能分区放在同目录的 .c 里；调用不受文件顺序限制。
 * ---------------------------------------------------------------------------- */

bool uv_baud_is_builtin(int rate);
void uv_baud_pool_init(void);
/* 按「内置表 + 配置里的自定义波特率」完整重建候选池（删除自定义档后下拉同步消失）。 */
void uv_baud_pool_rebuild(void);
int uv_baud_find(int rate);
int uv_baud_intern(int rate);
int uv_baud_items_build(const char **items);
int uv_baud_rate(const uv_baud *b);
bool uv_baud_check(const char *text, void *user);
win_serial_byte_size uv_data_bits_value(int index);
win_serial_stop_bits uv_stop_bits_value(int index);
win_serial_parity uv_parity_value(int index);
char uv_parity_code(win_serial_parity parity);
void uv_format_line(const uv_baud *b, int data_bits_index, int stop_bits_index,
                           int parity_index, char *out, size_t cap);
void uv_msg_at(uv_page *p, int slot, const char *fmt, ...);
void uv_msg(uv_page *p, const char *fmt, ...);
void uv_note(uv_port *a, const char *fmt, ...);
bool uv_note_shown(const uv_port *a);
void uv_fmt_bytes(unsigned long long v, char *out, size_t cap);
void uv_fmt_count(unsigned long long v, char *out, size_t cap);
void uv_fmt_bytes_pair(unsigned long long a, unsigned long long b, char *out, size_t cap);
void uv_reveal_path(const wchar_t *path);
int uv_open_count(const uv_page *p);
uv_port *uv_active_port(uv_page *p);
int uv_find_slot(const uv_page *p, const char *name);
int uv_find_port_name(const uv_page *p, const char *name);
void uv_send_restore(uv_port *a);
void uv_multi_restore(uv_port *a);
uv_port *uv_slot_alloc(uv_page *p);
void uv_port_title(uv_port *a);
void uv_utf8_clip(char *s);
void uv_port_label(const char *name, const char *desc, char *out, size_t cap);
double uv_evt_clock(void);
void uv_evt(uv_port *a, uv_evt_level level, uv_evt_cat cat, const char *fmt, ...);
void uv_evt_text(const char *text, char *out, size_t cap);
const char *uv_evt_enc_name(int enc);
const char *uv_evt_cr_name(int cr);
void uv_wait_begin(uv_port *a, const char *device_id);
void uv_wait_cancel(uv_port *a);
void uv_port_theme(uv_port *a, bool light);
void uv_evt_init(uv_port *a);
void uv_evt_free(uv_port *a);
void uv_evt_track_find(uv_port *a);
bool uv_view_create(cui_ctx *ui, uv_port *a);
bool uv_grow_pending(uv_port *a, size_t need);
void uv_queue_log(uv_port *a, const void *data, size_t length);
void uv_flush_log(uv_port *a);
int uv_stamp(char *out, size_t cap);
size_t uv_hex_byte(char *out, unsigned value);
size_t uv_hex_row(const unsigned char *block, int len, char *out);
void uv_hex_flush(uv_port *a);
void uv_rx_format(uv_port *a, const unsigned char *data, size_t len);
void uv_log_text(uv_port *a, const char *text);
void uv_logf(uv_port *a, const char *fmt, ...);
DWORD WINAPI uv_reader_main(LPVOID user);
/* 停读线程与串口句柄（保留视图/参数/槽位）。返回 true = 已确认线程退出并收尾完毕；
 * false = 等待超时，线程仍在运行，资源保持不动，稍后由 uv_port_reap_reader / tick 重试。 */
bool uv_port_stop_serial(uv_port *a);
/* 确认 reader 线程是否已退出并完成 serial / rawlog 收尾；wait_ms=0 只查询不阻塞（tick 用）。 */
bool uv_port_reap_reader(uv_port *a, DWORD wait_ms);
/* tick 用：处理因超时挂起的停止请求（线程退出后补完 uv_port_stop / 断电公告 / 重插恢复）。 */
void uv_port_stop_step(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_sys_error_text(DWORD error, char *out, size_t cap);
void uv_toast_open_failed(cui_ctx *ui, const uv_port *a, const char *line, DWORD error);
bool uv_raw_open(uv_port *a);
/* 状态栏「文件 → 日志文件另存为」：弹系统保存框，随后把当前原始日志移动并重命名到所选路径。
 * 串口正在写时由收包线程先换开新句柄（不清界面日志），在 tick 里异步完成移动。 */
bool uv_raw_save_as(cui_ctx *ui, uv_port *a);
void uv_raw_save_move_step(cui_ctx *ui, uv_page *p, uv_port *a);

void uv_clear_request(uv_port *a);
bool uv_view_reset(cui_ctx *ui, uv_port *a, bool light);
void uv_clear_step(cui_ctx *ui, uv_page *p, uv_port *a);
bool uv_port_open_serial(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_port_toggle_power(cui_ctx *ui, uv_page *p, uv_port *a, bool on);
int uv_lua_host_write(void *user, const char *data, size_t len);
int uv_lua_host_rts_get(void *user);
int uv_lua_host_rts_set(void *user, int on);
int uv_lua_host_dtr_get(void *user);
int uv_lua_host_dtr_set(void *user, int on);
void uv_lua_host_print(void *user, const char *text, size_t len);
/* 往接收日志里补一行"脚本自己的事"（启动 / 停止 / 随程序退出）。走接收数据那条
 * 排版路径，所以"显示时间"开关对这条同样有效。视图没建起来时静默丢弃。 */
void uv_lua_log(uv_port *a, const char *fmt, ...);
void uv_port_drain(uv_port *a);
void uv_port_stop(uv_page *p, uv_port *a, bool announce);
bool uv_switch_port(cui_ctx *ui, uv_page *p, uv_port *a, const char *name);
void uv_apply_param(uv_page *p, uv_port *a, uv_param which);
int uv_hex_val(char c);
bool uv_parse_hex(const char *text, unsigned char *out, size_t cap,
                         size_t *out_len, char *err, size_t err_cap);
bool uv_parse_esc(const char *text, unsigned char *out, size_t cap,
                         size_t *out_len, char *err, size_t err_cap);
size_t uv_append_cr(unsigned char *out, int cr_index);
bool uv_encode_ex(const char *text, int enc, int cr, unsigned char *out, size_t cap,
                         size_t *len, char *err, size_t err_cap);
bool uv_encode(const uv_port *a, const char *text, unsigned char *out, size_t cap,
                      size_t *len, char *err, size_t err_cap);
bool uv_send_ex(uv_page *p, uv_port *a, const char *text, int enc, int cr,
                       const char *label, bool auto_tick);
bool uv_send(uv_page *p, uv_port *a);
bool uv_send_tick(uv_page *p, uv_port *a);
void uv_send_now(uv_page *p, uv_port *a);
int uv_multi_checked_count(const uv_port *a);
int uv_multi_ordinal(const uv_port *a, int index);
void uv_multi_persist(const uv_port *a);
void uv_multi_apply_order(uv_port *a);
void uv_multi_add(uv_port *a);
void uv_multi_remove(uv_port *a, int index);
bool uv_send_multi_item(uv_page *p, uv_port *a, int index, bool auto_tick);
bool uv_send_multi_next(uv_page *p, uv_port *a);
void uv_refresh_ports(uv_page *p, bool announce);
int uv_find_port_id(const uv_page *p, const char *device_id);
void uv_ports_remove_at(uv_page *p, int index);
void uv_ports_reselect(uv_page *p, const char *name);
void uv_wait_resume(cui_ctx *ui, uv_page *p, const char *device_id,
                           const char *name, const char *desc);
void uv_wait_resume_scan(cui_ctx *ui, uv_page *p);
bool uv_device_msg(void *user, unsigned int msg, uintptr_t wp, uintptr_t lp, intptr_t *result);
int uv_port_choices(uv_page *p, const uv_port *a);
void uv_choice_port_name(const char *choice, char *out, size_t cap);
int uv_bar_choices(uv_page *p, const uv_port *a);
void uv_setup_baud_sync(cui_ctx *ui, uv_page *p);
void uv_tab_sync(uv_page *p);
int uv_tab_index(const uv_page *p, int slot);
void uv_tab_move(uv_page *p, int from, int to);
bool uv_field(cui_ctx *ui, const char *label, const char *id,
                     const char *const *items, int count, int *index, bool disabled);
bool uv_baud_field(cui_ctx *ui, const char *label, const char *id, uv_baud *b, bool disabled);
bool uv_port_start(cui_ctx *ui, uv_page *p);
void uv_fav_summary(const cim_favorite *f, char *out, size_t cap);
int uv_text_chars(const char *s);
bool uv_has_word(const char *s);
void uv_fav_apply(cui_ctx *ui, uv_page *p, const cim_favorite *f);
bool uv_fav_save(uv_page *p);
int uv_fav_dialog(cui_ctx *ui, uv_page *p);
void uv_fav_card(cui_ctx *ui, uv_page *p, int index, const cim_favorite *f);
void uv_favorites(cui_ctx *ui, uv_page *p);
void uv_draw_setup(cui_ctx *ui, uv_page *p);
void uv_context_menu(cui_ctx *ui, uv_page *p);
void uv_draw_port(cui_ctx *ui, uv_page *p, uv_port *a);
int uv_period_ms(const uv_port *a);
bool uv_period_accept(uv_page *p, uv_port *a);
void uv_send_persist(const uv_port *a);
void uv_set_line(uv_port *a, bool rts, bool on);
bool uv_text_looks_hex(const char *text);
bool uv_text_to_hex(char *buf, size_t cap, char *err, size_t err_cap);
bool uv_hex_to_text(char *buf, size_t cap, char *err, size_t err_cap);
void uv_draw_encoding(cui_ctx *ui, uv_page *p, uv_port *a, bool live);
void uv_draw_single_send(cui_ctx *ui, uv_page *p, uv_port *a);
float uv_multi_note_width(cui_ctx *ui, const char *note);
void uv_multi_row(cui_ctx *ui, uv_page *p, uv_port *a, int pos, bool live);
void uv_multi_list(cui_ctx *ui, uv_page *p, uv_port *a, bool live);
void uv_multi_settings(cui_ctx *ui, uv_page *p, uv_port *a, bool live);
void uv_draw_multi_send(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_paint_separator(cui_ctx *ui, cui_rect r, void *user);
int uv_split_from_px(float fn_px, float page_h);
float uv_fn_px_from_split(int permille, float page_h, float avail);
void uv_split_save(const uv_port *a);
void uv_draw_split(cui_ctx *ui, uv_page *p, uv_port *a, float avail,
                          float page_h, float boundary, float width);
bool uv_lua_dir(wchar_t *out, size_t cap);
void uv_lua_note(uv_lua_state *s, const char *fmt, ...);
int uv_lua_ename_cmp(const void *a, const void *b);
void uv_lua_fmt_size(ULONGLONG n, char *out, size_t cap);
void uv_lua_fmt_time(const FILETIME *ft, char *out, size_t cap);
int uv_lua_add(uv_lua_state *s, const char *name, const char *rel, int parent, bool folder);
bool uv_lua_walk(uv_lua_state *s, const wchar_t *full, const char *rel,
                        int parent, int *first, int *last, int depth);
int uv_lua_first_file(const uv_lua_state *s);
void uv_lua_scan(uv_lua_state *s);
bool uv_lua_stat(const char *rel, ULONGLONG *size, FILETIME *mtime);
bool uv_lua_read(uv_lua_state *s, const char *rel);
void uv_lua_sync(uv_lua_state *s, bool running);
bool uv_lua_write(uv_lua_state *s, const char *rel);
bool uv_lua_save(uv_lua_state *s);
void uv_lua_reveal(uv_lua_state *s);
bool uv_lua_user_dir(wchar_t *out, size_t cap);
bool uv_lua_create(uv_lua_state *s, const char *name);
bool uv_lua_name_check(const char *in, char *out, size_t cap, char *err, size_t errcap);
void uv_lua_new_dialog(cui_ctx *ui, uv_page *p);
void uv_lua_open(uv_lua_state *s, int idx);
void uv_lua_run_toggle(uv_page *p, uv_port *a);
/* sys.exit 的收尾（串口页）：报告 + 清协程/订阅 + 关虚拟机。vm 由调用方传，
 * 因为"启动阶段就退出的脚本"还没挂到 a->lua_vm 上。返回 true 表示确实是
 * sys.exit 导致的停止（调用方不用再报"启动失败"）。 */
bool uv_lua_exit_cleanup(uv_page *p, uv_port *a, lua_ext_vm *vm);
/* 脚本自己跑完了（顶层返回、没有协程、没有订阅、没有在途请求）：报告一句、
 * 关虚拟机，让界面恢复成"没在跑"。返回 true 表示确实收掉了；还有活的东西时
 * 什么都不做并返回 false。 */
bool uv_lua_finish(uv_page *p, uv_port *a, lua_ext_vm *vm);
void uv_draw_lua(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_draw_events(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_draw_functions(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_status_config(cui_ctx *ui, uv_page *p, uv_port *a);
void uv_status(cui_ctx *ui, uv_page *p);
void uv_tabs_draw(cui_ctx *ui, uv_page *p);
void uv_tabs_and_body(cui_ctx *ui, uv_page *p);
void uv_multi_delete_dialog(cui_ctx *ui, uv_page *p);

#endif /* CIMTOOLS_UARTVIEW_INTERNAL_H */
