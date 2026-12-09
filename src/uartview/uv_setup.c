/* ============================================================================
 *  uv_setup.c —— 主页（设备与收藏）
 * ----------------------------------------------------------------------------
 *  主页标签页：设备与四个参数的卡片、「打开串口」、默认波特率的对齐，
 *  以及收藏（星标保存、卡片载入 / 删除）。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 默认波特率                                                                */
/* ------------------------------------------------------------------------ */

/* 主页那个波特率下拉的 id。焦点判断要用同一个字符串算 id，所以抽成宏：改 id
 * 时这里和 uv_draw_setup 里的调用点一起改（两处写同一串字面量太容易漏一处）。 */
#define UV_SETUP_BAUD_ID "uart.setup.baud"

/* 主页预填的波特率跟着"上次真正用过的速率"走：启动时取一次，之后每次串口
 * 开成功 / 速率调成功都会写进配置，别的实例改了也会同步过来。
 *
 * 正在编辑这个下拉时不动它：用户输到一半被改成别的值（可能是另一个实例刚连上
 * 设备）会很难受。控件在编辑时只读 custom_value（b->text），rate 改了不影响
 * 已经输入的文字，但列表高亮会跳，所以还是让它先安心编辑完。 */
void uv_setup_baud_sync(cui_ctx *ui, uv_page *p) {
    int last = cim_config_baud_last();
    if (last < 50 || last > 4000000) return;
    if (ui && cui_focused_id(ui) == cui_make_id(ui, UV_SETUP_BAUD_ID)) return;
    p->setup_baud.rate = last;
    uv_baud_intern(last);   /* 表里有这一档，下拉才不会显示成"自定义…" */
}

/* 主页：设备与参数，外加“打开串口”。开出来的串口会成为新的标签页。 */
bool uv_field(cui_ctx *ui, const char *label, const char *id,
                     const char *const *items, int count, int *index, bool disabled) {
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .width = CUI_PX(58), .size = 12, .nowrap = true,
                 .color = CUI_COLOR_TEXT_SECONDARY);
        changed = cui_select(ui, id, items, count, index, .width = CUI_FILL, .disabled = disabled);
    }
    return changed;
}

/* 波特率一行：下拉末尾带「自定义…」，双击也能直接进编辑。校验与回退由控件
 * 负责（失败会弹轻提示并把文本还原）；确认的自定义值按大小插进候选表，所以
 * 之后展开列表能看到它排在应有的位置，而不是停在「自定义…」那一项上。 */
bool uv_baud_field(cui_ctx *ui, const char *label, const char *id, uv_baud *b, bool disabled) {
    bool changed = false;
    /* 当前速率不在表里就先补进去（例如初始化给的默认值被改过），再铺字符串 */
    int idx = uv_baud_find(uv_baud_rate(b));
    if (idx < 0) idx = uv_baud_intern(uv_baud_rate(b));
    const char *items[UV_BAUD_POOL_MAX];
    int n = uv_baud_items_build(items);
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .width = CUI_PX(58), .size = 12, .nowrap = true,
                 .color = CUI_COLOR_TEXT_SECONDARY);
        changed = cui_select(ui, id, items, n, &idx,
                             .width = CUI_FILL, .disabled = disabled,
                             .editable = true, .custom_label = "自定义…",
                             .custom_value = b->text, .custom_value_cap = sizeof b->text,
                             .custom_check = uv_baud_check, .custom_error = UV_BAUD_ERROR);
    }
    if (changed) {
        /* idx 落在表内就是选了那一项；等于 n 表示刚提交了自定义值（控件把原文
         * 写进了 b->text），把它插进表里，下标下次现算就能对上 */
        if (idx >= 0 && idx < n) b->rate = atoi(items[idx]);
        else if (b->text[0]) b->rate = atoi(b->text);
        if (b->rate > 0) uv_baud_intern(b->rate);
    }
    return changed;
}

