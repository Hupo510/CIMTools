# 内部接口（cui_internal.h）

写自定义组件时真正用到的那一层。**所有 `cui__` 函数都属于内部 ABI**：
升级 CUI 时要重新核对，尤其是 `cui_node` 的字段顺序与 `cui_nav_item_ex` 附近。

## 0. 前置条件

```c
#include "cui_internal.h"     /* 会自己定义 CUI_BUILDING 并包含 cui/cui.h */
```

- 编译时：`/I cui/include /I cui/src /I cui/third_party`，并把组件 `.c` 与
  `cui/src/*.c`、`cui/src/render/*.c`、`cui/src/platform/*.c`、
  `cui/src/cui_dw_bridge.cpp` 一起编译（`CUI_WIN_TEXT` 构建必须带 C++ 桥接层）。
- 集成到 vcxproj：`AdditionalIncludeDirectories` 增加 `..\cui\src` 与 `..\widget`，
  并 `ClCompile` 加入组件源文件。
- 内部头不导出符号：**不要做 DLL 边界**，组件必须静态编进同一可执行文件。

## 1. 一帧的生命周期

```
cui_begin_frame(ui, dt)
  ├─ 交换命中表；由上一帧 hits 计算 ui->hot
  ├─ 清空节点计数、id 栈、parent 栈
  ├─ 建 #root（w=vw, h=vh, CLIP）
  └─ 你的组件函数在这里跑：cui__node_new / cui__interact / paint 赋值
cui_end_frame(ui)
  ├─ 关闭残留容器
  ├─ cui__layout：measure_w → resolve_w → measure_h → resolve_h → place（5 趟）
  ├─ cui__paint：逐节点写绘制列表，最后调你的 paint 回调
  ├─ 清空 mpressed/mreleased/滚轮/按键
  ├─ cui__state_gc（约 300 帧未访问的状态被释放）
  └─ 提交绘制数据给渲染器
```

关键结论：
- 节点树只在帧内有效，**帧结束后所有 `cui_node*` 都是野指针**。
- 布局在 `end_frame` 才跑，所以组件函数里读 `n->rect` 得到的是**上一步计算值或 0**；
  要"上一帧结果"请用 `cui__prev_rect`。
- paint 回调在 `end_frame` 的绘制阶段执行，晚于组件函数返回——**回调数据必须帧分配**。

## 2. `cui_node` 字段（`cui_internal.h:288`）

| 分组 | 字段 | 说明 |
|---|---|---|
| 树 | `id, parent, first, last, next` | 普通子链 |
| | `abs_first, abs_last, abs_anchor` | 绝对定位子链；`abs_anchor` 指定参照节点（-1=父） |
| | `child_count, flags` | |
| 布局输入 | `direction` | 文本/段落方向（`CUI_DIRECTION_*`），不是 `dir` |
| | `rtl` | 解析后的方向，布局与绘制都读它 |
| | `dir, align, justify, self_align` | 主轴/交叉轴；`self_align==0` 表示继承 |
| | `w, h` | `cui_size` |
| | `min_w, max_w, min_h, max_h` | |
| | `pad[4]` | **上、右、下、左**（不是 CSS 顺序！） |
| | `gap, columns, col_min, pref_hint` | |
| 文本 | `text, text_len, font, font_size, line_height, text_align, text_color` | `text` 由 `cui__text_node` 帧拷贝 |
| 样式 | `bg, border_color, border, radius, elevation, elevation_alpha` | |
| | `opacity, scale, tx, ty` | `opacity` 0 表示 1；`scale` 围绕中心 |
| 自绘 | `paint, paint_data` | `cui__paint_fn` |
| | `text_fx, text_fx_data` | 逐字形着色/位移 |
| 浮动 | `z, anchor, placement, offset, fx, fy, fpos, root_index` | 由 `cui__float_begin` 设置 |
| 滚动 | `scroll_x, scroll_y` | 绘制时的偏移，由滚动区每帧写 |
| 计算值 | `pref_w, pref_h, minc_w, minc_h, cmin_w` | 只读，布局产生 |
| | `rect, content_w, content_h, text_lines, lines, grid_cols` | 只读 |

`content_h` 是"子节点最下沿 + 下内边距"，滚动区用它算 `max_y`。
`minc_h` 是最小内容高，**决定 `FILL` 被冻结时的下限**。

## 3. 节点标志 `CUI_NF_*`（`cui_internal.h:257`）

