# 公开 API 地图（CUI 1.5.0 / 本项目裁剪版）

头文件：`cui/include/cui/cui.h`（5374 行）、`cui/include/cui/cui_app.h`、`cui/include/cui/cui_icons.h`、
`cui/include/cui/cui_render.h`、`cui/include/cui/cui_wintext.h`。
行号对应当前仓库，升级 CUI 后需重新核对。**凡是标了「内部」的接口不在公开头里**，
见 `internals.md`。

---

## 1. 上下文与帧（cui.h:140）

```c
cui_ctx *cui_create(const cui_ctx_desc *desc);
void     cui_destroy(cui_ctx *ui);
void     cui_set_viewport(cui_ctx *ui, float w, float h, float scale);
void     cui_begin_frame(cui_ctx *ui, float dt);
void     cui_end_frame(cui_ctx *ui);
uint64_t cui_frame_count(cui_ctx *ui);
float    cui_delta_time(cui_ctx *ui);
double   cui_time(cui_ctx *ui);
```

- 一帧 = `begin_frame` →（建节点树）→ `end_frame`。`end_frame` 内部依次：
  闭合未关闭容器 → `cui__layout` → `cui__paint` → 清理每帧输入 → 状态 GC。
- **组件只在 begin/end 之间调用**，绝不能在 `end_frame` 之后建节点。
- `ui->vw` / `ui->vh` 是逻辑点视口；`ui->scale` 是 DPI 缩放。绘制坐标一律逻辑点，
  由绘制层乘 `scale`。
- 宿主用 `cui_app` 时不要自己调 `begin_frame`：`cui_app_frame` / `cui_app_run` 已包好。

## 2. 输入（cui.h:217）

平台层调用的注入接口（测试程序用它合成输入）：

```c
void cui_input_mouse_move(cui_ctx *ui, float x, float y);
void cui_input_mouse_button(cui_ctx *ui, cui_mouse_button b, bool down);
void cui_input_scroll(cui_ctx *ui, float dx, float dy);   /* 行单位；+dy = 向上滚 */
void cui_input_key(cui_ctx *ui, cui_key key, bool down, int mods);
void cui_input_text(cui_ctx *ui, const char *utf8);
```

组件读取：

```c
bool     cui_mouse_down(cui_ctx *ui, cui_mouse_button b);
bool     cui_mouse_clicked(cui_ctx *ui, cui_mouse_button b);
cui_vec2 cui_mouse_pos(cui_ctx *ui);
bool     cui_key_pressed(cui_ctx *ui, cui_key key);   /* 本帧按下（含重复） */
bool     cui_shortcut(cui_ctx *ui, int mods, cui_key key);
```

**时序是组件正确性的关键**（`cui_core.c:2380` 附近）：

| 量 | 含义 | 何时有效 |
|---|---|---|
| `ui->mdown[]` | 按住 | 直到抬起 |
| `ui->mpressed[]` / `ui->mreleased[]` | 本帧按下/抬起 | **`cui_end_frame` 末尾清空** |
| `ui->hot` | 指针下最顶层可交互项 | `begin_frame` 里由**上一帧**命中表算出 |

推论：
- 合成点击要在建树**之前**注入，否则本帧 `cui__interact` 看不到；
- 新出现的控件第一帧不可能 `hovered`，要先让它存在一帧；
- 自动化测试里移动指针后等 2~3 帧再按下。

## 3. 主题与颜色（cui.h:367）

```c
typedef struct cui_theme {
    cui_color colors[CUI_TOKEN_COUNT];
    float radius_control, radius_panel, radius_surface;   /* 10 / 14 / 18 */
    float control_sm, control_md, control_lg;             /* 30 / 36 / 44 */
    float text_xs, text_sm, text_body, text_lg;           /* 11 / 12 / 13 / 15 */
    float heading[4];                                     /* 36 / 28 / 22 / 17 */
    float motion;        /* 1 正常，0 减弱动效，>1 慢放 */
    float font_scale;    /* 用户文本缩放 */
} cui_theme;
```

