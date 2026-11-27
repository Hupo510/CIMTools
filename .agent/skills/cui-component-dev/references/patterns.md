# 组件模式库

每个模式都是"能直接抄的结构"，代码按 CUI 内部接口写。完整可编译版本见
`widget/cui_sidenav.c`（约 660 行）与 `widget/tests/test_sidenav.c`。

---

## 1. 可交互行：悬停 / 按下 / 焦点 / 选中

四套状态各自独立，互不覆盖：

```c
typedef struct { float hover, focus; cui_spring press; } row_state;

static bool row(cui_ctx *ui, cui_id id, const char *label, bool selected) {
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    row_state *st = cui_state(ui, id, sizeof *st);
    if (st->press.x == 0 && st->press.v == 0) st->press.x = 1;   /* 首帧初值 */

    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__spring(ui, &st->press, r.pressed ? CUI__PRESS_WIDE : 1.0f, CUI_SPRING_SNAPPY);

    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 10;
    n->w = CUI_FILL; n->h = CUI_PX(32);
    n->radius = CUI_CORNERS(CUI__R_ITEM(ui));
    n->scale = st->press.x;                       /* 0.98，像被按了一下 */
    if (selected)      n->bg = cui_alpha(CUI_C(ui, ACCENT), 0.12f);
    else if (st->hover > 0.01f) n->bg = cui_alpha(CUI_C(ui, HOVER), st->hover);
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);

    cui__open(ui, i);
      if (icon) cui__icon_node(ui, icon, 16, fg);
      int t = cui__text_node(ui, label, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), fg, false);
      ui->nodes[t].line_height = 1.3f;
      ui->nodes[t].w = CUI_FILL;
    cui__close(ui);

    /* 焦点环画在外层并 PAINT_AFTER，免得被行内子节点盖住 */
    if (st->focus > 0.01f) {
        float *fa = cui__frame_alloc(ui, sizeof *fa); *fa = st->focus;
        ui->nodes[i].paint = paint_focus_ring; ui->nodes[i].paint_data = fa;
        ui->nodes[i].flags |= CUI_NF_PAINT_AFTER;
    }
    return r.clicked;
}
```

要点：
- **背景色每帧重算**，不要只设一次（主题切换后不会更新）。
- 选中底优先于悬停底；两者叠加会发脏。
- `press` 初值必须补，否则首帧从 0 缩到 1 再弹回。

---

## 2. 自绘覆盖：贴边线 / 拖拽条 / 选中高亮

```c
static void paint_handle(cui_ctx *ui, cui_node *n, void *data) {
    float a = *(float *)data;                 /* 0..1 高亮强度 */
    cui_rect r = n->rect;
    if (r.w <= 0 || r.h <= 0) return;
    cui_draw_rect(ui, (cui_rect){ r.x, r.y, 1, r.h }, CUI_CORNERS(0),
                  CUI_C(ui, BORDER_SUBTLE));  /* 常驻分隔线 */
    if (a <= 0.01f) return;
    cui_draw_rect(ui, r, CUI_CORNERS(0), cui_alpha(CUI_C(ui, ACCENT), a));
}

n->paint = paint_handle;
n->paint_data = fa;                 /* frame_alloc */
n->flags |= CUI_NF_PAINT_AFTER;     /* 盖住邻居/子节点 */
```

高亮条铺满 `r.h`，与分隔线同起点：上下留缺口会让人以为"只有中间能拖"，
短窗口下也像被切了一截。

---

## 3. 计数徽标（1..99，100+ 显示 `99+`）