| 标志 | 作用 | 常见误用 |
|---|---|---|
| `TEXT` | 按文本节点绘制（`text/font/...`） | 手写 `paint` 时别同时置它，会画两遍 |
| `INTERACTIVE` | 记录命中矩形（下一帧生效） | 只设它不调 `cui__interact` 就不会有 hover/click 语义 |
| `SCROLL_X/Y` | 滚动区；裁剪 + 内置滚动条 + `minc=pad` | 想裁剪但不要滚动请用 `CLIP` |
| `CLIP` | 裁剪子节点 | 会把边框延后到子节点之后画（有意为之） |
| `FLOATING` | 浮动根，不参与父布局 | |
| `BLOCKER` | 阻断下方一切输入（模态遮罩） | |
| `WRAP` | 文本按宽折行 | |
| `TABULAR` | 等宽数字 | |
| `FOCUSABLE` | 可被 Tab 收集（`cui__mark_interactive` 设置） | |
| `HIT_OPAQUE` | 捕获点击（浮层背景） | |
| `PAINT_AFTER` | paint 回调在**子节点之后**执行 | 自绘覆盖内容时必须加 |
| `ABSOLUTE` | 脱离流，定位在 `(fx, fy)` | |
| `ON_TOP` | 在普通兄弟之后绘制 | |
| `ROW_WRAP` / `LINE_START` | 折行行 / 折行首元素 | 计算值，别手改 |
| `KEEP_W` | 永不窄于首选宽 | 横向滚动内容常用 |
| `ADAPTIVE` | 变窄时自行重排，`min_w` 是下限 | |
| `OVERLAY` | 绝对定位且在流式子节点之后绘制/命中 | 浮层、滚动条、拖拽条 |

## 4. 建树

```c
int  cui__node_new(cui_ctx *ui, cui_id id);   /* id=0 用自动 id；挂到当前父节点 */
int  cui__open(cui_ctx *ui, int node);        /* 压栈，后续节点成为它的子节点 */
void cui__close(cui_ctx *ui);                 /* 弹栈，必须成对 */
int  cui__current(cui_ctx *ui);
cui_node *cui__node(cui_ctx *ui, int index);  /* 取指针；节点数组可能 realloc，别跨帧存 */
int  cui__leaf(cui_ctx *ui, cui_id id, cui_size w, cui_size h);  /* 无子节点的空叶 */
void cui__apply_box(cui_ctx *ui, cui_node *n, const cui_box *b); /* 套用公开容器选项 */
void cui__soft_width(cui_node *n, cui_size requested, float def);
```

惯用法：

```c
int row = cui__node_new(ui, base);
cui_node *rn = &ui->nodes[row];        /* 之后不要再持有 rn，先取再改 */
rn->dir = CUI_ROW; rn->h = CUI_FILL;
cui__open(ui, row);
  int item = cui__node_new(ui, iid);
  ...
cui__close(ui);
```

⚠️ `cui__node_new` 可能使 `ui->nodes` 扩容，**指针会失效**。规则：
每次 `node_new` 之后重新 `&ui->nodes[i]`，不要在循环外缓存 `cui_node*`。

## 5. 交互

```c
typedef struct cui_interact {
    bool hovered, pressed, clicked, right_clicked, double_clicked;
    bool focused, active, released, keyboard_activate;
    bool focus_visible, keyboard_focused;
} cui_interact;

cui_interact cui__interact(cui_ctx *ui, cui_id id, int flags); /* CUI_IF_* */
void         cui__mark_interactive(cui_ctx *ui, int node, int flags);
void         cui__set_cursor(cui_ctx *ui, cui_cursor c);
```

`CUI_IF_*`（`cui_internal.h:453`）：

| 标志 | 作用 |
|---|---|
| `FOCUSABLE` | 进入 Tab 顺序；Enter/Space 产生 `clicked` + `keyboard_activate` |
| `DRAG` | 指针移出矩形后仍保持 `active/pressed`（拖拽必需） |
| `KEEP_FOCUS` | 按下时不抢走已有焦点 |
| `TEXT` | 文本输入控件（不参与 Enter 激活） |
| `COMPONENT_INPUT` | 自行路由按键的画布 |

**两个函数都要调**，职责不同：

- `cui__interact`：读本帧的 hover/press 结果、维护焦点顺序，**不写节点**；
- `cui__mark_interactive`：给节点置 `INTERACTIVE|FOCUSABLE`，让本帧布局把它写进
  命中表，**下一帧**才有 hover。

所以顺序必须是：

```c
cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);  /* 1. 读上一帧结果 */
int i = cui__node_new(ui, id);
...
cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);            /* 2. 登记本帧命中 */
```

拖拽（改宽度/分栏）的标准写法：

