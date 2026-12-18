/* ============================================================================
 *  hv_home.c —— HTTP 页面首页：收藏接口的 API Explorer
 * ----------------------------------------------------------------------------
 *  首页永远常驻、不可关闭。内容是一份 cui_api_explorer：
 *
 *      · 每个收藏接口变成一个端点（方法 / 路径 / host 摘要 / host 分组）。
 *      · 展开端点列出它的路径参数、查询参数与请求头（供查阅）。
 *      · 点 Try it 用该收藏的完整规格克隆出一个新的请求页，并切到那一页。
 *      · 顶部工具条提供「删除选中」（从 request.json 移除当前选中收藏）与
 *        「新建请求」（空白 GET 请求页）。
 *
 *  收藏接口的真相在 http_page::store（来自 request.json），界面只读；
 *  删除/选中变化后同步写回。
 * ==========================================================================*/

#include "httpview_internal.h"

/* 从 URL 里切出 host 与 path（去 query/fragment）。 */
static void hv_url_host_path(const char *url, char *host, size_t host_cap,
                             char *path, size_t path_cap) {
    if (host && host_cap) host[0] = 0;
    if (path && path_cap) path[0] = 0;
    if (!url) return;
    const char *p = url;
    while (*p == ' ' || *p == '\t') p++;
    const char *scheme = strstr(p, "://");
    if (scheme) {
        const char *q = p;
        bool ok = true;
        for (const char *s = p; s < scheme; s++) {
            if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
                  *s == '+' || *s == '-' || *s == '.')) { ok = false; break; }
        }
        if (ok) p = scheme + 3;
        (void)q;
    }
    const char *he = p;
    while (*he && *he != '/' && *he != '?' && *he != '#') he++;
    if (host && host_cap) {
        size_t n = (size_t)(he - p);
        if (n >= host_cap) n = host_cap - 1;
        memcpy(host, p, n);
        host[n] = 0;
    }
    if (path && path_cap) {
        if (*he == '/') {
            const char *pe = he;
            while (*pe && *pe != '?' && *pe != '#') pe++;
            size_t n = (size_t)(pe - he);
            if (n >= path_cap) n = path_cap - 1;
            memcpy(path, he, n);
            path[n] = 0;
        } else {
            hv_str_copy(path, path_cap, "/");
        }
    }
}

/* 给 API Explorer 添加一条参数说明。 */
static void hv_ep_add_param(http_page *p, int fi, int *pc, const char *name,
                            const char *in, const char *type, bool required,
                            const char *desc) {
    if (*pc >= HV_EP_PARAMS || !name || !name[0]) return;
    int k = (*pc)++;
    hv_str_copy(p->home_ep_pname[fi][k], sizeof p->home_ep_pname[fi][k], name);
    hv_str_copy(p->home_ep_pin[fi][k], sizeof p->home_ep_pin[fi][k], in);
    hv_str_copy(p->home_ep_ptype[fi][k], sizeof p->home_ep_ptype[fi][k], type);
    hv_str_copy(p->home_ep_pdesc[fi][k], sizeof p->home_ep_pdesc[fi][k], desc);
    p->home_ep_params[fi][k].name = p->home_ep_pname[fi][k];
    p->home_ep_params[fi][k].in = p->home_ep_pin[fi][k];
    p->home_ep_params[fi][k].type = p->home_ep_ptype[fi][k];
    p->home_ep_params[fi][k].required = required;
    p->home_ep_params[fi][k].description = p->home_ep_pdesc[fi][k][0] ? p->home_ep_pdesc[fi][k] : NULL;
}

