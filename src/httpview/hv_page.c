/* ============================================================================
 *  hv_page.c —— HTTP 调试页面骨架：生命周期、文档标签条、每帧调度
 * ----------------------------------------------------------------------------
 *  页面结构（与串口页同一套 cui_doc_tabs 外壳）：
 *
 *      ┌──────────────────────────────────────────────────────────────┐
 *      │ 首页 │ GET example.com/a │ POST … │ ＋                       │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │  选中页正文：首页（API Explorer）或某个请求页（上中下三段）    │
 *      └──────────────────────────────────────────────────────────────┘
 *
 *  首页永远常驻（no_close），其余每个请求页一个槽位（最多 12 个），标签
 *  可拖动重排、可关闭；桌签关闭时如果请求还在途，先 cancel 并保留槽位到
 *  回调返回再释放（避免回调里用到已释放的 hv_request）。
 *
 *  httpx 的结果在 httpview_page_tick 里泵回 UI 线程（宿主每帧无条件调用，
 *  不依赖本页是否正在显示）。
 * ==========================================================================*/

#include "httpview_internal.h"

/* ------------------------------------------------------------------------ */
/* 后台线程唤醒                                                              */
/* ------------------------------------------------------------------------ */

static void hv_client_wake(void *user) {
    http_page *p = (http_page *)user;
    if (p && p->wake) p->wake(p->wake_user);
}

/* httpx 回调（在 UI 线程的 httpx_client_pump 里执行）。 */
void hv_page_on_done(void *user, httpx_req *hreq, const httpx_result *res) {
    hv_request *req = (hv_request *)user;
    (void)hreq;
    if (!req) return;
    req->in_flight = NULL;
    req->pending = false;
    req->loading = false;
    if (req->closing || !req->used) {
        req->closing = false;
        return;
    }
    if (req->owner) hv_resp_apply(req->owner, req, res);
}

/* ------------------------------------------------------------------------ */
/* 生命周期                                                                  */
/* ------------------------------------------------------------------------ */

http_page *httpview_page_create(cui_ctx *ui) {
    http_page *p = (http_page *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->ui = ui;
    p->active_slot = -1;
    p->next_req_id = 1;
    hv_store_load(&p->store);

    httpx_host host;
    memset(&host, 0, sizeof host);
    host.user = p;
    host.wake = hv_client_wake;
    host.log = NULL;
    p->client = httpx_client_new(&host);
    return p;
}

/* 取 Content 页签用的原始报文缓冲（请求包/响应包共用）。按需倍增；返回的
 * 指针在下次扩容前有效，调用方拿到后立刻填写成 NUL 结尾文本。 */
char *hv_raw_buf(http_page *p, size_t need, size_t *cap_out) {
    if (!p) return NULL;
    if (need < 1) need = 1;
    if (need > p->raw_cap) {
        size_t nc = p->raw_cap ? p->raw_cap : 16384;
        while (nc < need) {
            if (nc > (size_t)-1 / 2) { nc = need; break; }
            nc *= 2;
        }
        char *nb = (char *)realloc(p->raw_buf, nc);
        if (!nb) return NULL;
        p->raw_buf = nb;
        p->raw_cap = nc;
    }
    if (cap_out) *cap_out = p->raw_cap;
    return p->raw_buf;
}

void httpview_page_set_waker(http_page *p, void (*wake)(void *user), void *user) {
    if (!p) return;
    p->wake = wake;
    p->wake_user = user;
}

void httpview_page_set_light(http_page *p, bool light) {
    if (p) p->light = light;
}

void httpview_page_tick(cui_ctx *ui, http_page *p) {
    if (!p) return;
    if (p->client) httpx_client_pump(p->client);

    bool loading = false, ws_live = false;
    for (int i = 0; i < HV_MAX_TABS; i++) {
        hv_request *r = &p->slots[i];
        if (r->used && r->loading) loading = true;
        if (r->used && r->ws && r->ws_state == HV_WS_OPEN) ws_live = true;
    }
    if (loading && ui) cui_request_wakeup(ui, 0.05f);
    else if (ws_live && ui) cui_request_wakeup(ui, 1.0f);   /* 刷新 Connected 时长 */

    if (p->store_dirty && GetTickCount64() - p->dirty_at >= 300) {
        p->store_dirty = false;
        hv_store_save(&p->store);
    }
}

/* ------------------------------------------------------------------------ */
/* 请求页槽位与标签顺序                                                      */
/* ------------------------------------------------------------------------ */

void hv_tab_sync(http_page *p) {
    if (!p) return;
    int n = 0;
    bool home = false;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s == -1) {
            if (home) continue;
            home = true;
            p->tab_order[n++] = -1;
        } else if (s >= 0 && s < HV_MAX_TABS && p->slots[s].used) {
            p->tab_order[n++] = s;
        }
    }
    if (!home) {
        for (int i = n; i > 0; i--) p->tab_order[i] = p->tab_order[i - 1];
        p->tab_order[0] = -1;
        n++;
    }
    for (int s = 0; s < HV_MAX_TABS; s++) {
        if (!p->slots[s].used) continue;
        bool have = false;
        for (int i = 0; i < n; i++) if (p->tab_order[i] == s) { have = true; break; }
        if (!have && n < HV_MAX_TABS + 1) p->tab_order[n++] = s;
    }
    p->tab_count = n;
    if (p->active_slot < -1) p->active_slot = -1;
    if (p->active_slot >= 0 &&
        (p->active_slot >= HV_MAX_TABS || !p->slots[p->active_slot].used))
        p->active_slot = -1;
}