```c
int badge_text(char *buf, size_t cap, int badge) {
    if (badge <= 0 || cap == 0) { if (cap) buf[0] = 0; return 0; }
    int n = badge > 99 ? snprintf(buf, cap, "99+") : snprintf(buf, cap, "%d", badge);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}

/* 胶囊宽：至少和高度一样（圆形），文字多了自然变长 */
static float badge_w(cui_ctx *ui, float size, int bh, const char *t) {
    float tw = cui_measure_text(ui, CUI_FONT_MEDIUM, size, t, -1).width;
    float w = tw + bh * 0.62f;
    return w < bh ? bh : w;
}

/* 绘制：底 + 数字 */
cui_rect br = { cx - bw * 0.5f, cy - bh * 0.5f, bw, bh };
cui_draw_rect(ui, br, CUI_CORNERS(bh * 0.5f), CUI_C(ui, DANGER));
cui__draw_text_at(ui, CUI_FONT_MEDIUM, bh * 0.68f, br.x + br.w * 0.5f,
                  br.y + br.h * 0.5f, CUI__AT_CENTER, cui__rgba(255,255,255,255), t, true);
```

要点：
- 文字/底色对比要够：`DANGER` 上用纯白；
- 用 `cui__draw_text_at`（y = 中线），不要再手算 `(bh - m.height)/2`；
- `tabular = true` 让 `1`/`99+` 宽度稳定，避免徽标随数字跳动；
- 数字长度为 0 时**不画底**。

---

## 4. 双形态插值 + 滞回

```c
static float smooth(float t) { t = cui__clampf(t, 0, 1); return t * t * (3 - 2 * t); }

/* 宽度 → 0..1 */
float t = smooth((w - lo) / (hi - lo));

/* 所有几何都是 t 的线性插值 */
float item_h  = cui__lerp(58, 34, t);
float icon_sz = cui__lerp(22, 16, t);
float gap     = cui__lerp(6, 2, t);
float radius  = cui__lerp(12, 8, t);

/* 文本交叉淡入：两段门函数，不要用同一个 t */
float a_wide  = smooth_gate(t, 0.55f, 0.88f);
float a_short = 1.0f - smooth_gate(t, 0.12f, 0.45f);
```

`gate(t, a, b) = smooth((t - a) / (b - a))`。两段错开，中间有一段"两边都半透明"，
视觉上像文字在变形，而不是突然换字。

形态量化要带滞回，否则指针停在阈值上会来回跳：

```c
int mode_for_width(float w, float lo, float hi, int cur) {
    float mid = (lo + hi) * 0.5f;
    float half = (hi - lo) * 0.08f * 0.5f;        /* 8% 滞回带 */
    if (cur == EXPANDED) return w < mid - half ? COMPACT : EXPANDED;
    return w > mid + half ? EXPANDED : COMPACT;
}
```

---

## 5. 拖拽改尺寸：跟手 + 松手吸附

```c
/* ---- 必须在建节点之前：用的是上一帧命中矩形 ---- */
cui_interact hr = cui__interact(ui, handle_id, CUI_IF_DRAG);
if (hr.double_clicked) { st->mode = !st->mode; st->dragging = false; }

if (hr.active && ui->mdown[CUI_MOUSE_LEFT]) {
    if (!st->dragging) { st->dragging = true; st->drag_w = w; }
    st->drag_w = cui__clampf(ui->mx - panel_x, lo, hi);   /* 跟手，不插值 */
    st->mode = mode_for_width(st->drag_w, lo, hi, st->mode);
} else if (st->dragging) {
    st->dragging = false;                                  /* 松手：弹簧吸附到目标 */
}

float w = st->dragging ? st->drag_w
                       : cui__spring(ui, &st->width, st->mode ? hi : lo, CUI_SPRING_MORPH);
```

要点：
- 拖拽期间**不要**再跑弹簧，否则手感发黏（弹簧追一个每帧变的目标）；
- 松手后目标固定为"当前形态对应的极值"，让弹簧自己收尾；
- `ui->mx` 是逻辑点；面板左缘用 `cui__prev_rect(panel_id).x` 取；
- 拖拽条节点本身要 `CUI_IF_DRAG`，否则指针一离开 5 点宽的区域就断。

---

## 6. 分组标题：展开是标题，折叠是分隔线