static int hv_home_build_endpoints(http_page *p) {
    int n = p->store.fav_count;
    if (n > HV_MAX_FAVORITES) n = HV_MAX_FAVORITES;
    for (int i = 0; i < n; i++) {
        hv_favorite *f = &p->store.favs[i];
        hv_spec *s = &f->spec;
        int m = s->method;
        if (m < 0 || m > CUI_HTTP_WEBSOCKET) m = 0;
        hv_str_copy(p->home_ep_method[i], sizeof p->home_ep_method[i], cui_http_method_name(m));

        char host[160];
        hv_url_host_path(s->url, host, sizeof host, p->home_ep_path[i], sizeof p->home_ep_path[i]);
        if (!p->home_ep_path[i][0]) hv_str_copy(p->home_ep_path[i], sizeof p->home_ep_path[i], "/");

        if (host[0]) {
            hv_str_copy(p->home_ep_summary[i], sizeof p->home_ep_summary[i], host);
        } else if (f->name[0]) {
            hv_str_copy(p->home_ep_summary[i], sizeof p->home_ep_summary[i], f->name);
        } else {
            hv_str_copy(p->home_ep_summary[i], sizeof p->home_ep_summary[i], "未填写 URL");
        }
        const char *tag = f->tag[0] ? f->tag : (host[0] ? host : "通用");
        hv_str_copy(p->home_ep_tag[i], sizeof p->home_ep_tag[i], tag);
        /* 收藏名称：条目行尾右对齐显示（用户可命名，见请求页星标弹层） */
        hv_str_copy(p->home_ep_name[i], sizeof p->home_ep_name[i], f->name);

        int pc = 0;
        /* 路径参数：/users/{id} 里的 {id} */
        const char *path = p->home_ep_path[i];
        for (const char *q = path; *q; q++) {
            if (*q != '{') continue;
            const char *e = strchr(q + 1, '}');
            if (!e || e - q > 40) continue;
            char nm[48];
            size_t len = (size_t)(e - q - 1);
            if (len >= sizeof nm) len = sizeof nm - 1;
            memcpy(nm, q + 1, len);
            nm[len] = 0;
            if (nm[0]) hv_ep_add_param(p, i, &pc, nm, "path", "string", true, "路径参数");
            q = e;
        }
        /* 查询参数（来自收藏的 Params 表，只列启用的） */
        for (int k = 0; k < s->param_count && k < HV_MAX_PARAMS; k++) {
            cui_kv_pair *kv = &s->params[k];
            if (!kv->enabled || !kv->key[0]) continue;
            char desc[128];
            if (kv->value[0]) snprintf(desc, sizeof desc, "值: %s", kv->value);
            else snprintf(desc, sizeof desc, "查询参数");
            hv_ep_add_param(p, i, &pc, kv->key, "query", "string", false, desc);
        }
        /* 请求体表单字段（form-data / x-www-form-urlencoded），只列启用的。
         * 以前这里漏了 Body 字段，收藏了带表单参数（如 data=…）的接口在首页
         * 展开却显示 No parameters——Body 页签的键值对同样属于接口参数。 */
        if (s->body_kind == HV_BODY_FORM_DATA || s->body_kind == HV_BODY_URLENCODED) {
            for (int k = 0; k < s->body_field_count && k < HV_MAX_BODY_FIELDS; k++) {
                cui_kv_pair *kv = &s->body_fields[k];
                if (!kv->enabled || !kv->key[0]) continue;
                char desc[160];
                if (kv->value[0]) snprintf(desc, sizeof desc, "值: %s", kv->value);
                else snprintf(desc, sizeof desc, "%s字段",
                              s->body_kind == HV_BODY_FORM_DATA ? "form-data" : "x-www-form-urlencoded");
                hv_ep_add_param(p, i, &pc, kv->key, "body", "string", false, desc);
            }
        }
        /* 请求头（只列名称，不展开敏感值） */
        for (int k = 0; k < s->header_count && k < HV_MAX_HEADERS; k++) {
            cui_kv_pair *kv = &s->headers[k];
            if (!kv->enabled || !kv->key[0]) continue;
            hv_ep_add_param(p, i, &pc, kv->key, "header", "string", false, "请求头");
        }

        cui_api_endpoint *ep = &p->home_eps[i];
        memset(ep, 0, sizeof *ep);
        ep->method = p->home_ep_method[i];
        ep->path = p->home_ep_path[i];
        ep->summary = p->home_ep_summary[i];
        ep->tag = p->home_ep_tag[i];
        ep->deprecated = false;
        ep->params = p->home_ep_params[i];
        ep->param_count = pc;
        ep->note = p->home_ep_name[i][0] ? p->home_ep_name[i] : NULL;
    }
    return n;
}