bool uv_port_start(cui_ctx *ui, uv_page *p) {
    if (!p->ports || p->setup_port < 0 || (size_t)p->setup_port >= p->ports->length) {
        uv_msg(p, "请先选择一个串口设备");
        return false;
    }
    const char *name = p->ports->items[p->setup_port]->port_name;
    int existing = uv_find_slot(p, name);
    if (existing >= 0) {
        /* 已经有一路开着同一个设备了：这不是错误，只是重复操作，用轻提示说一声，
         * 别往状态栏里塞——那里说的是设备怎么了，不是"你点重了"。 */
        char detail[192];
        if (p->slots[existing].wait_insert)
            snprintf(detail, sizeof detail, "%s 已拔除，正在等它重新插入", name);
        else
            snprintf(detail, sizeof detail, "%s 已经在标签页里打开了，切到那个标签就行", name);
        cui_toast(ui, "串口已经打开", .description = detail,
                  .tone = CUI_TONE_WARNING, .duration = 4);
        return false;
    }

    uv_port *a = uv_slot_alloc(p);
    if (!a) {
        uv_msg(p, "最多同时打开 %d 个串口", UV_MAX_PORTS);
        return false;
    }
    snprintf(a->name, sizeof a->name, "%s", name ? name : "");
    const char *desc = p->ports->items[p->setup_port]->device_description;
    snprintf(a->description, sizeof a->description, "%s", desc ? desc : "");
    uv_port_title(a);

    if (!uv_view_create(ui, a)) {
        uv_msg(p, "%s 的日志视图创建失败", a->name);
        a->used = false;
        return false;
    }
    uv_port_theme(a, p->light);

    if (!uv_port_open_serial(ui, p, a)) {
        /* 错误已经写进日志、状态栏并弹了轻提示；把这一路收掉 */
        uv_port_stop(p, a, false);
        return false;
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "已打开 %s @ %s", a->name, line);
    cui_logview_view_reveal(a->view, UINT64_MAX, true);

    /* 这一组参数是点收藏卡载入的、而且中间没被手改：把那张卡提到最前。常用的
     * 配置从此浮在卡片区第一个——和"最近打开的串口"同一套 MRU 直觉。
     * 参数对不上就不动：用户改过速率还照原卡置顶，顺序会骗人。 */
    if (p->fav_loaded) {
        const cim_favorite *f = &p->fav_loaded_cfg;
        /* data_bits 存的是**位数**（7/8），界面里的下标要转一道再比 */
        int db = atoi(k_data_bits[a->data_bits_index]);
        if (uv_baud_rate(&a->baud) == f->baud && db == f->data_bits &&
            a->stop_bits_index == f->stop_bits && a->parity_index == f->parity) {
            int at = cim_config_favorite_find(f->baud, f->data_bits, f->stop_bits, f->parity);
            cim_config_favorite_promote(at);   /* 已在最前 / 找不到都返回 false，无需管 */
        }
        p->fav_loaded = false;
    }

    /* 新标签排到条带末尾（uv_tab_sync 下一帧补进来），并停在新开的那一页上 */
    p->active_slot = a->slot;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 标签页：主页                                                              */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* 收藏：参数摘要、载入、卡片                                                */
/* ------------------------------------------------------------------------ */

/* 收藏区至少留这么高（约一行卡片）：卡片区先让位，剩下的都给收藏。
 * 两者都带滚动，所以被压到很矮时只是各自滚一下，不会有内容被裁没。 */
#define UV_FAV_MIN_H     132.0f
/* 串口连接卡片的自然高度（标题 40 + 分割线 + 4 行字段 + 按钮行 + 内外边距）。
 * 卡片区按它定高，多出来的高度全给收藏区——收藏越多越该占地方。 */
#define UV_SETUP_CARD_H  404.0f

/* 卡片第二行："115200 · 8N1"。波特率 + 数据位 + 校验位字母 + 停止位，
 * 与串口领域写惯的 8N1 / 7E2 一致；1.5 停止位写作 "1.5"（偶尔四个字符，
 * 但仍比"8 位数据 / 1.5 位停止 / 无校验"短得多）。 */
void uv_fav_summary(const cim_favorite *f, char *out, size_t cap) {
    int db = (f->data_bits >= 5 && f->data_bits <= 8) ? f->data_bits : 8;
    int sb = (f->stop_bits >= 0 && f->stop_bits <= 2) ? f->stop_bits : 0;
    snprintf(out, cap, "%d · %d%c%s", f->baud, db,
             uv_parity_code(uv_parity_value(f->parity)), k_stop_bits[sb]);
}

/* 描述里有多少个字符（UTF-8 码点，不是字节）。只用来判断"会不会被省略号截掉"，
 * 不需要精确，所以不引 ICU、不做归一化。 */
int uv_text_chars(const char *s) {
    int n = 0;
    for (; s && *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

/* 描述里有没有实际内容（全空白等于没写）。保存按钮的可用状态与回车提交共用。 */
bool uv_has_word(const char *s) {
    for (; s && *s; s++) if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return true;
    return false;
}

/* 把一张卡载入主页的四个字段。波特率顺手补进候选表，下拉才不会显示成"自定义…"。
 *
 * 同时记下"载入的就是这一组"：打开串口成功后据此把它提到最前（见 uv_port_start）。
 * 只记参数不记下标——下标会因为别处的增删而漂移，参数不会。 */
void uv_fav_apply(cui_ctx *ui, uv_page *p, const cim_favorite *f) {
    int db = 3;
    for (int i = 0; i < (int)(sizeof k_data_bits / sizeof k_data_bits[0]); i++)
        if (atoi(k_data_bits[i]) == f->data_bits) { db = i; break; }
    p->setup_baud.rate = f->baud;
    p->setup_baud.text[0] = 0;          /* 别让上次的自定义草稿盖住新速率 */
    uv_baud_intern(f->baud);
    /* 同步写"上次用过的速率"：主页每帧都会把预填值对齐到它（uv_setup_baud_sync），
     * 不写的话下一帧就被换回去了——载入收藏等于没载入。这和在下拉里亲手挑一档
     * 是同一件事（那里也是立刻写），语义一致。 */
    cim_config_set_baud_last(f->baud);
    p->setup_data_bits = db;
    p->setup_stop_bits = f->stop_bits;
    p->setup_parity = f->parity;
    p->fav_loaded = true;
    p->fav_loaded_cfg = *f;
    cui_toast(ui, "已载入收藏", .description = f->desc, .duration = 3);
}

/* 保存对话框里的"保存"：去掉首尾空白再存——回车提交常常顺手带一个空格，
 * 只有空格的名字也不该存成一张点不开名的卡。成功返回 true（描述留在 fav_desc
 * 里，给调用点的轻提示用；下次打开对话框时统一清空）。 */
bool uv_fav_save(uv_page *p) {
    char desc[CIM_CONFIG_FAVORITE_DESC_CAP];
    snprintf(desc, sizeof desc, "%s", p->fav_desc);
    char *s = desc;
    while (*s == ' ' || *s == '\t') s++;
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t')) s[--len] = 0;
    if (!len) return false;

    cim_favorite f;
    memset(&f, 0, sizeof f);
    snprintf(f.desc, sizeof f.desc, "%s", s);
    f.baud = uv_baud_rate(&p->setup_baud);
    f.data_bits = atoi(k_data_bits[p->setup_data_bits]);
    f.stop_bits = p->setup_stop_bits;
    f.parity = p->setup_parity;
    if (!cim_config_favorite_add(&f)) return false;
    snprintf(p->fav_desc, sizeof p->fav_desc, "%s", f.desc);   /* 提示里用去空白后的版本 */
    return true;
}

/* 描述输入气泡。**必须紧跟星标按钮构建**：cui_popover 的锚点是"上一个组件"，
 * 隔到收藏区之后调用就会锚到卡片上，弹出位置跑到下面去。
 *
 * 气泡内容是浮层根节点，不受外面滚动区的裁剪影响；回车等同"保存"。
 *
 * 返回值：0 = 没动作，1 = 已保存，2 = 取消。**关气泡与轻提示都留给调用点**：
 * 气泡内部已经把自己的 id 压进了作用域，在里面 cui_popover_close 同一个字符串
 * 会算成另一个 id，气泡就关不掉了（实测点了保存还留在原地）。 */
int uv_fav_dialog(cui_ctx *ui, uv_page *p) {
    int act = 0;
    char line[64];
    uv_format_line(&p->setup_baud, p->setup_data_bits, p->setup_stop_bits,
                   p->setup_parity, line, sizeof line);
    cui_popover(ui, UV_FAV_DLG_ID, .placement = CUI_PLACE_BOTTOM_START, .width = 300) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                cui_text(ui, "收藏当前配置", .size = 13, .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            int r = cui_input(ui, UV_FAV_TEXT_ID, p->fav_desc, sizeof p->fav_desc,
                              .placeholder = "写一句描述，例如「设备 A 调试口」",
                              .autofocus = p->fav_focus, .clearable = true);
            p->fav_focus = false;       /* 只在打开那一帧抢焦点 */
            bool ok = uv_has_word(p->fav_desc);
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT,
                    .justify = CUI_JUSTIFY_END, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "取消", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM))
                    act = 2;
                if (cui_button(ui, "保存", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = !ok) ||
                    ((r & CUI_SUBMITTED) && ok)) {
                    if (uv_fav_save(p)) act = 1;
                }
            }
        }
    }
    return act;
}