颜色令牌（`cui_token`，`cui.h:101`）：

| 类别 | 令牌 |
|---|---|
| 背景层 | `BACKGROUND` `SURFACE` `SURFACE_RAISED` `SURFACE_MUTED` |
| 前景层 | `FOREGROUND` `TEXT_SECONDARY` `TEXT_MUTED` |
| 描边 | `BORDER` `BORDER_SUBTLE` `BORDER_STRONG` |
| 强调 | `ACCENT` `ACCENT_STRONG` `ACCENT_SUBTLE` `ACCENT_FOREGROUND` |
| 语义 | `SUCCESS` `WARNING` `DANGER` `INFO` |
| 控件 | `CONTROL_ON` `CONTROL_GLYPH` `CONTROL_TRACK` `CONTROL_TRACK_HOVER` `CONTROL_THUMB` `CONTROL_THUMB_ON` |
| 状态 | `HOVER` `ACTIVE` `FOCUS_RING` `SCRIM` |
| 图表 | `SERIES_1..6` |

**令牌的本质是个 4 字节常量**：`{ r = 枚举值, g = 0xC5, b = 0x1D, a = 0 }`
（`CUI_TOKEN_COLOR`）。`cui_color_of` / `cui__rgba` 之外的绘制函数都会先解析它。
自己写颜色比较时不要直接比 `r/g/b`，用 `cui__is_token` 或先 `cui_color_of`。

```c
#define CUI_C(ui, TOK) ((ui)->theme.colors[CUI_TOKEN_##TOK])   /* 内部，最常用 */
cui_color cui_color_of(cui_ctx *ui, cui_color c);   /* 解析令牌，幂等 */
cui_color cui_alpha(cui_color c, float m);          /* 只乘 alpha：a*m */
cui_color cui_mix(cui_color a, cui_color b, float t); /* OKLab、预乘 alpha */
cui_color cui_oklch(float l, float c, float h, float a);
```

`cui_alpha` 的 `m` 是 0..1 的倍数，不是绝对 alpha 值。常见写法：
`cui_alpha(CUI_C(ui, ACCENT), dark ? 0.30f : 0.12f)`。

主题切换：

```c
void cui_set_theme(cui_ctx *ui, cui_theme_mode mode);   /* 平滑过渡 */
cui_theme_mode cui_get_theme_mode(cui_ctx *ui);         /* 组件判明暗用 */
cui_theme *cui_theme_get(cui_ctx *ui);                  /* 直接改，下一帧生效 */
void cui_set_reduced_motion(cui_ctx *ui, bool reduced);
```

## 4. 字体与度量（cui.h:428）

```c
enum { CUI_FONT_BODY = 0, CUI_FONT_MEDIUM = 1, CUI_FONT_DISPLAY = 2,
       CUI_FONT_MONO = 3, CUI_FONT_ICONS = 4 };

cui_text_metrics cui_measure_text(cui_ctx *ui, cui_font font, float size,
                                  const char *text, int len);   /* len<0 = strlen */
```

`cui_text_metrics`：`width, height, ascent, descent, line_height`。
- `descent` 为负值；
- `line_height = max(size*1.45, ascent - descent)`（`cui_text.c:1334`）；
- `height = line_height * 行数`。

⚠️ **`height` 不是行框高**：1.45 是多行排版用的经验值，换字体可能与
`cui__font_line_height` 不一致。垂直居中的正确基准见 `text-rendering.md`。

`cui_font_load_system(ui, family, weight, mono)` 在同一次上下文里按
(家族, 字重, 等宽) **去重**：同参数重复调用返回同一个 ID，不会再新建 DirectWrite
对象。但首帧是真的加载，所以只在初始化或"真正要画"的作用域里取一次，别放在
每帧路径上（见 `SKILL.md`「帧内执行：资源与可见性」）。

