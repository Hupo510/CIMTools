/* Terminal: output with ANSI colors over an input line. Output is parsed as
 * it is written: line breaks, carriage returns and tabs act right away, color
 * sequences are kept in the text and read again when a line is drawn, and
 * everything else is dropped. Each line keeps its count of visible
 * characters, so wrapping needs no second pass over the text, and the paint
 * walks only the rows in view. */
#include "cui_internal.h"
#include <stdarg.h>


enum { CUI__TM_TEXT = 0, CUI__TM_ESC, CUI__TM_CSI, CUI__TM_OSC, CUI__TM_OSC_ESC };

/* ------------------------------------------------------------------------ */
/* Buffer                                                                   */
/* ------------------------------------------------------------------------ */

static cui_terminal_line *cui__tm_cur(cui_terminal_buffer *t) { return &t->lines[(t->first + t->count - 1) % t->line_cap]; }
static cui_terminal_line *cui__tm_line(const cui_terminal_buffer *t, int i) { return &t->lines[(t->first + i) % t->line_cap]; }

void cui_terminal_init(cui_terminal_buffer *t, char *text, size_t text_cap, cui_terminal_line *lines, int line_cap) {
    if (!t) return;
    memset(t, 0, sizeof *t);
    t->text = text; t->text_cap = (uint32_t)CUI_MIN(text_cap, (size_t)0x7FFFFFFF);
    t->lines = lines; t->line_cap = line_cap;
    if (!text || !lines || line_cap < 2 || t->text_cap < 64) { t->line_cap = 0; return; }
    t->count = 1; t->total = 1;
    lines[0] = (cui_terminal_line){ 0, 0, 0 };
}

void cui_terminal_clear(cui_terminal_buffer *t) {
    if (!t || !t->line_cap) return;
    t->first = 0; t->count = 1; t->end = 0; t->total++;
    t->lines[0] = (cui_terminal_line){ 0, 0, 0 };
    t->cr = false; t->mode = CUI__TM_TEXT;
}

static void cui__tm_new_line(cui_terminal_buffer *t) {
    if (t->count == t->line_cap) { t->first = (t->first + 1) % t->line_cap; t->count--; }
    t->lines[(t->first + t->count) % t->line_cap] = (cui_terminal_line){ t->end, 0, 0 };
    t->count++; t->total++;
}

/* room for n more bytes at the end of the current line, which stays in one piece */
static bool cui__tm_room(cui_terminal_buffer *t, uint32_t n) {
    cui_terminal_line *c = cui__tm_cur(t);
    if (c->len + n > t->text_cap) return false;   /* longer than the whole buffer */
    if (c->offset + c->len + n > t->text_cap) {
        /* wrap: the oldest lines live at the start; make way, then move the current line there */
        uint32_t need = c->len + n;
        while (t->count > 1) {
            cui_terminal_line *o = cui__tm_line(t, 0);
            if (o->offset < need) { t->first = (t->first + 1) % t->line_cap; t->count--; }
            else break;
        }
        memmove(t->text, t->text + c->offset, c->len);
        c->offset = 0;
        t->end = c->len;
    }
    /* older lines in the way of the bytes about to be written go */
    while (t->count > 1) {
        cui_terminal_line *o = cui__tm_line(t, 0);
        if (o->offset >= t->end && o->offset < t->end + n) { t->first = (t->first + 1) % t->line_cap; t->count--; }
        else break;
    }
    return true;
}

static void cui__tm_put(cui_terminal_buffer *t, const char *b, uint32_t n, uint32_t cols) {
    if (!cui__tm_room(t, n)) return;
    memcpy(t->text + t->end, b, n);
    t->end += n;
    cui_terminal_line *c = cui__tm_cur(t);
    c->len += n; c->cols += cols;
}

/* \r then output: the line starts over */
static void cui__tm_restart(cui_terminal_buffer *t) {
    cui_terminal_line *c = cui__tm_cur(t);
    t->end = c->offset; c->len = 0; c->cols = 0;
    t->cr = false;
}

/* 一个码点占几个单元格。终端是按**单元格**排版的：字体里 CJK、全角标点、
 * emoji 这些字形的宽度正好是两格，按 1 格算就会和后面那个字叠在一起。
 * 范围照 Unicode 的 East_Asian_Width = W/F 取常用的几段（与 wcwidth 的
 * 主流实现一致），不引完整表——终端里出现生僻字的概率远低于为它多带 10 KB。 */
static int cui__tm_char_cells(uint32_t cp) {
    if (cp < 0x1100) return 1;
    return (cp <= 0x115F) ||                        /* 谚文字母 */
           (cp >= 0x2E80 && cp <= 0x303E) ||        /* CJK 部首、CJK 符号与标点 */
           (cp >= 0x3041 && cp <= 0x33FF) ||        /* 假名、注音、CJK 兼容 */
           (cp >= 0x3400 && cp <= 0x4DBF) ||        /* CJK 扩展 A */
           (cp >= 0x4E00 && cp <= 0x9FFF) ||        /* CJK 统一表意 */
           (cp >= 0xA000 && cp <= 0xA4CF) ||        /* 彝文 */
           (cp >= 0xA960 && cp <= 0xA97F) ||        /* 谚文字母扩展 A */
           (cp >= 0xAC00 && cp <= 0xD7A3) ||        /* 谚文音节 */
           (cp >= 0xF900 && cp <= 0xFAFF) ||        /* CJK 兼容表意 */
           (cp >= 0xFE10 && cp <= 0xFE19) ||        /* 竖排标点 */
           (cp >= 0xFE30 && cp <= 0xFE6F) ||        /* CJK 兼容形式 */
           (cp >= 0xFF00 && cp <= 0xFF60) ||        /* 全角 ASCII */
           (cp >= 0xFFE0 && cp <= 0xFFE6) ||        /* 全角符号 */
           (cp >= 0x1F300 && cp <= 0x1F64F) ||      /* emoji（象形、表情） */
           (cp >= 0x1F900 && cp <= 0x1F9FF) ||
           (cp >= 0x20000 && cp <= 0x3FFFD) ? 2 : 1;
}

