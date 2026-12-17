/* ============================================================================
 *  hv_response.c —— 请求页下段：响应查看区
 * ----------------------------------------------------------------------------
 *  上沿左侧是 Body / Headers / Content 页签（WebSocket 握手成功后追加
 *  Frame 页签），右侧固定显示状态、耗时与大小（WebSocket 显示 Connected /
 *  Messages / Duration；加载中显示 spinner，未发送显示「尚未发送」）。
 *
 *  Body 页按响应内容自动选查看器（可在右上角下拉里手动覆盖）：
 *      图片  → PNG/JPEG，cui_image（经 stb_image 解码成 RGBA 纹理）
 *      JSON  → cui_json_view（可折叠树；有效 JSON 才走这里；过大退回代码视图）
 *      Markdown → cui_markdown（标题/列表/表格/代码围栏）
 *      代码  → cui_code_editor（只读，带语法高亮）
 *      二进制 → cui_hex_view（偏移 / 十六进制 / ASCII）
 *      文本  → cui_code_editor（只读、无高亮）
 *  Headers 页把响应头解析成只会读的 cui_kv_editor，状态行单独一行显示。
 * ==========================================================================*/

#include "httpview_internal.h"

#include <jansson.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* CUI 内置 stb_image 解码入口（cui/src/cui_image.c）：RGBA8，需用 cui__png_free 释放。 */
extern unsigned char *cui__png_decode(const unsigned char *data, int len, int *w, int *h);
extern void cui__png_free(unsigned char *px);

/* ------------------------------------------------------------------------ */
/* 响应生命周期                                                              */
/* ------------------------------------------------------------------------ */

void hv_resp_clear(http_page *p, hv_request *req) {
    if (!req) return;
    if (req->img_tex && p && p->ui) {
        cui_image_destroy(p->ui, req->img_tex);
    }
    req->img_tex = 0;
    req->img_w = req->img_h = 0;
    req->img_tried = false;
    req->img_ok = false;
    free(req->resp_body);
    free(req->resp_heads);
    req->resp_body = NULL;
    req->resp_heads = NULL;
    req->resp_body_len = 0;
    req->resp_heads_len = 0;
    req->has_response = false;
    req->resp_status = 0;
    req->resp_seconds = 0;
    req->resp_bytes = 0;
    req->resp_err[0] = 0;
    req->resp_ctype[0] = 0;
    req->resp_status_line[0] = 0;
    req->resp_hdr_count = 0;
    memset(&req->hex_sel, 0, sizeof req->hex_sel);
    req->view_gen = 0;                      /* 强制重算自动格式 */
    req->auto_mode = HV_VIEW_TEXT;
    req->auto_lang = "text";
    req->auto_label[0] = 0;
    req->resp_gen++;
}

/* 把原始响应头解析成状态行 + key/value 列表，并提取 Content-Type。 */
void hv_resp_parse_headers(hv_request *req) {
    if (!req) return;
    req->resp_hdr_count = 0;
    req->resp_status_line[0] = 0;
    req->resp_ctype[0] = 0;
    if (!req->resp_heads || req->resp_heads_len == 0) return;
    const char *p = req->resp_heads;
    const char *end = req->resp_heads + req->resp_heads_len;
    while (p < end) {
        const char *le = p;
        while (le < end && *le != '\n') le++;
        size_t ln = (size_t)(le - p);
        if (ln > 0 && p[ln - 1] == '\r') ln--;
        if (ln == 0) {
            /* 空行：头部结束（httpx 只保留最后一段响应，一般不会有多段） */
            break;
        }
        if (ln >= 5 && hv_str_istarts(p, "HTTP/")) {
            size_t n = ln < sizeof req->resp_status_line - 1 ? ln : sizeof req->resp_status_line - 1;
            memcpy(req->resp_status_line, p, n);
            req->resp_status_line[n] = 0;
        } else if (p[0] == ' ' || p[0] == '\t') {
            /* 折行续接：接到上一条的值后面 */
            if (req->resp_hdr_count > 0) {
                cui_kv_pair *prev = &req->resp_hdr[req->resp_hdr_count - 1];
                while (ln > 0 && (*p == ' ' || *p == '\t')) { p++; ln--; }
                size_t cur = strlen(prev->value);
                if (cur + 1 < sizeof prev->value && ln > 0) {
                    size_t add = ln;
                    if (cur + add >= sizeof prev->value) add = sizeof prev->value - cur - 1;
                    prev->value[cur] = ' ';
                    memcpy(prev->value + cur + 1, p, add);
                    prev->value[cur + 1 + add] = 0;
                }
            }
        } else {
            const char *colon = NULL;
            for (size_t i = 0; i < ln; i++) if (p[i] == ':') { colon = p + i; break; }
            if (colon && req->resp_hdr_count < HV_RESP_HDR_CAP) {
                size_t kn = (size_t)(colon - p);
                const char *v = colon + 1;
                const char *ve = p + ln;
                while (v < ve && (*v == ' ' || *v == '\t')) v++;
                while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
                cui_kv_pair *kv = &req->resp_hdr[req->resp_hdr_count++];
                memset(kv, 0, sizeof *kv);
                size_t kc = kn < sizeof kv->key - 1 ? kn : sizeof kv->key - 1;
                memcpy(kv->key, p, kc);
                kv->key[kc] = 0;
                size_t vc = (size_t)(ve - v);
                if (vc > sizeof kv->value - 1) vc = sizeof kv->value - 1;
                memcpy(kv->value, v, vc);
                kv->value[vc] = 0;
                kv->enabled = true;
                if (hv_str_ieq(kv->key, "Content-Type"))
                    hv_str_copy(req->resp_ctype, sizeof req->resp_ctype, kv->value);
            }
        }
        p = le < end ? le + 1 : end;
    }
}

