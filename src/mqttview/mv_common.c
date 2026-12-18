/* ============================================================================
 *  mv_common.c —— MQTT 页面小工具
 * ----------------------------------------------------------------------------
 *  地址解析（host[:port][/path] → host/port/path）、MQTT 主题通配符匹配、
 *  时间格式化、载荷预览（文本 / 非 UTF-8 转 HEX 片段）等无状态辅助。
 * ==========================================================================*/
#include "mqttview_internal.h"

void mv_str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

const char *mv_scheme_name(int scheme) {
    switch (scheme) {
        case MV_SCHEME_MQTT:  return "mqtt://";
        case MV_SCHEME_MQTTS: return "mqtts://";
        case MV_SCHEME_WS:    return "ws://";
        case MV_SCHEME_WSS:   return "wss://";
        default:              return "mqtt://";
    }
}

const char *mv_scheme_tls_note(int scheme) {
    return mv_scheme_is_tls(scheme) ? "TLS" : "明文";
}

bool mv_scheme_is_tls(int scheme) { return scheme == MV_SCHEME_MQTTS || scheme == MV_SCHEME_WSS; }
bool mv_scheme_is_ws(int scheme) { return scheme == MV_SCHEME_WS || scheme == MV_SCHEME_WSS; }

int mv_scheme_default_port(int scheme) {
    switch (scheme) {
        case MV_SCHEME_MQTTS: return 8883;
        case MV_SCHEME_WS:    return 8083;
        case MV_SCHEME_WSS:   return 8084;
        default:              return 1883;
    }
}

const char *mv_version_name(int ver) {
    switch (ver) {
        case 3: return "3.1";
        case 5: return "5.0";
        default: return "3.1.1";
    }
}

static bool mv_is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* 解析 host[:port][/path]；host 不保留 []，IPv6 地址可用 [::1]:1883。 */
bool mv_parse_address(const char *addr, int scheme, char *host, size_t host_cap,
                      int *port, char *path, size_t path_cap, char *err, size_t err_cap) {
    const char *p = addr;
    size_t hn = 0;
    int pn = 0, pv = 0;

    if (host && host_cap) host[0] = 0;
    if (path && path_cap) path[0] = 0;
    if (port) *port = mv_scheme_default_port(scheme);
    if (err && err_cap) err[0] = 0;
    if (!addr) {
        if (err) snprintf(err, err_cap, "服务器地址不能为空");
        return false;
    }
    while (mv_is_space(*p)) p++;
    /* 允许把完整 URL（带方案）粘进地址框 */
    const char *sep = strstr(p, "://");
    if (sep) {
        bool ok = sep > p;
        for (const char *q = p; q < sep && ok; q++) {
            char c = *q;
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) ok = false;
        }
        if (ok) {
            p = sep + 3;
            /* 地址框以当前方案为准，粘贴的 URL 只取 host/path 部分 */
        }
    }
    if (!*p) {
        if (err) snprintf(err, err_cap, "服务器地址不能为空");
        return false;
    }
    if (*p == '[') {
        p++;
        while (*p && *p != ']' && !mv_is_space(*p)) {
            if (hn + 1 < host_cap) host[hn++] = *p;
            p++;
        }
        if (*p != ']') {
            if (err) snprintf(err, err_cap, "IPv6 地址缺少 ]");
            return false;
        }
        p++;
        if (*p == ':') p++;
        else if (*p && *p != '/' && !mv_is_space(*p)) {
            if (err) snprintf(err, err_cap, "地址格式不正确");
            return false;
        }
    } else {
        while (*p && *p != ':' && *p != '/' && !mv_is_space(*p)) {
            if (hn + 1 < host_cap) host[hn++] = *p;
            p++;
        }
        if (*p == ':') p++;
    }
    if (host && host_cap) host[hn] = 0;
    if (hn == 0) {
        if (err) snprintf(err, err_cap, "服务器地址缺少主机名");
        return false;
    }
    /* 端口解析：host 后面跟了 ':' 时 p 已越过冒号，此时 p[-1] == ':' */
    if (p > addr && p[-1] == ':') {
        if (*p < '0' || *p > '9') {
            if (err) snprintf(err, err_cap, "端口必须为 1..65535 的数字");
            return false;
        }
        while (*p >= '0' && *p <= '9') {
            if (pv < 100000) pv = pv * 10 + (*p - '0');
            p++;
        }
        if (pv <= 0 || pv > 65535) {
            if (err) snprintf(err, err_cap, "端口必须在 1..65535 之间");
            return false;
        }
        pn = pv;
        if (port) *port = pn;
    }
    while (*p && *p != '/' && !mv_is_space(*p)) {
        if (err) snprintf(err, err_cap, "地址格式不正确（host[:port][/path]）");
        return false;
    }
    if (*p == '/') {
        size_t i = 0;
        while (*p && !mv_is_space(*p)) {
            if (i + 1 < path_cap) path[i++] = *p;
            p++;
        }
        if (path && path_cap) path[i] = 0;
    }
    if (mv_scheme_is_ws(scheme) && path && path_cap && !path[0]) {
        snprintf(path, path_cap, "/mqtt");
    }
    if ((scheme == MV_SCHEME_MQTT || scheme == MV_SCHEME_MQTTS) && path && path_cap && path[0]) {
        /* mqtt/mqtts 不使用路径；忽略并给个明确错误更不容易误连 */
        if (err) snprintf(err, err_cap, "%s 不支持路径（仅 ws:// / wss:// 使用路径）", mv_scheme_name(scheme));
        return false;
    }
    return true;
}

