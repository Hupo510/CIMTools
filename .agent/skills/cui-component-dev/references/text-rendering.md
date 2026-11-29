# 文本渲染、垂直居中与 CUI_WIN_TEXT

这一页解释"为什么文本总是偏下约 1 点"，以及如何一次性写对。结论先给：

> **2026-11-29 修订（第三次）**：修掉两个"越改越偏"的坑。
>
> 1. `cui_dw_ink_bounds` 原先用 `DWRITE_GLYPH_METRICS` 的 `topSideBearing /
>    verticalOriginY / advanceHeight` 求边界——那三个是**竖排**字段，横排字形
>    套用时下沿恒等于基线，上沿随字形乱偏（Lucide 的 × 中心算成 0.396em，
>    实际 0.54em，13px 下偏 1.85 像素）。现在改走 `GetGlyphRunOutline` 求轮廓
>    包围盒，所有图标都是 0.500em。
> 2. 私用区码点不再当成汉字：否则图标按汉字字身框居中，比 cap 中心高 0.09em。
>    图标不参与整排投票，但继承整排结论。
>
> 下面第 3.6 / 3.6.1 节是修订后的机制；文中若与旧描述冲突，以那两节为准。

> **2026-11-29 修订（第二次）**：与基线有关的计算全部改由 DirectWrite 的设计度量
> 决定，绘制阶段不再测量任何位图：
>
> 1. 取消回退字形的整体下沉（原 `cui__fallback_shift`）。汉字与西文落在**同一条
>    基线**上，就像同一个字体的两套字形——这才是 DWrite 的默认行为，也是浏览器、
>    Skia、GPUI 的做法。"汉字看着偏上"是字体设计差异，不是错位。
> 2. 图标改用**字形设计框中心**定位（`cui__glyph_center_above`），不再读栅格化
>    位图盒（`g->h / g->y0`）。位图盒随字号取整与 hinting 变化，正是"图标时高时低"
>    的来源。
> 3. 同一排文字的基线锚点由**行容器**统一决定并写入子节点（`n->baseline`），
>    状态栏里"行1, 列1"与"15 px"不会各差 1 像素。
> 4. 删除了最后一条栅格化测量路径（`cui__text_ink_band`）：现在整条文本路径
>    只读字体度量，不读位图。

```c
/* 想把一行文本的视觉中心放在 cy： */
float fh = cui__font_line_height(ui, font, size);
float y  = cy - fh * 0.5f + cui__text_center_offset(ui, font, size, text, len);
cui_draw_text(ui, font, size, (cui_vec2){ x, y }, color, text, len);

/* 或者直接用内部封装（y 就是中线，最省事）： */
cui__draw_text_at(ui, font, size, cx, cy, CUI__AT_CENTER, color, text, tab);
```

## 1. 两条文本路径

| 路径 | 接口 | 谁负责排版 |
|---|---|---|
| **文本节点**（参与布局） | `cui__text_node` / `cui__label_text` / `cui_text` | 布局引擎：折行、行高、对齐、省略、光学居中全包 |
| **自绘**（在 paint 里画） | `cui_draw_text` / `cui__draw_text_at` / `cui__draw_text_ellipsis` | 调用方：宽度、换行、基线、省略都要自己算 |

自绘的优点是像素级可控（多段不同字号/颜色拼一行、按 `t` 插值位置），
代价是必须自己处理下面所有细节。

## 2. `CUI_WIN_TEXT` 到底改变了什么

它**只替换后端**：字形栅格化与字体度量改走 DirectWrite（`cui_dw_bridge.cpp`），
排版坐标系、节点结构、`cui_draw_text` 的参数语义**完全不变**。

```
cui_draw_text(ui, font, size, pos, color, text, len)
    pos 是「行框顶部」，不是左上角墨迹，也不是中线
        ↓
cui__draw_text_line(x, y)          y 原样下传
        ↓
cui__draw_run:  baseline = y + cui__font_ascent(font, size)
```

`cui__font_ascent` = `line_ascent * size + 1`。
`line_ascent` 取 `MAX(hhea ascent, ink_top)`，本机 Segoe UI 实测：

```
hhea ascent      1.0791
glyphBoxTop      1.2983   ← 胜出
=> line_ascent   1.2983
```

