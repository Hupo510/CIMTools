/* ============================================================================
 *  tools/harness/inject.c —— 无人值守的点击 / 键盘注入器（调试专用，不进发布包）
 * ----------------------------------------------------------------------------
 *  一、为什么不用 PostMessage
 * ----------------------------------------------------------------------------
 *  给窗口投 WM_LBUTTONDOWN 会被随后的 WM_MOUSELEAVE 立刻抹掉：真实光标不在窗口
 *  里，CUI 每帧校验 hover 时就把 hot / active 全清了，点击根本传不到控件里。
 *  所以这里直接调 CUI 的输入 API（cui_input_mouse_move / _button / _text / _key），
 *  等价于"这一帧的输入事件就是这些"，与真实输入走同一条路径。
 *
 *  二、为什么每个动作都要跨帧
 * ----------------------------------------------------------------------------
 *  CUI 是立即模式：命中判定用的是**上一帧**算出来的命中表，所以"这一帧移进去、
 *  这一帧按下去"命中不到任何控件。因此 move 与按下之间至少隔一帧。
 *
 *  但只隔固定帧数还不够：滚动、展开、面板收放都带 60~400ms 的缓动，按帧号算好
 *  的坐标等到按下时，布局可能已经挪了半行——表现就是"照着 nodes 打的矩形点，
 *  却命中了相邻一行"。所以 click 改成**等命中项稳定**再按：每帧检查光标下最上层
 *  的命中 id，连续两帧是同一个才按下。按下那一帧做判定的命中表，正是刚才检查的
 *  那一张，落点与检查结果严格一致；界面静止时仍然是原来的"移进去后第 2 帧按下"。
 *
 *  三、坐标
 * ----------------------------------------------------------------------------
 *  逻辑点，不是截图像素。截图默认按 DPI 放大，100% 缩放下两者相等；缩放不是
 *  100% 时逻辑点 = 截图像素 / scale。最省事的办法是先用 nodes 步骤把命中表
 *  打出来，那里的 rect 直接就是逻辑点。
 *
 *  四、脚本格式（环境变量 CIM_SCRIPT，步骤用 ; 分隔）
 * ----------------------------------------------------------------------------
 *      <帧号>:<动作>:<参数>
 *
 *      move:X,Y        把鼠标移到逻辑点 (X,Y)
 *      down:X,Y        按下左键      up:X,Y     抬起左键
 *      click:X,Y       单击（自动展开成 move / down / up 三步）
 *      dclick:X,Y      双击
 *      rclick:X,Y      右键单击（打开上下文菜单）；rdown / rup 是它的两步
 *      text:HELLO      投递一串字符（走 cui_input_text，中文也可以）
 *      scroll:-3       滚轮，以行为单位，+dy 向上滚（配合 move 指到可滚区域上；
 *                      在帧末注入，滚动从下一帧生效——和真实 WM_MOUSEWHEEL 同时机）
 *      key:enter       按一下键。可选 enter / esc / backspace / delete / tab /
 *                      left / right / up / down，也可以写单个字母/数字或枚举值：
 *                      key:f,ctrl（Ctrl+F）、key:20,ctrl（同一个键）。
 *                      按键会自动展开成"下一帧按下、再下一帧抬起"。
 *      nodes:600       打印命中表里 rect.y >= 600 的项（找控件坐标用）
 *      log             打印一帧输入快照（hot / active / focus / edit）
 *      devchg:del,COM3  伪造一次设备拔除 / 插回（devchg:add,COM3）：走真实的
 *                      WM_DEVICECHANGE → cui_app 登记回调这条链路，用来验设备
 *                      通知，不必真拔 USB。不写端口名就取枚举表里的第一台。
 *
 *  五、配套环境变量
 * ----------------------------------------------------------------------------
 *      CUI_SCREENSHOT=<png>        框架自带：到帧截图存盘后自行退出
 *      CUI_SCREENSHOT_FRAMES=<n>   框架自带：第 n 帧截图
 *      CIM_LOG=1                   每帧打印输入快照
 *
 *  六、典型用法（详见 AGENTS.md「调试」）
 * ----------------------------------------------------------------------------
 *      bash tools/build_app.sh --harness
 *      timeout 30 env \
 *        CIM_SCRIPT="40:click:634,563;60:dclick:668,323;72:text:256000" \
 *        CUI_SCREENSHOT=build/verify/edit.png CUI_SCREENSHOT_FRAMES=80 \
 *        ./build/harness/CIMTools.exe
 *
 *  七、三个坑（都踩过）
 * ----------------------------------------------------------------------------
 *  1. 一定要用 timeout 包一层：万一截帧号比实际能到的帧还大，进程会一直开着
 *     （它本身不卡死，只是窗口不退）。
 *  2. 帧号别贴着 0 开始用，前 30 帧布局还在稳，点下去可能落在旧位置上。
 *  3. 连续两次单击若挨得太近会被判成双击（CUI 按时间窗口算），所以想单击两次
 *     就中间隔 5 帧以上，或先点一下空白处把 click_count 复位。
 * ==========================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 顺序不能反：cui_internal.h 只有 struct cui_ctx 的定义，类型名来自 cui.h */