bool mv_valid_topic(const char *topic) {
    if (!topic || !topic[0]) return false;
    if (strlen(topic) > 65535) return false;
    return true;
}

bool mv_topic_match(const char *filter, const char *topic) {
    if (!filter || !topic) return false;
    const char *f = filter, *t = topic;
    while (*f) {
        if (*f == '#') {
            /* # 必须是最后一级 */
            if (f[1] != 0) return false;
            return true;
        }
        if (*f == '+') {
            /* 单级通配：不能跨 '/'；遇到结束或 '/' 后继续 */
            while (*t && *t != '/') t++;
            f++;
            if (*f == '/') {
                if (*t != '/') return false;
                f++;
                t++;
            } else if (*f == 0) {
                return *t == 0;
            } else {
                return false;
            }
            continue;
        }
        if (*f != *t) return false;
        f++;
        t++;
        if (*f == 0 && *t == 0) return true;
    }
    return *t == 0;
}

void mv_fmt_time_now(char *out, size_t cap) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(out, cap, "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
}

void mv_fmt_topic_line(char *out, size_t cap, const char *topic, size_t max_bytes) {
    if (!out || cap == 0) return;
    if (!topic) topic = "";
    size_t n = strlen(topic);
    if (max_bytes == 0 || max_bytes > 240) max_bytes = 240;
    if (n <= max_bytes) {
        snprintf(out, cap, "Topic: %s", topic);
        return;
    }
    size_t cut = max_bytes;
    /* 不把 UTF-8 多字节字符截半 */
    while (cut > 0 && ((unsigned char)topic[cut] & 0xC0) == 0x80) cut--;
    char tmp[260];
    if (cut >= sizeof tmp) cut = sizeof tmp - 1;
    memcpy(tmp, topic, cut);
    tmp[cut] = 0;
    snprintf(out, cap, "Topic: %s…", tmp);
}

const char *mv_state_text(int state) {
    switch (state) {
        case MV_ST_CONNECTING: return "连接中…";
        case MV_ST_CONNECTED: return "已连接";
        case MV_ST_DISCONNECTING: return "正在断开…";
        case MV_ST_RECONNECTING: return "等待重连…";
        default: return "未连接";
    }
}

cui_tone mv_state_tone(int state) {
    switch (state) {
        case MV_ST_CONNECTED: return CUI_TONE_SUCCESS;
        case MV_ST_CONNECTING: return CUI_TONE_INFO;
        case MV_ST_RECONNECTING: return CUI_TONE_WARNING;
        case MV_ST_DISCONNECTING: return CUI_TONE_WARNING;
        default: return CUI_TONE_NEUTRAL;
    }
}

void mv_fmt_duration(int ms, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (ms < 1000) snprintf(out, cap, "%d ms", ms < 0 ? 0 : ms);
    else if (ms < 60000) snprintf(out, cap, "%.2f s", (double)ms / 1000.0);
    else {
        int m = ms / 60000, s = (ms / 1000) % 60;
        snprintf(out, cap, "%d 分 %d 秒", m, s);
    }
}

/* 校验 UTF-8（容错：控制字符视为非文本） */
static bool mv_utf8_ok(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') return false;
        if (c < 0x80) { i++; continue; }
        int need;
        if ((c & 0xE0) == 0xC0) { if (c < 0xC2) return false; need = 1; }
        else if ((c & 0xF0) == 0xE0) { need = 2; }
        else if ((c & 0xF8) == 0xF0) { if (c > 0xF4) return false; need = 3; }
        else return false;
        if (i + (size_t)need >= n) return false;
        for (int k = 1; k <= need; k++) {
            if ((s[i + (size_t)k] & 0xC0) != 0x80) return false;
        }
        i += (size_t)need + 1;
    }
    return true;
}

void mv_msg_build_preview(mv_msg *m) {
    if (!m) return;
    const unsigned char *d = (const unsigned char *)(m->data ? m->data : "");
    size_t n = m->len;
    char *out = m->preview;
    size_t cap = sizeof m->preview;
    if (n == 0) {
        snprintf(out, cap, "（空消息）");
        return;
    }
    bool text = mv_utf8_ok(d, n);
    if (!text) {
        size_t o = 0, shown = 0;
        o += (size_t)snprintf(out + o, cap - o, "HEX: ");
        for (size_t i = 0; i < n && shown < 24 && o + 4 < cap; i++, shown++)
            o += (size_t)snprintf(out + o, cap - o, "%02X ", d[i]);
        if (n > shown) snprintf(out + o, cap - o, "…（共 %zu 字节）", n);
        return;
    }
    size_t o = 0, i = 0;
    size_t max_take = cap > 48 ? cap - 48 : cap / 2;
    while (i < n && o + 8 < cap && o < max_take) {
        unsigned char c = d[i];
        if (c == '\r') { i++; continue; }
        if (c == '\n') {
            if (o + 3 < cap) { out[o++] = ' '; out[o++] = '\xE2'; out[o++] = '\x86'; out[o++] = '\xB5'; out[o++] = ' '; }
            i++;
            continue;
        }
        if (c == '\t') { out[o++] = ' '; i++; continue; }
        out[o++] = (char)c;
        i++;
    }
    if (i < n) {
        /* 截断时回退到 UTF-8 字符边界 */
        while (o > 0 && ((unsigned char)out[o - 1] & 0xC0) == 0x80) o--;
        if (o > 0 && ((unsigned char)out[o - 1] & 0x80)) o--;
        o += (size_t)snprintf(out + o, cap - o, "…（共 %zu 字节）", n);
        out[o < cap ? o : cap - 1] = 0;
    } else {
        out[o] = 0;
    }
}
