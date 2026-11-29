# cuiwin —— CUI 1.5.0 的最小 Win32 子集与组件实验室

从 `CUI` 仓库里挑出的**最小可运行文件集**：Win32 后端 + 软件/OpenGL 渲染器 + 组件层，
构建配置与上游 CMake 的 Release 对齐（`/MD` + `CUI_WIN_TEXT`）。不依赖 CMake，VS 打开 `hello.sln` 按 F5 就能跑。

2026-11-26：核心代码已从 **1.4.0-base 同步到 1.5.0**（源 `D:/Hupo/CUI-Serial/CUI-1.5.0`），
`CUI_WIN_TEXT`（DirectWrite 系统字体）保留可用；`hello.c` 从 24 行示例改写为**组件实验室**，
把 `cui_widgets` 与 `cui_textedit` 的组件全部铺在一页，可当整层的冒烟测试。

2026-11-26（同日）：本目录**全部第一方代码的注释已译为中文**（2,950 个注释块 / 约 4,500 行），
`third_party/` 保持上游原文不动。见「注释语言与编码」一节。

## 目录

```
cuiwin/
  hello.sln                  VS 解决方案（Debug|x64 / Release|x64）
  hello.vcxproj              MSVC 工程（22 个 .c + 1 个 .cpp，17 个头文件）
  hello.vcxproj.filters      VS 里的分组
  build.bat                  命令行构建（Release / fonts / debug / clean）
  hello.c                    组件实验室（约 900 行，12 个分区）
  include/cui/               公开 API：cui.h cui_app.h cui_render.h cui_icons.h cui_wintext.h
  src/                       内核 + 组件（16 个 .c + cui_dw_bridge.cpp）
  src/render/                软件光栅化 + OpenGL 渲染器
  src/platform/              cui_app.c cui_app_win32.c cui_dialogs.c
  third_party/               stb_image / stb_truetype / stb_rect_pack / stb_image_write
```

## 构建

**Visual Studio**：双击 `hello.sln` → 选 `Release|x64` → F5。

**命令行**（不需要先开 VS 开发者命令行）：

```bat
build.bat             :: Release + DirectWrite    → hello.exe       419 KB
build.bat fonts       :: Release + 内嵌字体       → hello_fonts.exe 493 KB
build.bat debug       :: Debug + DirectWrite      → hello_d.exe     786 KB
build.bat clean       :: 清掉 obj / objf / objd 与 exe
```

脚本自己从 `VC\Tools\MSVC\14.*` 和 `Windows Kits\10\Include\10.*` 里取**最高版本**拼出
`PATH / INCLUDE / LIB`，不依赖 `vcvars64.bat`（后者会调用 `reg.exe`，在受限环境里可能被拦）。

## 注释语言与编码

第一方代码（`hello.c`、`include/cui/*.h`、`src/**`）的注释全部是中文，`third_party/` 里四个
stb 单头库保持上游英文原文——它们是 vendored 代码，改了以后没法再和上游 diff。

| 文件 | 编码 | 原因 |
|---|---|---|
| `*.c` `*.h` `*.cpp` | UTF-8（无 BOM，`cui_font_data.c` 保留原 BOM） | 编译时带 `/utf-8`，源码字符集与执行字符集都声明为 UTF-8 |
| `build.bat` | **GBK** | cmd.exe 按系统 OEM 代码页（中文 Windows 为 936）解析批处理，UTF-8 中文会让命令解析错位 |

两条硬规则：

1. **不要把 `build.bat` 存成 UTF-8**。字节序列在 GBK 下会被拆错，报 `'xxx' 不是内部或外部命令`。
   要改它就用支持 GBK 的编辑器，或改完再转一次。
2. **`cl` 必须带 `/utf-8`**（`build.bat` 与 `hello.vcxproj` 都已带）。缺了它 MSVC 会按 GBK 读源码，
   中文注释里的某些字节会被当成非法字符而报 C2001/C4819。

排版约定：注释按英文原版的 **80 列**折行（中文按 2 列宽计，`--` 即一行约 36 个汉字）。
标点用「避头尾」规则——句号、逗号不落到行首（允许出边一格），左括号不留在行尾。
代码样例、`#include`、分隔条（`/* ---- memory ---- */`）不参与折行。