void hv_draw_home(cui_ctx *ui, http_page *p) {
    if (!ui || !p) return;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 16, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "API Explorer", .font = CUI_FONT_MEDIUM, .size = 18);
                char cnt[64];
                snprintf(cnt, sizeof cnt, "收藏 %d", p->store.fav_count);
                cui_badge(ui, cnt, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM, .dot = true);
            }
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (p->store.fav_count > 0 && p->store.selected >= 0 &&
                    p->store.selected < p->store.fav_count) {
                    if (cui_button(ui, "删除选中", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_TRASH_2)) {
                        int idx = p->store.selected;
                        char nm[128];
                        hv_str_copy(nm, sizeof nm, p->store.favs[idx].name);
                        hv_store_remove(&p->store, idx);
                        hv_store_save(&p->store);
                        p->store_dirty = false;
                        char msg[192];
                        snprintf(msg, sizeof msg, "已删除收藏：%s", nm[0] ? nm : "未命名");
                        cui_toast(ui, msg, .tone = CUI_TONE_SUCCESS, .description = "request.json 已更新");
                    }
                }
                if (cui_button(ui, "新建请求###http.home.new", .size = CUI_SIZE_SM,
                               .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLUS)) {
                    int ns = hv_page_new_request(p, NULL, 0);
                    if (ns >= 0) p->active_slot = ns;
                    else cui_toast(ui, "最多同时打开 12 个请求页", .tone = CUI_TONE_WARNING);
                }
            }
        }
        cui_text(ui, "收藏的接口保存在 request.json；展开接口查看参数，点 Try it 新建对应的 HTTP 请求页。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        if (p->store.err[0])
            cui_text(ui, p->store.err, .size = 12, .color = CUI_COLOR_DANGER);

        int n = hv_home_build_endpoints(p);
        if (p->store.selected < -1) p->store.selected = -1;
        if (p->store.selected >= n) p->store.selected = n > 0 ? n - 1 : -1;

        if (n <= 0) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                           .align = CUI_ALIGN_CENTER, .gap = 6) {
                    if (cui_empty_state(ui, "还没有收藏的接口", .icon = CUI_ICON_BOOKMARK,
                                        .description = "在请求页点击右上角收藏按钮把当前接口加入这里；也可以先新建一个请求。",
                                        .action = "新建请求###http.home.empty")) {
                        int ns = hv_page_new_request(p, NULL, 0);
                        if (ns >= 0) p->active_slot = ns;
                        else cui_toast(ui, "最多同时打开 12 个请求页", .tone = CUI_TONE_WARNING);
                    }
                }
            }
        } else {
            int old_sel = p->store.selected;
            cui_api_explorer_result er = cui_api_explorer(ui, "http.home.api",
                                                          p->home_eps, n,
                                                          .selected = &p->store.selected,
                                                          .height = -1);
            if (p->store.selected != old_sel) {
                p->store_dirty = true;
                p->dirty_at = GetTickCount64();
                cui_request_wakeup(ui, 0.35f);
            }
            if (er.try_it >= 0 && er.try_it < n) {
                hv_favorite *f = &p->store.favs[er.try_it];
                int ns = hv_page_new_request(p, &f->spec, f->id);
                if (ns >= 0) p->active_slot = ns;
                else cui_toast(ui, "最多同时打开 12 个请求页", .tone = CUI_TONE_WARNING);
            }
        }
    }
}