```c
cui_interact hr = cui__interact(ui, handle_id, CUI_IF_DRAG);
if (hr.double_clicked) toggle_mode();              /* 双击切换 */
if (hr.active && ui->mdown[CUI_MOUSE_LEFT])        /* 注意是 mdown 不是 pressed */
    drag_w = cui__clampf(ui->mx - panel_x, lo, hi);
```

`ui->mx/my` 是逻辑点指针位置。`hr.pressed` 在 `DRAG` 下会一直为真，
用它判断"是否正在拖"比 `hovered && mdown` 可靠。

## 6. 状态与矩形

```c
void *cui_state(cui_ctx *ui, cui_id id, size_t size);       /* 首次清零；只增不减 */
void *cui__state_lazy(cui_ctx *ui, cui_id id, size_t size, bool want);
void  cui__state_set_dtor(cui_ctx *ui, cui_id id, void (*dtor)(cui_ctx *, void *));
float cui__hover_fade(cui_ctx *ui, cui_id id, bool on, float duration);
cui_rect cui__prev_rect(cui_ctx *ui, cui_id id);
bool  cui__has_prev_rect(cui_ctx *ui, cui_id id);
```

- 状态按 id 存，**约 300 帧未访问被 GC**，没有例外、没有"常驻"档位；必须能从
  其他数据重建（选中项、模式、布局这类用户可见的值由宿主持有）。
- 结构体只能"加字段"：`size` 变大时新增尾部清零、旧内容保留。改了字段顺序要换 id。
- `cui__prev_rect` 是构建期唯一可靠的几何来源（上一帧布局结果）。
  首帧返回全零，用 `cui__has_prev_rect` 判。
- 大量静态行用 `cui__state_lazy`，避免滚过的行也分配内存。

### 用户摆出来的东西：宿主持有，状态只当缓存

判据一句话：**"程序每帧能重新算出来的"放 `cui_state`；"用户摆出来的"放宿主自己的
字段。** 后者典型是停靠空间布局（标签顺序、分栏比例、哪些面板关着、选中哪个标签）。

框架不再提供 `cui__state_pin`（曾有过，已删）：它只能钉不能解，一旦拿循环下标或
临时字符串生成的 id 去钉就是永久泄漏。正确做法是**把布局序列化成文本，宿主每帧
存一份、每帧再传回去**：

```c
/* 宿主结构体里：char layout[512]; */
size_t n = cui_dock_save(ui, DOCK_ID, text, sizeof text);
if (n > 0 && n < sizeof text) memcpy(host->layout, text, n + 1);   /* 每帧，画完存 */

cui_dockspace(ui, DOCK_ID, .layout = host->layout) { ... }         /* 下一帧再喂回去 */
```

- `cui_dock_save` 写全了重建所需的一切：分栏树与比例、叶子里的标签顺序、
  `*` 选中的那个、`-` 关掉的那些。所以回收后重建是**无损**的（只丢拖动中/键盘焦点
  这类本就该丢的瞬时值）。
- 顺带白拿两件事：布局能存盘（进程重启也在），能被测试断言（字符串比较）。
- 代价是回收后要多走一次解析（≤96 节点，微秒级），只发生在"离开超过约 5 秒再回来"。
- 参见 `src/uartview.c` 的 `uv_layout_save` + `cui_dockspace(.layout = p->layout)`。

## 7. 动画

```c
typedef struct cui_spring { float x, v; } cui_spring;
float cui__spring(cui_ctx *ui, cui_spring *s, float target, float duration, float bounce);
float cui__tween(cui_ctx *ui, float *x, float target, float duration);
```

| 常量 | 值 | 用途 |
|---|---|---|
| `CUI_SPRING_SMOOTH` | 0.40, 0.00 | 位置/尺寸的默认平滑 |
| `CUI_SPRING_SNAPPY` | 0.26, 0.12 | 按下回弹、按钮 |
| `CUI_SPRING_MORPH` | 0.42, 0.16 | 形态切换（宽高同时变） |
| `CUI__SPRING_EXPAND` | 0.32, 0.00 | 展开/收起 |
| `CUI__SPRING_ENTER/EXIT` | 0.28/0.16 | 浮层进出场 |
| `CUI__T_HOVER` | 0.14 | 悬停颜色 |
| `CUI__T_FOCUS` | 0.14 | 焦点环 |
| `CUI__T_STATE` | 0.18 | 勾选/选中填充 |
| `CUI__PRESS` / `CUI__PRESS_WIDE` | 0.97 / 0.98 | 按下缩放（宽目标用后者） |

