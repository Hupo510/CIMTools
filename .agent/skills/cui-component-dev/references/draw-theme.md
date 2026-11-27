# 绘制与主题

## 1. `paint` 回调

```c
typedef void (*cui__paint_fn)(cui_ctx *ui, struct cui_node *n, void *data);
n->paint = my_paint;
n->paint_data = cui__frame_alloc(ui, sizeof(my_data));   /* 必须帧分配 */
```

- 回调在 `cui_end_frame` 的绘制阶段执行，**晚于组件函数返回**；
  `paint_data` 若指向栈变量就是野指针（典型症状：随机色块、偶发崩溃）。
- 默认在**背景之后、子节点之前**执行；需要盖住子节点就加 `CUI_NF_PAINT_AFTER`。
- `n->rect` 已由布局算好，可直接用；不要在这里改布局字段（改了也不会重排）。
- 只受**祖先**裁剪约束：节点自身的 `CLIP` 要到子节点阶段才压栈，不裁剪自己的
  paint。画的几何要自己保证落在 `rect` 内。

什么时候用 `paint` 而不是"再建一个文本/矩形节点"：

| 用 `paint` | 用子节点 |
|---|---|
| 装饰性几何（分隔线、进度弧、点阵、渐变） | 需要参与布局与命中 |
| 位置要按插值因子实时算（跟随 `t`） | 固定内容（图标、标签） |
| 一个节点里画多层（底 + 内容 + 覆盖） | 每个元素要单独被 Tab/点击 |

## 2. 颜色令牌

只用 `CUI_C(ui, TOKEN)`。令牌的物理表示是 `{r = 枚举值, g = 0xC5, b = 0x1D, a = 0}`，
所有公开绘制函数都会先 `cui_color_of` 解析；自己比较颜色时必须先解析，
否则"同一个颜色"会有两种字节表示。

| 令牌 | 语义 | 使用建议 |
|---|---|---|
| `BACKGROUND` | 窗口底 | 页面背景 |
| `SURFACE` | 卡片/面板底 | 侧栏、卡片 |
| `SURFACE_RAISED` | 抬升表面 | 弹层、悬浮卡 |
| `SURFACE_MUTED` | 弱化表面 | 次级区块、表头 |
| `FOREGROUND` | 主文本 | 标题、正文 |
| `TEXT_SECONDARY` | 次文本 | 说明、未选中项 |
| `TEXT_MUTED` | 弱文本 | 分组标题、占位符 |
| `BORDER` / `BORDER_SUBTLE` / `BORDER_STRONG` | 描边三档 | 分割线用 `SUBTLE` 或 `BORDER` |
| `ACCENT` | 强调色（随用户选择变） | 选中、进度、拖拽高亮 |
| `ACCENT_STRONG` | 更深一档 | 文字压在浅强调底上 |
| `ACCENT_SUBTLE` | 强调底（低 alpha） | 选中底；**深色下只有 13% alpha，常不够** |
| `ACCENT_FOREGROUND` | 强调底上的文字 | 实心按钮文字 |
| `SUCCESS/WARNING/DANGER/INFO` | 语义色 | 徽标、状态点 |
| `HOVER` | 前景 5% alpha | 行悬停底 |
| `ACTIVE` | 前景更高 alpha | 按下底 |
| `FOCUS_RING` | 焦点环（强调与背景混合） | 键盘焦点 |
| `SCRIM` | 遮罩 | 模态背景 |

经验值（本项目实测）：

```c
/* 选中底：浅色 12%，深色 30%。用 ACCENT_SUBTLE 在深色下几乎看不见 */
cui_color sel = cui_alpha(CUI_C(ui, ACCENT), dark ? 0.30f : 0.12f);

/* 悬停底：直接用 HOVER（已经是 5% 前景），再乘 tween 值 */
n->bg = cui_alpha(CUI_C(ui, HOVER), st->hover);

/* 分隔线：BORDER_SUBTLE @ 0.5，柔和但可辨 */
cui_alpha(CUI_C(ui, BORDER_STRONG), 0.5f);
```

判明暗：`cui_get_theme_mode(ui) == CUI_THEME_DARK`（不要在绘制里读全局变量）。

## 3. 颜色运算

```c
cui_color cui_alpha(cui_color c, float m);       /* 只改 alpha：a * m */
cui_color cui_mix(cui_color a, cui_color b, float t);  /* OKLab 预乘插值 */
cui_color cui_oklch(float l, float c, float h, float a);
```

- `cui_alpha` 的 `m` 是倍数，不是绝对 alpha。
- `cui_mix` 在 OKLab 里插值，比 sRGB 线性插值更接近设计稿的"混色"，
  适合 hover 时把次要色向主色靠：
  `cui_mix(TEXT_SECONDARY, FOREGROUND, hover * 0.6f)`。
- 透明度叠加是**乘法链**：父节点 `opacity` × 绘制色 alpha × 变换 alpha。
  不要为了"变淡"去改令牌本身。

## 4. 圆角、间距、字号档位

圆角由主题推导，别硬编码：

