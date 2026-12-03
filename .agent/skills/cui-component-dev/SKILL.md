---
name: cui-component-dev
description: 在本仓库（CIMTools / cuiwin，CUI 1.5.0 的 Win32 子集）中编写、修改或调试 CUI 自定义组件时使用。覆盖 widget/ 目录下的组件实现、布局与滚动、文本垂直居中、主题绘制、cui_internal.h 内部接口、MSVC 构建、自检/拖拽测试与截图像素级验收。触发词：cui 组件、自定义控件、widget、cui_sidenav、cui_internal.h、侧边栏、滚动条压字、文本没居中、FILL 撑高、CUI_WIN_TEXT。
agent_created: true
---

# CUI 自定义组件开发

本技能把"能写出正确 CUI 组件"所需的隐性知识固化下来：哪些接口能碰、布局怎么会算出这个尺寸、
文本为什么偏下 1 点、滚动条为什么压在图标上、以及怎么用像素量测证明改对了。
读完本文件即可动手；细节按需打开 `references/` 下的分册，不必再通读 3 万行 CUI 源码。

## 三条必须先接受的事实

1. **CUI 是即时模式（IMGUI）框架，但节点树是显式的**：每帧重建节点、布局、绘制。
   没有"控件对象"可持有，跨帧的一切都靠 `cui_state(ui, id, size)` 按 id 持久化。
2. **本项目的 CUI 是裁剪过的 Win32 子集，不是上游全量**：`cui/src` 下只有 21 个 `.c`
   加 1 个 C++ 桥接（`cui_dw_bridge.cpp`），文本默认走 DirectWrite（`CUI_WIN_TEXT`）。
   改动前先确认目标文件在 `cui/src` 里存在。
3. **公开 API 不足以写复杂组件**：`cui_canvas` 只给整块画布一个命中矩形，做不出
   "一行一个可 Tab 入口 + 行内徽标"。真实组件（`cui_nav_item_ex`、`cui_badge`）
   都走 `cui_internal.h`。所以本项目的组件 `.c` **必须与 CUI 源码一起编译**，
   并 `#include "cui_internal.h"`。

## 工作流

### 1. 定位：先读最接近的现有实现，不要从零设计

| 要写的东西 | 先读 |
|---|---|
| 列表/导航行、可选中项 | `cui/src/cui_controls.c` 的 `cui_nav_item_ex`（771 行起） |
| 带徽标/圆点的行内元素 | `cui/src/cui_widgets.c` 的 `cui__icon_node` / `cui_badge_ex` 调用点 |
| 可滚动面板、自绘滚动条 | `cui/src/cui_widgets.c:1203 cui__scroll_begin_ex` 与 `:1268 cui__paint_scrollbars` |
| 双形态/插值动画 | `widget/cui_sidenav.c`（本项目已完成的范例，几何全部是 t 的插值） |
| 浮层/菜单 | `cui/src/cui_overlay.c` 的 `cui__float_begin` 用法 |

同时确认三件事：这个组件会不会被多个实例使用（决定 id 策略）、
内容会不会超长（决定是否要滚动/省略）、尺寸由内容决定还是由父容器决定（决定 `FIT`/`FILL`）。

### 2. 设计：先定"谁决定尺寸"，再定几何

把组件拆成**容器行/列 + 自绘叶子**，而不是一个巨型 `paint` 回调：

- 尺寸链：外层给 `CUI_PX`/`CUI_FILL`；内部条目给显式宽高，尽量不用 `CUI_FILL` 跟着
  一个"故意的宽度把戏"走（见 `references/layout-rules.md` 的滚动区章节）。
- 每个可交互条目 = 一个节点 + `cui__mark_interactive` + `cui__interact`；
  文字/图标若用 `cui__text_node` 建子节点，就不要在 paint 里再画一遍。
- 需要跨形态插值时，把所有几何写成 `t` 的 `lerp`，并让 `t` 由 `smoothstep` 平滑；
  不要写 `if (mode) {...} else {...}` 两套几何，否则中间帧会跳。

### 3. 实现：用下面的骨架，按顺序填空