- 首次使用弹簧要给初值（`if (!inited) { s->x = target; inited = true; }`），
  否则第一帧从 0 弹到目标，看起来像"飞入"。
- `theme.motion == 0` 时 `cui__spring` 直接吸附；自己的动画也要尊重这个开关。
- 弹簧会置 `ui->animating`，框架据此请求下一帧，不用手动 `cui_request_redraw`。

## 8. 绘制顺序（`cui_layout.c:1529` `cui__paint_node`）

```
1. 视口剔除（浮动节点不剔除）
2. 压变换（scale / opacity / tx,ty）
3. 登记命中矩形（INTERACTIVE/BLOCKER/HIT_OPAQUE/SCROLL_*）
4. elevation 阴影
5. 背景 / 边框（带 CLIP 的节点：只画背景，边框留到第 10 步）
6. paint 回调（未置 PAINT_AFTER 时）
7. 文本（TEXT 节点）
8. 压裁剪（CLIP / SCROLL_*）
9. 子节点：abs 子链 → 普通子链 → ON_TOP → OVERLAY
10. 弹裁剪 → 补边框 → PAINT_AFTER 的 paint 回调 → 内置滚动条
11. 弹变换
```

实践含义：
- 想让自绘的东西**盖住**子节点（贴边滚动条、选中高亮、分隔线），必须
  `flags |= CUI_NF_PAINT_AFTER`；
- 想让它**在背景之上、子节点之下**（网格、点阵装饰），用默认 paint；
- **节点自身的 `CLIP` 不裁剪它自己的 paint**：`push_clip` 在第 8 步，晚于默认
  paint，`PAINT_AFTER` 更是在 `pop_clip` 之后。paint 只受**祖先**裁剪约束，
  自己画的几何要保证落在 `rect` 内；
- 内置滚动条永远最后画，且不受 `paint` 影响——想换样式只能绕开它
  （见 `patterns.md` 的自绘滚动条）。

## 9. 绝对定位与浮动

```c
int  cui__absolute(cui_ctx *ui, cui_id id, float x, float y, float w, float h);
int  cui__float_begin(cui_ctx *ui, cui_id id, int z, cui_id anchor, int placement, float offset);
void cui__float_end(cui_ctx *ui);
```

- `cui__absolute`：仍是当前父节点的子节点，但走 `abs_*` 链、不参与父布局，
  坐标相对父节点内容盒。配合 `CUI_NF_OVERLAY` 可稳定压在流式内容上。
- `cui__float_begin`：脱离主树单独测量与定位，用于菜单/气泡/对话框；
  会切换 `current_layer`，适合跨裁剪区域的浮层。
- 自绘的"虚拟子元素"（例如滑动高亮）常用 `cui__absolute` + 锚点 +
  `CUI_NF_PAINT_AFTER`，见 `cui_nav_item_ex` 的 `cui__paint_nav_highlight`。

## 10. 帧内存

```c
void *cui__frame_alloc(cui_ctx *ui, size_t size);            /* 帧开始统一释放 */
char *cui__frame_strdup(cui_ctx *ui, const char *s, int len);
char *cui__frame_printf(cui_ctx *ui, const char *fmt, ...);
```

凡是"要活到本帧绘制结束"的数据都放这里：`paint_data`、临时字符串、快照数组。
不要用 `malloc`（会泄漏），也不要用栈地址（回调执行时栈已失效）。
`cui__frame_printf` 适合拼 id 与临时标签。

**帧内不要"创建资源"。** 字体、纹理、文件句柄都只在首次真正需要时取一次并缓存；
`cui_font_load_system()` 现在按 (家族, 字重, 等宽) 去重，重复加载返回同一个 ID，
但它首帧会真的走 DirectWrite，所以仍不该出现在每帧路径上。同理，只在
`cui_sheet` / `cui_popover` / `cui_dock_panel` body 里用到的资源，也不要写在 `begin`
之前 —— 那些 body 在隐藏时根本不执行，写在前面等于每帧白取一次。

**异步增强不能当交付闸门。** 快照的几何是契约，"补色/样式/图标"只是增强。
写法上很容易出现 `if (样式还没齐) { 留在暂存区; return; }` —— 在数据持续到达的
场景里这个条件可以长期不成立（可见区一直在动、每次追加还会作废 EOF 那个词法块），
结果就是数据在涨、画面不动。这类分支必须有超时兜底（几十毫秒），并且增强结果
在补齐之后能就地刷新到已交付的快照上，而不是只能等下一份快照。

