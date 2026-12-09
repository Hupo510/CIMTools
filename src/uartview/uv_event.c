/* ============================================================================
 *  uv_event.c —— 输出日志（事件流水）
 * ----------------------------------------------------------------------------
 *  uv_evt() 往这一路的内存环形控制台里记一行，供功能面板的「输出日志」
 *  页签查看；查找条件变化也由这里记。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 输出日志（事件流水）                                                       */
/* ------------------------------------------------------------------------ */

/* 事件的级别与类别。级别说"这事成了没有"，类别说"它属于哪一块"。
 * 级别交给组件（它按级别上色、按级别过滤，warn/error 还有一层淡底），
 * 类别写进正文开头——组件不认类别，硬塞进级别只会把过滤搞乱。 */

const char *const k_evt_cats[] = { "PORT", "CFG", "SEND", "FIND", "APP" };

/* 时间戳用"当天已过的秒数"：cui_log_view 的 timestamps 会把秒数按
 * HH:MM:SS.mmm 格式化（内部对 86400 取模），给它本地时间的秒数就正好。 */
double uv_evt_clock(void) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return (double)t.wHour * 3600.0 + (double)t.wMinute * 60.0 + (double)t.wSecond +
           (double)t.wMilliseconds / 1000.0;
}

/* 记一条事件。a 可能为 NULL（页面刚建、槽位还没分配），调用点不必到处判空。
 * 内存控制台的追加不分配、不失败，写不进去只可能是"槽位还没铺缓冲"，
 * 那时静默跳过——事件是排查用的旁路，不该反过来挡住串口本身的动作。 */
void uv_evt(uv_port *a, uv_evt_level level, uv_evt_cat cat, const char *fmt, ...) {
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
void uv_evt_text(const char *text, char *out, size_t cap) {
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
const char *uv_evt_enc_name(int enc) {
    return enc == UV_ENC_HEX ? "HEX" : enc == UV_ENC_ESC ? "ESC" : "ASCII";
}

const char *uv_evt_cr_name(int cr) {
    static const char *const names[] = { "CRLF", "LF", "CR", "无" };
    return (cr >= 0 && cr < UV_CR_COUNT) ? names[cr] : "CRLF";
}

/* 铺好这一路的输出日志缓冲。槽位第一次被用到时分配行记录与文本池，之后
 * 一直复用（uv_slot_alloc 只清空，不释放）——反复开关串口不该反复 malloc。
 * 分配失败就退化成"没有输出日志"：事件是排查用的旁路，不挡串口本身。 */
void uv_evt_init(uv_port *a) {
    if (!a) return;
    if (!a->evt_lines) a->evt_lines = (cui_log_line *)malloc(sizeof(cui_log_line) * UV_EVT_LINES);
    if (!a->evt_text) a->evt_text = (char *)malloc(UV_EVT_TEXT);
    if (!a->evt_lines || !a->evt_text) return;
    cui_log_init(&a->evt_log, a->evt_lines, UV_EVT_LINES, a->evt_text, UV_EVT_TEXT);
    a->evt_log.now = uv_evt_clock();
}

/* 释放（页面销毁时）。 */
void uv_evt_free(uv_port *a) {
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
void uv_evt_track_find(uv_port *a) {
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
