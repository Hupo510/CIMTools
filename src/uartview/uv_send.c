/* ============================================================================
 *  uv_send.c —— 单条发送
 * ----------------------------------------------------------------------------
 *  编码（ASCII / HEX / ESC）、末尾追加换行、发送与定时发送，以及功能面板
 *  第一个页签的界面。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* 单条发送面板的"上次的样子"从配置里铺回来：输入框内容、Hex/Esc、追加的换行、
 * 周期。定时/循环的**开关**不恢复（见 appconfig.h 的说明：一启动就自动发数据
 * 不是用户想要的），RTS/DTR 的两个勾先按配置摆着，串口一打开就会被线路的真实
 * 电平覆盖（uv_port_open_serial）。 */
void uv_send_restore(uv_port *a) {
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

int uv_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 十六进制文本 → 字节。空格、制表、换行、逗号、分号、冒号、横线、下划线都算
 * 分隔符，也可以带 0x / 0X 前缀：`AA BB`、`AABB`、`0xAA,0xBB`、`AA-BB` 等价。
 * 位数必须是偶数——半个字节没法发，这里直接报错而不是悄悄补 0。 */
bool uv_parse_hex(const char *text, unsigned char *out, size_t cap,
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
bool uv_parse_esc(const char *text, unsigned char *out, size_t cap,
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
size_t uv_append_cr(unsigned char *out, int cr_index) {
    switch (cr_index) {
        case UV_CR_CRLF: out[0] = '\r'; out[1] = '\n'; return 2;
        case UV_CR_LF:   out[0] = '\n'; return 1;
        case UV_CR_CR:   out[0] = '\r'; return 1;
        default:         return 0;
    }
}

/* 编码 + 追加换行。enc / cr 显式给：多条发送里每条指令各带一套，不能读
 * uv_port 上那两个全局勾选（那是单条发送面板的状态）。 */
bool uv_encode_ex(const char *text, int enc, int cr, unsigned char *out, size_t cap,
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

bool uv_encode(const uv_port *a, const char *text, unsigned char *out, size_t cap,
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
bool uv_send_ex(uv_page *p, uv_port *a, const char *text, int enc, int cr,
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
bool uv_send(uv_page *p, uv_port *a) {
    int enc = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    return uv_send_ex(p, a, a->send, enc, a->cr_index, NULL, false);
}

/* 定时发送的一发：与手动发送同一条编码/写口路径，区别只在"成功不写事件"——
 * 每周期一条会把输出日志刷成发送流水，真正该看的（改参数、开关、失败）就沉底了。
 * 失败照记，见 uv_send_ex。 */
bool uv_send_tick(uv_page *p, uv_port *a) {
    int enc = a->hex_send ? UV_ENC_HEX : a->esc_send ? UV_ENC_ESC : UV_ENC_ASCII;
    return uv_send_ex(p, a, a->send, enc, a->cr_index, NULL, true);
}

/* 用户点了一次发送（按钮或 Ctrl+Enter）：发出去了才开始"转一圈"。
 * 串口写是同步的、几毫秒就返回，直接把命中当忙碌时长的话，按钮根本来不及被
 * 看到在转——所以给它一个最短可见时长，到点由 uartview_page_tick 收回。 */
void uv_send_now(uv_page *p, uv_port *a) {
    if (!uv_send(p, a)) return;
    a->send_busy = true;
    a->send_busy_until = GetTickCount64() + UV_SEND_BUSY_MS;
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
int uv_period_ms(const uv_port *a) {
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
bool uv_period_accept(uv_page *p, uv_port *a) {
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
void uv_send_persist(const uv_port *a) {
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
void uv_set_line(uv_port *a, bool rts, bool on) {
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

const char k_hex_digits[] = "0123456789ABCDEF";

/* 文本本身已经是一串十六进制字节了吗（"41 42" / "AABB" / "0x41,0x42"）。
 *
 * 勾选时先问这一句：用户手打了一串十六进制、再点"Hex编码"表示"按字节发"，
 * 这时候把 "41 42" 再转一遍成 "34 31 20 34 32" 显然不是他要的。判不出来
 * （有非十六进制字符、位数为奇数…）就当普通文本，照常转换。 */
bool uv_text_looks_hex(const char *text) {
    static unsigned char scratch[UV_SEND_CAP / 2];
    size_t n = 0;
    char err[64];
    while (*text == ' ' || *text == '\t') text++;
    if (!*text) return false;
    if (!uv_parse_hex(text, scratch, sizeof scratch, &n, err, sizeof err)) return false;
    return n > 0;
}

/* 文本 → "41 42 43"。空文本算成功（没什么可转的）。 */
bool uv_text_to_hex(char *buf, size_t cap, char *err, size_t err_cap) {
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
bool uv_hex_to_text(char *buf, size_t cap, char *err, size_t err_cap) {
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
void uv_draw_encoding(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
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
void uv_draw_single_send(cui_ctx *ui, uv_page *p, uv_port *a) {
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