也就是说**行框顶由字体极限盒决定，不是 hhea 行度量**。极限盒包含 `Ǻ`、`|`
这类装饰字形，比正文实际占位高约 30%。这一点在排查"行框为什么这么高"
时必须记住——它不是 bug，是 `MAX` 取到了墨迹那一侧。

`cui__font_line_height` = `(line_ascent - line_descent) * size + 2`。

**行框天生不对称**。本机系统字体、`scale = 1` 实测：

| 字号 | `fh` 行框高 | `ascent` 行顶→基线 | 下行余量 |
|---|---|---|---|
| 13.0 | 24.22 | 17.88 | 6.34 |
| 11.9 | 22.53 | 16.45 | 6.08 |
| 10.5 | 19.95 | 14.63 | 5.32 |

把行框几何中心对到 `cy` 时，基线与墨迹中心都会跟着行框的"上重下轻"偏移。
设 `off = fh/2 - ascent - (top+bottom)/2`（`top/bottom` 是墨迹上下界），
那么几何居中后的墨迹中心正好是 `cy - off`——**`off` 就是"偏下量"的相反数**。
本机实测 `off = -0.79 ~ -1.15`，即偏下 0.8~1.2 点，字号与具体字形都会影响它
（同样是 11.9 号，`1` 是 -0.927、`3` 是 -1.020、`99+` 是 -1.023）。

所以"看起来偏下"不是错觉，是行框居中与视觉居中的定义差。

## 3. `CUI_WIN_TEXT_AUTO_CENTER` 与两套基线

`cui/include/cui/cui_wintext.h`：

```c
#if defined(CUI_WIN_TEXT) && !defined(CUI_WIN_TEXT_AUTO_CENTER)
#define CUI_WIN_TEXT_AUTO_CENTER 1      /* 只要开 DW 就默认打开 */
#endif
```

它**不是**"自动把文本居中"的开关（CUI 从不自动排版）。它是**单行垂直居中修正**
的开关，唯一作用点是 `cui__text_center_offset_ex`。

### 3.1 偏移怎么算（2026-11-29 起改为纯设计度量）

```c
offset = fh * 0.5f - ascent + half
half   = (baseline == IDEOGRAPHIC ? ideo_height : cap_height) * 0.5f
```

三步：

1. 判定基线类型：显式传入，或 `AUTO` 时扫前 32 个非空白码点，
   遇到 `>= 0x2e80` 即判为表意式；
2. 取该基线的半高：字母式用 `cui__font_cap_height`（DWrite `capHeight`），
   表意式用 `cui__font_ideo_height`（加载期实测的汉字字身框 `cjk_top`）；
3. 与行框中线求差。

**全程不栅格化任何字形**。这就是与旧实现的根本区别：旧实现在这里遍历
`cui__glyph_iter`、取每个字形位图框并集，结果是字符串的函数。

### 3.2 为什么必须去掉字符串依赖

旧实现下，同样 11.9 号：`1` 的偏移是 0.927、`3` 是 1.020、`99+` 是 1.023 点。
差 0.1 点意味着**同一排控件永远差零点几像素**，且每换一段文案都要重新目测。
新实现的输入只有 (字体, 字号, 基线类型) 三元组，可以在容器层统一。

本机实测（`cui__font_metrics_dump`，Segoe UI，scale=1）：

| 字号 | `fh` | `ascent` | `off_latin` | `cap` |
|---|---|---|---|---|
| 13.0 | 24.22 | 17.88 | -0.77 | 10.00 |
| 11.9 | 22.34 | 16.45 | -0.78 | 9.00 |
| 40.0 | 70.38 | 52.93 | -3.24 | 29.00 |

### 3.3 两套基线差多少

含汉字度量的字体（本机 `cjk_top = 0.8442`、`cap = 0.7563`），13 号字：

```
off_latin = -0.07    off_ideo = +0.41    差 0.48 点
```

汉字比西文低 0.48 点——这正是"中英混排看着汉字偏上"的量化答案。
字体**不含**汉字时，`cui__font_ideo_height` 直接返回 `cui__font_cap_height`，
两者差值恰好为 0，不会出现"换字体就跳 0.45 点"。

### 3.4 失效条件

- 编译时未开 `CUI_WIN_TEXT && CUI_WIN_TEXT_AUTO_CENTER` → 恒返回 0；
- 空串、全空白、含 `\n` → 返回 0（多行必须共用基线，逐行居中会让行距抖动）；
- 字体既无 `capHeight` 也无汉字度量时，`cap_height` 由加载期兜底为 `size`，
  函数仍返回可用值——**不存在**退回位图测量的分支。