#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"

#include "win_devnotify.h"
#include "win_listports.h"
#include "ghaccel.h"

/* main.c 提供的测试钩子（仅 harness 构建存在） */
void cim_test_open_update_dialog(void);
void cim_test_updater_state(void);
void cim_test_apply_update(void);
void cim_test_bg_download(void);

/* ---------------------------------------------------------------- 工具函数 */

static float cim_num(const char *s, const char **end) {
    char *e = NULL;
    float v = (float)strtod(s, &e);
    if (end) *end = e ? e : s;
    return v;
}

/* "X,Y" -> 两个逻辑点 */
static bool cim_xy(const char *s, float *x, float *y) {
    const char *e = NULL;
    *x = cim_num(s, &e);
    if (*e != ',') return false;
    *y = cim_num(e + 1, NULL);
    return true;
}

static int cim_key_code(const char *name) {
    /* 参数形如 "f,ctrl"：先切出逗号前的那一段再认名字，否则带修饰键就总是不认识。 */
    char token[32];
    size_t n = strcspn(name, ",");
    if (n >= sizeof token) n = sizeof token - 1;
    memcpy(token, name, n);
    token[n] = 0;

    if (!strcmp(token, "enter")) return CUI_KEY_ENTER;
    if (!strcmp(token, "esc")) return CUI_KEY_ESCAPE;
    if (!strcmp(token, "backspace")) return CUI_KEY_BACKSPACE;
    if (!strcmp(token, "delete")) return CUI_KEY_DELETE;
    if (!strcmp(token, "tab")) return CUI_KEY_TAB;
    if (!strcmp(token, "left")) return CUI_KEY_LEFT;
    if (!strcmp(token, "right")) return CUI_KEY_RIGHT;
    if (!strcmp(token, "up")) return CUI_KEY_UP;
    if (!strcmp(token, "down")) return CUI_KEY_DOWN;
    /* 行首/行尾与翻页：选整行、跳视口这类脚本天天要用，别逼脚本写枚举数字。 */
    if (!strcmp(token, "home")) return CUI_KEY_HOME;
    if (!strcmp(token, "end")) return CUI_KEY_END;
    if (!strcmp(token, "pgup")) return CUI_KEY_PAGE_UP;
    if (!strcmp(token, "pgdn")) return CUI_KEY_PAGE_DOWN;
    /* 单个字母/数字：CUI_KEY_A..Z 与 CUI_KEY_0..9 是连续枚举，按偏移算，
     * 不要写 ASCII 码（68 是 'D'，但 CUI_KEY_D 只有 18）。 */
    if (n == 1) {
        if (token[0] >= 'a' && token[0] <= 'z') return CUI_KEY_A + (token[0] - 'a');
        if (token[0] >= 'A' && token[0] <= 'Z') return CUI_KEY_A + (token[0] - 'A');
        if (token[0] >= '0' && token[0] <= '9') return CUI_KEY_0 + (token[0] - '0');
    }
    /* 也允许直接写枚举值（key:20,ctrl 就是 Ctrl+F） */
    char *end = NULL;
    long code = strtol(token, &end, 10);
    if (end && end != token && code > 0 && code < CUI_KEY_COUNT) return (int)code;
    fprintf(stderr, "cim: 不认识的按键 %s\n", token);
    return CUI_KEY_NONE;
}
static int cim_key_mods(const char *s) {
    int m = 0;
    if (strstr(s, "ctrl")) m |= CUI_MOD_CTRL;
    if (strstr(s, "shift")) m |= CUI_MOD_SHIFT;
    if (strstr(s, "alt")) m |= CUI_MOD_ALT;
    return m;
}