## 内核函数的 Doxygen 注释

五个内核文件（`cui_core.c`、`cui_layout.c`、`cui_draw.c`、`cui_text.c`、`cui_theme.c`）
里**每个函数**（含 `static` 内部函数，共 313 个）都有一个中文 Doxygen 块，格式统一：

```c
/**
 * @brief 一句话说明这个函数做什么。
 *
 * 展开说明语义、约束与副作用（可选，1~4 行）。
 *
 * @param ui 上下文，不可为 `NULL`
 * @param dt 距上一帧的秒数；负数或非有限值按 0 处理
 * @return 节点最终的绝对矩形，单位为逻辑点
 * @note 必须在上一帧绘制数据渲染完之前调用
 */
```

写法要求（生成与校验脚本是 `C:\Users\lhm\WorkBuddy\2026-11-26-09-42-24\.cui_comments\dox.py`）：

- `@param` 覆盖签名里的**每一个**参数，顺序与签名一致；未使用的参数写「未使用」。
- 非 `void` 必须有 `@return`，写清边界与失败时的返回值。
- 参数说明给**单位**（逻辑点 / 像素 / 弧度 / 秒）、**范围**（0..1）、**所有权**（借用 / 转移）。
- 正文回答「为什么」，不复述函数名：不变量、缓存假设、帧内调用顺序。
- 行宽 80 列，与文件其它注释一致；`@param` 过长时续行缩进两格。

| 文件 | 函数 | 新增注释行 | `@param` | `@return` | `@note` |
|---|---|---|---|---|---|
| `src/cui_core.c` | 127 | 1,351 | 265 | 78 | 50 |
| `src/cui_layout.c` | 49 | 574 | 118 | 23 | 46 |
| `src/cui_draw.c` | 44 | 579 | 203 | 11 | 59 |
| `src/cui_text.c` | 67 | 807 | 260 | 40 | 40 |
| `src/cui_theme.c` | 26 | 265 | 48 | 19 | 10 |

## 字体度量与垂直基线（2026-11-29）

`src/cui_dw_bridge.cpp` 现在取全量字体度量，不再只用 advance 和 outline：

| 来源 | 字段 | 用途 |
|---|---|---|
| `DWRITE_FONT_METRICS` | `ascent` / `descent` / `lineGap` / `capHeight` / **`xHeight`** | 行框、垂直居中 |
| `DWRITE_FONT_METRICS1` | `glyphBoxLeft/Top/Right/Bottom` | 字体极限盒、水平界 |
| OS/2 表 | `sTypoAscender/Descender/LineGap`、`usWinAscent/Descent` | 设计者意图行距、Windows 裁剪界 |
| `IDWriteTextLayout` | `DWRITE_LINE_METRICS.baseline/height` | 验收对照（诊断用，不进热路径） |

符号约定是**实测**确认的，不要按文档推断：`glyphBoxTop` 是**正值**（基线以上
高度，Segoe UI 为 1.298em），`glyphBoxBottom` 也是正值（0.411em）。CUI 的
line box 靠「top 正 / bottom 负」求上下界，所以 bottom 在 `layout_metrics()`
里取反——**改这两个符号会让所有行高变化、整页重排**。

### 垂直居中：两套基线

单行文本不再"画出来再量墨迹"，而是按基线类型取字体常量：

```c
offset = fh * 0.5f - ascent + half
half   = (baseline == IDEOGRAPHIC ? ideo_height : cap_height) * 0.5f
```

- `CUI_BASELINE_ALPHABETIC`：西文与数字，锚在 `capHeight / 2`
- `CUI_BASELINE_IDEOGRAPHIC`：中日韩，锚在汉字字身框 `cjk_top / 2`
- `CUI_BASELINE_AUTO`：扫前 32 个码点自动判定（默认）

两套基线在含汉字的字体上差 **0.48 点**（13 号字），这正是"中文看着偏上"
的量化答案；纯拉丁字体两者差值为 0。

