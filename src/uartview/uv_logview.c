/* ============================================================================
 *  uv_logview.c —— 串口日志页（显示）
 * ----------------------------------------------------------------------------
 *  接收数据的两套排版（ASCII / HEX、行首时间戳）、待提交缓冲，以及标签页
 *  正文（cui_logview）的绘制与右键菜单。只负责显示：字节怎么来、怎么
 *  落盘在 uv_port.c。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* 视图经 annotation_handler 同步回调（Ctrl+Shift+A / Ctrl+M）：打开标注插件菜单。
 * 此时还没有可用的 ui 指针，弹出位置传 (-1,-1)，真正弹出时取当时鼠标位置。 */
static void uv_annot_request(void *user, const cui_logview_annotation_request *q) {
    uv_port *a = (uv_port *)user;
    uv_page *p = a ? a->owner : NULL;
    if (!p || !q || !a->view) return;
    annot_session_begin(&p->annot, &p->plugins, a->view, q->request, q->start, q->end, -1, -1);
}

/* 每一路日志一个临时文件（logview 的正文落在文件里），关掉串口时删掉。 */
bool uv_view_create(cui_ctx *ui, uv_port *a) {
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
    /* 标注入口（Ctrl+Shift+A / Ctrl+M）经回调交给页面上的标注会话 */
    cui_logview_view_annotation_handler(a->view, uv_annot_request, a);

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
bool uv_grow_pending(uv_port *a, size_t need) {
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

void uv_queue_log(uv_port *a, const void *data, size_t length) {
    if (!a || !data || !length) return;
    if (!uv_grow_pending(a, a->pending_len + length)) {
        a->log_dropped += length;
        return;
    }
    memcpy(a->pending + a->pending_len, data, length);
    a->pending_len += length;
}

void uv_flush_log(uv_port *a) {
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
int uv_stamp(char *out, size_t cap) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(out, cap, "[%02d:%02d:%02d.%03d] ",
                     t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    return n > 0 ? n : 0;
}

size_t uv_hex_byte(char *out, unsigned value) {
    static const char digits[] = "0123456789ABCDEF";
    out[0] = digits[(value >> 4) & 0xF];
    out[1] = digits[value & 0xF];
    out[2] = ' ';
    return 3;
}

/* 一行十六进制："41 42 43 «补齐到 16 个» ··· «空格» ABC····" + 换行。
 * 右边那半是同一批字节的可打印形式，见 notelog.c 的 lexBlock2Hex：
 * 0x20～0x7E 原样，其余用 U+00B7（"·"，两个字节）占位。 */
size_t uv_hex_row(const unsigned char *block, int len, char *out) {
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
void uv_hex_flush(uv_port *a) {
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
void uv_rx_format(uv_port *a, const unsigned char *data, size_t len) {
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

void uv_log_text(uv_port *a, const char *text) {
    /* 系统消息总是整行文本：先把攒着的半行十六进制落下来，再写这一行；
     * 之后收到的数据从新的一行、新的一轮开始 */
    uv_hex_flush(a);
    uv_queue_log(a, text, strlen(text));
    uv_flush_log(a);
    a->line_start = true;
    a->hex_fresh = true;
}

void uv_logf(uv_port *a, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    uv_log_text(a, line);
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
void uv_context_menu(cui_ctx *ui, uv_page *p) {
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
    if (cui_menu_item(ui, "标注", .icon = CUI_CODICON_EDIT, .shortcut = "Ctrl+Shift+A",
                      .disabled = !has_selection)) {
        uint64_t sel0 = st.anchor < st.caret ? st.anchor : st.caret;
        uint64_t sel1 = st.anchor < st.caret ? st.caret : st.anchor;
        cui_vec2 mm = cui_mouse_pos(ui);
        annot_session_begin(&p->annot, &p->plugins, a->view, 0, sel0, sel1, mm.x, mm.y);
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

void uv_draw_port(cui_ctx *ui, uv_page *p, uv_port *a) {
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