/* ---------------------------------------------------------------- 事件队列 */

/* click / dclick 会展开成跨帧的 move / down / up，统一排进这张小表里按帧号执行。
 * 队列很短（一次脚本顶多几十个事件），线性扫就行。 */
enum { CIM_EV_MOVE, CIM_EV_DOWN, CIM_EV_UP, CIM_EV_RDOWN, CIM_EV_RUP, CIM_EV_KEYDOWN, CIM_EV_KEYUP };

typedef struct cim_ev {
    int at;          /* 帧号 */
    int what;
    float x, y;
    int key, mods;   /* 只给按键事件用 */
} cim_ev;

static cim_ev cim_q[128];
static int cim_qn;

static void cim_push(int at, int what, float x, float y) {
    if (cim_qn >= (int)(sizeof cim_q / sizeof cim_q[0])) return;
    cim_q[cim_qn++] = (cim_ev){ at, what, x, y, 0, 0 };
}

/* 按键必须跨帧：同一帧里"按下 + 抬起"会在同一帧把 kpressed 清掉，
 * cui_key_pressed() 就永远读不到这次按键（Ctrl+F 之类全靠它）。 */
static void cim_push_key(int at, int what, int key, int mods) {
    if (cim_qn >= (int)(sizeof cim_q / sizeof cim_q[0])) return;
    cim_q[cim_qn++] = (cim_ev){ at, what, 0, 0, key, mods };
}

/* 本帧要执行的事件，按入队顺序执行 */
static void cim_run_queue(cui_ctx *ui, int f) {
    for (int i = 0; i < cim_qn; i++) {
        if (cim_q[i].at != f) continue;
        switch (cim_q[i].what) {
            case CIM_EV_MOVE:
                cui_input_mouse_move(ui, cim_q[i].x, cim_q[i].y);
                break;
            case CIM_EV_DOWN:
                cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
                break;
            case CIM_EV_UP:
                cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
                break;
            case CIM_EV_RDOWN:
                cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
                break;
            case CIM_EV_RUP:
                cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
                break;
            case CIM_EV_KEYDOWN:
                cui_input_key(ui, (cui_key)cim_q[i].key, true, cim_q[i].mods);
                break;
            case CIM_EV_KEYUP:
                cui_input_key(ui, (cui_key)cim_q[i].key, false, cim_q[i].mods);
                break;
        }
    }
}

/* -------------------------------------------------------------- 点击落位 */

/* 一次待落位的点击。见文件头"为什么每个动作都要跨帧"：先移进去，再等光标下的
 * 命中项连续两帧不变，然后按下。kind 只是把按下/抬起换成左键还是右键、以及
 * 要不要补第二对（双击）。 */
typedef struct {
    bool active;
    float x, y;
    int kind;          /* 0 单击、1 双击、2 右键 */
    int frames;        /* 已经等了几帧：只用来兜底，别无限等下去 */
    unsigned last;     /* 上一帧光标下的命中 id（0 = 空白处 / 没有可交互项） */
    bool have_last;
} cim_pending_click;