```c
/* 普通标签 */
float off = cui__text_center_offset(ui, font, size, text, len);
/* 同一排控件强制共用一条基线：表格行、工具栏、图标按钮组 */
float off = cui__text_center_offset_ex(ui, font, size, text, len,
                                       CUI_BASELINE_ALPHABETIC);
```

### 一排文字共用一条基线

逐条按内容选基线时，含汉字的那条走表意式、纯西文那条走字母式，两条基线差
`(ideo − cap) / 2 ≈ 0.08em`——12px 下正好 1 像素，单看每条都居中，并排看就是
"参差"。布局期由**行容器**统一决定并写入子节点 `n->baseline`
（`cui__row_baseline`，`cui_layout.c`）：

- 从行容器向下最多收两层文本（状态栏的真实结构是"行 → 条目行 → 文本"）；
- 图标文本**不投票、只继承**：它按设计框对齐，不定义文字基线，参与投票会把
  纯西文行误判成表意式；但同样要知道这一排锚在哪，否则只能按自己那串私用区
  码点去猜，而私用区码点会被一律猜成汉字；
- 在同字号文本之间投票：只要一条含汉字，整组按表意式；
- 布局是先序，外层结论压过内层，整条状态栏因此共用一条基线。

`n->baseline` 存的是 `枚举 + 1`：`CUI_BASELINE_ALPHABETIC` 的枚举值就是 0，
直接存 0 会与"尚未决定"混为一谈，读取端退回自动判定，已经统一的整排又被拆散。

### 图标：按字形轮廓几何定位

```c
/* 绘制端：中心取自设计边界，目标中心取同行文字的光学中心 */
gy = roundf(center + cui__glyph_center_above(ui, glyph) * gs_px + 0.5f);
```

三处细节都有实测依据，改动前先看这几条：

1. **边界来自轮廓，不来自 `DWRITE_GLYPH_METRICS`**。后者的 `topSideBearing`
   与 `verticalOriginY` 是**竖排**语义，横排字形套用时下沿恒等于基线（实测
   所有字形 `bottom == 0`），上沿则随字形乱偏。Lucide 的 ×（U+E1B2）按它算
   出的中心是 `0.396em`，而实际墨迹中心是 `0.54em`——13px 下差 1.85 像素，
   这正是"芯片上的叉明显偏高"的原因。现在改走
   `IDWriteFace::GetGlyphRunOutline`，用几何 sink 求包围盒（含贝塞尔极值），
   图标一律得到 `0.500em`，与 Lucide/Codicon 的 1em 设计网格一致。
2. **用 `gs_px` 而不是 `size`**。正文里混入的图标会被放大 1.15 倍；用请求
   字号算设计中心会少算 15% 的高度，图标随之整体偏上。
3. **`+ 0.5` 是像素中心约定**。位图原点落在像素上边界，而"中心"指像素中心，
   两者差半个像素；不加这一项所有图标统一偏高 0.5 像素。

图标节点**跳过** `cui__text_center_offset`（`cui__font_is_icon` 判断）：图标是
图形，按 cap/汉字字身框居中会让它随字体度量偏移，等于把"文字那套"硬套到图标上。

私用区码点（`U+E000..U+F8FF`）在 `cui__text_baseline_auto` 与
`cui__has_ideograph` 里都**不算汉字**：它们是图标，按码点大小一律判成表意式，
图标就会按汉字字身框居中，比拉丁字母的 cap 中心高约 `0.09em`（13px 下 1.2 像素）。

本机实测（`CUI_GALLERY_PAGE=2`，Inputs 页 Topics 芯片，13px 正文）：

| | × 墨迹 | 文字 cap 上沿..基线 | × 中心 − cap 中心 |
|---|---|---|---|
| 改动前 | 中心 503.0 | 501..509（中心 505） | **−2.0** |
| 改动后 | 中心 505.5 | 501..509（中心 505） | **+0.5** |

日志查看器状态栏（"ℹ 已打开: sample.log"，12px）：

| | 图标墨迹 | 文字墨迹 | 差 |
|---|---|---|---|
| 第一轮（去掉误加的光学居中） | 780..791（中心 785.5） | 781..791（中心 786.0） | 0.5 点 |
| 本轮（轮廓边界 + 半像素） | 781..792（中心 786.5） | 781..791（中心 786.0） | 0.5 点 |