```c
static void paint_section(cui_ctx *ui, cui_node *n, void *data) {
    sec_paint *p = data;
    cui_rect r = n->rect;
    float a_title = smooth_gate(p->t, 0.55f, 0.85f);
    if (a_title > 0.01f) {
        cui__draw_text_line(ui, CUI_FONT_MEDIUM, size, r.x + 8,
                            r.y + (r.h - fh) * 0.5f,   /* 或 draw_text_at */
                            cui_alpha(CUI_C(ui, TEXT_MUTED), a_title), p->title, p->len, false);
    }
    float a_line = 1.0f - a_title;
    if (a_line > 0.01f) {
        float lw = CUI_MIN(r.w * 0.5f, 24.0f);
        cui_draw_rect(ui, (cui_rect){ r.x + (r.w - lw) * 0.5f, r.y + r.h * 0.5f, lw, 1 },
                      CUI_CORNERS(0), cui_alpha(CUI_C(ui, BORDER_STRONG), 0.5f * a_line));
    }
}
```

折叠态的分隔线要**水平居中**在条目区（不是面板）：`r.x + (r.w - lw)/2`。
分组行高也参与插值（18 → 34），否则折叠时空白过多。

---

## 7. 内部滚动 + 自绘滚动条

问题：CUI 内置滚动条固定在滚动区右缘内侧 3~9 点（6/8 宽），
68 点宽的折叠栏里正好压在图标与徽标上，且**没有样式项可关**。

解法：把滚动区做宽 6 点，让内置条落在面板裁剪框之外；自己画一条贴边细条。

```c
/* 面板：裁剪 + 自绘回调（PAINT_AFTER 才会盖在条目上） */
pn->flags |= CUI_NF_CLIP | CUI_NF_PAINT_AFTER;
pp->scroll_id = cui_make_id(ui, scroll_id);   /* 绘制期要读滚动状态 */
pn->paint = paint_scrollbar; pn->paint_data = pp;

/* 滚动区比面板内宽多 6 点 */
cui_scroll_begin(ui, &(cui_scroll_opts){
    .id = scroll_id, .width = CUI_PX(w + 6.0f), .height = CUI_FILL, .gap = gap, .pad = 0,
});

/* 条目必须给显式宽度，不能再用 FILL 跟着"加宽的滚动区"走 */
n->w = CUI_PX(w - 12.0f);
```

```c
static void paint_scrollbar(cui_ctx *ui, cui_node *n, void *data) {
    panel_paint *p = data;
    cui_scroll_state *ss = cui_state(ui, p->scroll_id, sizeof *ss);
    float view = ss->view_h, content = ss->content_h;
    if (view < 12 || content <= view + 0.5f) return;     /* 首帧 / 装得下 */
    float alpha = 0.34f * ss->bar_t;                     /* 沿用 CUI 的淡入淡出 */
    if (alpha <= 0.01f) return;
    float thumb = CUI_MAX(28.0f, view * view / content);
    float pad = view > 36.0f ? 4.0f : 1.0f;          /* 上下留白，别顶到圆角 */
    float max_thumb = view - pad * 2.0f;
    if (max_thumb < 4.0f) max_thumb = view;          /* 视口极矮时兜底 */
    if (thumb > max_thumb) thumb = max_thumb;
    float track = view - pad * 2.0f - thumb;
    if (track < 0.0f) track = 0.0f;
    float k = cui__clampf(ss->y / (content - view), 0, 1);
    cui_draw_rect(ui, (cui_rect){ n->rect.x + n->rect.w - 3,      /* 贴右缘 */
                                  n->rect.y + pad + k * track, 3, thumb },
                  CUI_CORNERS(1.5f), cui_alpha(CUI_C(ui, FOREGROUND), alpha));
}
```

代价（要写进头文件）：细条**不可拖**。3 点宽的可拖命中带会把瓦片右缘的点击抢走，
不划算；滚动靠滚轮。若组件够宽（>= 120 点），也可以只在悬停时把命中带收窄到 8 点。

---

## 8. 徽标压图标右上角

折叠态瓦片 56 宽、图标 22 见方、徽标 15 高：

```c
/* 图标中心：瓦片中心 */
float icon_cx = r.x + r.w * 0.5f;
float icon_cy = r.y + 9 + icon_sz * 0.5f;

/* 徽标圆心：图标右上角再向外挪一点，避免遮住图形主体 */
float bx = icon_cx + icon_sz * 0.5f - bh * 0.10f;
float by = icon_cy - icon_sz * 0.5f + bh * 0.22f;
```