## 5. 布局（cui.h:456）

尺寸：

```c
CUI_FIT          /* 由内容决定（默认） */
CUI_FILL         /* 增长填满；空间不足会被冻结到最小尺寸，见 layout-rules.md */
CUI_GROW(w)      /* 带权重的增长，多子项按权重分 */
CUI_PX(v)        /* 固定逻辑点 */
CUI_PCT(p)       /* 父内容尺寸的 0..100 */
```

容器选项 `cui_box`（`cui.h:478`）关键字段：

| 字段 | 语义 / 坑 |
|---|---|
| `id` | 只用于滚动状态、锚点等；普通容器可省（自动 id） |
| `dir` | `CUI_COLUMN`（默认）/`ROW`/`STACK`/`GRID` |
| `width/height` | 默认 `FIT`；**列会在水平方向拉伸子项** |
| `min_*/max_*` | 参与 `clamp`；`max_h` 是"防撑高"的常用手段 |
| `pad` `pad_x` `pad_y` `pad_top/right/bottom/left` | 可混用，具体字段优先 |
| `gap` | 子项间距（折行时也是行间距） |
| `columns` / `min_column_width` | 网格：固定列数 / 按最小列宽算列数 |
| `wrap` | 行放不下时换行 |
| `align` | 交叉轴：`DEFAULT` 时**列拉伸、行居中** |
| `justify` | 主轴分布：`START/CENTER/END/BETWEEN/AROUND` |
| `bg` `border` `border_color` `radius` | 背景与描边；`radius_tl..bl` 单角 |
| `elevation` | 阴影档位 |
| `scroll_x/scroll_y` | 直接把盒子变成滚动区域 |
| `clip` | 裁剪子项（不滚动） |
| `opacity` | 0 表示 1（不是透明！） |
| `direction` | 继承；`RTL` 镜像水平布局与内边距 |

入口：

```c
cui_id cui_box_begin(cui_ctx *ui, const cui_box *opts);
void   cui_box_end(cui_ctx *ui);
cui_id cui_row_begin / cui_column_begin(...);
void   cui_spacer(cui_ctx *ui);     /* 弹性占位，吃掉剩余空间 */
void   cui_gap(cui_ctx *ui, float size);
void   cui_separator(cui_ctx *ui);  /* 跟随父方向的 1 点细线 */
```

滚动（`cui.h:532`）：

```c
typedef struct cui_scroll_opts {
    int _; const char *id;
    cui_size width, height;   /* height 为 FIT 时自动变 FILL */
    bool horizontal;          /* 同时支持横向 */
    float pad, gap;
    bool fade_edges;          /* 边缘渐隐（需要 fade_color 或最近不透明底色） */
    cui_color fade_color;
} cui_scroll_opts;

void cui_scroll_begin(cui_ctx *ui, const cui_scroll_opts *o);
void cui_scroll_end(cui_ctx *ui);
void cui_scroll_to(cui_ctx *ui, const char *scroll_id, float y);   /* 只设目标值 */
void cui_scroll_reveal(cui_ctx *ui, const char *scroll_id, cui_id row);
```

- `id` 必须与后续 `cui_scroll_to` 用的字符串**完全一致**（内部 `cui_make_id`）。
- `cui_scroll_to` 不做钳制，钳制发生在下一帧 `cui__scroll_begin_ex`（用**上一帧**的
  `content_h/view_h`）。所以首帧设偏移可能被当成 0，脚本化滚动要在第 2 帧之后再设。
- 滚轮步长 44 点/行；`Shift` 在 `horizontal` 时转横向。

分栏：`cui_split_begin(ui, id, &ratio, opts)` → `cui_split_next` → `cui_split_end`。
比例存在内部状态，拖动由框架处理（`cui_widgets.c` 的 `cui_split_begin`）。