```c
#include "cui_internal.h"          /* 必须：节点/交互/弹簧都是内部接口 */
#include "cui_xxx.h"               /* 自己的公开头，只暴露 cui_ctx* 与纯数据 */

typedef struct {                   /* 跨帧状态：只放"能重建也无所谓"的东西 */
    cui_spring width;
    int mode, selected;
    bool inited;
} xxx_state;

bool cui_xxx_ex(cui_ctx *ui, const xxx_entry *items, int count, const xxx_opts *o) {
    if (!ui || count < 0) return false;
    cui_id base = cui_make_id(ui, (o && o->id) ? o->id : "#xxx");

    /* ① 交互要读"上一帧"的命中矩形，所以必须在建节点之前处理 */
    cui_interact r = cui__interact(ui, base ^ 0x1234u, CUI_IF_DRAG);
    xxx_state *st = cui_state(ui, base, sizeof *st);
    if (!st->inited) { st->width.x = 68; st->inited = true; }   /* 首帧给初值，别从 0 弹 */

    /* ② 本帧几何先用上"本帧刚算出的状态"，不要等布局回写 */
    float w = cui__spring(ui, &st->width, target_w, CUI_SPRING_MORPH);

    /* ③ 建树：外层 → 面板 → 内容 */
    int row = cui__node_new(ui, base);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW; rn->h = CUI_FILL; rn->w = CUI_PX(w);
    cui__open(ui, row);
    ...
    cui__close(ui);            /* 与 cui__open 成对；漏了会把兄弟节点建成子节点 */

    return r.clicked;
}
```

公开头里另外导出**纯函数**（几何、阈值、文本格式化），它们不需要 `cui_ctx`，
因此能被 `--selftest` 直接覆盖——`cui_sidenav_measure/mode_for_width/badge_text`
就是这么做的，29 项自检不建窗口。

### 4. 构建：三选一，别发明第四种

| 场景 | 命令 |
|---|---|
| 只编 CUI 自带的示例 | `cui\build.bat`（Release + DW） |
| 编组件测试 | `widget\tests\build.bat`（`run` / `shots` / `metrics` / `clean`） |
| 集成进应用 | `win32\CIMTools.vcxproj`（已包含 `widget\cui_sidenav.c`） |

从 Git Bash 里调 MSVC 时用 `scripts/build_msvc.sh`（本机 `cmd.exe` 被沙箱拦截，
且 MSYS 会把 `/utf-8` 改写成路径）。参数、坑与逐项解释见 `references/build-and-verify.md`。

### 5. 验收：三件事缺一不可

1. **全量重建 0 警告 0 错误**（`/W4` + 既有豁免清单，不要新增警告）。
2. **自动测试**：纯逻辑 `--selftest`、合成输入 `--dragtest`。
3. **像素级截图核对**：`CUI_SCREENSHOT` 存 PNG，再用 `scripts/measure_png.py`
   量墨迹包围盒、分隔线位置、滚动条落点。目视只能发现"明显不对"，
   居中差 1 点、滚动条压 2 点只有量像素才看得出来。

## 十条铁律

1. **id 就是身份**：label 参与 id 计算，两个控件同名 = 共用状态 = 残影/错位。
   多实例用 `cui_push_id(ui, 实例名)`，循环用 `cui_push_id_int(ui, i)`，
   同标签多份用 `"标签###唯一后缀"`。详见 `references/internals.md`。
2. **`paint_data` 必须 `cui__frame_alloc`**。节点树在 `cui_end_frame` 里才绘制，
   组件函数返回后栈变量已失效；用局部变量地址会画出随机内容。
3. **文本只传递指针不拥有**：`cui__text_node` 内部 `cui__frame_strdup` 了，
   `cui_draw_text` 没有——paint 回调里画的外部字符串必须活到帧末。
4. **垂直居中不能用 `cui_measure_text().height`**，必须
   `y = cy - cui__font_line_height(...)*0.5f + cui__text_center_offset(...)`。
   该偏移已是纯字体度量（cap / 汉字字身框），与文案内容无关；同一排条目由
   行容器统一写 `n->baseline`，绘制端自动沿用，不用你手算。
   （`measure().height` 的 1.45 倍是排版魔数，见分册。）
   **图标不要套这套偏移**：图标节点跳过 `cui__text_center_offset`，绘制端按
   字形**轮廓包围盒**中心定位（`cui__glyph_center_above` → `cui_dw_ink_bounds`
   → `GetGlyphRunOutline`），目标中心取同行文字的光学中心。注意两点：
   边界不能用 `DWRITE_GLYPH_METRICS`（竖排语义，会让图标整体偏上 1.5–2 像素）；
   私用区码点 `U+E000..U+F8FF` 不是汉字，不能按码点大小判表意式。
   给图标手写 `-1`/`-2` 之类的补偿，一定会随字号漂移。
   **回退字形不要加下沉**：汉字与西文共用 DWrite 的一条基线，`cui__fallback_shift`
   已删除，别再复活它。