**提交/回收两段的队列，必须有不绘制的泵。** `cui_logview_view_append()` 只提交
任务（每视图 32 槽 + 8 MiB 载荷预算），完成项由 `draw` 里的 `lv_poll` take 走。
视图在后台标签页不 draw 时没人回收，槽被"已完成"占满，之后的 append 全部
`WOULD_BLOCK`，宿主只能丢显示数据。`cui_logview_view_pump()` 是给这种宿主的：
只收 open/append/refresh/copy 的结果、更新 `info.size`，不交换快照、不排版、
不请求唤醒；`changed` 记到 `v->dirty`，切回前台那一帧再重排。宿主每帧 tick
对**所有**视图调用，与它是不是前台标签无关。临时验证见
`build/verify/test_bg_pump.c`：不 pump 时 400 次 append 成功 32 次、失败 368 次；
pump 后 400/400。

**标签文字会变，id 不能跟着变。** `cui_make_id()` 默认拿文字做种子，所以
`"字节 1.2 MB"` 这种每帧都在涨的标签会让控件每帧换一个 id：悬停补间、
`cui_tooltip` 的悬停计时（`ui->hot == tt->anchor` 才显示）全部从头开始，
用户看到的就是提示气泡一闪一闪。约定写法是 `"字节 1.2 MB###logview.bar.size"`：
`cui__display_len` 在第一个 `##` 处截断只显示前半段，`cui_make_id` 只哈希 `###`
之后那段。判据很简单——指针不动、内容在涨，`ui->hot` 必须保持不变
（`CIM_LOG=1` 打的就是它）。状态栏 `cui_status_bar_item` 的 `label` 直接支持这个
写法，不需要额外传 id。

**"回到光标"要能看见光标。** `cui_logview_view_state.caret_line` 只在光标落在已排版
区时才有值，所以直接拿它控制状态栏那一格的显隐，会在用户滚远之后把"点一下回到光标"
的入口一起藏掉。`cui_logview_view_caret_hint()` 给的是"上次算出的行列"（离屏沿用），
跳转本身用 `cui_logview_view_reveal_center()`：把该行放到视口正中并退出跟随
（跟随开着的话下一批数据会立刻把视口拽回底部）。

## 11. 常用片段

```c
void cui__label_text(cui_ctx *ui, const char *label, cui_font font, float size, cui_color color);
void cui__icon_node(cui_ctx *ui, const char *icon, float size, cui_color color);
int  cui__text_node(cui_ctx *ui, const char *text, int len, cui_font font,
                    float size, cui_color color, bool wrap);
```

- `cui__label_text`：自动 `cui__display_len`（去掉 `##` 后缀）+ `line_height=1.3`。
- `cui__icon_node`：图标字体 + `line_height=1.0` + `self_align=CENTER`，
  尺寸由 `size` 决定；外层给 `ROW` 时会自然垂直居中。
- `cui__text_node`：`len<0` 表示 `strlen`；文本会被帧拷贝，可以传临时缓冲。
- `cui__keep_ltr(ui, first_node)`：RTL 界面里让代码/数字/网格保持 LTR。

绘制辅助：

```c
void cui__draw_focus_ring(cui_ctx *ui, cui_rect r, cui_corners radius, float alpha);
void cui__draw_elevation(cui_ctx *ui, cui_rect r, cui_corners radius, cui_elevation e, float alpha);
void cui__draw_top_light(cui_ctx *ui, cui_rect r, cui_corners radius, float alpha);
void cui__paint_add_hit(cui_ctx *ui, cui_id id, cui_rect r, uint32_t flags);
```

`cui__draw_focus_ring` 的 `alpha` 一般直接传 `st->focus`（0..1 的 tween 值）；
`cui__paint_add_hit` 让 paint 回调里手工算出的矩形也参与命中（滚动条拖动就是这么做的）。

## 12. 升级兼容检查清单

升级 CUI 后按顺序核对，通常 10 分钟内能定位破坏点：

1. `cui_internal.h` 里 `cui_node` 字段是否移位/删除（尤其 `pad`、`flags`、`rect`）；
2. `CUI_NF_*` / `CUI_IF_*` 位值是否变化（组件里直接写 `1<<n` 就会错）；
3. `cui__interact` 返回结构是否新增字段（旧代码仍可编译，但语义可能变）；
4. `cui__scroll_begin_ex` / `cui__paint_scrollbars` 的滚动条几何；
5. `cui__text_center_offset` 与 `cui__font_line_height` 的签名；
6. 全量重编，`/W4` 下新增的警告逐条看——CUI 内部改动常先以警告形式暴露。