static cim_pending_click cim_pc;

/* 每帧（pre 阶段）推进一次。ui->hot 是 begin_frame 刚按"上一帧命中表 + 当前
 * 指针位置"算出来的——正是这一帧按下时会命中的那个 id，所以"检查到的"和
 * "按下去的"是同一张表、同一个位置，不存在估计误差。
 *
 * 空白处（hot == 0）也允许点：收起弹层、清空选择都靠它。这种情况没有 id 可比，
 * 等两帧就按。 */
static void cim_resolve_click(cui_ctx *ui, int f) {
    if (!cim_pc.active) return;
    unsigned id = (unsigned)ui->hot;
    bool stable = cim_pc.have_last && id == cim_pc.last && (id != 0 || cim_pc.frames >= 2);
    cim_pc.last = id;
    cim_pc.have_last = true;
    if (!stable && cim_pc.frames < 30) { cim_pc.frames++; return; }   /* 兜底约 0.5s */

    int down = cim_pc.kind == 2 ? CIM_EV_RDOWN : CIM_EV_DOWN;
    int up = cim_pc.kind == 2 ? CIM_EV_RUP : CIM_EV_UP;
    cim_push(f, down, cim_pc.x, cim_pc.y);
    cim_push(f + 1, up, cim_pc.x, cim_pc.y);
    if (cim_pc.kind == 1) {   /* 第二对落在双击窗口（0.4s、5 点）之内 */
        cim_push(f + 4, CIM_EV_DOWN, cim_pc.x, cim_pc.y);
        cim_push(f + 5, CIM_EV_UP, cim_pc.x, cim_pc.y);
    }
    cim_pc.active = false;
}

/* 命中表：draw 刚结束时本帧的还没算出来（绘制阶段才填），上一帧的在 prev_hits */
static void cim_print_hits(cui_ctx *ui, float min_y) {
    fprintf(stderr, "cim: 命中项 %d 个（rect.y >= %.0f）\n", ui->prev_hit_count, min_y);
    for (int i = 0; i < ui->prev_hit_count; i++) {
        const cui_hit *h = &ui->prev_hits[i];
        if (!h->id || h->rect.y < min_y) continue;
        fprintf(stderr, "  hit[%3d] id=%6u rect=%.0f,%.0f %.0fx%.0f flags=%#x\n", i,
                (unsigned)h->id, h->rect.x, h->rect.y, h->rect.w, h->rect.h,
                (unsigned)h->flags);
    }
}

/* ---------------------------------------------------------------- 伪造插拔 */

/* 本进程主窗口：伪造插拔时把消息投给它（cim_inject 每次刷新） */
static HWND cim_hwnd;
/* 改窗口尺寸用：cim_after_draw 只拿得到 ui，拿不到 app，所以在 cim_inject 里
 * 留一份。size 动作是 pre 阶段的（改完尺寸当帧就按新视口布局）。 */
static cui_app *cim_app;

/* 不真拔 USB 也能走一遍设备通知链路：把枚举表里某台设备当成"刚到了 / 刚走了"，
 * 按系统同样的格式造一条 WM_DEVICECHANGE 发给本进程的主窗口。走的是窗口过程
 * → cui_app 登记的回调，与真实插拔完全同一条路径。
 *
 *      devchg:del,COM3     把 COM3 当拔掉（不写端口名就取第一台）
 *      devchg:add,COM3     把 COM3 当插回来
 *
 * 回调里做的事不少（停接收线程、改列表、弹轻提示），所以必须发在主窗口的消息
 * 循环里：这里 SendMessage 是同步的，调用点又正好在两帧之间，不会打断构建。 */