5. **`CUI_FILL` 不是"等于剩余空间"**：空间不足时会被冻结到 `max(minc, min_h)`，
   这就是"窗口变矮、内容被切"的根因。容器最小内容高由子节点自然高决定，
   滚动区则把 `minc` 压到只剩内边距。
6. **滚动区的内置滚动条位置写死**（右缘内侧 3~9 点，6/8 宽），没有样式项也关不掉。
   窄组件要么加宽滚动区把它推出裁剪框，要么自己画。见 `references/patterns.md`。
7. **输入要在建树之前注入**：`mpressed`/`mreleased` 在 `cui_end_frame` 末尾清空；
   而 `ui->hot` 来自上一帧命中表，所以合成点击前先让指针停 2~3 帧。
8. **跨帧状态必须可重建**：`cui_state` 约 300 帧未访问会被 GC，没有"常驻"档位，
   不能当唯一真相。需要资源时用 `cui__state_set_dtor` 注册析构；用户摆出来的布局
   （停靠空间、分栏）由**宿主每帧 `cui_dock_save` 存一份文本、再作为 `.layout` 喂回去**
   （`references/internals.md` §6）。
9. **动画用语义 token，不要手写秒数**：`CUI__T_HOVER`(0.14)、`CUI__T_STATE`(0.18)、
   `CUI_SPRING_MORPH`(0.42,0.16)、`CUI__PRESS`(0.97)。主题 `motion=0` 时框架会自动跳过。
10. **颜色只用主题令牌**：`CUI_C(ui, ACCENT)`、`CUI_C(ui, TEXT_SECONDARY)`。
    原始 RGB 在深色主题下必翻车；需要透明叠加用 `cui_alpha`。

## 帧内执行：资源与可见性

绘制函数每帧跑一遍，所以帧内代码分三档：

- **状态读取、局部变量**：随便写。
- **资源获取**（字体、纹理、句柄）：取一次就缓存；位置要落在"真要画"的作用域里。
- **创建型调用**（`*_load` / `*_create` / `malloc` / `fopen` / `pcre2_compile`）：
  **禁止**出现在 draw/paint 路径。命中即缺陷，除非紧跟一次性守卫并在注释里写明。

一条判断法：**只在 `cui_sheet` / `cui_popover` / `cui_dock_panel` 的 body 里用到的值，
不能写在 `begin` 之前**。这些容器不可见时 `begin` 返回 false（`CUI__SCOPE_IF`），
body 与 `end` 都不执行；写在前面就是"面板关着也白算"，很容易连带每帧创建资源。

反例（2026-12，真实事故）：`lexer_panel_draw()` 在顶部取等宽字体，而它只在抽屉 body
里用 —— 抽屉关着也每帧新建 2 个 DirectWrite 字体（15 KB/帧），挂机一晚 6.8 GB，
CPU 还因每帧遍历字体表从 0.4% 爬到 2.2%。两层修法：挪进 body + 加载接口去重。

**反向也成立**：数据通路不能挂在可见性上。串口收包泵在 `uartview_page_tick()`
（帧首无条件调用），不在 `uartview_page_draw()` 里，否则换页/最小化就静默丢包。

**异步队列要有"不绘制"的泵**：`cui_logview_view_append` 只提交任务，完成项由
`cui_logview_view_draw` 里的 `lv_poll` 回收。视图在后台标签页不绘制时，32 个写槽
会被完成项占满，之后所有追加都返回 `WOULD_BLOCK`（实测 400 次只成功 32 次）。
所以组件要提供 `cui_logview_view_pump()`：只收 IO 结果、不排版，宿主的每帧 tick
对**所有**实例调用，与前台/后台无关。

**标签文字会变，id 不能跟着变**：`cui_make_id` 默认拿文字当种子，"字节 1.2 MB"
这种每帧上涨的标签会让控件每帧换 id —— 悬停补间和提示气泡计时（要求
`ui->hot == tt->anchor`）全部复位，表现是气泡一闪一闪。写法 `"字节 1.2 MB###lv.size"`：
`##` 前是显示文字、`###` 后是 id。判据：指针不动、内容在涨时 `ui->hot` 必须不变
（`CIM_LOG=1`）。

