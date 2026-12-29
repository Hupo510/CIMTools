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

#include "uartview_internal.h"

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
    annot_session_init(&p->annot, "uv.annot.menu");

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
        /* 另存为的旧文件移动不依赖该标签是否还开着/可见，每帧推进直到落地 */
        uv_raw_save_move_step(ui, p, a);
        /* 之前因 reader 线程超时未退出而挂起的停止请求：每帧看一次，线程退出后补完收尾 */
        uv_port_stop_step(ui, p, a);
        if (!a->used) continue;
        /* 正则绘图：编译/测试/待启动/超时刷半行（与这一页是否可见无关） */
        uv_rp_tick(ui, a, now);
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
            /* 脚本在协程里 sys.exit：pump 之后统一收尾（这里已脱离 resume，
             * 可以安全地 stop_all + close）。收掉之后这个块不能再碰 lua_vm。 */
            if (lua_ext_exit_pending(a->lua_vm)) {
                uv_lua_exit_cleanup(p, a, a->lua_vm);
            } else if (lua_ext_alive(a->lua_vm) || lua_ext_subscribed(a->lua_vm)) {
                uint64_t due = lua_ext_next_due(a->lua_vm);
                if (due && (!next_due || due < next_due)) next_due = (ULONGLONG)due;
            } else {
                /* 顶层返回了，也没有协程/订阅留下：脚本到此为止。留着虚拟机只会
                 * 让界面一直显示"运行中"（编辑器只读、串口数据不刷屏），所以
                 * 当场收掉。一次性脚本（发一帧、改个配置）走的就是这条。 */
                uv_lua_finish(p, a, a->lua_vm);
            }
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
    uv_lua_new_dialog(ui, p);
    /* 标注插件菜单 / 标注内容输入对话框（浮层，挂在页这一层统一画） */
    annot_session_draw(ui, &p->annot);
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
    /* 这一位只用来改 uv_port_stop 里那句日志的措辞（程序退出 / 串口已关闭）。 */
    p->exiting = true;
    bool any_unjoined = false;
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (a->used || a->reader || a->serial || a->reader_pending_stop)
            uv_port_stop(p, a, false);
        uv_rp_reset(a);   /* 图表/编译对象不依赖视图，先释放（幂等） */
        if (a->reader_pending_stop || a->reader || a->serial) {
            /* reader 线程超时仍未退出：绝不能销毁它还在用的 rx_lock / wake_evt / rx / raw /
             * 槽位内存（也不能 free 整页）。程序马上就要退出，故意保留这页内存由系统回收，
             * 线程随进程终止，避免释放后使用。 */
            any_unjoined = true;
            continue;
        }
        if (a->rx_lock_ready) DeleteCriticalSection(&a->rx_lock);
        if (a->wake_evt) CloseHandle(a->wake_evt);
        free(a->pending);
        free(a->rx);
        rawlog_free(&a->raw);
        uv_evt_free(a);
    }
    win_serial_list_ports_free(p->ports);
    /* 各槽位的视图已在 uv_port_stop 里摘掉标注会话；这里再兜一次底 */
    annot_session_detach(&p->annot);
    if (any_unjoined) {
        fprintf(stderr, "[uartview] reader thread did not stop in time; keeping page memory alive\n");
        return;   /* 有线程仍在用页面内的资源：整页不释放 */
    }
    free(p);
}

/* ============================================================================
 *  跨实例同步：配置被别人改了
 * ----------------------------------------------------------------------------
 *  两个入口，都由 main 在 cim_config_tick() 报出"哪一块变了"之后调用：
 *      reload_rules  词法规则表换了 → 每个打开的面板重编一份
 *      sync_bauds    自定义波特率表换了（新增或删除） → 重建全局候选表
 *
 *  候选表（uv_baud_rates）是排好序的静态表，下拉每帧按速率现算下标，所以
 *  重建不会让已有选择错位（下拉每帧按速率重新找下标）。内置表 + 当前配置
 *  里的自定义速率完整重建，删掉的自定义档随即从下拉消失。
 * ==========================================================================*/
void uartview_page_sync_bauds(void) {
    uv_baud_pool_rebuild();
}

bool uartview_baud_is_builtin(int rate) {
    return uv_baud_is_builtin(rate);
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