static void cim_fake_devchg(HWND hwnd, const char *arg) {
    if (!hwnd) return;
    bool arrived = !strncmp(arg, "add", 3);
    char want[64] = "";
    const char *comma = strchr(arg, ',');
    if (comma) snprintf(want, sizeof want, "%s", comma + 1);
    else if (strncmp(arg, "add", 3) && strncmp(arg, "del", 3)) snprintf(want, sizeof want, "%s", arg);

    win_serial_port_list *list = win_serial_list_ports_get();
    if (!list) return;
    const win_serial_port_info *pick = NULL;
    for (size_t i = 0; i < list->length && !pick; i++) {
        const win_serial_port_info *it = list->items[i];
        if (!it || !it->device_id || !it->device_id[0]) continue;
        if (!want[0] || (it->port_name && !strcmp(it->port_name, want))) pick = it;
    }
    if (!pick) {
        fprintf(stderr, "cim: devchg 找不到设备 %s\n", want[0] ? want : "(第一台)");
        win_serial_list_ports_free(list);
        return;
    }

    /* dbcc_name 的格式："\\?\USB#VID_1A86&PID_55D2&MI_00#6&..#0000#{com-port-guid}" */
    char name[512];
    size_t n = 0;
    name[n++] = '\\'; name[n++] = '\\'; name[n++] = '?'; name[n++] = '\\';
    for (const char *p = pick->device_id; *p && n + 64 < sizeof name; p++)
        name[n++] = (*p == '\\') ? '#' : *p;
    const char *suffix = "#{86e0d1e0-8089-11d0-9ce4-08003e301f73}";
    for (const char *p = suffix; *p; p++) name[n++] = *p;
    name[n] = 0;

    size_t bytes = sizeof(DEV_BROADCAST_DEVICEINTERFACE) + n + 1;
    DEV_BROADCAST_DEVICEINTERFACE *db = (DEV_BROADCAST_DEVICEINTERFACE *)calloc(1, bytes);
    if (!db) { win_serial_list_ports_free(list); return; }
    db->dbcc_size = (DWORD)bytes;
    db->dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    /* COM 端口接口类 GUID（GUID_DEVINTERFACE_COMPORT）：与 win_devnotify.c 同一个 */
    db->dbcc_classguid = (GUID){0x86e0d1e0, 0x8089, 0x11d0,
                                {0x9c, 0xe4, 0x08, 0x00, 0x3e, 0x30, 0x1f, 0x73}};
    memcpy(db->dbcc_name, name, n + 1);
    SendMessageW(hwnd, WM_DEVICECHANGE,
                 arrived ? DBT_DEVICEARRIVAL : DBT_DEVICEREMOVECOMPLETE, (LPARAM)db);
    free(db);
    win_serial_list_ports_free(list);
    fprintf(stderr, "cim: devchg %s %s\n", arrived ? "add" : "del", name);
}

/* ---------------------------------------------------------------- 主入口 */

/* 注入分两个阶段：draw 之前投输入，draw 之后才能看命中表。nodes 只在 post
 * 阶段执行，其余步骤只在 pre 阶段执行。 */