设 `CUI_WIN_TEXT_AUTO_CENTER=0` 即整体退化为纯几何居中——CUI 自身行为一致，
你的组件也跟着退化，不会打架。

### 3.5 一排文字共用一条基线（`n->baseline`）

单看一条文本，"按各自内容选锚点"是正确的；并排看几条，就会出现参差：含汉字的
那条走表意式、纯西文那条走字母式，两条基线差 `(ideo − cap) / 2 ≈ 0.08em`
（12px 下正好 1 像素）。所以基线锚点由**行容器**统一决定：

```c
/* cui_layout.c：ROW 节点摆位置之前 */
if (row) cui__row_baseline(ui, n);
```

规则（`cui__row_baseline`）：

1. 从行容器向下最多收两层文本（状态栏/工具栏的真实结构是"行 → 条目行 → 文本"）；
2. 跳过图标字体（私用区码点会污染判定）；
3. 在**同字号**的文本之间投票：只要有一条含表意字符，整组按表意式；
4. 布局是**先序**，外层先写、内层跳过已写的节点，所以整条状态栏的结论压过
   单个条目自己的结论。

绘制端直接读结论，`AUTO` 只在节点没有行容器时兜底：

```c
top_pad += cui__text_center_offset_ex(ui, n->font, n->font_size, n->text, n->text_len,
                                      n->baseline ? (cui_baseline)n->baseline : CUI_BASELINE_AUTO);
```

排里既有中文又有英文、又不想依赖布局结论时，仍可显式传 `ALPHABETIC` / `IDEOGRAPHIC`：

```c
float off = cui__text_center_offset_ex(ui, font, size, text, len,
                                       CUI_BASELINE_ALPHABETIC);
```

`cui_baseline` 定义在 `cui_internal.h`：`ALPHABETIC` / `IDEOGRAPHIC` / `AUTO`。

### 3.6 图标：用字形轮廓几何定位

图标字体（Lucide / Codicon）只约定"1em 网格"，字形在 em 框里的位置由各家设计
决定，所以图标不能按文字基线摆。但**也不能按栅格化后的位图盒摆**——位图盒的高度
随字号取整与 hinting 变化，同一个图标在 12px 与 13px 下算出的中心差零点几像素，
表现出来就是"图标时而偏高、换一版界面又偏了"。

```c
/* cui_text.c：绘制端 */
gy = roundf(center + cui__glyph_center_above(ui, it.gfont, it.gi) * gs_px + 0.5f);
```

`cui__glyph_center_above` 取 `cui_dw_ink_bounds` 的上下界，按 em 求中心，缓存进
`cui_font_data.center_cache[128]`（`glyph % 128` 直接映射，命中只做一次整数比较）。
目标中心 `center` 分两种：

| 场景 | 目标中心 |
|---|---|
| 整段都是图标（`cui__icon_node`） | 自身行框中心 `y + size/2` |
| 正文里混进图标 | 同行文字的光学中心 `baseline − half`，`half` 取节点的 `n->baseline` |

**边界必须来自轮廓，不能来自 `DWRITE_GLYPH_METRICS`。** 后者的 `topSideBearing`
与 `verticalOriginY` 是竖排语义；横排字形套用时下沿恒等于基线（实测所有字形
`bottom == 0`），上沿则随字形乱偏。Lucide 的 ×（U+E1B2）按它算出的中心是
`0.396em`，实际墨迹中心是 `0.54em`——13px 下差 1.85 像素，看起来就是"叉明显
偏高"。现在 `cui_dw_ink_bounds` 改走 `IDWriteFontFace::GetGlyphRunOutline`，用
一个极简 sink 求包围盒（三次/二次贝塞尔取导数零点，不用控制点凸包近似），
所有图标都得到 `0.500em`。

另外两处容易漏的细节：

- **用 `gs_px`（实际栅格化尺寸）而不是 `size`**：正文里混入的图标会被放大
  1.15 倍，用请求字号算设计中心会少算 15% 的高度，图标整体偏上。
- **`+ 0.5f` 是像素中心约定**：位图原点落在像素上边界，而"中心"指像素中心，
  两者差半个像素；不加这一项所有图标统一偏高 0.5 像素。图标墨迹高为偶数时
  中心只能落在半像素上，所以 0.5 是这类对齐的下限，不必再抠。