经验：
- 徽标**不要**严格贴图标外接框的角，会显得飘；向内 10%、向下 22% 更稳；
- 徽标超出瓦片时会被 `CLIP` 裁掉，先算 `bx + bw/2 <= r.x + r.w`；
- 展开态同一枚徽标改用"贴行右缘"：`x = r.x + r.w - pad - bw`，
  两个位置都从 `t` 插值，跨形态才不跳。

---

## 9. 多实例、id 作用域与纯函数外露

```c
bool cui_xxx_ex(cui_ctx *ui, ..., const cui_xxx_opts *o) {
    const char *id = (o && o->id) ? o->id : "#cui_xxx";
    cui_id base = cui_make_id(ui, id);

    xxx_state *st = cui_state(ui, base, sizeof *st);      /* 实例级状态 */

    cui_push_id(ui, id);                                  /* 内部标签不跨实例冲突 */
    for (int k = 0; k < count; k++) {
        char iid[96]; snprintf(iid, sizeof iid, "%s/%d", id, k);
        ... cui__node_new(ui, cui_make_id(ui, iid)) ...    /* 或 cui_push_id_int(ui,k) */
    }
    cui_pop_id(ui);
    ...
}
```

- 同一页面放两个实例而不给不同 `id` → 共用状态（宽度、选中、动画全联动）。
- 循环里的 `label` 若允许重复，必须用下标参与 id，或用 `"标签###k3"`。
- 把几何/阈值/格式化做成**不依赖 `cui_ctx` 的纯函数**并导出：
  `cui_xxx_measure(w)`、`cui_xxx_mode_for_width(...)`、`cui_xxx_badge_text(...)`。
  这样 `--selftest` 能覆盖它们，宿主也能预排版。

---

## 10. 键盘可达性与滚动跟随

- `cui__interact(..., CUI_IF_FOCUSABLE)` 自动把条目加入 Tab 顺序；
  Enter/Space 会产生 `r.clicked` + `r.keyboard_activate`。
- 方向键切换选中项时，让列表跟随：

```c
if (key_down) { sel = (sel + 1) % count; }
/* 条目 id 建完后，用上一帧矩形把选中项滚进视野 */
if (sel_changed) cui_scroll_to(ui, scroll_id, ...);     /* 或 */
cui_scroll_reveal(ui, scroll_id, item_id);              /* 最小幅度、更好 */
```

`cui_scroll_reveal` 用上一帧矩形计算，要求条目与滚动区都已有 `prev_rect`；
首帧无效果是正常的。

---

## 11. 反模式（都踩过）

| 反模式 | 后果 | 正解 |
|---|---|---|
| `paint_data` 指向局部变量 | 随机色块/崩溃 | `cui__frame_alloc` |
| 两套 `if (mode)` 几何 | 中间帧跳变、文字重叠 | 全部 `lerp(t)` |
| 用 `measure().height` 做垂直居中 | 偏下 1 点 | `fh` + `center_offset` |
| 条目用 `FILL` 跟着"加宽的滚动区" | 右缘被裁一半 | 显式宽度 |
| 只在首帧算背景色 | 切主题不更新 | 每帧重算 |
| 拖拽状态存在局部变量 | 松手后仍跟手 | 存 `cui_state` |
| 用 `hovered && mdown` 判拖拽 | 指针移出就断 | `CUI_IF_DRAG` + `r.active` |
| 组件内 `malloc` | 泄漏 | `cui__frame_alloc` / `cui_state` |
| 自绘后不加 `PAINT_AFTER` | 被条目盖住 | 按需加 |
| 直接写 `1<<n` 当标志位 | 升级 CUI 后错位 | 用 `CUI_NF_*` / `CUI_IF_*` |
| 手乘 `ui->scale` | 二次缩放、模糊 | 只用逻辑点 |
| 用原始 RGB 画选中态 | 深色主题下刺眼 | 令牌 + `cui_alpha` |