定量验证：同一 exe 用 `CUI_SCREENSHOT_FRAMES=1500` 连续跑 1500 帧，私有内存应持平；
斜率/帧数就是每帧泄漏的字节数。工程侧的完整规则见仓库根 `AGENTS.md`
「帧内执行：可见性、资源与数据泵」。

## 决策表：公开 API 还是内部 API

| 需求 | 用什么 | 理由 |
|---|---|---|
| 整块画布 + 少量命中区 | `cui_canvas`（公开） | 不需要逐行焦点 |
| 一行一个可 Tab/可拖拽入口 | `cui__node_new` + `cui__interact` + `cui__mark_interactive` | 公开 API 没有这个粒度 |
| 需要自绘但保留布局占位 | 节点 + `paint`/`CUI_NF_PAINT_AFTER` | 比 `absolute` 稳，参与布局 |
| 需要脱离布局叠在上面 | `cui__absolute` + `CUI_NF_PAINT_AFTER`（同级覆盖）或 `cui__float_begin`（跨层） | 浮动不参与父布局 |
| 弹簧/指数动画 | `cui__spring` / `cui__tween` / `cui__hover_fade` | 与全框架节奏一致 |
| 持久状态 | `cui_state` / `cui__state_lazy` | 按 id 存，自动 GC |
| 跨页/长时间要保留的布局 | 宿主每帧 `cui_dock_save` 存文本，下次作 `.layout` 传回 | 状态表只有缓存语义，几秒不画就回收 |
| 上一帧矩形（做锚点/拖拽） | `cui__prev_rect` / `cui__has_prev_rect` | 构建期只有上一帧结果 |

## 常见需求 → 做法

| 需求 | 做法 | 分册 |
|---|---|---|
| 悬停变底色 | `cui__tween(&st->hover, r.hovered, CUI__T_HOVER)`，再 `cui_alpha` 叠 `HOVER` | patterns |
| 按下缩放 | `cui__spring(&st->press, r.pressed ? CUI__PRESS_WIDE : 1, CUI_SPRING_SNAPPY)`，赋给 `n->scale` | patterns |
| 键盘焦点环 | `st->focus = tween(r.focus_visible)`；`CUI_NF_PAINT_AFTER` + `cui__draw_focus_ring` | draw-theme |
| 选中底色 | `cui_alpha(CUI_C(ui,ACCENT), dark ? 0.30 : 0.12)`（浅色 12% 深色 30%） | draw-theme |
| 文本超宽省略 | `cui__draw_text_ellipsis`，或自己按 UTF-8 边界算前缀 + "…" | text-rendering |
| 计数徽标 `99+` | 纯函数格式化 + 胶囊宽 `max(h, 文本宽+2*pad)`，`DANGER` 底白字 | patterns |
| 内部滚动 | `cui_scroll_begin` + `cui_scroll_to`；条目别再用 `FILL` 跟滚动区宽 | layout-rules |
| 拖拽改宽度 | 上一帧 `cui__interact(handle, CUI_IF_DRAG)` → `drag_w = clamp(mx - panel.x)`；松手后弹簧吸附 + 滞回切形态 | patterns |
| 分组标题折叠后退化成线 | 同一条目数组里放 `SECTION`，按 `t` 在"标题文字"与"短分隔线"之间切换 | patterns |
| 多实例 | 全部子 id 由 `opts.id` 派生，并 `cui_push_id` 包住内部循环 | internals |
| 输入框做等宽/彩色预览 | `cui_input(..., .font = mono, .color = ink, .background = back, .height = 30)`（alpha=0 回退主题） | api-map |
| 一行里塞两个紧凑色块 | `cui_color_picker_ex(..., .size = CUI_SIZE_SM, .compact = true, .allow_clear = true)` | api-map |

## 诊断手册（症状 → 第一嫌疑）