/* UTF-8 解码一个码点；len 是它占的字节数（调用方已经切好边界）。 */
static uint32_t cui__tm_cp(const char *s, int len) {
    const unsigned char *p = (const unsigned char *)s;
    if (len <= 1) return p[0];
    if (len == 2) return (uint32_t)((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    if (len == 3) return (uint32_t)((p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return (uint32_t)((p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
           ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
}

/* 一个码点从 s 起占几个字节。 */
static int cui__tm_cp_len(const char *s, int left) {
    unsigned char b = (unsigned char)s[0];
    int len = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 1;
    return len <= left ? len : 1;
}

/* 一段 UTF-8 文本占几个单元格（宽字符算 2）。 */
static uint32_t cui__tm_cells(const char *s, int n) {
    uint32_t cells = 0;
    for (int i = 0; i < n;) {
        int len = cui__tm_cp_len(s + i, n - i);
        cells += (uint32_t)cui__tm_char_cells(cui__tm_cp(s + i, len));
        i += len;
    }
    return cells;
}

/* 把列吸附到字符边界。选区按单元格记位置，而鼠标可以停在宽字符的两格之间：
 * 不吸附的话高亮会从半个汉字处开始（看起来像选中了半个字），复制时那一格
 * 又被整字吞掉，选择和结果对不上。dir < 0 取该字的起点（选区左端），
 * dir > 0 取它的末尾（选区右端）。 */
static uint32_t cui__tm_snap_col(const cui_terminal_buffer *t, int li, uint32_t col, int dir) {
    const cui_terminal_line *L = cui__tm_line(t, li);
    const char *s = t->text + L->offset;
    uint32_t i = 0, c = 0;
    while (i < L->len) {
        if ((unsigned char)s[i] == 0x1b) {          /* SGR 序列不占格，跳过 */
            uint32_t j = i + 1;
            while (j < L->len && !((unsigned char)s[j] >= 0x40 && (unsigned char)s[j] <= 0x7e && j > i + 1)) j++;
            i = j + 1;
            continue;
        }
        int cl = cui__tm_cp_len(s + i, (int)(L->len - i));
        uint32_t cells = (uint32_t)cui__tm_char_cells(cui__tm_cp(s + i, cl));
        if (c > col) break;
        if (c + cells > col) return dir < 0 ? c : c + cells;   /* 列落在字中间 */
        c += cells;
        i += (uint32_t)cl;
    }
    return col;
}

void cui_terminal_write(cui_terminal_buffer *t, const char *data, int len) {
    if (!t || !t->line_cap || !data) return;
    if (len < 0) len = (int)strlen(data);
    int run = -1;   /* start of a run of plain text */
#define CUI__TM_FLUSH(upto) do { \
        if (run >= 0) { \
            cui__tm_put(t, data + run, (uint32_t)((upto) - run), \
                        cui__tm_cells(data + run, (upto) - run)); \
            run = -1; } } while (0)
    for (int i = 0; i < len; i++) {
        unsigned char b = (unsigned char)data[i];
        switch (t->mode) {
        case CUI__TM_TEXT:
            if (b == 0x1b) { CUI__TM_FLUSH(i); t->mode = CUI__TM_ESC; t->seq_n = 0; t->seq[t->seq_n++] = (char)b; }
            else if (b == '\n') { CUI__TM_FLUSH(i); t->cr = false; cui__tm_new_line(t); }
            else if (b == '\r') { CUI__TM_FLUSH(i); t->cr = true; }
            else if (b == '\t') {
                CUI__TM_FLUSH(i);
                if (t->cr) cui__tm_restart(t);
                uint32_t sp = 8 - cui__tm_cur(t)->cols % 8;
                cui__tm_put(t, "        ", sp, sp);
            } else if (b == '\b') {
                CUI__TM_FLUSH(i);
                cui_terminal_line *c = cui__tm_cur(t);
                if (c->len > 0 && c->len == c->cols) { c->len--; c->cols--; t->end--; }   /* plain ASCII lines only */
            } else if (b < 0x20 || b == 0x7f) { CUI__TM_FLUSH(i); }   /* other controls: dropped */
            else {
                if (t->cr) { CUI__TM_FLUSH(i); cui__tm_restart(t); }
                if (run < 0) run = i;
            }
            break;
        case CUI__TM_ESC:
            if (b == '[') { t->mode = CUI__TM_CSI; if (t->seq_n < sizeof t->seq) t->seq[t->seq_n++] = (char)b; }
            else if (b == ']') t->mode = CUI__TM_OSC;
            else t->mode = CUI__TM_TEXT;   /* a two byte escape: dropped */
            break;
        case CUI__TM_CSI:
            if (t->seq_n < sizeof t->seq) t->seq[t->seq_n++] = (char)b;
            if (b >= 0x40 && b <= 0x7e) {
                t->mode = CUI__TM_TEXT;
                if (b == 'm' && t->seq[t->seq_n - 1] == 'm') {
                    if (t->cr) cui__tm_restart(t);
                    cui__tm_put(t, t->seq, t->seq_n, 0);
                } else if (b == 'K' && t->cr) cui__tm_restart(t);
                else if (b == 'J' && memchr(t->seq, '2', t->seq_n)) cui_terminal_clear(t);
            }
            break;
        case CUI__TM_OSC:
            if (b == 0x07) t->mode = CUI__TM_TEXT;
            else if (b == 0x1b) t->mode = CUI__TM_OSC_ESC;
            break;
        case CUI__TM_OSC_ESC:
            t->mode = b == '\\' ? CUI__TM_TEXT : CUI__TM_OSC;
            break;
        }
    }
    CUI__TM_FLUSH(len);
#undef CUI__TM_FLUSH
}

void cui_terminal_printf(cui_terminal_buffer *t, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) cui_terminal_write(t, buf, CUI_MIN(n, (int)sizeof buf - 1));
}

/* ------------------------------------------------------------------------ */
/* Colors                                                                   */
/* ------------------------------------------------------------------------ */

typedef struct { cui_color fg, bg; bool has_fg, has_bg, bold, dim, italic, underline, inverse; } cui__tm_style;

static cui_color cui__tm_palette(cui_ctx *ui, int k) {
    /* tuned per mode so every color reads on the panel */
    static const uint32_t light[16] = { 0x27272a, 0xc4302b, 0x2e7d32, 0x9a6700, 0x1f5fbf, 0x8e3fb0, 0x0f7c84, 0x71717a,
                                        0x52525b, 0xe5484d, 0x30a46c, 0xb08300, 0x3e7bfa, 0xab4aba, 0x12a4ad, 0x18181b };
    static const uint32_t dark[16] = { 0x52525b, 0xff6b6b, 0x5bd18b, 0xf5c451, 0x6aa8ff, 0xd38cf2, 0x4fd1d9, 0xd4d4d8,
                                       0x71717a, 0xff8f8f, 0x7ee2a8, 0xffd97a, 0x93c0ff, 0xe2adf7, 0x7fe3e9, 0xfafafa };
    uint32_t v = (ui->mode == CUI_THEME_DARK ? dark : light)[k & 15];
    return cui__rgba((v >> 16) & 255, (v >> 8) & 255, v & 255, 255);
}

static cui_color cui__tm_256(cui_ctx *ui, int n) {
    if (n < 16) return cui__tm_palette(ui, n);
    if (n < 232) {
        n -= 16;
        static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
        return cui__rgba(lv[n / 36], lv[n / 6 % 6], lv[n % 6], 255);
    }
    int g = 8 + (n - 232) * 10;
    return cui__rgba(g, g, g, 255);
}

/* applies "ESC [ p ; p ... m" to st */
static void cui__tm_sgr(cui_ctx *ui, cui__tm_style *st, const char *s, int n) {
    int p[16], np = 0, v = -1;
    for (int k = 2; k < n - 1 && np < 16; k++) {
        char c = s[k];
        if (c >= '0' && c <= '9') v = (v < 0 ? 0 : v) * 10 + (c - '0');
        else if (c == ';' || c == ':') { p[np++] = v < 0 ? 0 : v; v = -1; }
    }
    if (np < 16) p[np++] = v < 0 ? 0 : v;
    for (int k = 0; k < np; k++) {
        int c = p[k];
        if (c == 0) { memset(st, 0, sizeof *st); }
        else if (c == 1) st->bold = true;
        else if (c == 2) st->dim = true;
        else if (c == 3) st->italic = true;
        else if (c == 4) st->underline = true;
        else if (c == 7) st->inverse = true;
        else if (c == 22) st->bold = st->dim = false;
        else if (c == 23) st->italic = false;
        else if (c == 24) st->underline = false;
        else if (c == 27) st->inverse = false;
        else if (c >= 30 && c <= 37) { st->fg = cui__tm_palette(ui, c - 30); st->has_fg = true; }
        else if (c >= 90 && c <= 97) { st->fg = cui__tm_palette(ui, c - 90 + 8); st->has_fg = true; }
        else if (c >= 40 && c <= 47) { st->bg = cui__tm_palette(ui, c - 40); st->has_bg = true; }
        else if (c >= 100 && c <= 107) { st->bg = cui__tm_palette(ui, c - 100 + 8); st->has_bg = true; }
        else if (c == 39) st->has_fg = false;
        else if (c == 49) st->has_bg = false;
        else if ((c == 38 || c == 48) && k + 1 < np) {
            cui_color col;
            if (p[k + 1] == 5 && k + 2 < np) { col = cui__tm_256(ui, p[k + 2] & 255); k += 2; }
            else if (p[k + 1] == 2 && k + 4 < np) { col = cui__rgba(p[k + 2] & 255, p[k + 3] & 255, p[k + 4] & 255, 255); k += 4; }
            else continue;
            if (c == 38) { st->fg = col; st->has_fg = true; } else { st->bg = col; st->has_bg = true; }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* View                                                                     */
/* ------------------------------------------------------------------------ */

typedef struct { uint64_t line; uint32_t col; } cui__tm_pos;   /* line number (total based) and visible column */

typedef struct {
    double top;                    /* first row in view */
    bool follow, init, selecting, has_sel;
    bool was_locked;               /* 上一帧输入行是否被锁：用来在解禁那一帧清空 */
    cui__tm_pos a, b;              /* selection: anchor and moving end */
    char input[1024];
    char hist[32][256]; int hn, hpos; bool browsing;
    float press_x, press_y;
} cui__tm_state;

typedef struct {
    const cui_terminal_buffer *t;   /* read during the paint only (the lines in view are unchanged until then) */
    double top; int cols; float cw, lh, size;
    bool has_sel; cui__tm_pos s0, s1;
    cui_color fg, sel, bar;
    float bar_t; double rows_total;
    cui_id wheel;
} cui__tm_paint;

static int cui__tm_rows(uint32_t cols, int width_cols) { return cols == 0 ? 1 : (int)((cols + (uint32_t)width_cols - 1) / (uint32_t)width_cols); }

/* block elements U+2580..U+2593: half and eighth blocks, and the three shades */
static void cui__tm_block(cui_ctx *ui, int k, cui_rect c, cui_color col) {
    float s = ui->scale > 0 ? ui->scale : 1;
    /* whole device pixels, so neighbouring cells meet without seams */
    float x0 = floorf(c.x * s + 0.5f) / s, x1 = floorf((c.x + c.w) * s + 0.5f) / s;
    float y0 = floorf(c.y * s + 0.5f) / s, y1 = floorf((c.y + c.h) * s + 0.5f) / s;
    float w = x1 - x0, h = y1 - y0;
    cui_rect r = { x0, y0, w, h };
    if (k == 0) r.h = floorf(h * 0.5f * s) / s;                                       /* upper half */
    else if (k >= 1 && k <= 8) { float f = k / 8.0f; r.y = y1 - floorf(h * f * s + 0.5f) / s; r.h = y1 - r.y; }   /* lower eighths up to full */
    else if (k >= 9 && k <= 15) r.w = floorf(w * (16 - k) / 8.0f * s + 0.5f) / s;         /* left eighths */
    else if (k == 16) { r.x = x0 + floorf(w * 0.5f * s) / s; r.w = x1 - r.x; }           /* right half */
    else if (k >= 17 && k <= 19) col = cui_alpha(col, (k - 16) * 0.25f);                /* light, medium, dark shade */
    cui_draw_rect(ui, r, CUI_CORNERS(0), col);
}

static void cui__paint_terminal(cui_ctx *ui, cui_node *n, void *data) {
    cui__tm_paint *p = data;
    cui_rect r = n->rect;
    cui__paint_wheel_hit(ui, p->wheel, r);
    const cui_terminal_buffer *t = p->t;
    if (!t || !t->line_cap) return;
    float pad = 10, x0 = r.x + pad, y0 = r.y + 6;
    float fh = cui__font_line_height(ui, CUI_FONT_MONO, p->size);
    /* find the line holding the first row in view */
    double row = 0;
    int li = 0;
    long long want = (long long)floor(p->top);
    while (li < t->count) {
        int rr = cui__tm_rows(cui__tm_line(t, li)->cols, p->cols);
        if (row + rr > want) break;
        row += rr; li++;
    }
    float y = y0 + (float)(row - p->top) * p->lh;
    /* rows show whole: one cut by the top edge is left out, as a terminal does */
    float first_y = y0 + (float)(floor(p->top) - p->top) * p->lh;
    float clip_top = first_y < y0 - 0.5f ? first_y + p->lh : r.y + 3;
    cui_push_clip(ui, (cui_rect){ r.x, clip_top, r.w, r.y + r.h - 3 - clip_top });
    uint64_t first_no = t->total - (uint64_t)t->count;
    cui__tm_pos s0 = p->s0, s1 = p->s1;
    for (; li < t->count && y < r.y + r.h; li++) {
        const cui_terminal_line *L = cui__tm_line(t, li);
        uint64_t no = first_no + (uint64_t)li;
        int nrows = cui__tm_rows(L->cols, p->cols);
        /* selection on this line, by visible column */
        if (p->has_sel && no >= s0.line && no <= s1.line) {
            uint32_t c0 = no == s0.line ? s0.col : 0, c1 = no == s1.line ? s1.col : L->cols + 1;
            for (uint32_t c = c0; c < c1;) {
                uint32_t rowi = c / (uint32_t)p->cols, end = CUI_MIN(c1, (rowi + 1) * (uint32_t)p->cols);
                float sy = y + rowi * p->lh;
                cui_draw_rect(ui, (cui_rect){ x0 + (c % (uint32_t)p->cols) * p->cw, sy, (end - c) * p->cw, p->lh }, CUI_CORNERS(0), p->sel);
                c = end;
            }
        }
        /* the text, run by run, wrapping at the column count */
        cui__tm_style st;
        memset(&st, 0, sizeof st);
        const char *s = t->text + L->offset;
        uint32_t i = 0, col = 0;
        while (i < L->len) {
            if ((unsigned char)s[i] == 0x1b) {
                uint32_t j = i + 1;
                while (j < L->len && !((unsigned char)s[j] >= 0x40 && (unsigned char)s[j] <= 0x7e && j > i + 1)) j++;
                if (j < L->len) cui__tm_sgr(ui, &st, s + i, (int)(j - i + 1));
                i = j + 1;
                continue;
            }
            /* plain text up to the next escape or the end of the row */
            uint32_t j = i, c = col, room = (uint32_t)p->cols - col % (uint32_t)p->cols;
            uint32_t taken = 0;
            while (j < L->len && (unsigned char)s[j] != 0x1b) {
                int cl = cui__tm_cp_len(s + j, (int)(L->len - j));
                uint32_t cells = (uint32_t)cui__tm_char_cells(cui__tm_cp(s + j, cl));
                /* 宽字符放不进这一行剩下的格子：断在这儿，让它整字换到下一行，
                 * 而不是劈成两半（半个汉字画不出来，还会和下一行错位） */
                if (taken + cells > room) break;
                taken += cells;
                j += (uint32_t)cl;
            }
            cui_color fg = st.has_fg ? st.fg : p->fg, bg = st.has_bg ? st.bg : cui__rgba(0, 0, 0, 0);
            if (st.inverse) { cui_color tmp = fg; fg = st.has_bg ? st.bg : CUI_C(ui, SURFACE); bg = tmp; }
            if (st.dim) fg = cui_alpha(fg, 0.6f);
            float rx = x0 + (c % (uint32_t)p->cols) * p->cw, ry = y + (c / (uint32_t)p->cols) * p->lh;
            if (ry > r.y + r.h) break;
            if (bg.a) cui_draw_rect(ui, (cui_rect){ rx, ry, taken * p->cw, p->lh }, CUI_CORNERS(0), bg);
            if (ry + p->lh >= r.y) {
                /* the grid: each character at its cell, so a font that is not quite monospaced still lines up.
                 * A run with right-to-left script is drawn whole instead, so it is shaped and put in order. */
                uint32_t k = i;
                float cx = rx;
                bool rtl = false;
                for (uint32_t q = i; q < j && !rtl; q++) {
                    unsigned char ch = (unsigned char)s[q];
                    rtl = (ch >= 0xD6 && ch <= 0xDF) || (ch == 0xEF && q + 1 < j && (unsigned char)s[q + 1] >= 0xAC && (unsigned char)s[q + 1] <= 0xBB);
                }
                if (rtl) {
                    uint32_t q = i;
                    while (q < j && s[q] == ' ') q++;   /* spaces before it keep their cells; bidi would move them to the far end */
                    cui__draw_text_line(ui, CUI_FONT_MONO, p->size, rx + (q - i) * p->cw, ry + (p->lh - fh) * 0.5f, fg, s + q, (int)(j - q), true);
                    k = j;
                }
                while (k < j) {
                    uint32_t e = k + 1;
                    while (e < j && ((unsigned char)s[e] & 0xC0) == 0x80) e++;
                    unsigned char b0 = (unsigned char)s[k];
                    /* 宽字符占两格：画完要把笔往后挪两格，否则下一个字压上来 */
                    float step = p->cw * (float)cui__tm_char_cells(cui__tm_cp(s + k, (int)(e - k)));
                    if (e - k == 3 && b0 == 0xE2 && (unsigned char)s[k + 1] == 0x96 && (unsigned char)s[k + 2] >= 0x80 && (unsigned char)s[k + 2] <= 0x93) {
                        cui__tm_block(ui, (unsigned char)s[k + 2] - 0x80, (cui_rect){ cx, ry, p->cw, p->lh }, fg);   /* fonts rarely have these; drawn so bars join */
                    } else if (s[k] != ' ') {
                        cui__draw_text_line(ui, st.bold ? CUI_FONT_MONO : CUI_FONT_MONO, p->size, cx, ry + (p->lh - fh) * 0.5f, fg, s + k, (int)(e - k), true);
                        if (st.bold) cui__draw_text_line(ui, CUI_FONT_MONO, p->size, cx + 0.45f, ry + (p->lh - fh) * 0.5f, fg, s + k, (int)(e - k), true);
                    }
                    k = e; cx += step;
                }
                if (st.underline) cui_draw_rect(ui, (cui_rect){ rx, ry + p->lh - 3, taken * p->cw, 1 }, CUI_CORNERS(0), fg);
            }
            col += taken; i = j;
        }
        y += nrows * p->lh;
    }
    cui_pop_clip(ui);
    /* a thin scrollbar while there is more above */
    if (p->bar_t > 0.01f && p->rows_total * p->lh > r.h) {
        float vh = r.h, th = CUI_MAX(24.0f, vh * vh / (float)(p->rows_total * p->lh));
        float maxtop = (float)(p->rows_total - (r.h - 12) / p->lh);
        float ty = r.y + (maxtop > 0 ? (float)(p->top / maxtop) : 1) * (vh - th);
        cui_draw_rect(ui, (cui_rect){ r.x + r.w - 6, ty, 3, th }, CUI_CORNERS(1.5f), cui_alpha(p->bar, p->bar_t));
    }
}

/* the visible text of line i between columns, escapes left out */
static size_t cui__tm_copy_line(const cui_terminal_buffer *t, int li, uint32_t c0, uint32_t c1, char *out, size_t cap) {
    const cui_terminal_line *L = cui__tm_line(t, li);
    const char *s = t->text + L->offset;
    size_t n = 0;
    uint32_t col = 0;
    for (uint32_t i = 0; i < L->len;) {
        if ((unsigned char)s[i] == 0x1b) {
            uint32_t j = i + 1;
            while (j < L->len && !((unsigned char)s[j] >= 0x40 && (unsigned char)s[j] <= 0x7e && j > i + 1)) j++;
            i = j + 1;
            continue;
        }
        uint32_t e = i + 1;
        while (e < L->len && ((unsigned char)s[e] & 0xC0) == 0x80) e++;
        if (col >= c0 && col < c1 && n + (e - i) < cap) { memcpy(out + n, s + i, e - i); n += e - i; }
        /* 选区按单元格算：宽字符占两格，复制时它仍是一个字 */
        col += (uint32_t)cui__tm_char_cells(cui__tm_cp(s + i, (int)(e - i)));
        i = e;
    }
    return n;
}

static cui_terminal_result cui__terminal_ex_body(cui_ctx *ui, const char *id_str, cui_terminal_buffer *t, const cui_terminal_opts *o);

/* left to right in any interface: see cui__keep_ltr */
cui_terminal_result cui_terminal_ex(cui_ctx *ui, const char *id_str, cui_terminal_buffer *t, const cui_terminal_opts *o) {
    int first = ui->node_count;
    cui_terminal_result r = cui__terminal_ex_body(ui, id_str, t, o);
    cui__keep_ltr(ui, first);
    return r;
}

static cui_terminal_result cui__terminal_ex_body(cui_ctx *ui, const char *id_str, cui_terminal_buffer *t, const cui_terminal_opts *o) {
    cui_terminal_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_terminal_result res = { NULL, false };
    cui_id id = cui_make_id(ui, id_str ? id_str : "terminal");
    cui_id vid = id ^ 0x7E2Du, wid = id ^ 0x7E2Eu;
    cui_id fid = cui__hash_str("#term-input", id);
    cui__tm_state *st = cui_state(ui, id, sizeof *st);
    if (!st->init) { st->follow = true; st->init = true; }
    float size = cui__fs(ui, o->size > 0 ? o->size : 13);
    float cw = cui__text_width(ui, CUI_FONT_MONO, size, "0", 1, true);
    if (cw <= 0) cw = size * 0.6f;
    float lh = ceilf(size * 1.45f);
    cui_rect pr = cui__prev_rect(ui, vid);
    float vw = pr.w > 0 ? pr.w : 600, vh = pr.h > 0 ? pr.h : (o->height > 0 ? o->height : 320) - 40;
    int cols = CUI_MAX(8, (int)((vw - 20) / cw));
    /* rows of the whole buffer at this width */
    double rows_total = 0;
    bool ok = t && t->line_cap;
    if (ok) for (int i = 0; i < t->count; i++) rows_total += cui__tm_rows(cui__tm_line(t, i)->cols, cols);
    double page = (vh - 12) / lh, maxtop = CUI_MAX(0.0, rows_total - page);
    cui_interact vr = cui__interact(ui, vid, CUI_IF_DRAG);
    if (ui->scroll_target == wid && ui->scroll_dy != 0) {
        st->top -= ui->scroll_dy * 3;
        st->follow = st->top >= maxtop - 0.5;
        ui->scroll_dy = 0;
    }
    if (st->follow) st->top = maxtop;
    st->top = CUI_CLAMP(st->top, 0, maxtop);
    if (st->top >= maxtop - 0.01) st->follow = true;
    /* the pointer as a text position */
    cui__tm_pos at = { 0, 0 };
    bool at_ok = false;
    if (ok && pr.w > 0) {
        double rr = st->top + (ui->my - pr.y - 6) / lh;
        if (rr < 0) rr = 0;
        double row = 0;
        int li = 0;
        while (li < t->count - 1) {
            int nr = cui__tm_rows(cui__tm_line(t, li)->cols, cols);
            if (row + nr > rr) break;
            row += nr; li++;
        }
        int sub = (int)(rr - row);
        long cc = (long)floorf((ui->mx - pr.x - 10) / cw + 0.5f);
        cc = CUI_CLAMP(cc, 0, cols);
        uint32_t col = (uint32_t)(sub * cols + cc);
        col = CUI_MIN(col, cui__tm_line(t, li)->cols);
        at = (cui__tm_pos){ t->total - (uint64_t)t->count + (uint64_t)li, col };
        at_ok = true;
    }
    if (vr.active && ui->mpressed[0] && at_ok) { st->a = st->b = at; st->selecting = true; st->has_sel = false; st->press_x = ui->mx; st->press_y = ui->my; }
    if (st->selecting && ui->mdown[0] && at_ok) {
        st->b = at;
        if (fabsf(ui->mx - st->press_x) + fabsf(ui->my - st->press_y) > 3) st->has_sel = true;
        /* dragging past the edge scrolls */
        if (ui->my < pr.y) { st->top = CUI_MAX(0.0, st->top - 0.5); st->follow = false; ui->animating = true; }
        if (ui->my > pr.y + pr.h) { st->top = CUI_MIN(maxtop, st->top + 0.5); ui->animating = true; }
    }
    if (st->selecting && !ui->mdown[0]) {
        st->selecting = false;
        ui->focus = o->no_input ? vid : fid;   /* keys reach the terminal; a click on the output types at the prompt */
    }
    if (vr.hovered) cui__set_cursor(ui, CUI_CURSOR_TEXT);
    cui__tm_pos s0 = st->a, s1 = st->b;
    if (s1.line < s0.line || (s1.line == s0.line && s1.col < s0.col)) { cui__tm_pos tmp = s0; s0 = s1; s1 = tmp; }
    /* 选区两端吸附到整字边界：高亮与复制都从这里取列，吸附一次两边一致，
     * 中文/emoji 不会被切开半个。 */
    if (ok && st->has_sel) {
        uint64_t first_no = t->total - (uint64_t)t->count;
        if (s0.line >= first_no && s0.line < t->total)
            s0.col = cui__tm_snap_col(t, (int)(s0.line - first_no), s0.col, -1);
        if (s1.line >= first_no && s1.line < t->total)
            s1.col = cui__tm_snap_col(t, (int)(s1.line - first_no), s1.col, 1);
    }
    /* the copy shortcut copies a selection; Ctrl+C without one interrupts; Ctrl+L clears */
    bool ours = ui->focus == fid || ui->focus == vid;
    bool field_sel = false;
    if (ui->focus == fid) { cui_edit_state *e = cui_state(ui, fid, sizeof(cui_edit_state)); field_sel = e->cursor != e->anchor; }
    if (ours && !field_sel && cui_key_pressed(ui, CUI_KEY_C) && (ui->mods & (CUI_MOD_CTRL | CUI_MOD_PRIMARY))) {
        if (st->has_sel && (ui->mods & CUI_MOD_PRIMARY)) {
            if (ok && ui->platform.set_clipboard) {
            size_t cap = 256 * 1024, n = 0;
            char *buf = cui__alloc(ui, cap);
            if (buf) {
                uint64_t first_no = t->total - (uint64_t)t->count;
                for (uint64_t no = CUI_MAX(s0.line, first_no); no <= s1.line && no < t->total; no++) {
                    int li = (int)(no - first_no);
                    uint32_t c0 = no == s0.line ? s0.col : 0, c1 = no == s1.line ? s1.col : 0xFFFFFFFFu;
                    n += cui__tm_copy_line(t, li, c0, c1, buf + n, cap - n - 2);
                    if (no != s1.line && n < cap - 2) buf[n++] = '\n';
                }
                buf[n] = 0;
                ui->platform.set_clipboard(ui->platform.user, buf);
                cui__free(ui, buf);
            }
            }
            st->has_sel = false;
            ui->kpressed[CUI_KEY_C] = 0;
        } else if (ui->mods & CUI_MOD_CTRL) {
            res.interrupt = true;
            if (ok) cui_terminal_write(t, "^C\n", 3);
            st->input[0] = 0;
            ui->kpressed[CUI_KEY_C] = 0;
        }
    }
    if (ours && cui_key_pressed(ui, CUI_KEY_L) && (ui->mods & CUI_MOD_CTRL) && ok) { cui_terminal_clear(t); st->top = 0; st->follow = true; st->has_sel = false; }
    /* history */
    if (ui->focus == fid && !o->input_locked && st->hn > 0) {
        int dir = cui_key_pressed(ui, CUI_KEY_UP) ? -1 : cui_key_pressed(ui, CUI_KEY_DOWN) ? 1 : 0;
        if (dir) {
            if (!st->browsing) { st->hpos = st->hn; st->browsing = true; }
            st->hpos = CUI_CLAMP(st->hpos + dir, 0, st->hn);
            snprintf(st->input, sizeof st->input, "%s", st->hpos < st->hn ? st->hist[st->hpos] : "");
            ui->tf_select_all = 0;
            cui_edit_state *e = cui_state(ui, fid, sizeof(cui_edit_state));
            e->cursor = e->anchor = (int)strlen(st->input);
            ui->kpressed[CUI_KEY_UP] = ui->kpressed[CUI_KEY_DOWN] = 0;
        }
    }

    /* 声明独占 Tab。不声明的话，begin_frame 里的 Tab 导航会先把焦点挪到下一个
     * 控件、顺手清掉 kpressed[TAB]，补全回调连键都看不到——现象就是"按 Tab
     * 光标跑到导航栏去了，一个字也没补上"。框架按上一帧声明的 tab_owner 判断，
     * 所以这里每帧都要设；焦点不在输入行时 tab_kept 不成立，导航照旧。 */
    if (o->complete && !o->no_input) ui->tab_owner = fid;

    /* Tab 补全：只有输入行有焦点时才抢这个键。补全结果写回输入行并把光标放到
     * 末尾——用户按 Tab 是想接着敲下一个词，不是回去改中间。
     * 补不上也照样把 Tab 吃掉：终端里 Tab 从来不该是"换焦点"，否则敲一半想
     * 补全，焦点却跑到别的控件上去了。 */
    if (o->complete && !o->input_locked && ui->focus == fid &&
        cui_key_pressed(ui, CUI_KEY_TAB) &&
        !(ui->mods & (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SHIFT))) {
        char line[sizeof st->input], out[sizeof st->input];
        memcpy(line, st->input, sizeof line);
        out[0] = 0;
        if (o->complete(o->complete_user, t, line, out, sizeof out) && strcmp(out, line) != 0) {
            snprintf(st->input, sizeof st->input, "%s", out);
            cui_edit_state *e = cui_state(ui, fid, sizeof(cui_edit_state));
            e->cursor = e->anchor = (int)strlen(st->input);
            st->browsing = false;
        }
        ui->kpressed[CUI_KEY_TAB] = 0;
    }

    float h = o->height > 0 ? o->height : 320;
    int col = cui__node_new(ui, id);
    cui_node *cn = &ui->nodes[col];
    cn->w = o->width.kind ? o->width : CUI_FILL;
    cn->h = o->height < 0 ? CUI_FILL : CUI_PX(h);
    cn->self_align = CUI_ALIGN_STRETCH; cn->gap = 0;
    cn->bg = ui->mode == CUI_THEME_DARK ? cui_mix(CUI_C(ui, BACKGROUND), CUI_C(ui, SURFACE), 0.5f) : CUI_C(ui, SURFACE);
    /* 不画边框与圆角：终端是"一整块输出面"，套一圈圆角框会把它变成一张卡片，
     * 和上下工具条、状态栏都接不上；边界由宿主布局（面板/页签区）交代。 */
    cn->border = 0;
    cn->radius = CUI_CORNERS(0);
    cn->flags |= CUI_NF_CLIP;
    cui__open(ui, col);
    int v = cui__leaf(ui, vid, CUI_FILL, CUI_FILL);
    ui->nodes[v].self_align = CUI_ALIGN_STRETCH;
    cui__mark_interactive(ui, v, 0);
    cui__tm_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->t = ok ? t : NULL; p->top = st->top; p->cols = cols; p->cw = cw; p->lh = lh; p->size = size;
    p->has_sel = st->has_sel; p->s0 = s0; p->s1 = s1;
    p->fg = CUI_C(ui, FOREGROUND);
    p->sel = cui_alpha(cui__emphasis(ui), ui->mode == CUI_THEME_DARK ? 0.3f : 0.18f);
    p->bar = CUI_C(ui, BORDER_STRONG); p->bar_t = vr.hovered || !st->follow ? 1.0f : 0.0f; p->rows_total = rows_total;
    p->wheel = wid;
    ui->nodes[v].paint = cui__paint_terminal;
    ui->nodes[v].paint_data = p;
    if (!o->no_input) {
        int line = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
        ui->nodes[line].bg = CUI_C(ui, BORDER_SUBTLE);
        int row = cui__node_new(ui, 0);
        cui_node *rn = &ui->nodes[row];
        rn->dir = CUI_ROW; rn->align = CUI_ALIGN_CENTER; rn->w = CUI_FILL; rn->h = CUI_PX(34);
        rn->pad[1] = rn->pad[3] = 10; rn->gap = 0;
        cui__open(ui, row);
        bool locked = o->input_locked;
        if (locked) {
            /* 锁住时输入行显示正在跑的那条命令（灰字、只读、无插入符）：用户
             * 一眼能看到卡在什么上面，而不是对着一个空白但敲不进去的框。
             * 调用方没给 locked_text 时退回占位提示。 */
            const char *txt = o->locked_text ? o->locked_text : "";
            if (strcmp(st->input, txt) != 0) {
                snprintf(st->input, sizeof st->input, "%s", txt);
                cui_edit_state *le = cui_state(ui, fid, sizeof(cui_edit_state));
                le->cursor = le->anchor = (int)strlen(st->input);
            }
        } else if (st->was_locked) {
            /* 刚解禁（脚本结束或 Ctrl+C）：清掉灰字，恢复空白输入框。 */
            st->input[0] = 0;
            cui_edit_state *le = cui_state(ui, fid, sizeof(cui_edit_state));
            le->cursor = le->anchor = 0;
        }
        st->was_locked = locked;
        const char *prompt = o->prompt ? o->prompt : "$ ";
        cui_color pc = locked ? CUI_C(ui, TEXT_MUTED)
                              : (ui->accent == CUI_ACCENT_NEUTRAL ? CUI_C(ui, TEXT_SECONDARY) : CUI_C(ui, ACCENT));
        int pt = cui__text_node(ui, prompt, -1, CUI_FONT_MONO, size, pc, false);
        ui->nodes[pt].flags |= CUI_NF_TABULAR;
        cui_input_opts io;
        memset(&io, 0, sizeof io);
        io.width = CUI_FILL;
        io.read_only = locked;
        io.caret_hidden = locked;      /* 只读展示：内容在，但不闪插入符 */
        if (locked && !st->input[0]) io.placeholder = "运行中…（Ctrl+C 中断）";
        if (locked) io.color = CUI_C(ui, TEXT_MUTED);
        ui->tf_override = true; ui->tf_font = CUI_FONT_MONO; ui->tf_size = size;
        int f = cui__text_field(ui, fid, st->input, sizeof st->input, &io, false, 1, NULL);
        if (f & CUI_CHANGED) st->browsing = false;
        if ((f & CUI_SUBMITTED) && !locked) {
            if (ok) { cui_terminal_write(t, "\x1b[2m", 4); cui_terminal_write(t, prompt, -1); cui_terminal_write(t, "\x1b[0m", 4); cui_terminal_write(t, st->input, -1); cui_terminal_write(t, "\n", 1); }
            if (st->input[0] && (st->hn == 0 || strcmp(st->hist[st->hn - 1], st->input))) {
                if (st->hn == 32) { memmove(st->hist[0], st->hist[1], sizeof st->hist[0] * 31); st->hn--; }
                size_t n = strlen(st->input), cap = sizeof st->hist[0] - 1;
                if (n > cap) { n = cap; while (n > 0 && ((unsigned char)st->input[n] & 0xC0) == 0x80) n--; }   /* whole characters */
                memcpy(st->hist[st->hn], st->input, n); st->hist[st->hn++][n] = 0;
            }
            res.command = cui__frame_strdup(ui, st->input, -1);
            st->input[0] = 0;
            st->browsing = false; st->follow = true;
            cui_edit_state *e = cui_state(ui, fid, sizeof(cui_edit_state));
            e->cursor = e->anchor = 0;
        }
        cui__close(ui);
    }
    cui__close(ui);
    ui->last_id = o->no_input ? vid : fid;
    return res;
}