void hv_resp_apply(http_page *p, hv_request *req, const httpx_result *res) {
    if (!req || !res) return;
    hv_resp_clear(p, req);
    req->has_response = true;
    ULONGLONG now = GetTickCount64();
    req->resp_seconds = now > req->started_ms ? (double)(now - req->started_ms) / 1000.0 : 0.0;
    if (res->status == HTTPX_OK) {
        req->resp_status = (int)res->http_status;
        req->resp_bytes = res->body_len;
        if (res->body && res->body_len) {
            req->resp_body = (char *)malloc(res->body_len + 1);
            if (req->resp_body) {
                memcpy(req->resp_body, res->body, res->body_len);
                req->resp_body[res->body_len] = 0;
                req->resp_body_len = res->body_len;
            }
        }
        if (res->heads && res->heads_len) {
            req->resp_heads = (char *)malloc(res->heads_len + 1);
            if (req->resp_heads) {
                memcpy(req->resp_heads, res->heads, res->heads_len);
                req->resp_heads[res->heads_len] = 0;
                req->resp_heads_len = res->heads_len;
            }
        }
        req->resp_err[0] = 0;
        hv_resp_parse_headers(req);
    } else {
        req->resp_status = 0;
        req->resp_bytes = 0;
        const char *msg = res->err[0] ? res->err : "请求失败";
        if (res->status == HTTPX_ERR_ABORTED) msg = "请求已取消";
        hv_str_copy(req->resp_err, sizeof req->resp_err, msg);
    }
}

/* ------------------------------------------------------------------------ */
/* 自动格式检测                                                              */
/* ------------------------------------------------------------------------ */

static bool hv_ct_has(const hv_request *req, const char *token) {
    return hv_str_icontains(req->resp_ctype, token);
}

static bool hv_json_valid(const char *body, size_t len) {
    if (!body || len == 0) return false;
    json_error_t je;
    json_t *root = json_loadb(body, len, JSON_DECODE_ANY, &je);
    if (!root) return false;
    json_decref(root);
    return true;
}

static bool hv_looks_json(const char *body, size_t len) {
    size_t i = 0;
    while (i < len && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) i++;
    if (i >= len) return false;
    return body[i] == '{' || body[i] == '[';
}

static bool hv_looks_binary(const hv_request *req, const char *body, size_t len) {
    if (!body || len == 0) return false;
    size_t lim = len < 4096 ? len : 4096;
    if (memchr(body, 0, lim)) return true;
    size_t ctrl = 0;
    for (size_t i = 0; i < lim; i++) {
        unsigned char c = (unsigned char)body[i];
        if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n' && c != '\f') || c == 0x7F) ctrl++;
    }
    if (ctrl * 100 > lim * 8) return true;
    if (hv_ct_has(req, "octet-stream") || hv_ct_has(req, "application/pdf") ||
        hv_ct_has(req, "application/zip") || hv_ct_has(req, "gzip") ||
        hv_ct_has(req, "x-tar") || hv_ct_has(req, "application/x-msdownload") ||
        hv_ct_has(req, "image/")) return true;
    return false;
}

/* 从 URL 取路径的最后一段扩展名（小写，不含点）。 */
static void hv_url_ext(const char *url, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!url || !out || cap < 2) return;
    const char *q = strchr(url, '#');
    if (!q) q = url + strlen(url);
    const char *q2 = strchr(url, '?');
    if (q2 && q2 < q) q = q2;
    const char *slash = NULL;
    for (const char *p = url; p < q; p++) if (*p == '/') slash = p;
    const char *dot = NULL;
    const char *start = slash ? slash + 1 : url;
    for (const char *p = start; p < q; p++) if (*p == '.') dot = p;
    if (!dot || dot + 1 >= q) return;
    size_t n = (size_t)(q - dot - 1);
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)dot[1 + i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        out[i] = (char)c;
    }
    out[n] = 0;
}

static bool hv_ext_is(const char *ext, const char *const *list) {
    for (; *list; list++) if (!strcmp(ext, *list)) return true;
    return false;
}