| 症状 | 先查 |
|---|---|
| 出现残影、错位、双份焦点环 | id 撞车（同名 label / 没做 id 作用域） |
| 文字/数字偏下约 1 点 | 少了 `cui__text_center_offset`；用了 `measure().height` 当基准 |
| 窗口变矮后底部被切、滚不到 | 祖先 `FILL` 被 `minc` 冻结撑高；给行加 `max_h = ui->vh`，右栏套滚动区 |
| 滚动条压住图标/文字 | 内置条固定在右缘内侧；滚动区加宽 6 点推出裁剪框 |
| 徽标数字消失 | 自写封装把 `len < 0`（=strlen）当空串返回 |
| 拉宽时条目被裁一半 | 条目宽用了 `FILL`，跟着"加宽的滚动区"走；改显式宽度 |
| 拖拽滞后一帧 | 拖拽交互写在了建节点之后，本帧宽度没用上新值 |
| 首帧元素从 0 飞入 | 弹簧/状态没在首次使用时给初值 |
| 自绘内容盖住子节点 | `paint` 默认在子节点之前画；要覆盖就加 `CUI_NF_PAINT_AFTER` |
| 窗口出现一条空白/控件错位 | `cui__open`/`cui__close` 没成对 |
| 中文注释引发 C4819 / C2001 | 源文件编码或 MSYS 把 `/utf-8` 改写成了路径 |
| 改了 `cui_state` 结构体但行为诡异 | 旧状态尺寸在增长时保留旧内容；改名 id 或加版本后缀 |

## 参考分册

| 文件 | 内容 |
|---|---|
| `references/api-map.md` | 公开 API 全景：布局、文本、绘制、主题、输入、组件清单，含语义要点与源码位置 |
| `references/internals.md` | `cui_node` 字段、`CUI_NF_*`/`CUI_IF_*`、交互与状态、绘制顺序、内部函数签名 |
| `references/layout-rules.md` | 五趟布局、`FILL` 冻结、`minc`、滚动区、绝对定位、撑高问题的完整推导 |
| `references/text-rendering.md` | `CUI_WIN_TEXT` 链路、`AUTO_CENTER`、居中公式、度量差异、UTF-8 安全截断 |
| `references/draw-theme.md` | 令牌表、颜色混合、圆角/运动档位、绘制原语、焦点环、深色主题对比 |
| `references/build-and-verify.md` | cl/link 全参数、vcxproj 集成、Git Bash 构建、截图自动化、像素量测与测试骨架；应用级构建脚本 `tools/build_app.sh` 与 `build/` 产物规则 |
| `references/debug-harness.md` | 注入 harness：用脚本点击/输入/按键、找控件坐标、卡死根因、命中表与节点树的区别、常用配方 |
| `references/patterns.md` | 10 个可复用组件模式（行、徽标、弹簧、双形态、拖拽、自绘滚动条……）与反模式 |
| `references/case-sidenav.md` | 完整案例复盘：`cui_sidenav` 的设计、5 个真实 bug 的根因与修法、验收数据 |

## 脚本

```bash
# 应用级全量构建（首选）：中间物全部进 build/，不污染仓库根
bash tools/build_app.sh                 # 正式 → win32/x64/Release/CIMTools.exe
bash tools/build_app.sh --harness       # 注入版 → build/harness/CIMTools.exe
bash tools/build_app.sh --check src/uartview.c   # 只语法检查

# 从 Git Bash 编译「CUI + 组件 + 测试」为一个 exe
bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
     -o widget/tests/test_xxx.exe -s "widget/cui_xxx.c widget/tests/test_xxx.c"

# 无人值守截图（环境变量由 CUI 的 app 层直接识别）
cd widget/tests && CUI_SCREENSHOT=shot.png CUI_SCREENSHOT_FRAMES=40 ./test_xxx.exe

# 用脚本点界面（点击/双击/输入/按键），详见 references/debug-harness.md
timeout 30 env CIM_SCRIPT="60:dclick:365,786;72:text:256000;76:key:enter" \
  CUI_SCREENSHOT=build/verify/edit.png CUI_SCREENSHOT_FRAMES=84 \
  ./build/harness/CIMTools.exe

# 像素量测：尺寸、某行横向色段、墨迹包围盒、放大裁剪
python .agent/skills/cui-component-dev/scripts/measure_png.py shot.png info
python .agent/skills/cui-component-dev/scripts/measure_png.py shot.png runs --y 300 --x0 0 --x1 90
python .agent/skills/cui-component-dev/scripts/measure_png.py shot.png bbox --x0 180 --y0 0 --x1 216 --y1 60 --color red
python .agent/skills/cui-component-dev/scripts/measure_png.py shot.png zoom --x0 0 --y0 0 --x1 70 --y1 140 --scale 8 --out _z.png
```

脚本只依赖 Python 标准库（本机没有 PIL），PNG 解码、反滤波、写回都是自己实现的。