/* 一张收藏卡：两行文字 + 右上角的 x。
 *
 * 版式照 cui_ai.c 的 cui_prompt_suggestions_ex：去掉了左边的图标，中间两行
 * （描述 / 参数摘要），右上角一个只带提示的 x（删除）。悬停上浮、按下回弹由
 * cui_card 的 hoverable 负责——和那些建议卡是同一套手感。
 *
 * x 的点击判定交给按钮自己：卡片在拿到 pressed 之前就返回了 clicked，
 * 按在 x 上时 pressed 是按钮，卡片这一帧不算被点（实测两件事不会同时发生，
 * 这里仍加一道 fav_delete 守卫，避免万一删掉又载入）。 */
void uv_fav_card(cui_ctx *ui, uv_page *p, int index, const cim_favorite *f) {
    char summary[48];
    uv_fav_summary(f, summary, sizeof summary);
    char cid[40];
    snprintf(cid, sizeof cid, "uart.setup.fav.%d", index);

    cui_card_opts co;
    memset(&co, 0, sizeof co);
    co.id = cid;
    co.width = CUI_FILL;
    co.dir = CUI_ROW;
    co.align = CUI_ALIGN_START;
    co.gap = 6;
    co.pad_x = 6;
    co.pad_y = 3;
    co.radius = 8;               /* 紧凑网格：比主题的 18 收一大圈，别让圆角吃掉内容 */
    co.hoverable = true;
    /* 卡片在滚动区里：上浮 2 点会被裁剪，看起来像上边框被切了一刀。
     * 悬停反馈改由阴影与边框承担（elevation_alpha 仍随 hover 走）。 */
    co.no_lift = true;
    bool clicked = cui_card_begin(ui, &co);
    /* 每张卡一个作用域：x 的 id 是「图标 + 提示」，不隔开的话五张卡的 x 算同一个
     * 控件（实测点第一张的 x，删掉的是最后一张——点击被最后绘制的那个消费了）。 */
    cui_push_id(ui, cid);
    /* 卡片宽度随窗口变，长描述会被省略号截掉——被截掉的可能正是区分两张卡的那半句。
     * 挂一条完整提示（短描述不挂，免得每次悬停都弹出与卡上一模一样的字）。 */
    if (uv_text_chars(f->desc) > 18) {
        char tip[CIM_CONFIG_FAVORITE_DESC_CAP + 56];
        snprintf(tip, sizeof tip, "%s\n%s", f->desc, summary);
        cui_tooltip(ui, tip);
    }
    {
        /* 两行文字的行高默认 1.45，12/11 号在卡片里各占 22 点——上下留白全靠行框
         * 撑着，卡片看上去很"松"。收到 1.15：字形本身约 1.0，还有一点呼吸。 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 0) {
            cui_text(ui, f->desc, .width = CUI_FILL, .size = 12, .line_height = 1.15f,
                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);
            cui_text(ui, summary, .width = CUI_FILL, .size = 11, .line_height = 1.15f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
        if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .pad = 2,
                            .variant = CUI_BUTTON_GHOST, .tooltip = "删除"))
            p->fav_delete = index;
    }
    cui_pop_id(ui);
    cui_card_end(ui);

    if (clicked && p->fav_delete != index) uv_fav_apply(ui, p, f);
}

/* 卡片区：标题行 + 自适应网格（放不下就换行，超出高度自己滚）。
 * 点 x 的删除推迟到整片画完之后：一边遍历一边改表，下标的含义会当场变掉。 */
void uv_favorites(cui_ctx *ui, uv_page *p) {
    int n = cim_config_favorite_count();

    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, "收藏", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        if (n > 0) {
            char cnt[16];
            snprintf(cnt, sizeof cnt, "%d", n);
            cui_text(ui, cnt, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
        cui_spacer(ui);
        if (n > 0)
            cui_text(ui, "点击卡片载入参数", .size = 11,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    }

    p->fav_delete = -1;
    cui_scroll(ui, .id = "uart.setup.favs", .width = CUI_FILL, .height = CUI_FILL) {
        if (n <= 0) {
            cui_text(ui, "还没有收藏。点「打开串口」左边的星标，可以把当前参数存成一张卡片。",
                     .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
        } else {
            /* min_column_width：窄窗口一列、宽窗口最多五列；卡片自己填满列宽 */
            cui_box(ui, .width = CUI_FILL, .dir = CUI_GRID, .columns = 5,
                    .min_column_width = 180, .gap = 6) {
                for (int i = 0; i < n; i++) {
                    const cim_favorite *f = cim_config_favorite_at(i);
                    if (f) uv_fav_card(ui, p, i, f);
                }
            }
        }
    }

    if (p->fav_delete >= 0) {
        if (cim_config_favorite_remove(p->fav_delete))
            cui_toast(ui, "已删除收藏", .duration = 2);
        p->fav_delete = -1;
    }
}

void uv_draw_setup(cui_ctx *ui, uv_page *p) {
    /* 先对齐预填的波特率：别的实例可能刚连上设备/改了速率，本帧就要显示新值。
     * 每帧一次是两次字段读 + 一次哈希，比"记一个标志等谁清"简单也不出错。 */
    uv_setup_baud_sync(ui, p);

    int n = uv_port_choices(p, NULL);
    if (p->setup_port < 0 && n > 0) p->setup_port = 0;
    if (p->setup_port >= n) p->setup_port = n > 0 ? 0 : -1;
    bool no_port = n <= 0;
    int free_slot = -1;
    for (int i = 0; i < UV_MAX_PORTS; i++) if (!p->slots[i].used) { free_slot = i; break; }

    /* 主页是标签条上的第一页，标签上没有 x（no_close）：任何时候都关不掉，
     * Ctrl+W 也不会把它收起来——它是"再打开一路串口"的唯一入口。
     *
     * 纵向分两段：卡片按自然高度、收藏吃剩下。上段被拖矮（或窗口只有最小高度）
     * 时两段都放不下，所以各自套一层滚动区：宁可滚一下，也要让"打开串口"够得着
     * ——那是这一页唯一的入口，被裁掉就等于没法用。
     *
     * 高度用**上一帧**的容器矩形算（和分隔条同一套做法）：容器高度由外层给，
     * 比"卡片高 + 收藏高"推算稳；首帧拿不到就按视口估一次，下一帧即修正。 */
    float avail = cui_get_rect(ui, cui_make_id(ui, UV_SETUP_PAGE_ID)).h;
    if (avail <= 0) avail = cui_viewport_size(ui).y - 80.0f;
    float inner = avail - 40.0f;                 /* 上下各 20 点内边距 */
    float top_h = inner - UV_FAV_MIN_H - 12.0f;  /* 12 是两段之间的间距 */
    if (top_h > UV_SETUP_CARD_H) top_h = UV_SETUP_CARD_H;
    if (top_h < 96.0f) top_h = 96.0f;            /* 卡片区再挤也留一行半 */

    cui_column(ui, .id = UV_SETUP_PAGE_ID, .width = CUI_FILL, .height = CUI_FILL,
               .pad = 20, .gap = 12) {
        cui_scroll(ui, .id = "uart.setup.card", .width = CUI_FILL, .height = CUI_PX(top_h)) {
            cui_column(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                cui_card(ui, .width = CUI_FILL, .max_width = 380, .pad = 18, .gap = 12) {
                    /* 标题行：图标 + 两行文字 + 右侧刷新 */
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_PX(40), .height = CUI_PX(40),
                                   .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER,
                                   .bg = CUI_COLOR_ACCENT_SUBTLE, .radius = 10) {
                            cui_icon(ui, CUI_CODICON_PLUG, 20, CUI_COLOR_ACCENT);
                        }
                        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                            cui_text(ui, "串口连接", .size = 15, .color = CUI_COLOR_FOREGROUND);
                            cui_text(ui, "选择设备与通信参数后打开", .size = 12,
                                     .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                        }
                        if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                            .tooltip = "重新枚举串口设备")) {
                            uv_refresh_ports(p, true);
                        }
                    }

                    cui_separator(ui);

                    if (no_port) {
                        cui_text(ui, "未发现串口设备", .width = CUI_FILL, .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_text(ui, "接上设备后会自动出现在这里；也可以点右上角的刷新重新枚举。",
                                 .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                    } else {
                        uv_field(ui, "串口设备", "uart.setup.port", p->choices, n, &p->setup_port, false);
                        /* 首页改波特率也算"用了一次这个速率"：下次打开（哪怕换了设备）就照它来，
                         * 别的实例的主页也跟着变。只有真提交了才记，展开又收起不会写盘。 */
                        if (uv_baud_field(ui, "波特率", UV_SETUP_BAUD_ID, &p->setup_baud, false))
                            cim_config_set_baud_last(uv_baud_rate(&p->setup_baud));
                        uv_field(ui, "数据位", "uart.setup.data_bits", k_data_bits,
                                 (int)(sizeof k_data_bits / sizeof k_data_bits[0]), &p->setup_data_bits, false);
                        uv_field(ui, "停止位", "uart.setup.stop_bits", k_stop_bits,
                                 (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]), &p->setup_stop_bits, false);
                        uv_field(ui, "校验位", "uart.setup.parity", k_parities,
                                 (int)(sizeof k_parities / sizeof k_parities[0]), &p->setup_parity, false);
                    }

                    /* 星标 + 打开串口：收藏是"打开"的辅助动作，摆在它左边、
                     * 同一行里，不抢主按钮的宽度。 */
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        if (cui_icon_button(ui, CUI_ICON_STAR, .size = CUI_SIZE_MD,
                                            .variant = CUI_BUTTON_OUTLINE,
                                            .tooltip = "收藏当前参数\n把这一组速率与格式存成卡片")) {
                            p->fav_desc[0] = 0;
                            p->fav_focus = true;
                            cui_popover_toggle(ui, UV_FAV_DLG_ID);
                        }
                        /* 紧跟着星标：气泡的锚点就是它。关闭与提示写在这里——
                         * 气泡自己的 id 作用域里 close 不到它。 */
                        int fav_act = uv_fav_dialog(ui, p);
                        if (fav_act) {
                            cui_popover_close(ui, UV_FAV_DLG_ID);
                            if (fav_act == 1)
                                cui_toast(ui, "已收藏", .description = p->fav_desc, .duration = 3);
                        }

                        if (cui_button(ui, "打开串口", .variant = CUI_BUTTON_PRIMARY,
                                       .icon = CUI_CODICON_PLUG, .width = CUI_FILL,
                                       .disabled = no_port || free_slot < 0)) {
                            uv_port_start(ui, p);
                        }
                    }
                }
            }
        }

        uv_favorites(ui, p);
    }
}