## 6. 标识（cui.h:558）

```c
cui_id cui_make_id(cui_ctx *ui, const char *str);
void   cui_push_id(cui_ctx *ui, const char *str);
void   cui_push_id_int(cui_ctx *ui, int value);
void   cui_pop_id(cui_ctx *ui);
cui_rect cui_get_rect(cui_ctx *ui, cui_id id);   /* 最新布局 */
bool   cui_last_hovered(cui_ctx *ui);
void   cui_push_focus_scope(cui_ctx *ui, cui_id id, bool active);
```

- id = `hash(字符串, 当前 id 作用域种子)`。**标签参与 id**，所以同名即同身份。
- `cui_make_id` 识别 `###`：`"标签###稳定id"` 只用 `###` 之后的部分（`cui_core.c:1052`）。
  `cui__display_len` 识别 `##`（含 `###`），只把前半段当可见文本（`cui_core.c:425`）。
- 惯例：
  - 同一分区包 `cui_id_scope(ui, "分区名") { ... }`（宏，等于 push/pop）；
  - 循环用 `cui_push_id_int(ui, i)`；
  - 组件实例用 `opts.id` 派生所有子 id——多实例必须不同，否则共用状态。

## 7. 文本（cui.h:581）

```c
void cui_text_ex(cui_ctx *ui, const char *text, const cui_text_opts *o);
void cui_textf(cui_ctx *ui, const char *fmt, ...);
void cui_heading(ui, text, level);  /* 1..4 */
void cui_label / cui_secondary / cui_muted / cui_code / cui_kbd / cui_icon;
bool cui_link(cui_ctx *ui, const char *text);
```

`cui_text_opts`：`font`（默认 BODY）、`size`（默认 `text_body`）、`color`、`align`、
`nowrap`（单行 + 省略号）、`tabular`（等宽数字）、`width`、`line_height`（倍数，默认 1.45）、
`direction`。

文本控件会自动参与布局：`FIT` 宽高、`nowrap` 时 `min_w` 很大，别塞进窄容器。

## 8. 内置组件索引（按行号）

不需要自己写时优先复用；它们也是最好的实现参考。

| 区间 | 内容 |
|---|---|
| 612–650 | 按钮 `cui_button_ex`（6 variant / 3 size / icon / loading / color） |
| 652–678 | 复选、开关、单选、滑块、评分、chip |
| 680–724 | 输入框、搜索、文本域、数字框 |
| 726–774 | select、日期选择、日历、取色器 |
| 750–775 | 导航：`cui_tabs_ex`、`cui_segmented_ex`、**`cui_nav_item_ex`**、`cui_nav_section` |
| 776–904 | 气泡浮层、菜单、右键菜单、tooltip、对话框、sheet、toast、alert |
| 905–1020 | 进度、spinner、skeleton、badge、avatar、empty state、metric、meter |
| 1021–1205 | 卡片、分栏、tab 条、列表项、虚拟列表、表格、图表、图像、canvas |
| 1207–1295 | 命令面板、radio cards、tag input、OTP、按钮组、copy/hold 按钮 |
| 1296–1408 | 密码强度、时间线、重排、进度环、split button、状态按钮、reactions |
| 1409–1676 | 数据网格（data grid） |
| 1677–1921 | 代码编辑器、diff 查看器、Markdown 视图 |
| 1922–2041 | 会话/聊天、评论、轮播 |
| 2043–2262 | 更多图表（radar、funnel、sankey、treemap、candlestick…） |
| 2263–2395 | 动效与文字效果（shimmer、typewriter、number roll…） |
| 2396–4826 | AI 界面、语音、规划、折叠展开、采集、更多输入、应用外壳（菜单栏/工具栏/状态栏/标签页）、开发者工具、仪表——用到再按行号翻 |
| 4827–5001 | 画布与工具条、格式栏、实时光标、结果卡片 |