int hv_tab_index(const http_page *p, int slot) {
    if (!p) return -1;
    for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == slot) return i;
    return -1;
}

void hv_tab_move(http_page *p, int from, int to) {
    if (!p || from < 0 || to < 0 || from >= p->tab_count || to >= p->tab_count || from == to) return;
    int tmp = p->tab_order[from];
    if (from < to) {
        for (int i = from; i < to; i++) p->tab_order[i] = p->tab_order[i + 1];
    } else {
        for (int i = from; i > to; i--) p->tab_order[i] = p->tab_order[i - 1];
    }
    p->tab_order[to] = tmp;
}

/* 新建一个请求页槽位。src 非空时克隆它（Try it / 收藏载入），否则空白 GET。
 * 返回槽位下标，失败（槽位用完或分配失败）返回 -1。调用方负责设置 active_slot。 */
int hv_page_new_request(http_page *p, const hv_spec *src, int fav_id) {
    if (!p) return -1;
    int slot = -1;
    for (int i = 0; i < HV_MAX_TABS; i++) {
        if (!p->slots[i].used && !p->slots[i].pending) { slot = i; break; }
    }
    if (slot < 0) return -1;
    hv_request *r = &p->slots[slot];
    memset(r, 0, sizeof *r);
    if (src) {
        if (!hv_spec_copy(&r->spec, src, HV_BODY_CAP)) return -1;
    } else {
        hv_spec_init(&r->spec);
        r->spec.body = (char *)calloc(1, HV_BODY_CAP);
        if (!r->spec.body) return -1;
        r->spec.body_cap = HV_BODY_CAP;
    }
    r->used = true;
    r->ui = p->ui;
    r->owner = p;
    r->id = p->next_req_id++;
    r->fav_id = fav_id;
    r->req_tab = HV_RTAB_PARAMS;
    r->resp_tab = HV_RESP_BODY;
    r->body_view = HV_VIEW_AUTO;
    r->ws_sel = -1;
    r->ws_rx_idx = -1;
    if (!r->spec.timeout_text[0])
        snprintf(r->spec.timeout_text, sizeof r->spec.timeout_text, "%d",
                 r->spec.timeout_ms > 0 ? r->spec.timeout_ms : 30000);
    hv_tab_sync(p);
    return slot;
}

/* 关闭一个请求页：在途请求先取消，槽位保留到回调到达（pending）后再复用。 */
void hv_page_close_slot(http_page *p, int slot) {
    if (!p || slot < 0 || slot >= HV_MAX_TABS || !p->slots[slot].used) return;
    hv_request *r = &p->slots[slot];
    bool ws_active = r->ws != NULL;
    bool in_flight = r->pending && r->in_flight != NULL;
    if (ws_active) {
        /* 关闭标签：让后台发 Close 帧；槽位保留 pending，等 CLOSED 回调再复用 */
        if (r->ws_state != HV_WS_CLOSING) httpx_ws_close(r->ws, 1000, "页面关闭");
        r->ws_state = HV_WS_CLOSING;
        r->closing = true;
        r->used = false;
        r->pending = true;
        r->loading = false;
    } else if (in_flight) {
        httpx_cancel(r->in_flight);
        r->closing = true;
        r->used = false;
        r->loading = false;
    } else {
        r->used = false;
        r->pending = false;
        r->closing = false;
    }
    hv_spec_free(&r->spec);
    hv_ws_clear(r);
    hv_resp_clear(p, r);
    r->fav_id = 0;
    hv_tab_sync(p);
    if (p->active_slot == slot) p->active_slot = -1;
}

void httpview_page_destroy(http_page *p) {
    if (!p) return;
    if (p->client) {
        httpx_client_free(p->client);       /* 等在途线程退出，未回调的请求静默丢弃 */
        p->client = NULL;
    }
    if (p->store_dirty) {
        p->store_dirty = false;
        hv_store_save(&p->store);
    }
    for (int i = 0; i < HV_MAX_TABS; i++) {
        hv_request *r = &p->slots[i];
        if (r->img_tex && p->ui) {
            cui_image_destroy(p->ui, r->img_tex);
            r->img_tex = 0;
        }
        hv_ws_clear(r);
        r->ws = NULL;
        free(r->resp_body);
        free(r->resp_heads);
        r->resp_body = NULL;
        r->resp_heads = NULL;
        free(r->spec.body);
        r->spec.body = NULL;
    }
    for (int i = 0; i < p->store.fav_count; i++) hv_spec_free(&p->store.favs[i].spec);
    free(p->raw_buf);
    p->raw_buf = NULL;
    p->raw_cap = 0;
    free(p);
}