图标节点**跳过** `cui__text_center_offset`（`cui__font_is_icon` 判断）：图标是图形，
按 cap/汉字字身框居中会让它随字体度量偏移，等于把"文字那套"硬套到图标上。

### 3.6.1 私用区码点不是汉字

`U+E000..U+F8FF` 是 Lucide / Codicon 的图标码点，两处判定都必须排除：

- `cui__text_baseline_auto`：否则纯图标节点会被判成表意式，图标按汉字字身框
  居中，比拉丁字母的 cap 中心高约 `0.09em`（13px 下 1.2 像素）；
- `cui__has_ideograph`：否则一行里只要有个图标，整排文字都会被拉去按表意式锚定。

图标不投票、但要**继承**整排结论（`cui__row_baseline` 里第二遍写入）：图标与
旁边的文字同处一条视觉中线，18px 的关闭按钮也应当跟着 13px 的文字走，而不是
按自己那串私用区码点另算一套。

### 3.7 回退字形：与主字体共用一条基线

`cui__fallback_shift` 已删除。历史上它给汉字加 0.13em 下沉量，让"汉字墨迹中心"
和"西文墨迹中心"对齐；代价是：

- 回退字体表现得不像"内嵌"——它被单独平移，行内基线不再唯一；
- 下沉量与字符串有关（有无汉字、有无降部），同一行的字会随内容上下浮动；
- 与 DWrite、Skia、浏览器、GPUI 的行为都不同，对照时永远对不上。

现在汉字与西文同一基线落字，汉字下沿压基线、西文降部伸到基线以下——这是正确
排版。整行的视觉居中由第 3 节的双基线负责，不再靠逐字补偿。

CUI 内部有三处消费它：
- `cui__paint_text_lines`（`cui_layout.c:1475`）：折进 `top_pad`，**只对单行**；
- `cui__draw_text_at`（`cui_draw.c:1182`）：`y - fh/2 + offset`，`y` 是中线；
- 文本编辑框的单行与占位符。

## 4. 为什么不能用 `cui_measure_text().height`

`cui_measure_text`（`cui_text.c:1321`）：

```c
m.line_height = CUI_MAX(size * 1.45f, m.ascent - m.descent);
m.height      = m.line_height * 行数;
```

- `1.45` 是**多行排版**的经验行距，不是字体行高；
- 本机字体下 `size*1.45` 小于真实行高，所以 `height == fh` 恰好成立——
  换一个行距更紧的字体就会 `height > fh`，此时"行框居中"也不成立了；
- 它**不含** `cui__text_center_offset`。

正确基准只有 `cui__font_line_height`。三个函数的职责别混：

| 函数 | 含义 | 用途 |
|---|---|---|
| `cui__font_line_height` | 行框高（基线上下之和） | 垂直居中、行距 |
| `cui__font_ascent` | 行顶→基线 | 需要自己算基线时 |
| `cui_measure_text().width` | 文本宽 | 水平居中、省略 |

## 5. 水平居中与省略号

水平方向简单：`x = cx - width * 0.5f`。但**截断后要重新量宽度**，
否则文本被省略号截短后仍按原宽居中，会明显偏左。

UTF-8 安全截断（不能按字节切，否则半个汉字变乱码）：

```c
float ell = cui__text_width(ui, font, size, "…", -1, false);
int cut = 0; float acc = 0;
while (cut < len) {
    uint32_t cp = 0;
    int step = cui__utf8_decode(text + cut, len - cut, &cp);   /* 至少返回 1 */
    if (step <= 0) step = 1;
    float cw = cui__text_width(ui, font, size, text + cut, step, false);
    if (acc + cw + ell > max_w) break;
    acc += cw; cut += step;
}
/* 画前缀 + 单独画 "…"，两段用同一个 y（同一条基线），不要各自居中 */
```

更省事的两个现成接口：

```c
void cui__draw_text_ellipsis(ui, font, size, x, y, max_w, color, text, len, tab);
/* x = 左缘，y = 行顶；内部按字节回退并补省略号 */

void cui__draw_text_at(ui, font, size, x, y, anchor, color, s, tab);
/* y = 垂直中线；不裁剪、不省略，适合短标签与徽标数字 */
```

## 6. `len` 参数约定（踩过的坑）