最常用的两个内部片段（不在公开头，见 `internals.md`）：

```c
void cui__label_text(cui_ctx *ui, const char *label, cui_font font, float size, cui_color color);
void cui__icon_node(cui_ctx *ui, const char *icon, float size, cui_color color);
```

两个"少用但救命"的选项组（做只读预览、紧凑行时用）：

- `cui_input_ex` 的 `.font / .color / .background / .height`：字体可传 `lv_font_load` 拿到的
  等宽字体（`cui_logview_mono_font(ui)`），字色/底色为 `alpha=0` 时回退主题；`.height`
  对单行也生效，用来和右侧 30 点高的按钮/取色器对齐。改颜色下一帧就生效，可以直接
  拿输入框当"所见即所得"的预览。
- `cui_color_picker_ex(ui, id, &c, &(cui_color_picker_opts){ .size = CUI_SIZE_SM,
  .compact = true, .allow_clear = true })`：`compact` 只画色块不写字（一行里塞两个也不挤），
  `allow_clear` 在预设色板末尾加一个**透明网格**格（悬停有提示，点它把 `alpha` 清成 0、
  rgb 保留），`size` 决定触发器与弹层锚点高度。返回 true 表示颜色变了。
  `alpha == 0` 时触发器和预设项都自动画成棋盘格——纯透明不能画成任何一种纯色，
  否则会被读成某个色号；透明态的业务含义仍由调用方决定（例如"没有背景"）。

- `cui_group(ui, CUI_SIZE_SM) { … }`：把一个圆角矩形借给里面几个紧凑控件（外框与
  `cui_toggle_group` 相同：SURFACE 底、1 点边框、3 点内边距、成员间隔 2 点，整组高
  等于该 size 的控件高）。组内取色器会自动收成贴边色块、不画自己的边框底色，所以
  "前景 + 背景"这类成对颜色能看起来是一个控件。按钮不进这个组，用 `cui_button_group`。

- `cui_menu_submenu(ui, label, .width = …) { … }`：菜单里的二级项，右边自带箭头。
  指针悬停（或右方向键）就展开，不用先点；子菜单面板本身是一个菜单，既能放
  `cui_menu_item`，也能放分段控件、色板这类普通控件——点它们只会改状态，不会
  把父菜单关掉。父菜单关了子菜单跟着关。Esc 只收子菜单；指针停在那一行上时
  按过 Esc 就不再自动弹，直到指针离开。

- `cui_reorder_begin(ui, id, order, n, .gap =, .row_gap =, .pad =, .pad_left =, .pad_right =)`：
  可重排列表的行外壳尺寸全在列表这层给，0 表示默认（10 / 6 / 10 / 14 / 8）。一行全是
  30 点高的表单控件时按默认会显得空，压成 `.gap = 6, .pad = 6, .pad_left = 10,
  .pad_right = 4` 行高就从 50 降到 42（见 `src/lexer_settings.c` 的规则列表）。

- `cui_popover_ex` 之外的 `cui_popover_opts.plain`：不画浮层面板（背景/边框/圆角/
  阴影/内边距全交给内容）。当浮层里**只放一个自带边框的控件**（`cui_scrub`、
  单个输入框之类）时用它：默认面板会给内容再套一层框，两层圆角对不齐，边上多一圈。
  需要 padding 的普通气泡不要开它。

- `cui_popover_opts` 另外两个给"自制菜单"用的字段：`.menu = true` 让上下方向键在
  `cui_menu_item` 之间移动高亮、回车激活（默认 10 点的行距也改成 0，和 `cui_menu`
  一致，不然几行之间会显得散）；`.width` 留 0 时面板按内容自适应，`.min_width`
  兜住下限。菜单行是 `CUI_FILL`，所以宽度实际由最宽的一项 + `min_width` 决定，
  加更长的项不用改宽度。

## 9. 自定义绘制（cui.h:5002）