图标墨迹高 12（偶数），中心只能落在半像素上，0.5 是这类对齐的下限。

### 回退字形与主字体同基线

`cui__fallback_shift` 已删除。汉字不再相对西文整体下沉 0.13em：回退字体就像
"内嵌"在主字体里，两者共用 DWrite 给出的唯一基线。历史上的下沉是为了让两种
文字的墨迹中心对齐，代价是行内基线不唯一、字形随文案上下浮动，且与浏览器、
Skia、GPUI 的行为都不一致。

### 度量探针

探针函数 `cui__font_metrics_dump` / `cui__font_glyph_dump` 只在定义了
`CUI_TEXT_PROBE` 时编译，**默认构建里根本不存在**（不进 stdio、不建位图、
不占代码体积）。要用时必须在编译命令里显式打开，且宏要对库源码同时生效：

```bash
bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
     -o build/probe_metrics.exe -s "cui/tests/probe_metrics.c" \
     --objdir build/obj_metrics -D "/DCUI_TEXT_PROBE=1"
```

只给探针源文件 `#define` 而不给库源码定义，会因函数体被裁掉而链接失败；
探针文件顶部有 `#error` 守着，忘记加宏会直接提示而不是报一堆 `LNK2019`。

```c
cui_app_frame(app);
cui__font_metrics_dump(cui_app_ui(app));   /* 一行一字体，含原始与派生度量 */
```

完整示例见 `cui/tests/probe_metrics.c`（隐藏窗口、不占屏幕，编译后直接运行），
输出形如：

```
font[2] upem=2048 asc=1.0156 desc=-0.2544 ink_top=1.0361 ink_bottom=0.2554
        line_asc=1.0361 line_desc=-0.2554 cap=0.7563 xh=0.5400 cjk_top=0.8442
    size=13.0  lh=18.79  ascent=14.47  off_latin=-0.07  off_ideo=0.41  cap=10.00  ideo=10.98
```

改动任何与基线有关的代码前先跑它看数值，不要目测调 ±1。

单个字形的核对用 `cui/tests/probe_icon_ink.c`：它把每个字形的"设计边界中心"
与"栅格化位图盒"并排打出来，最后一列是**按设计中心定位后墨迹中心相对目标的
偏差**——那一列就是肉眼看到的错位量，正数是偏低、负数是偏高。编译时同样要
带 `-D "/DCUI_TEXT_PROBE=1"`。

```
U+E1B2 gid=165 icon=1 设计上=-0.7910 设计下=-0.2090 设计中心=0.5000
    13px: 位图盒 y0=-11 h=9  墨迹中心=-7.00  设计中心定位后=-0.50  偏差=-0.50 px
```

### 尚未完成

无。文本路径已不含任何"绘制后测量"：居中、图标定位、回退混排全部读字体设计
度量。若后续要接多栏排版，建议再加 `StrutStyle`（固定 `line_ascent/line_descent`），
让多行行距不再依赖字体 hhea 值。

## 组件实验室（hello.c）

顶部一条工具条：版本徽标、8 个 accent 色板（可点）、Light/Dark 分段控件（`Ctrl+J` 也能切）。
下面是一个滚动页，12 个分区覆盖 `cui_widgets.c`、`cui_textedit.c`、`cui_controls.c`、
`cui_overlay.c`、`cui_loading.c`、`cui_charts.c` 的公开组件：