/* 依据 Content-Type 与 URL 扩展名识别代码语言；返回 true 时带出 lang/label。 */
static bool hv_code_kind(const hv_request *req, const char **lang, const char **label) {
    char ext[16];
    hv_url_ext(req->spec.url, ext, sizeof ext);
    const hv_request *r = req;
    if (hv_ct_has(r, "javascript") || hv_ct_has(r, "ecmascript")) { *lang = "js"; *label = "JavaScript"; return true; }
    if (hv_ct_has(r, "typescript")) { *lang = "ts"; *label = "TypeScript"; return true; }
    if (hv_ct_has(r, "python")) { *lang = "python"; *label = "Python"; return true; }
    if (hv_ct_has(r, "rust")) { *lang = "rust"; *label = "Rust"; return true; }
    if (hv_ct_has(r, "sql")) { *lang = "sql"; *label = "SQL"; return true; }
    if (hv_ct_has(r, "shell") || hv_ct_has(r, "x-sh") || hv_ct_has(r, "bash")) { *lang = "shell"; *label = "Shell"; return true; }
    if (hv_ct_has(r, "lua")) { *lang = "lua"; *label = "Lua"; return true; }
    if (hv_ct_has(r, "c++") || hv_ct_has(r, "cpp")) { *lang = "cpp"; *label = "C++"; return true; }
    if (hv_ct_has(r, "x-c") && !hv_ct_has(r, "x-c++")) { *lang = "c"; *label = "C"; return true; }
    if (hv_ct_has(r, "html")) { *lang = "text"; *label = "HTML"; return true; }
    if (hv_ct_has(r, "svg")) { *lang = "text"; *label = "SVG"; return true; }
    if (hv_ct_has(r, "xml")) { *lang = "text"; *label = "XML"; return true; }
    if (hv_ct_has(r, "css")) { *lang = "text"; *label = "CSS"; return true; }
    if (hv_ct_has(r, "csv")) { *lang = "text"; *label = "CSV"; return true; }
    if (hv_ct_has(r, "yaml")) { *lang = "text"; *label = "YAML"; return true; }
    if (hv_ct_has(r, "graphql")) { *lang = "text"; *label = "GraphQL"; return true; }
    if (hv_ct_has(r, "x-www-form-urlencoded")) { *lang = "text"; *label = "Form"; return true; }

    /* 只有 Content-Type 不具体时（缺失 / text/plain / octet-stream）才看扩展名 */
    bool generic = !r->resp_ctype[0] || hv_ct_has(r, "text/plain") || hv_ct_has(r, "octet-stream");
    if (generic && ext[0]) {
        static const char *const js_ext[] = { "js", "mjs", "cjs", NULL };
        static const char *const ts_ext[] = { "ts", "tsx", NULL };
        static const char *const py_ext[] = { "py", NULL };
        static const char *const rs_ext[] = { "rs", NULL };
        static const char *const go_ext[] = { "go", NULL };
        static const char *const sql_ext[] = { "sql", NULL };
        static const char *const sh_ext[] = { "sh", "bash", "zsh", NULL };
        static const char *const lua_ext[] = { "lua", NULL };
        static const char *const c_ext[] = { "c", "h", NULL };
        static const char *const cpp_ext[] = { "cpp", "cc", "cxx", "hpp", "hh", NULL };
        static const char *const html_ext[] = { "html", "htm", NULL };
        static const char *const xml_ext[] = { "xml", "xsl", "xsd", NULL };
        static const char *const css_ext[] = { "css", NULL };
        static const char *const json_ext[] = { "json", NULL };
        static const char *const csv_ext[] = { "csv", NULL };
        static const char *const yaml_ext[] = { "yaml", "yml", NULL };
        static const char *const toml_ext[] = { "toml", NULL };
        static const char *const svg_ext[] = { "svg", NULL };
        if (hv_ext_is(ext, js_ext)) { *lang = "js"; *label = "JavaScript"; return true; }
        if (hv_ext_is(ext, ts_ext)) { *lang = "ts"; *label = "TypeScript"; return true; }
        if (hv_ext_is(ext, py_ext)) { *lang = "python"; *label = "Python"; return true; }
        if (hv_ext_is(ext, rs_ext)) { *lang = "rust"; *label = "Rust"; return true; }
        if (hv_ext_is(ext, go_ext)) { *lang = "go"; *label = "Go"; return true; }
        if (hv_ext_is(ext, sql_ext)) { *lang = "sql"; *label = "SQL"; return true; }
        if (hv_ext_is(ext, sh_ext)) { *lang = "shell"; *label = "Shell"; return true; }
        if (hv_ext_is(ext, lua_ext)) { *lang = "lua"; *label = "Lua"; return true; }
        if (hv_ext_is(ext, cpp_ext)) { *lang = "cpp"; *label = "C++"; return true; }
        if (hv_ext_is(ext, c_ext)) { *lang = "c"; *label = "C"; return true; }
        if (hv_ext_is(ext, html_ext)) { *lang = "text"; *label = "HTML"; return true; }
        if (hv_ext_is(ext, xml_ext)) { *lang = "text"; *label = "XML"; return true; }
        if (hv_ext_is(ext, css_ext)) { *lang = "text"; *label = "CSS"; return true; }
        if (hv_ext_is(ext, json_ext)) { *lang = "json"; *label = "JSON"; return true; }
        if (hv_ext_is(ext, csv_ext)) { *lang = "text"; *label = "CSV"; return true; }
        if (hv_ext_is(ext, yaml_ext)) { *lang = "text"; *label = "YAML"; return true; }
        if (hv_ext_is(ext, toml_ext)) { *lang = "text"; *label = "TOML"; return true; }
        if (hv_ext_is(ext, svg_ext)) { *lang = "text"; *label = "SVG"; return true; }
    }

    /* 再按内容开头嗅探 XML / HTML */
    const char *b = req->resp_body;
    size_t n = req->resp_body_len;
    size_t i = 0;
    while (i < n && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n')) i++;
    if (i < n && b[i] == '<') {
        if (n - i >= 5 && hv_str_istarts(b + i, "<?xml")) { *lang = "text"; *label = "XML"; return true; }
        if (n - i >= 4 && hv_str_istarts(b + i, "<!--") && hv_str_icontains(b + i, "<html")) { *lang = "text"; *label = "HTML"; return true; }
        if (n - i >= 9 && hv_str_istarts(b + i, "<!DOCTYPE")) { *lang = "text"; *label = "HTML"; return true; }
        if (n - i >= 5 && hv_str_istarts(b + i, "<html")) { *lang = "text"; *label = "HTML"; return true; }
        if (n - i >= 4 && hv_str_istarts(b + i, "<svg")) { *lang = "text"; *label = "SVG"; return true; }
    }
    return false;
}

static bool hv_is_md_ext(const char *ext) {
    return !strcmp(ext, "md") || !strcmp(ext, "markdown");
}

static int hv_markdown_score(const char *s, size_t n) {
    int score = 0;
    bool line_start = true;
    size_t lim = n < 4096 ? n : 4096;
    for (size_t i = 0; i < lim && score < 8; i++) {
        char c = s[i];
        if (line_start) {
            if (c == '#') {
                size_t k = i;
                while (k < lim && s[k] == '#') k++;
                if (k - i <= 6 && k < lim && (s[k] == ' ' || s[k] == '\t')) score += 2;
            } else if (c == '`' && i + 2 < lim && s[i + 1] == '`' && s[i + 2] == '`') {
                score += 3;
            } else if (c == '-' && i + 3 < lim && s[i + 1] == ' ' && s[i + 2] == '[' &&
                       (s[i + 3] == ' ' || s[i + 3] == 'x' || s[i + 3] == 'X')) {
                score += 2;
            } else if ((c == '-' || c == '*' || c == '+') && i + 1 < lim && s[i + 1] == ' ') {
                score += 1;
            } else if (c == '|' && i + 1 < lim && s[i + 1] != ' ' && s[i + 1] != '\n') {
                score += 1;
            }
        }
        if (c == '*' && i + 1 < lim && s[i + 1] == '*') score += 1;
        line_start = (c == '\n');
    }
    return score;
}

static void hv_detect_cache(hv_request *req) {
    if (req->view_gen == req->resp_gen && req->auto_label[0]) return;
    const char *body = req->resp_body ? req->resp_body : "";
    size_t n = req->resp_body_len;
    char ext[16];
    hv_url_ext(req->spec.url, ext, sizeof ext);

    int mode = HV_VIEW_TEXT;
    const char *lang = "text";
    const char *label = "纯文本";

    unsigned char b0 = n > 0 ? (unsigned char)body[0] : 0;
    bool png = n >= 8 && b0 == 0x89 && (unsigned char)body[1] == 'P' && (unsigned char)body[2] == 'N' &&
               (unsigned char)body[3] == 'G';
    bool jpg = n >= 3 && b0 == 0xFF && (unsigned char)body[1] == 0xD8 && (unsigned char)body[2] == 0xFF;

    if (n == 0) {
        mode = HV_VIEW_TEXT; lang = "text"; label = "空响应";
    } else if (png || jpg || hv_ct_has(req, "image/png") || hv_ct_has(req, "image/jpeg") ||
               hv_ct_has(req, "image/jpg")) {
        mode = HV_VIEW_IMAGE;
        lang = "text";
        label = (png || hv_ct_has(req, "image/png")) ? "图片 · PNG" :
                (jpg || hv_ct_has(req, "image/jpeg") || hv_ct_has(req, "image/jpg")) ? "图片 · JPEG" : "图片";
    } else {
        bool ct_json = hv_ct_has(req, "json");
        bool looks_json = hv_looks_json(body, n);
        if ((ct_json || looks_json) && hv_json_valid(body, n)) {
            if (n <= HV_JSON_VIEW_MAX) { mode = HV_VIEW_JSON; label = "JSON"; }
            else { mode = HV_VIEW_CODE; lang = "json"; label = "JSON（大响应，按代码显示）"; }
        } else if (ct_json) {
            mode = HV_VIEW_CODE; lang = "json"; label = "JSON（原始）";
        } else if (hv_looks_binary(req, body, n)) {
            mode = HV_VIEW_HEX; label = "二进制 · HEX";
        } else {
            bool ct_md = hv_ct_has(req, "markdown");
            bool ext_md = hv_is_md_ext(ext);
            bool generic_ct = !req->resp_ctype[0] || hv_ct_has(req, "text/plain");
            if (ct_md || ext_md || (generic_ct && hv_markdown_score(body, n) >= 3)) {
                if (n <= HV_MD_VIEW_MAX && !hv_looks_binary(req, body, n)) {
                    mode = HV_VIEW_MARKDOWN; label = "Markdown";
                } else {
                    mode = HV_VIEW_CODE; lang = "text"; label = "Markdown（原始）";
                }
            } else if (hv_code_kind(req, &lang, &label)) {
                mode = HV_VIEW_CODE;
            } else {
                mode = HV_VIEW_TEXT; lang = "text"; label = "纯文本";
            }
        }
    }

    req->view_gen = req->resp_gen;
    req->auto_mode = mode;
    req->auto_lang = lang;
    hv_str_copy(req->auto_label, sizeof req->auto_label, label);
}

typedef struct hv_view_info {
    int auto_mode;
    int mode;
    const char *lang;
    const char *label;
} hv_view_info;

static void hv_view_info_get(hv_request *req, hv_view_info *vi) {
    hv_detect_cache(req);
    memset(vi, 0, sizeof *vi);
    vi->auto_mode = req->auto_mode;
    vi->mode = req->auto_mode;
    vi->lang = req->auto_lang ? req->auto_lang : "text";
    vi->label = req->auto_label;
    int bv = req->body_view;
    if (bv >= HV_VIEW_JSON && bv < HV_VIEW_COUNT) {
        vi->mode = bv;
        switch (bv) {
        case HV_VIEW_JSON: vi->lang = "json"; vi->label = "JSON"; break;
        case HV_VIEW_MARKDOWN: vi->lang = "text"; vi->label = "Markdown"; break;
        case HV_VIEW_CODE:
            if (req->auto_mode != HV_VIEW_CODE) { vi->lang = "text"; vi->label = "代码"; }
            break;
        case HV_VIEW_HEX: vi->label = "HEX"; break;
        case HV_VIEW_IMAGE: vi->label = "图片"; break;
        case HV_VIEW_TEXT: vi->lang = "text"; vi->label = "纯文本"; break;
        default: break;
        }
    }
}

static cui_tone hv_label_tone(int mode) {
    switch (mode) {
    case HV_VIEW_JSON: return CUI_TONE_INFO;
    case HV_VIEW_MARKDOWN: return CUI_TONE_VIOLET;
    case HV_VIEW_CODE: return CUI_TONE_SUCCESS;
    case HV_VIEW_HEX: return CUI_TONE_WARNING;
    case HV_VIEW_IMAGE: return CUI_TONE_TEAL;
    case HV_VIEW_TEXT: return CUI_TONE_NEUTRAL;
    default: return CUI_TONE_NEUTRAL;
    }
}

/* ------------------------------------------------------------------------ */
/* 图片解码                                                                  */
/* ------------------------------------------------------------------------ */

static void hv_image_prepare(http_page *p, hv_request *req) {
    if (req->img_tried) return;
    req->img_tried = true;
    req->img_ok = false;
    if (!p || !p->ui || !req->resp_body || req->resp_body_len == 0) return;
    if (req->resp_body_len > (size_t)INT32_MAX) return;
    int w = 0, h = 0;
    unsigned char *px = cui__png_decode((const unsigned char *)req->resp_body,
                                        (int)req->resp_body_len, &w, &h);
    if (!px || w <= 0 || h <= 0) {
        if (px) cui__png_free(px);
        return;
    }
    req->img_tex = cui_image_create(p->ui, w, h, px);
    cui__png_free(px);
    if (req->img_tex) {
        req->img_w = w;
        req->img_h = h;
        req->img_ok = true;
    }
}

/* ------------------------------------------------------------------------ */
/* Body 页                                                                   */
/* ------------------------------------------------------------------------ */

static void hv_draw_body_view(cui_ctx *ui, http_page *p, hv_request *req,
                              const hv_view_info *vi, float fallback_h) {
    /* 视图容器的 id 带响应代号：换一次响应就重置滚动/选区/折叠状态 */
    char viewid[96];
    snprintf(viewid, sizeof viewid, "http.r%llu.g%u.view", (unsigned long long)req->id, req->resp_gen);
    cui_rect prev = cui_get_rect(ui, cui_make_id(ui, viewid));
    float box_w = prev.w > 64.0f ? prev.w : 560.0f;
    float view_h = prev.h > 32.0f ? prev.h : fallback_h;
    if (view_h < 80.0f) view_h = 80.0f;

    cui_box(ui, .id = viewid, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
        if (vi->mode == HV_VIEW_JSON) {
            char jid[96];
            snprintf(jid, sizeof jid, "http.r%llu.g%u.json", (unsigned long long)req->id, req->resp_gen);
            if (req->resp_body && req->resp_body_len)
                cui_json_view(ui, jid, req->resp_body, .expand_depth = 3, .max_height = view_h);
        } else if (vi->mode == HV_VIEW_MARKDOWN) {
            char sid[96], mid[96];
            snprintf(sid, sizeof sid, "http.r%llu.g%u.mdscroll", (unsigned long long)req->id, req->resp_gen);
            snprintf(mid, sizeof mid, "http.r%llu.g%u.md", (unsigned long long)req->id, req->resp_gen);
            cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .fade_edges = true) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_y = 2) {
                    cui_markdown(ui, mid, req->resp_body ? req->resp_body : "",
                                 .length = (int)req->resp_body_len, .size = 14);
                }
            }
        } else if (vi->mode == HV_VIEW_HEX) {
            char hid[96];
            snprintf(hid, sizeof hid, "http.r%llu.g%u.hex", (unsigned long long)req->id, req->resp_gen);
            cui_hex_view(ui, hid, (const uint8_t *)(req->resp_body ? req->resp_body : ""),
                         req->resp_body_len, &req->hex_sel,
                         .width = CUI_FILL, .height = -1, .size = 12);
        } else if (vi->mode == HV_VIEW_IMAGE) {
            hv_image_prepare(p, req);
            if (req->img_ok && req->img_tex) {
                char cap[128], bytes[32], scrollid[96];
                hv_fmt_bytes(req->resp_body_len, bytes, sizeof bytes);
                snprintf(cap, sizeof cap, "%d × %d 像素 · %s", req->img_w, req->img_h, bytes);
                float avail_w = box_w - 8.0f;
                float avail_h = view_h - 34.0f;
                if (avail_w < 32.0f) avail_w = 32.0f;
                if (avail_h < 32.0f) avail_h = 32.0f;
                float s = 1.0f;
                if (req->img_w > 0 && req->img_h > 0) {
                    float sw = avail_w / (float)req->img_w;
                    float sh = avail_h / (float)req->img_h;
                    if (sw < s) s = sw;
                    if (sh < s) s = sh;
                }
                if (s < 0.01f) s = 0.01f;
                float dw = (float)req->img_w * s, dh = (float)req->img_h * s;
                snprintf(scrollid, sizeof scrollid, "http.r%llu.g%u.imgscroll",
                         (unsigned long long)req->id, req->resp_gen);
                cui_scroll(ui, .id = scrollid, .width = CUI_FILL, .height = CUI_FILL) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .align = CUI_ALIGN_CENTER,
                               .gap = 8, .pad_y = 4) {
                        cui_text(ui, cap, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_image(ui, req->img_tex, .width = CUI_PX(dw), .height = CUI_PX(dh),
                                  .radius = 4);
                    }
                }
            } else {
                cui_alert(ui, "无法预览图片",
                          .description = "仅支持 PNG / JPEG 解码；可在右上角把视图切换为 HEX 查看原始字节。",
                          .tone = CUI_TONE_WARNING, .icon = CUI_ICON_CIRCLE_ALERT);
            }
        } else {
            /* CODE / TEXT：只读代码编辑器（缓冲区是响应体副本，NUL 结尾） */
            char eid[96];
            snprintf(eid, sizeof eid, "http.r%llu.g%u.ed%s",
                     (unsigned long long)req->id, req->resp_gen,
                     vi->mode == HV_VIEW_TEXT ? "t" : "c");
            if (req->resp_body)
                cui_code_editor(ui, eid, req->resp_body, req->resp_body_len + 1,
                                .lang = vi->lang ? vi->lang : "text",
                                .height = -1, .size = 12, .read_only = true,
                                .no_line_numbers = (vi->mode == HV_VIEW_TEXT));
        }
    }
}