/* ------------------------------------------------------------------------ */
/* 标签条                                                                    */
/* ------------------------------------------------------------------------ */

/* 标签标题：已收藏且命名过的请求页显示收藏名称，否则按方法 + 主机/路径生成。
 * 名称里的 '#' 换成空格，避免破坏 doc_tabs 的 "##r<id>" 键分隔。 */
static void hv_tab_title(const http_page *p, const hv_request *r, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    int fi = r ? hv_store_find_id(&p->store, r->fav_id) : -1;
    if (fi >= 0 && p->store.favs[fi].name[0]) {
        snprintf(out, cap, "%s", p->store.favs[fi].name);
        for (char *s = out; *s; s++) {
            if (*s == '#' || *s == '\r' || *s == '\n' || *s == '\t') *s = ' ';
        }
        size_t n = strlen(out);
        if (n > 48) {
            size_t cut = 48;
            while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) cut--;
            out[cut] = 0;
            strncat(out, "…", cap - strlen(out) - 1);
        }
    } else if (r) {
        hv_request_label(r, out, cap);
    }
}

void httpview_page_draw_tabs(cui_ctx *ui, http_page *p) {
    hv_tab_sync(p);
    if (p->tab_count <= 0) {
        p->tab_order[0] = -1;
        p->tab_count = 1;
    }
    cui_doc_tab tabs[HV_MAX_TABS + 1];
    char titles[HV_MAX_TABS + 1][128];
    memset(tabs, 0, sizeof tabs);
    int n = 0;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s < 0) {
            tabs[n].title = "首页##http.home";
            tabs[n].icon = CUI_CODICON_HOME;
            tabs[n].tooltip = "API Explorer：管理收藏的接口";
            tabs[n].no_close = false;   /* 首页也显示 x（关闭请求被 s<0 守卫忽略，首页常驻） */
        } else if (s < HV_MAX_TABS && p->slots[s].used) {
            hv_request *r = &p->slots[s];
            hv_tab_title(p, r, titles[n], sizeof titles[n]);
            size_t l = strlen(titles[n]);
            snprintf(titles[n] + l, sizeof titles[n] - l, "##r%llu", (unsigned long long)r->id);
            tabs[n].title = titles[n];
            tabs[n].icon = CUI_CODICON_GLOBE;
            tabs[n].tooltip = r->spec.url[0] ? r->spec.url : "未填写 URL";
        } else {
            tabs[n].title = "新请求";
            tabs[n].icon = CUI_CODICON_GLOBE;
        }
        n++;
    }

    int sel = hv_tab_index(p, p->active_slot >= 0 ? p->active_slot : -1);
    if (sel < 0) sel = 0;
    cui_doc_tabs_result r = cui_doc_tabs(ui, "http/tabs", tabs, n, &sel,
                                        .shortcuts = true, .new_tab = true);

    if (r.move_from >= 0 && r.move_to >= 0) hv_tab_move(p, r.move_from, r.move_to);
    if (r.new_tab) {
        int ns = hv_page_new_request(p, NULL, 0);
        if (ns >= 0) {
            hv_tab_sync(p);
            sel = hv_tab_index(p, ns);
        } else {
            cui_toast(ui, "最多同时打开 12 个请求页", .tone = CUI_TONE_WARNING);
        }
    }
    if (r.close >= 0 && r.close < n) {
        int s = (r.close < p->tab_count) ? p->tab_order[r.close] : -1;
        if (s >= 0) {
            hv_page_close_slot(p, s);
            hv_tab_sync(p);
            if (sel > r.close) sel--;
            else if (sel == r.close) sel = r.close < p->tab_count ? r.close : p->tab_count - 1;
        }
    }
    hv_tab_sync(p);
    if (sel < 0) sel = 0;
    if (sel >= p->tab_count) sel = p->tab_count - 1;
    p->active_slot = (sel >= 0 && sel < p->tab_count) ? p->tab_order[sel] : -1;
}

void httpview_page_draw(cui_ctx *ui, http_page *p) {
    if (!ui || !p) return;
    hv_tab_sync(p);
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0,
               .bg = CUI_COLOR_SURFACE_MUTED) {
        /* 标签条已并入主标题栏（httpview_page_draw_tabs 由 main 调用） */
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                .bg = CUI_COLOR_SURFACE) {
            if (p->active_slot < 0 || p->active_slot >= HV_MAX_TABS ||
                !p->slots[p->active_slot].used)
                hv_draw_home(ui, p);
            else
                hv_draw_request(ui, p, p->active_slot);
        }
    }
}