`cui_draw_text` / `cui_measure_text` / `cui__draw_text_at` 一律：

| 值 | 含义 |
|---|---|
| `len > 0` | 取前 `len` 字节 |
| `len == 0` | **空串，什么都不画** |
| `len < 0` | `strlen(text)` |

自己封装时如果写 `if (len <= 0) return;`，就会把 `len = -1` 当成空串——
徽标数字会整颗消失。正确写法：

```c
if (!text) return;
if (len < 0) len = (int)strlen(text);
if (len == 0) return;
```

## 7. 文本节点 vs 自绘的取舍

**用文本节点**（推荐，除非需要逐像素控制）：

```c
int i = cui__text_node(ui, s, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), fg, false);
ui->nodes[i].line_height = 1.3f;     /* 行距倍数，默认 1.45 */
ui->nodes[i].w = CUI_FILL;           /* 吃掉剩余宽，配合省略号 */
```

- 文本被帧拷贝，可以传临时缓冲；
- 单行时光学居中自动生效（`cui__paint_text_lines` 里的 `top_pad`）；
- `line_height < 1.0` 会裁字，`1.2~1.35` 是紧凑 UI 的常用值。

**必须自绘**的场合：
- 一行里有多段不同字号/颜色（也要跟着 `t` 淡入淡出）；
- 文本位置本身是插值出来的（图标下方 → 行中间）；
- 徽标数字这种"胶囊内居中"的微排版。

此时统一走第 0 节的两条公式之一，**不要**自己写 `cy - measure.height/2`。

## 8. 本项目的度量探针

`widget/tests/test_sidenav.c --metrics`（`build.bat metrics`）不建节点树，
只打印各字号的 `H / fh / ascent / off` 以及两种写法的差值：

```
role     size text         H      fh  ascent     off   err(A)      A-B
BODY     13.0 消息   24.22   24.22   17.88  -1.146     1.15     0.00
MEDIUM   13.0 消息   24.43   24.43   17.88  -1.044     1.04     0.00
BODY     10.5 消息   19.95   19.95   14.63  -0.925     0.93     0.00
MEDIUM   11.9 1      22.53   22.53   16.45  -0.927     0.93    -0.00
```

- `err(A)` = 旧写法（`cy - H/2` 且不加 offset）相对正确位置的偏差；
- `A-B` = 两种基准（`H` 与 `fh`）的差，本机为 0，换字体可能非 0。

写新组件时把这个模式复制过去：**先把"偏多少"变成可打印的数字，再改代码**。
纯目视调 `-1`/`-2` 是在猜，换字号又会错。

### 8.1 库内置的度量转储（2026-11-29 新增）

`cui__font_metrics_dump(ui)` 一行打一个字体槽，给原始度量与派生值。
这两个转储函数（连同 `cui__font_glyph_dump`）用宏 `CUI_TEXT_PROBE` 包着，
**默认构建不编译**：正式产物里既没有函数体，也没有声明。启用方式：

```bash
bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
     -o build/probe_metrics.exe -s "cui/tests/probe_metrics.c" \
     --objdir build/obj_metrics -D "/DCUI_TEXT_PROBE=1"
```

要点：

- 宏必须对 **CUI 库源码**生效，不能只在探针文件里 `#define`——否则
  `cui_text.c` 里函数体被裁掉，链接期报 `LNK2019`；
- 探针文件顶部写了 `#if !defined(CUI_TEXT_PROBE)` + `#error`，忘记加宏会
  直接给出可读的提示；
- 因为共用 `build_msvc.sh` 的 `--objdir`，探针的中间文件应单独放一个目录，
  避免与正式构建共用同一批 `.obj` 而混用宏。

最省事的用法见 `cui/tests/probe_metrics.c`：建隐藏窗口、跑一帧、调用即可。

```
font[2] upem=2048 asc=1.0156 desc=-0.2544 ink_top=1.0361 ink_bottom=0.2554
        line_asc=1.0361 line_desc=-0.2554 cap=0.7563 xh=0.5400 cjk_top=0.8442
    size=13.0  lh=18.79  ascent=14.47  off_latin=-0.07  off_ideo=0.41  cap=10.00  ideo=10.98
```

