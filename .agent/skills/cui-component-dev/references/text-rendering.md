# 文本渲染、垂直居中与 CUI_WIN_TEXT

这一页解释"为什么文本总是偏下约 1 点"，以及如何一次性写对。结论先给：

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

`cui__font_ascent`（`cui_text.c:1246`）= `line_ascent * size + 1`，来自字体的
**line metrics**（hhea/typo，含上下行间距），不是汉字墨迹的顶。
`cui__font_line_height`（`cui_text.c:1230`）= `(line_ascent - line_descent) * size + 2`。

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

## 3. `CUI_WIN_TEXT_AUTO_CENTER`

`cui/include/cui/cui_wintext.h`：

```c
#if defined(CUI_WIN_TEXT) && !defined(CUI_WIN_TEXT_AUTO_CENTER)
#define CUI_WIN_TEXT_AUTO_CENTER 1      /* 只要开 DW 就默认打开 */
#endif
```

它**不是**"自动把文本居中"的开关（CUI 从不自动排版）。它是**光学居中修正**的开关，
唯一作用点是 `cui__text_center_offset`（`cui_text.c:1279`）：

1. 用 `cui__glyph_iter` 逐字形遍历，跳过空格、制表符、缺失字形；
2. 对每个字形取 `DWRITE_GLYPH_METRICS` 的 `topSideBearing / advanceHeight /
   bottomSideBearing`，算出以 em 为单位的墨迹上下界（`cui_dw_ink_bounds`）；
3. 取这批字形的**并集** `[top, bottom]`，乘字号换成逻辑点；
4. 返回

```c
fh * 0.5f - ascent - (top + bottom) * 0.5f
```

即"要让墨迹中心落在 `cy`，行顶还要再偏移多少"。结果缓存在每个字体的
`ink_cache[128]`（按 glyph id 索引），热路径只做命中比较。

**生效条件**（不满足直接返回 0）：
- 编译时 `CUI_WIN_TEXT && CUI_WIN_TEXT_AUTO_CENTER`；
- 单行（遇到 `\n` 立即返回 0）；
- 非空、非图标字体（`is_icon` 返回 0）。

设 `CUI_WIN_TEXT_AUTO_CENTER=0` 即退化为纯几何居中——CUI 自身行为一致，
你的组件也跟着退化，不会打架。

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
| 自绘文本比邻近控件高/低 | 一个用文本节点、一个自绘且基准不同 | 两者都改用 `fh` + offset |
| 中文注释报 C4819 | 源文件非 UTF-8 或无 BOM 且编译缺 `/utf-8` | 统一 UTF-8 + `/utf-8` |