static void cim_run(cui_ctx *ui, int f, int post) {
    if (!post && getenv("CIM_LOG")) {
        fprintf(stderr, "cim: f=%d mouse=%.0f,%.0f hot=%u active=%u clicks=%d focus=%u edit=%p\n",
                f, ui->mx, ui->my, (unsigned)ui->hot, (unsigned)ui->active, ui->click_count,
                (unsigned)ui->focus, (void *)ui->edit);
    }

    /* 待落位的点击先推进一步：这一步用的是本帧的命中表，所以按下与检查同表。 */
    if (!post) cim_resolve_click(ui, f);

    const char *script = getenv("CIM_SCRIPT");
    if (!script || !*script) return;

    /* 逐条扫描："帧号:" 对不上就跳过，对上了执行。步骤很少，不必建表。 */
    const char *p = script;
    while (*p) {
        const char *c = strchr(p, ':');
        if (!c) break;

        char fr_buf[16];
        size_t n = (size_t)(c - p);
        if (n >= sizeof fr_buf) n = sizeof fr_buf - 1;
        memcpy(fr_buf, p, n);
        fr_buf[n] = 0;
        int frame = atoi(fr_buf);

        const char *act_end = strchr(c + 1, ';');
        if (!act_end) act_end = c + 1 + strlen(c + 1);

        char body[256];
        size_t bl = (size_t)(act_end - (c + 1));
        if (bl >= sizeof body) bl = sizeof body - 1;
        memcpy(body, c + 1, bl);
        body[bl] = 0;

        char arg[192] = { 0 };
        char *sep = strchr(body, ':');
        if (sep) {
            size_t al = strlen(sep + 1);
            if (al >= sizeof arg) al = sizeof arg - 1;
            memcpy(arg, sep + 1, al);
            arg[al] = 0;
            *sep = 0;               /* body 现在只剩动作名 */
        }

        /* nodes 归 post 阶段；滚动也归 post：滚轮必须落在 end_frame 之后、下一帧
         * begin_frame 之前，那一帧的 compute_hot 才能把它解析成滚动目标。放 pre
         * 阶段会晚于本帧的 compute_hot（目标已是 0），滚动量在帧末被清掉，什么
         * 都不会动——真实窗口里的 WM_MOUSEWHEEL 正是这个时机。 */
        bool want_post = !strcmp(body, "nodes") || !strcmp(body, "scroll");
        if (frame == f && want_post == (post != 0)) {
            float x, y;
            if (!strcmp(body, "move") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_MOVE, x, y);
            } else if (!strcmp(body, "down") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_DOWN, x, y);
            } else if (!strcmp(body, "up") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_UP, x, y);
            } else if (!strcmp(body, "rdown") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_RDOWN, x, y);
            } else if (!strcmp(body, "rup") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_RUP, x, y);
            } else if (!strcmp(body, "rclick") && cim_xy(arg, &x, &y)) {
                /* 右键菜单走的是"按下那一帧打开"的路径，同样要等落位稳定 */
                cim_push(f, CIM_EV_MOVE, x, y);
                cim_pc = (cim_pending_click){ .active = true, .x = x, .y = y, .kind = 2 };
            } else if (!strcmp(body, "click") && cim_xy(arg, &x, &y)) {
                /* 移进去之后等命中项稳定（至少一帧），再由 cim_resolve_click 按下 */
                cim_push(f, CIM_EV_MOVE, x, y);
                cim_pc = (cim_pending_click){ .active = true, .x = x, .y = y, .kind = 0 };
            } else if (!strcmp(body, "dclick") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_MOVE, x, y);
                cim_pc = (cim_pending_click){ .active = true, .x = x, .y = y, .kind = 1 };
            } else if (!strcmp(body, "updlg")) {
                cim_test_open_update_dialog();
            } else if (!strcmp(body, "upstate")) {
                cim_test_updater_state();
            } else if (!strcmp(body, "upinst")) {
                cim_test_apply_update();
            } else if (!strcmp(body, "upbg")) {
                cim_test_bg_download();
            } else if (!strcmp(body, "ghprobe")) {
                ghaccel_probe(arg);
            } else if (!strcmp(body, "ghstate")) {
                const gh_accel_snapshot *sn = ghaccel_snapshot();
                fprintf(stderr, "cim: ghaccel hosts=%d\n", sn->count);
                for (int i = 0; i < sn->count; i++) {
                    const gh_accel_host_info *h = &sn->hosts[i];
                    fprintf(stderr, "cim: gh %s state=%d best=%s %.0fms sni=%s err=%s\n",
                            h->host, h->state, h->best_ip, h->best_ms, h->sni, h->err);
                    for (int k = 0; k < h->count; k++)
                        fprintf(stderr, "cim: gh   ip=%s ms=%.0f\n", h->ip[k], h->ms[k]);
                }
            } else if (!strcmp(body, "text")) {
                cui_input_text(ui, arg);
            } else if (!strcmp(body, "scroll")) {
                /* 走真实链路：PostMessage 一条 WM_MOUSEWHEEL，由窗口过程在下一帧的
                 * 消息泵里转成 cui_input_scroll——和手转滚轮完全同时机。直接调
                 * cui_input_scroll 的话，滚动量会落在一帧中间，赶不上那一帧的
                 * compute_hot（算出滚动目标），帧末就被清掉了。 */
                int delta = (int)(atof(arg) * WHEEL_DELTA);
                PostMessageW(cim_hwnd, WM_MOUSEWHEEL, (WPARAM)(((LPARAM)(short)delta << 16) & 0xffff0000), 0);
            } else if (!strcmp(body, "key")) {
                int code = cim_key_code(arg);
                int mods = cim_key_mods(arg);
                if (code != CUI_KEY_NONE) {
                    /* 队列在每帧开头扫，所以本帧排的事件要落到后面两帧 */
                    cim_push_key(frame + 1, CIM_EV_KEYDOWN, code, mods);
                    cim_push_key(frame + 2, CIM_EV_KEYUP, code, mods);
                    /* 真实键盘松开 Ctrl 时平台会补一个 CUI_KEY_NONE 事件把 mods 清零。
                     * 不补的话 ui->mods 会一直挂着 CTRL：文本输入被"有命令键按住"的
                     * 判断拦掉（cui_textedit.c），后面的 text 步骤就什么也打不进去。 */
                    if (mods) cim_push_key(frame + 3, CIM_EV_KEYDOWN, CUI_KEY_NONE, 0);
                }
            } else if (!strcmp(body, "size")) {
                /* size:1200x800 —— 改客户区尺寸，验收"窗口放大后再缩小"这类布局
                 * 问题（CIM_WINDOW 只能定开机尺寸）。走 cui_app_set_size，和用户拖
                 * 窗口边是同一个入口，WM_SIZE → 视口 → 下一帧布局一条链。 */
                int w = 0, h = 0;
                if (cim_app && sscanf(arg, "%dx%d", &w, &h) == 2 && w > 0 && h > 0)
                    cui_app_set_size(cim_app, w, h);
                else
                    fprintf(stderr, "cim: size 参数看不懂：%s\n", arg);
            } else if (!strcmp(body, "devchg")) {
                cim_fake_devchg(cim_hwnd, arg);
            } else if (!strcmp(body, "winfocus")) {
                /* winfocus:0/1 —— 测试钩子：直接置窗口焦点态，验收标题栏焦点 tint */
                ui->window_focused = atoi(arg) != 0;
            } else if (!strcmp(body, "nodes")) {
                cim_print_hits(ui, arg[0] ? (float)atof(arg) : 0.0f);
            } else if (!strcmp(body, "log")) {
                fprintf(stderr, "cim: f=%d mouse=%.0f,%.0f hot=%u active=%u focus=%u edit=%p\n",
                        f, ui->mx, ui->my, (unsigned)ui->hot, (unsigned)ui->active,
                        (unsigned)ui->focus, (void *)ui->edit);
            } else {
                fprintf(stderr, "cim: 第 %d 帧的步骤不认识：%s\n", frame, body);
            }
        }

        p = (*act_end == ';') ? act_end + 1 : act_end;
    }

    /* 必须先解析、后排事件：脚本里 f 这一帧的步骤是在本次调用里才读到的，
     * 放到前面执行的话当帧事件永远赶不上（会整整晚一帧而且不同步）。 */
    if (!post) cim_run_queue(ui, f);
}

/* src/main.c 里的两个钩子（都在 CIM_HARNESS 下才编译） */
void cim_inject(cui_app *app, cui_ctx *ui, int f) {
    cim_app = app;
    if (!cim_hwnd) cim_hwnd = (HWND)cui_app_native_window(app);
    cim_run(ui, f, 0);
}
void cim_after_draw(cui_ctx *ui, int f) { cim_run(ui, f, 1); }