| 字段 | 含义 |
|---|---|
| `ink_top` / `ink_bottom` | DWrite glyphBox 上下沿，em 单位；**top 为正、bottom 为负** |
| `line_asc` / `line_desc` | 行框实际使用的上下沿，`MAX` / `MIN` 取过的结果 |
| `cap` / `xh` / `cjk_top` | 大写高度 / x 高度 / 汉字字身框，em |
| `off_latin` / `off_ideo` | 两套基线下的居中偏移，逻辑点 |

`cjk_top = 0` 表示该字体不含汉字（纯拉丁），此时 `off_ideo` 必然等于
`off_latin`——若不等，说明回退路径取整不一致，是 bug。

## 9. 像素级验收

改完之后用 `scripts/measure_png.py` 量墨迹中心，而不是看截图：

```bash
python measure_png.py shot.png runs --y0 70 --y1 135 --x0 6 --x1 62   # 行内墨迹带
python measure_png.py shot.png bbox --x0 25 --y0 0 --x1 62 --y1 70 --color red  # 徽标
```

判定标准：
- 单行文本墨迹中心与设计中线差 **≤ 0.5 点**（像素量化极限，墨迹高为偶数时
  中心必然落在 `.5` 上）；
- 徽标白字中心与圆心重合（`dx, dy` 都 ≤ 0.5）；
- 若差 1 点以上，先查"是否漏了 offset"，再查"是否用了 `measure().height`"。

## 10. 常见症状对照

| 症状 | 原因 | 修法 |
|---|---|---|
| 文本整体偏下约 1 点 | 没吃 `cui__text_center_offset` | 用第 0 节公式或 `cui__draw_text_at` |
| 字号变大后偏得更多 | 用固定像素补偿 | 改成按 `fh` 与 `offset` 计算 |
| 徽标数字整颗不见 | 封装把 `len < 0` 当空串 | 归一化 `len` |
| 文本被截断成乱码 | 按字节而不是 UTF-8 边界切 | `cui__utf8_decode` 步进 |
| 截断后文本偏左 | 用了截断前的宽度居中 | 用前缀实际宽 + `acc` |
| 多行文本每行高低不一 | 对每行单独做光学居中 | 多行共用基线，只在单行时加 offset |
| 中文比西文低约 0.5 点 | 正常：两套基线本就有差（13 号 0.48 点） | 同排控件统一传 `CUI_BASELINE_ALPHABETIC` |
| 换字体后整体位置跳 0.45 点 | 汉字度量回退路径与 `cap_height` 取整不一致 | 已修：无汉字时直接复用 `cap_height` |
| 图标与文字差 1 点且随文案变 | 图标曾按「整行墨迹带中心」定位 | 已修：图标按字形设计框中心，目标中心取同行文字的光学中心 |
| **图标整体偏高 1.5–2 像素**（芯片上的 × 最明显） | `cui_dw_ink_bounds` 曾用 `DWRITE_GLYPH_METRICS` 的竖排字段算横排边界 | 已修：改走 `GetGlyphRunOutline` 求轮廓包围盒（见 3.6） |
| 图标统一偏高 0.5 像素 | 位图原点在像素上边界，与"像素中心"差半格 | 已修：定位时 `+ 0.5f` |
| 图标偏高约 1.2 像素且只在中文环境出现 | 私用区码点被判成汉字，图标按汉字字身框居中 | 已修：`U+E000..U+F8FF` 不算表意字符（见 3.6.1） |
| 图标随字号偏 | 用了请求字号 `size` 而不是实际栅格化尺寸 `gs_px` | 用 `gs_px` 算设计中心 |
| 状态栏相邻条目基线差 1 像素 | 每条各自按内容选基线 | 已修：行容器统一写 `n->baseline`（见 3.5） |
| 图标比文字高 2.5 像素 | 图标节点被当成文本做了光学居中 | 已修：`cui__font_is_icon` 跳过居中，图标按设计框定位 |
| 汉字看起来比数字高 | 回退字体被整体下沉补偿 | 已修：删除 `cui__fallback_shift`，同基线落字（见 3.7） |
| 调了 `+1`/`-1` 反而更歪 | 用常数补偿字符串相关的偏移 | 改用 `cui__text_center_offset_ex` 显式基线 |
| 自绘文本比邻近控件高/低 | 一个用文本节点、一个自绘且基准不同 | 两者都改用 `fh` + offset |
| 中文注释报 C4819 | 源文件非 UTF-8 或无 BOM 且编译缺 `/utf-8` | 统一 UTF-8 + `/utf-8` |