| 分区 | 覆盖的组件 / 关键选项 |
|---|---|
| **Text** | `cui_heading`(1–4)、`cui_label`、`cui_secondary`、`cui_muted`、`cui_code`、`cui_kbd`、`cui_link`、`cui_text`（居中/右对齐/nowrap 省略/行高/等宽数字）、`cui_textf`、`cui_icon` |
| **Buttons** | `cui_button` 六个 variant、三种 size、`icon`/`icon_right`、`loading`、`disabled`、`selected`、`color`、`full_width`；`cui_icon_button` 六种（带 tooltip + 快捷键提示） |
| **Badges and avatars** | `cui_badge`（9 个 tone、dot、solid、icon、三种 size）、`cui_avatar`（size/status/square）、`cui_avatar_group` |
| **Selection** | `cui_checkbox`（description / disabled / indeterminate）、`cui_switch`、`cui_radio`、`cui_radio_group`、`cui_slider`（step、format、show_value、disabled）、`cui_range_slider`、`cui_chip`、`cui_rating` |
| **Text input** | `cui_input`（label/icon/hint/error/password/clearable/prefix/suffix/read_only/disabled/三尺寸）、`cui_search`、`cui_textarea`、`cui_number` |
| **Select, date and color** | `cui_select`（普通 + searchable combobox + 图标）、`cui_date_picker`、`cui_calendar`、`cui_color_picker` |
| **Navigation** | `cui_tabs`（underline + pill + 图标）、`cui_segmented`、`cui_nav_section`、`cui_nav_item`（icon/badge/selected/group）、`cui_breadcrumb`、`cui_pagination`、`cui_stepper` |
| **Menus, popovers, dialogs** | `cui_menu`（label/separator/shortcut/checked/danger/disabled/icon_only）、`cui_context_menu`、`cui_popover`、`cui_tooltip`、`cui_toast`（tone/action/show_timer/sticky）、`cui_alert`（4 tone、dismissible） |
| **Feedback** | `cui_progress`（确定值 / dither / indeterminate / tone / 自定义高度）、`cui_meter`、`cui_spinner` **全部 15 种样式**、`cui_skeleton`、`cui_skeleton_group`(dither) |
| **Data display** | `cui_metric`（delta、delta_label、sparkline、icon、lower_is_better）、`cui_card`（default/hoverable/muted/selected）、`cui_empty_state`、`cui_image`（程序化 RGBA 纹理 + tint + `cui_image_update` + 退出时 `cui_image_destroy`）、`cui_canvas`（自绘 + 命中矩形）、`cui_focused_id` / `cui_focus_visible`（实时焦点内省） |
| **Charts** | `cui_line_chart`(area/smooth)、`cui_bar_chart`、`cui_donut_chart`、`cui_sparkline`、`cui_gauge`、`cui_pattern_meter`(grayscale) |
| **Layout** | `cui_split`（可拖分隔条 + ratio 持久）、`cui_row`(wrap)/`cui_column`/`cui_separator`/`cui_spacer`、`cui_scroll` |

另有三个浮层：`cui_dialog`（可拖动/可缩放）、确认对话框、`cui_sheet`。

### 静态截图（无人值守跑）

```bat
set CUI_SCREENSHOT=shot.png
set CUI_SCREENSHOT_FRAMES=40
set CUI_LAB_SCROLL=2850     :: 可选：页面滚动到该偏移，用来截指定分区
set CUI_LAB_DARK=1          :: 可选：直接以深色主题启动
hello.exe
```

`CUI_LAB_SCROLL` / `CUI_LAB_DARK` 是 `hello.c` 自己读的环境变量，只为批量截图方便，正常使用时不设即可。

## 一个必须知道的坑：标签就是 ID

第一版实验室里，按钮卡片有个 `cui_button(ui, "Disabled", .disabled = true)`，滑块卡片有个
`cui_slider(ui, "Disabled", ...)`。两者**标签相同 → 身份相同 → 共用同一块 `cui_state`**，
后果是按钮区上方出现一个 3 倍大的残影和巨大的焦点环，而两处控件本身看起来都正常。

诊断过程（可复用的方法）：

1. 现象随滚动移动 → 属于内容，不是窗口层覆盖；
2. 用最小程序复现（20 行：按钮卡 + 滑块卡），把 `cui_last_rect` 打出来 → 矩形正常，说明不是布局；
3. 把滑块标签从 `"Disabled"` 改成 `"Disabled slider"` → 残影消失，坐实是**标识撞车**。

修复分两步，缺一不可：

- 每个分区包一层 `cui_id_scope(ui, "buttons") { ... }`，把重名限制在本分区内；
- 同一分区内仍重名的（`Disabled` 出现在 switch / slider / chip 上）改成语义化名字。

