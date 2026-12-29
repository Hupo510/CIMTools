/* ============================================================================
 *  uv_layout.c —— 窗口布局
 * ----------------------------------------------------------------------------
 *  三段的上下分栏（千分比换算、分隔条的绘制与拖拽、收起 / 展开）、
 *  中段（功能面板）的骨架与页签，以及上段（标签条 + 正文）的拼装。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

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
void uv_paint_separator(cui_ctx *ui, cui_rect r, void *user) {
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
int uv_split_from_px(float fn_px, float page_h) {
    if (page_h <= 1.0f || fn_px <= 0.0f) return 0;
    float v = 1000.0f * fn_px / page_h;
    if (v >= (float)CIM_CONFIG_FN_SPLIT_MAX) return CIM_CONFIG_FN_SPLIT_MAX;
    return (int)lroundf(v);
}

/* 千分比 -> 这一帧功能区该有多高（像素）。上下限按"上段至少留 UV_MIN_TOP、
 * 面板至少装得下一行"来夹；**配置里的千分比不动**——窗口小的时候只是画不下，
 * 拉大窗口还是原来的比例，不会因为拖小一次窗口就把用户存的比例改掉。 */
float uv_fn_px_from_split(int permille, float page_h, float avail) {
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
void uv_split_save(const uv_port *a) {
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
void uv_draw_split(cui_ctx *ui, uv_page *p, uv_port *a, float avail,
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

/* 输出日志：这一路的事件流水。正文是内存控制台（cui_log_buffer + cui_log_view），
 * 与接收区那个文件背书的日志视图不是一回事：事件量小、要的是一眼扫过去，
 * 不需要索引、搜索线程与磁盘。
 *
 * 时间戳与级别都由组件负责（HH:MM:SS.mmm、按级别上色、按级别过滤、warn/error
 * 带淡底），这里只把类别写在正文开头。 */
void uv_draw_events(cui_ctx *ui, uv_page *p, uv_port *a) {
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

/* 中段整体的骨架：页签 + 右侧工具 + 当前页的内容。只在有激活串口时画——首页
 * 没有功能面板（见 uartview_page_draw），这里拿到的一定是具体的那一路。
 *
 * 页签条走**紧凑**一档（CUI_SIZE_SM + 收窄的内边距与间距），也不画那条下缘基线：
 * 它上不接日志区、下就是内容区，基线在这里只是凭空多一道灰线，还让标题条比正文
 * 更"重"。分界交给面板自己的边框去说。 */
void uv_draw_functions(cui_ctx *ui, uv_page *p, uv_port *a) {
    static const char *const tabs[5] = { "单条发送", "多条发送", "输出日志", "Lua脚本", "正则绘图" };
    static const char *const icons[5] = { CUI_CODICON_SEND, CUI_CODICON_LIST_UNORDERED,
                                          CUI_CODICON_OUTPUT, CUI_CODICON_CODE,
                                          CUI_CODICON_GRAPH_LINE };
    if (a->fn_tab < 0 || a->fn_tab > 4) a->fn_tab = 0;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        /* 页签条这一行：左边页签、右边工具按钮。 */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 0,
                .align = CUI_ALIGN_CENTER) {
            /* 页签吃掉剩余宽度，工具区才被挤到右端 */
            cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 0) {
                cui_tabs(ui, "uart.fn.tabs", tabs, 5, &a->fn_tab, .icons = icons,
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
            if (a->fn_tab == 4) uv_draw_regex_plot(ui, a);
            else if (a->fn_tab == 3) uv_draw_lua(ui, p, a);
            else if (a->fn_tab == 2) uv_draw_events(ui, p, a);
            else if (a->fn_tab == 1) uv_draw_multi_send(ui, p, a);
            else uv_draw_single_send(ui, p, a);
        }
    }
}

/* 上段：标签条 + 选中的那一页。
 *
 * 标签条与正文共用一列：条带坐在 SURFACE_MUTED 上、正文是 SURFACE，选中的那一
 * 页和下面的正文连成一片——和日志页、停靠面板的层次是同一套。
 *
 * 本帧的点击结果当场生效：点了哪一页，下面的正文这一帧就换成哪一页（引擎的
 * 标签条自己晚一帧才把高亮挪过去，这一帧高亮还是旧页——与日志页一致）。 */
void uv_tabs_draw(cui_ctx *ui, uv_page *p) {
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
            tabs[n].no_close = true;    /* 主页常驻：不显示 x（它是"再开一路"的唯一入口） */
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

/* 对外：只画文档标签条（供主标题栏嵌入调用）。 */
void uartview_page_draw_tabs(cui_ctx *ui, uv_page *p) { uv_tabs_draw(ui, p); }

/* 上段整块：正文在下（标签条已并入主标题栏）。 */
void uv_tabs_and_body(cui_ctx *ui, uv_page *p) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0,
               .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                .bg = CUI_COLOR_SURFACE) {
            if (p->active_slot < 0) uv_draw_setup(ui, p);
            else uv_draw_port(ui, p, &p->slots[p->active_slot]);
        }
    }
}
