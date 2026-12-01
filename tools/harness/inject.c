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
 *  这一帧按下去"命中不到任何控件。因此脚本里的 click 会被自动展开成
 *
 *      f 移动 -> f+1 按下 -> f+2 抬起
 *
 *  dclick 再往后隔两帧补一次按下/抬起（f+4 / f+5），落在 CUI 的双击窗口内。
 *  写脚本时只关心"第几帧点哪儿"，不用自己排这三步。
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
 *      text:HELLO      投递一串字符（走 cui_input_text，中文也可以）
 *      scroll:-3       滚轮，以行为单位，+dy 向上滚（配合 move 指到可滚区域上）
 *      key:enter       按一下键。可选 enter / esc / backspace / delete / tab /
 *                      left / right / up / down，修饰键写成 key:65,ctrl
 *      nodes:600       打印命中表里 rect.y >= 600 的项（找控件坐标用）
 *      log             打印一帧输入快照（hot / active / focus / edit）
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
    if (!strcmp(name, "enter")) return CUI_KEY_ENTER;
    if (!strcmp(name, "esc")) return CUI_KEY_ESCAPE;
    if (!strcmp(name, "backspace")) return CUI_KEY_BACKSPACE;
    if (!strcmp(name, "delete")) return CUI_KEY_DELETE;
    if (!strcmp(name, "tab")) return CUI_KEY_TAB;
    if (!strcmp(name, "left")) return CUI_KEY_LEFT;
    if (!strcmp(name, "right")) return CUI_KEY_RIGHT;
    if (!strcmp(name, "up")) return CUI_KEY_UP;
    if (!strcmp(name, "down")) return CUI_KEY_DOWN;
    fprintf(stderr, "cim: 不认识的按键 %s\n", name);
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
enum { CIM_EV_MOVE, CIM_EV_DOWN, CIM_EV_UP };

typedef struct cim_ev {
    int at;          /* 帧号 */
    int what;
    float x, y;
} cim_ev;

static cim_ev cim_q[128];
static int cim_qn;

static void cim_push(int at, int what, float x, float y) {
    if (cim_qn >= (int)(sizeof cim_q / sizeof cim_q[0])) return;
    cim_q[cim_qn++] = (cim_ev){ at, what, x, y };
}

/* 本帧要执行的事件，按入队顺序执行 */
static void cim_run_queue(cui_ctx *ui, int f) {
    for (int i = 0; i < cim_qn; i++) {
        if (cim_q[i].at != f) continue;
        cui_input_mouse_move(ui, cim_q[i].x, cim_q[i].y);
        if (cim_q[i].what == CIM_EV_DOWN) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        else if (cim_q[i].what == CIM_EV_UP) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    }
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

/* ---------------------------------------------------------------- 主入口 */

/* 注入分两个阶段：draw 之前投输入，draw 之后才能看命中表。nodes 只在 post
 * 阶段执行，其余步骤只在 pre 阶段执行。 */
static void cim_run(cui_ctx *ui, int f, int post) {
    if (!post && getenv("CIM_LOG")) {
        fprintf(stderr, "cim: f=%d mouse=%.0f,%.0f hot=%u active=%u clicks=%d focus=%u edit=%p\n",
                f, ui->mx, ui->my, (unsigned)ui->hot, (unsigned)ui->active, ui->click_count,
                (unsigned)ui->focus, (void *)ui->edit);
    }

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

        /* nodes 归 post 阶段，其余都归 pre 阶段 */
        bool want_post = !strcmp(body, "nodes");
        if (frame == f && want_post == (post != 0)) {
            float x, y;
            if (!strcmp(body, "move") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_MOVE, x, y);
            } else if (!strcmp(body, "down") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_DOWN, x, y);
            } else if (!strcmp(body, "up") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_UP, x, y);
            } else if (!strcmp(body, "click") && cim_xy(arg, &x, &y)) {
                /* 移进去之后要等两帧：命中表是在 begin_frame 里按"上一帧的鼠标
                 * 位置"算的，落位当帧 hot 还是 0 */
                cim_push(f, CIM_EV_MOVE, x, y);
                cim_push(f + 2, CIM_EV_DOWN, x, y);
                cim_push(f + 3, CIM_EV_UP, x, y);
            } else if (!strcmp(body, "dclick") && cim_xy(arg, &x, &y)) {
                cim_push(f, CIM_EV_MOVE, x, y);
                cim_push(f + 2, CIM_EV_DOWN, x, y);
                cim_push(f + 3, CIM_EV_UP, x, y);
                cim_push(f + 6, CIM_EV_DOWN, x, y);
                cim_push(f + 7, CIM_EV_UP, x, y);
            } else if (!strcmp(body, "text")) {
                cui_input_text(ui, arg);
            } else if (!strcmp(body, "scroll")) {
                /* 以行为单位，+dy 向上滚。滚轮先落到鼠标所指的区域，所以先用
                 * move 把指针移到列表上（同样要等两帧命中才生效）。 */
                cui_input_scroll(ui, 0, (float)atof(arg));
            } else if (!strcmp(body, "key")) {
                int code = cim_key_code(arg);
                int mods = cim_key_mods(arg);
                cui_input_key(ui, code, true, mods);
                cui_input_key(ui, code, false, mods);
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
void cim_inject(cui_app *app, cui_ctx *ui, int f) { (void)app; cim_run(ui, f, 0); }
void cim_after_draw(cui_ctx *ui, int f) { cim_run(ui, f, 1); }