**结论：这个框架里 label 参与 id 计算，页面上所有可交互控件的 label 必须唯一。**
循环里用 `cui_push_id_int(ui, i)`，同标签多实例用 `"Edit##profile"` 的 `##` 写法。
（`cui.h` 里有 `id` 参数的组件如 `cui_input`/`cui_select`/`cui_tabs` 不受影响，它们的 id 是显式字符串。）

## 1.5.0 同步是怎么做的

不能直接覆盖：`cuiwin` 不是基于 tag `v1.4.0`，而是基于 fork 跟的上游 **main**（`c8baf35`，
即 `CUI` 仓库里 merge commit `16f237d` 的 master 侧父提交），上面叠了 DirectWrite 补丁。
所以用了三方合并，每个文件执行 `git merge-file ours base theirs`：

| 角色 | 来源 |
|---|---|
| base | `git show 16f237d^2:<file>`（上游 main，无 DW） |
| ours | `CIMT/cuiwin`（= fork HEAD，含 DW） |
| theirs | `CUI-1.5.0` |

结果：24 个文件里只有 **8 处冲突**，其余全自动合并，DW 标识符（`CUI_WIN_TEXT`/`cui_dw_*`/
`CUI_ATLAS_BPP`/`CUI_SHADE_WIN_TEXT`）逐文件核对，**一处没丢**。

### 8 处冲突的处置

| 文件 | 冲突 | 处置 |
|---|---|---|
| `platform/cui_app_win32.c` | 5 | **整文件用 1.5.0 原版**。fork 对该文件的改动只有 `CUI_WIN32_IMM` 那套 IME 定位，1.5.0 已重写得更完整（TSF 走候选位置、日韩输入法走排除矩形、隐藏系统 caret、DWM 动画期间关 vsync） |
| `cui_textedit.c` | 2 | 用 1.5.0。光标绘制与 IME 锚点都已被上游重写，且同样修了「行首光标被裁剪」 |
| `render/cui_render_gl.c` | 1 | 两者都保留：1.5.0 的 `bayer8()`（抖动）+ fork 的 `void shade()` 入口（下面的 `main()` 还在调 `shade()`） |
| `cui_platform.h` | — | 首轮漏了，编译报 `present_fast` 不存在才补上（`cui_app` 结构体在这里） |

### 必须记住的一个坑：shade 枚举撞号

1.5.0 新增 `CUI_SHADE_DITHER = 5`，而 fork 的 `cui_dw_bridge.h` 里 `CUI_SHADE_WIN_TEXT` 也是 **5**。
撞号的后果很隐蔽：hello 文本照常渲染（WIN_TEXT 分支先命中），但**所有 1.5.0 抖动组件**
（dither 进度条、dot spinner、veil、pattern meter）会被当成文字采样，画成空的或错的。

已改为 **6**，共三处：

- `src/cui_dw_bridge.h`：`#define CUI_SHADE_WIN_TEXT 6`
- `src/render/cui_render_gl.c`：GLSL 里两处硬编码 `mode==5` 与 `int(v_params.y+0.5)==5` → `6`
- 软件渲染器用的是宏，自动跟随

**以后再加 shade 模式，先看 1.5.0 的 `CUI_SHADE_*` 用了哪些值。**

### CUI_WIN_TEXT 的保留方式

- `src/cui_dw_bridge.cpp`（440 行 C++17 COM 封装）、`src/cui_dw_bridge.h`、
  `include/cui/cui_wintext.h` 三个文件原样保留（1.5.0 没有它们）。
- `cui_text.c` 的 25 个 `#ifdef CUI_WIN_TEXT` 块全部保留；打开时用系统字体
  （Segoe UI / Microsoft YaHei UI / Consolas），`.rdata` 不装 Inter/Geist，只留 Lucide 图标。
- 编译需要 `CUI_WIN_TEXT`、`CUI_WIN_TEXT_AUTO_CENTER=1`、`CUI_WIN_TEXT_GL_LCD=1` + `dwrite.lib`，
  由 `build.bat` 与 `hello.vcxproj` 同时给出。

### 新增 / 未纳入的 1.5.0 文件

1.5.0 新增 4 个源文件。逐个试过链接：