static void hv_draw_resp_body(cui_ctx *ui, http_page *p, hv_request *req, float mid_h) {
    if (req->loading) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_CENTER, .gap = 10) {
            cui_spinner(ui, 24);
            cui_text(ui, "正在等待服务器响应…", .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
        }
        return;
    }
    if (!req->has_response) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_CENTER, .gap = 8) {
            cui_text(ui, "还没有响应", .font = CUI_FONT_MEDIUM, .size = 14,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "填写 URL 后点击 Send（或在 URL 输入框按 Enter）发送请求。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        return;
    }

    hv_view_info vi;
    hv_view_info_get(req, &vi);

    cui_vec2 vp = cui_viewport_size(ui);
    float fallback = vp.y - mid_h - 190.0f;
    if (fallback < 120.0f) fallback = 120.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        if (req->resp_err[0]) {
            cui_alert(ui, "请求失败", .description = req->resp_err,
                      .tone = CUI_TONE_DANGER, .icon = CUI_ICON_CIRCLE_ALERT);
            fallback -= 46.0f;
            if (fallback < 80.0f) fallback = 80.0f;
        }
        if (req->resp_body_len == 0) {
            if (!req->resp_err[0])
                cui_text(ui, "响应体为空（0 字节）", .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY);
        } else {
            /* 工具栏：自动格式标签 + Content-Type + 手动视图选择 */
            char selid[96];
            snprintf(selid, sizeof selid, "http.r%llu.viewsel", (unsigned long long)req->id);
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_badge(ui, vi.label && vi.label[0] ? vi.label : "响应",
                              .tone = hv_label_tone(vi.mode), .size = CUI_SIZE_SM, .dot = true);
                    if (req->resp_ctype[0])
                        cui_text(ui, req->resp_ctype, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true, .width = CUI_GROW(1));
                }
                cui_text(ui, "视图", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                static const char *const views[HV_VIEW_COUNT] = {
                    "自动", "JSON", "Markdown", "代码", "HEX", "图片", "文本"
                };
                int bv = req->body_view;
                if (bv < 0 || bv >= HV_VIEW_COUNT) bv = HV_VIEW_AUTO;
                if (cui_select(ui, selid, views, HV_VIEW_COUNT, &bv, .width = CUI_PX(130))) {
                    if (bv < 0 || bv >= HV_VIEW_COUNT) bv = HV_VIEW_AUTO;
                    req->body_view = bv;
                }
            }
            hv_draw_body_view(ui, p, req, &vi, fallback - 36.0f);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Headers 页                                                                */
/* ------------------------------------------------------------------------ */

static void hv_draw_resp_headers(cui_ctx *ui, hv_request *req) {
    if (!req->has_response) {
        cui_text(ui, "发送请求后在这里查看响应头。", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        return;
    }
    if (req->resp_err[0]) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8) {
            cui_alert(ui, "请求失败", .description = req->resp_err,
                      .tone = CUI_TONE_DANGER, .icon = CUI_ICON_CIRCLE_ALERT);
        }
        if (!req->resp_heads || req->resp_heads_len == 0) return;
    }
    if (!req->resp_heads || req->resp_heads_len == 0) {
        cui_text(ui, "没有响应头。", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        return;
    }
    char sid[96], kid[96];
    snprintf(sid, sizeof sid, "http.r%llu.g%u.hdrscroll", (unsigned long long)req->id, req->resp_gen);
    snprintf(kid, sizeof kid, "http.r%llu.g%u.hdrkv", (unsigned long long)req->id, req->resp_gen);
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8) {
            if (req->resp_status_line[0])
                cui_text(ui, req->resp_status_line, .font = CUI_FONT_MONO, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            if (req->resp_hdr_count > 0) {
                cui_kv_editor(ui, kid, req->resp_hdr, &req->resp_hdr_count, HV_RESP_HDR_CAP,
                              .read_only = true, .no_toggles = true, .no_secrets = true,
                              .key_placeholder = "Header", .value_placeholder = "值");
            } else {
                cui_text(ui, "（没有可显示的响应头字段）", .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Content 页：原始 HTTP 响应包（状态行 + 响应头 + 空行 + 响应体）             */
/* ------------------------------------------------------------------------ */

#define HV_RAW_RESP_MAX (2u * 1024u * 1024u)

static void hv_resp_put(char *buf, size_t cap, size_t *at, const char *s, size_t n) {
    if (!buf || cap == 0 || !at) return;
    if (*at + 1 >= cap) return;
    if (n > cap - 1 - *at) n = cap - 1 - *at;
    memcpy(buf + *at, s, n);
    *at += n;
    buf[*at] = 0;
}

static void hv_draw_resp_content(cui_ctx *ui, http_page *p, hv_request *req) {
    if (req->loading) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_CENTER, .gap = 10) {
            cui_spinner(ui, 24);
            cui_text(ui, "正在等待服务器响应…", .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
        }
        return;
    }
    if (!req->has_response) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_CENTER, .gap = 8) {
            cui_text(ui, "还没有响应", .font = CUI_FONT_MEDIUM, .size = 14,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "发送请求后在这里查看原始 HTTP 响应包（状态行、响应头与响应体）。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        return;
    }
    const char *heads = req->resp_heads ? req->resp_heads : "";
    size_t hlen = req->resp_heads_len;
    const char *body = req->resp_body ? req->resp_body : "";
    size_t blen = req->resp_body_len;
    if (hlen == 0 && blen == 0) {
        if (req->resp_err[0]) {
            cui_alert(ui, "请求失败", .description = req->resp_err,
                      .tone = CUI_TONE_DANGER, .icon = CUI_ICON_CIRCLE_ALERT);
        } else {
            cui_text(ui, "（没有响应数据）", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        }
        return;
    }

    bool binary = hv_looks_binary(req, body, blen);
    size_t need = hlen + HV_RAW_RESP_MAX + 512;
    size_t cap = 0;
    char *buf = hv_raw_buf(p, need, &cap);
    if (!buf) {
        cui_text(ui, "原始响应包缓冲不可用（内存不足）", .size = 12, .color = CUI_COLOR_DANGER);
        return;
    }
    size_t o = 0;
    buf[0] = 0;
    if (hlen) hv_resp_put(buf, cap, &o, heads, hlen);
    bool head_end = hlen >= 4 && memcmp(heads + hlen - 4, "\r\n\r\n", 4) == 0;
    if (!head_end) hv_resp_put(buf, cap, &o, "\r\n", 2);

    bool trunc = false;
    if (blen > 0) {
        if (!binary) {
            size_t take = blen;
            if (take > HV_RAW_RESP_MAX) { take = HV_RAW_RESP_MAX; trunc = true; }
            if (take > cap - 1 - o) { take = cap - 1 - o; trunc = true; }
            hv_resp_put(buf, cap, &o, body, take);
        } else {
            static const char hex[] = "0123456789ABCDEF";
            size_t used = 0;
            for (size_t i = 0; i < blen; i++) {
                unsigned char c = (unsigned char)body[i];
                bool pr = c >= 0x20 && c <= 0x7E;
                size_t add = pr ? 1 : 4;
                if (used + add > HV_RAW_RESP_MAX || o + 1 + add >= cap) { trunc = true; break; }
                if (pr) {
                    buf[o++] = (char)c;
                } else {
                    buf[o++] = '\\';
                    buf[o++] = 'x';
                    buf[o++] = hex[c >> 4];
                    buf[o++] = hex[c & 15];
                }
                used += add;
            }
            buf[o] = 0;
        }
    }
    if (trunc) {
        const char *note = "\r\n\r\n…（内容过长，Content 仅显示前 2 MiB；完整内容请在 Body 页签查看）";
        if (o + strlen(note) + 1 < cap) hv_resp_put(buf, cap, &o, note, strlen(note));
    }

    char ed[96];
    snprintf(ed, sizeof ed, "http.r%llu.g%u.contented", (unsigned long long)req->id, req->resp_gen);
    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
        cui_code_editor(ui, ed, buf, cap, .lang = "text", .height = -1, .size = 12,
                        .read_only = true, .no_line_numbers = true);
    }
}

/* ------------------------------------------------------------------------ */
/* 下段整体：页签行 + 状态 + 内容                                            */
/* ------------------------------------------------------------------------ */

static void hv_status_pair(cui_ctx *ui, const char *label, const char *value, cui_color vc) {
    cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 4, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .font = CUI_FONT_MEDIUM,
                 .color = CUI_COLOR_FOREGROUND, .nowrap = true);
        cui_text(ui, value, .size = 12, .font = CUI_FONT_MEDIUM,
                 .color = vc, .nowrap = true);
    }
}

static cui_color hv_resp_status_color(int status) {
    if (status <= 0) return CUI_COLOR_DANGER;
    if (status < 300) return CUI_COLOR_SUCCESS;
    if (status < 400) return CUI_COLOR_INFO;
    if (status < 500) return CUI_COLOR_WARNING;
    return CUI_COLOR_DANGER;
}

void hv_draw_response(cui_ctx *ui, http_page *p, hv_request *req, int slot, float mid_h) {
    (void)slot;
    if (!ui || !req) return;
    char tabsid[96];
    snprintf(tabsid, sizeof tabsid, "http.r%llu.resptabs", (unsigned long long)req->id);
    /* 普通 HTTP 页签顺序 Body / Headers / Content；WebSocket 握手成功后为
     * Frame / Body / Headers / Content（Frame 排第一并默认选中）。 */
    static const char *const names_http[3] = { "Body", "Headers", "Content" };
    static const char *const names_ws[4] = { "Frame", "Body", "Headers", "Content" };
    static const int ws_order[4] = { HV_RESP_FRAME, HV_RESP_BODY, HV_RESP_HEADERS, HV_RESP_CONTENT };
    bool is_ws = req->spec.method == CUI_HTTP_WEBSOCKET;
    bool show_chat = is_ws && req->ws_opened_once;
    int tab_n = show_chat ? 4 : 3;
    int tab_cur = req->resp_tab;
    if (tab_cur < 0 || tab_cur >= HV_RESP_COUNT || (!show_chat && tab_cur == HV_RESP_FRAME))
        tab_cur = show_chat ? HV_RESP_FRAME : HV_RESP_BODY;
    int tab_ui = 0;
    if (show_chat) {
        tab_ui = 0;
        for (int i = 0; i < 4; i++) if (ws_order[i] == tab_cur) { tab_ui = i; break; }
    } else {
        tab_ui = tab_cur == HV_RESP_HEADERS ? 1 : (tab_cur == HV_RESP_CONTENT ? 2 : 0);
    }

    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 12, .pad_y = 4,
                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
                cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .align = CUI_ALIGN_CENTER) {
                    if (cui_tabs(ui, tabsid, show_chat ? names_ws : names_http, tab_n, &tab_ui,
                                 .size = CUI_SIZE_SM, .no_rule = true)) {
                        tab_cur = show_chat ? ws_order[tab_ui]
                                            : (tab_ui == 1 ? HV_RESP_HEADERS
                                                           : (tab_ui == 2 ? HV_RESP_CONTENT : HV_RESP_BODY));
                        req->resp_tab = tab_cur;
                    }
                }
                cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 12, .align = CUI_ALIGN_CENTER) {
                    if (is_ws) {
                        if (req->ws_state == HV_WS_CONNECTING) {
                            cui_spinner(ui, 14);
                            cui_text(ui, "连接中…", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        } else if (req->ws_state == HV_WS_OPEN) {
                            char dur[32], count[32];
                            hv_fmt_duration((int)(GetTickCount64() - req->ws_opened_ms), dur, sizeof dur);
                            snprintf(count, sizeof count, "%d", req->ws_msg_count);
                            hv_status_pair(ui, "Status:", "Connected", CUI_COLOR_SUCCESS);
                            hv_status_pair(ui, "Messages:", count, CUI_COLOR_SUCCESS);
                            hv_status_pair(ui, "Duration:", dur, CUI_COLOR_SUCCESS);
                        } else if (req->ws_state == HV_WS_CLOSING) {
                            cui_spinner(ui, 14);
                            cui_text(ui, "正在断开…", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        } else if (req->ws_state == HV_WS_CLOSED) {
                            bool ok = req->resp_err[0] == 0;
                            char st[64], count[32], dur[32];
                            if (req->ws_close_code > 0)
                                snprintf(st, sizeof st, "Closed (%d)", req->ws_close_code);
                            else
                                snprintf(st, sizeof st, "%s", ok ? "Closed" : "Failed");
                            hv_fmt_duration(req->ws_duration_ms, dur, sizeof dur);
                            snprintf(count, sizeof count, "%d", req->ws_msg_count);
                            hv_status_pair(ui, "Status:", st, ok ? CUI_COLOR_WARNING : CUI_COLOR_DANGER);
                            if (req->ws_opened_once) {
                                hv_status_pair(ui, "Messages:", count, CUI_COLOR_SUCCESS);
                                hv_status_pair(ui, "Duration:", dur, CUI_COLOR_SUCCESS);
                            }
                        } else if (req->resp_err[0]) {
                            hv_status_pair(ui, "Status:", "Failed", CUI_COLOR_DANGER);
                        } else {
                            cui_text(ui, "尚未连接", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                        }
                    } else if (req->loading) {
                        cui_spinner(ui, 14);
                        cui_text(ui, "请求中…", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                    } else if (req->has_response) {
                        char status_txt[64], dur_txt[32], size_txt[32];
                        if (req->resp_status > 0) {
                            const char *reason = cui_http_reason(req->resp_status);
                            if (reason && reason[0])
                                snprintf(status_txt, sizeof status_txt, "%d %s", req->resp_status, reason);
                            else
                                snprintf(status_txt, sizeof status_txt, "%d", req->resp_status);
                        } else {
                            hv_str_copy(status_txt, sizeof status_txt, "No response");
                        }
                        if (req->resp_seconds < 1.0)
                            snprintf(dur_txt, sizeof dur_txt, "%.0f ms", req->resp_seconds * 1000.0);
                        else
                            snprintf(dur_txt, sizeof dur_txt, "%.2f s", req->resp_seconds);
                        hv_fmt_bytes(req->resp_bytes, size_txt, sizeof size_txt);
                        hv_status_pair(ui, "Status:", status_txt, hv_resp_status_color(req->resp_status));
                        hv_status_pair(ui, "Duration:", dur_txt, CUI_COLOR_SUCCESS);
                        hv_status_pair(ui, "Size:", size_txt, CUI_COLOR_SUCCESS);
                    } else {
                        cui_text(ui, "尚未发送", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                    }
                }
            }
            cui_separator(ui);
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                    .pad_x = 12, .pad_y = 8) {
                if (is_ws) {
                    if (req->resp_tab == HV_RESP_FRAME && show_chat)
                        hv_draw_resp_chat(ui, p, req, mid_h);
                    else if (req->resp_tab == HV_RESP_BODY)
                        hv_draw_ws_body(ui, p, req, mid_h);
                    else if (req->resp_tab == HV_RESP_HEADERS)
                        hv_draw_resp_headers(ui, req);
                    else
                        hv_draw_resp_content(ui, p, req);
                } else if (req->resp_tab == HV_RESP_HEADERS) {
                    hv_draw_resp_headers(ui, req);
                } else if (req->resp_tab == HV_RESP_CONTENT) {
                    hv_draw_resp_content(ui, p, req);
                } else {
                    hv_draw_resp_body(ui, p, req, mid_h);
                }
            }
        }
    }
}