```c
#define CUI__R_ITEM(ui)        CUI_MAX(6.0f, (ui)->theme.radius_panel - 6.0f)  /* 面板内行 */
#define CUI__R_CONTROL(ui, h)  CUI_MIN((ui)->theme.radius_control, (h) * 0.5f) /* 控件、胶囊 */
#define CUI__R_SMALL           6.0f                                            /* 行内小标记 */
CUI_CORNERS(r)                 /* 四角同值 */
```

字号取主题，并用 `cui__fs` 乘用户缩放：

```c
float size = cui__fs(ui, ui->theme.text_body);   /* 13 * font_scale */
/* text_xs 11 / text_sm 12 / text_body 13 / text_lg 15 */
/* heading[0..3] = 36 / 28 / 22 / 17 */
```

控件高度 `control_sm/md/lg = 30/36/44`，做行高与图标尺寸时可参考，
但组件自己的视觉节奏（例如侧栏折叠瓦片 56×58）可以另立一套常量，集中定义。

## 5. 绘制原语细节

| 函数 | 注意 |
|---|---|
| `cui_draw_rect` | `radius` 是四角结构；`w/h <= 0` 直接返回 |
| `cui_draw_rect_border` | 边框画在矩形内缘；`border_width` 为 0 等于只填充 |
| `cui_draw_rect_gradient` | 上下两色，用于边缘渐隐、受光面 |
| `cui_draw_shadow` | `offset.y` 正值向下；深色主题下阴影几乎不可见，别依赖它区分层级 |
| `cui_draw_line` | 端点坐标；粗线是四边形，斜线可能有 1px 台阶 |
| `cui_draw_arc` | **角度是弧度**，0 在 +x 轴，顺时针（y 向下）；`a1-a0` 为整圈时自动闭合 |
| `cui_draw_circle` | 实心圆，用于状态点、徽标底 |
| `cui_draw_text` | `pos` 是行顶（见 `text-rendering.md`） |
| `cui_draw_icon` | 在矩形内居中画 `size` 见方，颜色/尺寸独立于字体 |
| `cui_draw_image` | `uv` 是 0..1 归一化；`tint` 会与纹理相乘 |

图标名来自 `cui_icons.h` 的 `CUI_ICON_*`（Lucide 子集）。用之前先 grep 确认存在，
不要凭记忆写 `"message-square"` 这类字符串——图标字体按码点查表，拼错就是空白。

## 6. 焦点环

```c
void cui__draw_focus_ring(cui_ctx *ui, cui_rect r, cui_corners radius, float alpha);
```

标准用法（与 `cui_nav_item_ex` 一致）：

```c
st->focus = cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
if (st->focus > 0.01f) {
    float *fa = cui__frame_alloc(ui, sizeof *fa);
    *fa = st->focus;
    n->paint = paint_focus_ring;
    n->paint_data = fa;
    n->flags |= CUI_NF_PAINT_AFTER;
}
/* paint_focus_ring: cui__draw_focus_ring(ui, n->rect, n->radius, *(float*)data); */
```

- 焦点环画在**外层节点**上并 `PAINT_AFTER`，避免被行内子节点盖住；
- 用 `r.focus_visible` 而不是 `r.focused`：鼠标点击获得的焦点不显示环，
  只有键盘操作后才显示（与浏览器一致）；
- 环的颜色由 `FOCUS_RING` 令牌给，不要自己调 alpha。

## 7. 深色主题的两个坑

1. **低 alpha 的强调底会消失**：`ACCENT_SUBTLE` 深色只有 13% alpha，
   叠在深色面板上几乎无对比。选中/激活底一律走
   `cui_alpha(ACCENT, 0.30f)`（深色）。
2. **阴影不等于层级**：深色下阴影不可见，层级靠 `SURFACE_RAISED` 提亮与
   描边（`BORDER_SUBTLE`）表达。

验收方式：同一张截图分别在浅色/深色下拍，用
`measure_png.py bbox --color accent` 之类量选中底的像素差；
若差值 < 8/255，基本等于没画。

## 8. 抗锯齿与像素对齐

- 坐标是浮点，渲染器按 `ui->scale` 取整字形与线宽；**不要在组件里做 `floor/round`**，
  除非你明确要 1 物理像素线（例如拖拽分隔线）。
- 1 点宽的竖线放在整数 x 上最清晰；放在 `.5` 上会糊成两列半透明。
- 徽标、圆点这类小圆，直径取偶数更容易在两种 DPI 下都居中。
- 半透明叠半透明会出现"边缘发灰"，尽量让覆盖层只有一层 alpha。

## 9. 绘制自检清单

1. 颜色全部走令牌？有没有裸 `CUI_RGB`？
2. `paint_data` 是 `cui__frame_alloc` 吗？
3. 需要覆盖子节点的绘制加了 `CUI_NF_PAINT_AFTER` 吗？
4. 尺寸是逻辑点、没有手乘 `scale` 吧？（乘了会二次缩放）
5. 深色主题下对比度够吗？（量像素，不靠肉眼）
6. 焦点环用的是 `focus_visible` 吗？
7. 动画走 token 吗？`theme.motion = 0` 时会退化成瞬移，可接受吗？