| 文件 | 处理 | 原因 |
|---|---|---|
| `cui_loading.c` | **已加入** | `cui_spinner` / dither spinner 在这里，组件族常用 |
| `cui_canvas.c` | 未加入 | 依赖 `cui_toolbar_*`（在 `cui_chrome.c`），会连锁拖进整库 |
| `cui_creative.c` | 未加入 | 依赖 `cui_gradient_eval`（`cui_viz.c`）与 `cui__draw_checker` |
| `cui_voice.c` | 未加入 | 依赖媒体/播放器族 |

实验室里用到的 `cui_canvas` 来自 `cui_widgets.c`（不是 `cui_canvas.c` 的 format bar 那套），
所以不受影响。

## 体积

| 配置 | hello.c 是 24 行示例时 | 现在的组件实验室 |
|---|---|---|
| Release + `CUI_WIN_TEXT`（`/MD`） | 228,352 | **428,544** |
| Release + 内嵌字体 | 305,152 | **504,320** |
| Debug（`/MDd`） | 714,752 | **804,864** |

实验室多出的约 200 KB 是 12 个分区的绘制代码、图表与 15 种 spinner 的几何，不是配置差异。
配置方面的结论不变：

- **`cl` 默认 `/MT` 会多吃 197 KB**（printf/locale/浮点格式化/SEH 表）；
- 把 obj 打成 `cui.lib` 再链接与直接传 obj **体积完全相同**，省体积靠的是 `/Gy /Gw` +
  `/OPT:REF /OPT:ICF`，不是静态库。

## 已验证

| 项 | 结果 |
|---|---|
| MSVC 14.44.35207 (v143) + Windows SDK 10.0.26100.0，x64 | 编译 **0 错误 0 警告** |
| `build.bat`（Release + DW） | `hello.exe` 428,544 字节，依赖 `DWrite.dll` |
| `build.bat fonts`（内嵌字体） | `hello_fonts.exe` 504,320 字节 |
| `build.bat debug` | `hello_d.exe` 804,864 字节（`/MDd`） |
| 组件实验室出图 | Light 与 Dark 两种主题、12 个分区逐屏核对：无重叠、无裁剪、无缺字 |
| 15 种 spinner / 3 种进度条 / dither 骨架屏 | 全部正常（含 1.5.0 新增抖动路径，证明 shade 枚举修复有效） |
| 图表 | 折线（area+smooth）、柱状、环形、sparkline、gauge、pattern meter 全部带轴/图例/悬停 |
| 空闲 CPU | 0（无动画时事件驱动休眠） |

> 本机安全策略禁止直接调用 MSBuild，`hello.sln` / `hello.vcxproj` 的编译参数与 `build.bat`
> **逐项一致**（23 个编译单元、17 个头、`/MD`、`CUI_WIN_TEXT` 三个宏、`dwrite.lib`、
> `/OPT:REF /OPT:ICF`、`mainCRTStartup`），命令行已完整走通。

## 为什么是这 22 个 .c

库是"一整个"的：`cui.h` 里 470+ 个函数互相引用，最小集按**链接闭包**收，不按功能挑。
实验室不调用的组件（命令面板、tree、table）也必须进来，因为引用它们的符号在链接期就要解析：

| 缺失符号 | 出处 |
|---|---|
| `cui__text_field` | `cui_textedit.c`（被 `cui_overlay.c` 的命令面板用） |
| `cui_sparkline` | `cui_charts.c`（被 `cui_widgets.c` 的 `cui_metric_ex` 用） |
| `cui__paint_annotations` / `cui__copy_annotations` | `cui_instrument.c`（被 `cui_charts.c` 用） |
| `__imp_RegOpenKeyExW` 等 | `advapi32.lib`（`cui_app_win32.c` 读系统亮/暗主题） |

## 想加回某个组件

1. 拷 `cui_xxx.c` 到 `src/`，**连同它引用的族一起**（1.5.0 的组件跨文件依赖比 1.4.0 多）；
2. `hello.vcxproj` 加 `<ClCompile Include="src\cui_xxx.c" />`，`filters` 归组；
3. 编译；链接报缺符号时按提示补文件（`build.bat` 用 `src\*.c` 通配，不用改脚本）。