```c
void cui_draw_rect(ui, cui_rect r, cui_corners radius, cui_color fill);
void cui_draw_rect_border(ui, r, radius, fill, border, border_w);
void cui_draw_rect_gradient(ui, r, radius, top, bottom);
void cui_draw_shadow(ui, r, radius, blur, spread, cui_vec2 offset, color);
void cui_draw_line(ui, cui_vec2 a, cui_vec2 b, float thickness, color);
void cui_draw_polyline(ui, const cui_vec2 *pts, int n, float t, color, bool closed);
void cui_draw_polygon(ui, const cui_vec2 *pts, int n, color);   /* 凸多边形 */
void cui_draw_circle(ui, cui_vec2 c, float radius, color);
void cui_draw_arc(ui, c, radius, a0, a1, thickness, color);
void cui_draw_text(ui, cui_font font, float size, cui_vec2 pos, color, const char *text, int len);
void cui_draw_icon(ui, const char *icon, cui_rect r, float size, color);
void cui_draw_image(ui, cui_texture tex, cui_rect r, cui_rect uv, radius, tint);
void cui_draw_emoji(ui, const char *utf8, int len, cui_rect r);
```

- `cui_corners` 是四角结构，`CUI_CORNERS(r)` 生成四角同值。
- `cui_draw_text` 的 `pos` 是**行顶左端**，`len < 0` 表示 `strlen`。
- `cui_draw_icon` 在 `r` 内居中绘制 `size` 见方的图标（`cui_text.c:2297`）。
- 这些函数只能在 `paint` 回调或组件函数内调用（本质是往当前帧绘制列表追加）。
- 裁剪由外层节点 `CUI_NF_CLIP` / 滚动区自动施加，绘制函数不接收 clip 参数。

## 10. 具名参数宏（cui.h:5131）

```c
#define CUI__OPTS(type, ...) (&(type){ ._ = 0, __VA_ARGS__ })
#define CUI__SCOPE(begin, end) for (int CUI__V = ...; !CUI__V; CUI__V = 1, (end))
```

所以每个 opts 结构体第一个字段必须是 `int _;`，且只能用于 C 复合字面量
（C++ 下 `CUI__LIT` 展开为 `T`，靠聚合初始化）。

容器宏：`cui_box / cui_row / cui_column / cui_card / cui_scroll / cui_split /
cui_id_scope / cui_disabled_scope / cui_focus_scope`。
控件宏：`cui_text / cui_button / cui_input / ...`，一律 `xxx(ui, ..., .field = v)`。

自定义组件照抄这个模式：

```c
#define cui_sidenav(ui, entries, count, ...) \
    cui_sidenav_ex((ui), (entries), (count), CUI__OPTS(cui_sidenav_opts, __VA_ARGS__))
```

## 11. 原生窗口消息（cui_app.h）

窗口过程只把后端**没处理**的消息交给用户登记项，其余（鼠标、键盘、绘制、
主题、DPI、IME 等）照旧由 CUI 消费。热路径代价是一次整数比较，没登记时连表
都不看。

```c
typedef bool (*cui_app_msg_fn)(void *user, unsigned int msg,
                               uintptr_t wparam, uintptr_t lparam, intptr_t *result);
#define CUI_APP_MSG_MAX 8
bool cui_app_register_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn, void *user);
void cui_app_unregister_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn);
```

- 回调在事件循环线程、两帧之间同步执行；返回 `true` = 已处理，`*result` 即消息
  结果（`false` 时继续走 `DefWindowProc`）。
- 同一 `(msg, fn)` 重复登记只更新 `user`；表满返回 `false`。
- 只在 win32 后端派发；其他后端登记成功但永远不会被调用。
- 本工程唯一的用户是串口页（`uv_device_msg`，`WM_DEVICECHANGE` +
  `WM_POWERBROADCAST`），见 `src/uartview.c` 的 `uartview_page_watch_devices`。
