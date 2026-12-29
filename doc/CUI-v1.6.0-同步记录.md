# CUI v1.5.0 → v1.6.0 升级同步记录

> 项目：CIMTools（`D:\Hupo\CUI-Serial\CIMTools`）
> 官方上游：`D:\Hupo\CUI-Serial\CUI`（tag `v1.5.0` → `v1.6.0`）
> 记录日期：2026-12-28
> 方法：`git log/diff v1.5.0..v1.6.0` 分析上游变更；将本地 `cui/` 与官方 `v1.5.0` 逐文件 diff 得到本地自定义分叉；两者交叉做冲突检查。
> 结论先行：**本地是重度定制分叉，不建议整体合并 v1.6.0；按"低风险直接同步 / 中高风险手工合并 / 可选 / 不同步"四级选择性移植。**

---

## 一、基线与本地分叉概况

- 上游跨度：`v1.5.0..v1.6.0` 共 **254 个提交、156 个文件、+21876/−1594**；其中核心 `src/`+`include/` 57 个文件 **+10090/−1233**。
- 本地 `cui/` 为 **Win32 专用裁剪 + 深度定制** 分叉：仅保留 win32 平台与 GL/SW/D3D12 渲染器，新增 DirectWrite 文本桥，删减其它平台/渲染后端。
- 本地相对 v1.5.0 的主要分叉（diff 行数，`>`/`<` 计）：

| 文件 | 分叉行数 | 性质 |
|---|---|---|
| `include/cui/cui.h` | 5342 | 大量 API/选项定制 |
| `src/cui_layout.c` | 3027 | 布局深度定制 |
| `src/cui_font_data.c` | 2228 | 字体数据定制 |
| `src/cui_text.c` | 1916 | DirectWrite 文本路径 |
| `src/cui_core.c` | 1504 | 核心定制 |
| `src/cui_theme.c` | 989 | 主题定制 |
| `src/cui_overlay.c` | 819 | toast/弹层定制（含 description 换行/自适应） |
| `src/cui_draw.c` | 757 | 绘制定制 |
| `src/cui_internal.h` | 711 | 内部结构定制 |
| `src/cui_textedit.c` | 411 | 编辑控件定制 |
| `src/cui_chrome.c` | 425 | 外壳定制 |
| `src/render/cui_render_sw.c` | 182 | 注入 `CUI_WIN_TEXT` LCD 混合 |
| `src/platform/cui_app_win32.c` | 154 | win32 定制 |
| `src/platform/cui_app.c` | 200 | 应用层定制 |
| `src/render/cui_render_d3d12.c` | 45 | D3D12 维护 |

- 本地**新增**：`src/cui_dw_bridge.cpp/.h`、`include/cui/cui_wintext.h`（DirectWrite）。
- 本地**删除**：android/glfw/sdl2/x11 平台、vulkan/metal 渲染、ios 头。
- **本地已具备**（无需再同步）：`cui_app_wake`（worker 唤醒）、`cui_wants_keyboard`。

> 因核心文件分叉巨大，凡上游改动落在上述定制文件者，一律按"手工合并"评估，不做 `git merge`。

---

## 二、v1.6.0 上游变更总览（与本项目相关度标注）

### 新增（Added）
- **Board 画板**（思维导图/白板，`cui_nodes.c` +1938）——相关度低。
- **自定义标题栏** `cui_title_bar` / `custom_title_bar`（win32）——外观可选。
- **窗口背景材料** backdrops（Mica/Acrylic/blur，win32+DirectComposition）——外观可选；**D3D12 不支持**（保持不透明）。
- **全屏** `cui_app_fullscreen/restore/window_state`、`desc.fullscreen`——可选。
- **关闭前询问** `cui_app_set_intercept_close/close_requested`—— useful（串口工具防误关）。
- **循环式 live resize** `cui_app_set_live_frame`——可选。
- **`cui_app_set_sw_threads`** 软件渲染线程数——性能相关。
- **Click-on-press** `cui_set_click_on_press` 及 scope——交互可选。
- **`cui_focus_id`** 任意控件请求焦点—— useful（搜索框快捷键）。
- **新标点键** `[ ] ; ' \ `` `—— useful（快捷键绑定）。
- **系统 CJK 回退** `cui_font_add_system_fallback` / `load_system_cjk`——中文相关，但本地走 DirectWrite 已自带系统字体回退，**收益需评估**。
- **`day_first`** 日期日在前——中文习惯 useful。
- **表格分组行** `cui_table_group_row`、**`cui_table_reveal_row`**、**`descending_first`**—— useful（日志/数据表）。
- **Tabs badges/size**—— useful（功能页签计数）。
- **`cui_image_load_memory`**—— useful（内存图解码）。
- **`CUI_ALIGN_BASELINE`** 基线对齐——布局可选。
- JSON viewer 选中取值/`max_nodes`、command palette query、metric color、dependency-graph 边选项、trace/flame 时钟尺/悬停时间——部分 useful。
- 原生 Wayland、SDL3 后端、Android 软键盘、macOS 标题栏/背景、pinch 缩放——**不同步**（非 Win32 目标）。

### 变更（Changed）
- 软件渲染器大改：work-stealing 线程池、**Scroll-Blit 垂直滚动快路径**、damage rect、primitive 优化（`cui_render_sw.c` +944）——**高价值性能**。
- win32：**zero-copy DIB section + 局部 BitBlt**（`e8bcdc7`）——**高价值性能**。
- 文本：shaped 测量跨帧缓存（`5e29148`）、RTL 阅读序编辑、`cui_input_text` 过滤 ASCII 控制字符。
- `cui_app_set_opacity` 改名 `cui_app_set_backdrop_opacity`。

### 修复（Fixed，摘与本项目相关）
- **regex 硬化**：parse 深度上限、迭代 VM、步预算、`(?P<name>)`、`[\b]`、UTF-8 回溯（`c77aad5` 等）——**安全/稳定，本地 regex 未定制，可直接同步**。
- overlay：关闭 modal 归还焦点、popover 嵌套、toast 堆叠/对齐——与本地 toast 定制交叉。
- core：ID/disabled/clip栈溢出保护、`cui_wants_keyboard` 帧序安全、focus 请求清理。
- 输入：click 计数/出窗拖拽不跳变/快捷修饰键保留/滚轮主轴路由/键盘 keypad NumLock。
- charts：窄范围 float 精度、candlestick 焦点环、chart 滚轮路由。
- 大量组件动画/焦点/裁剪圆角修复。

---

## 三、建议同步清单（四级）

### A 级 · 低风险、直接同步（本地未定制或仅小改）
| 功能 | 上游 commit | 涉及文件 | 本地冲突 | 收益 |
|---|---|---|---|---|
| regex 硬化 | `c77aad5`,`0eb7623`,`5f64ea6`,`a44aa27` | `cui_regex.c` | 无（本地==1.5） | 安全/防卡死 |
| `cui_table_reveal_row` | `d689724` | `cui_data.c` | 极小(8行) | 表格滚动定位 |
| `cui_table_group_row`+焦点 | `3f07904`,`7a8c3ec`,`8dbc049` | `cui_data.c` | 极小 | 分组折叠 |
| `descending_first` | `8a7073a` | `cui_data.c` | 极小 | 排序习惯 |
| Tabs badges/size | `81027bd`,`7f2c95a`,`0cadc0b` | `cui_widgets.c` | 小(246) | 页签计数 |
| `cui_image_load_memory` | `de61fb2` | `cui_image.c` | 小(20) | 内存图 |
| `day_first` | `b3f6988` | `cui_strings.c` | 小(14) | 中文日期 |
| metric color | `f459df5` | `cui_widgets.c` | 小 | 数值着色 |
| charts 窄范围/焦点环/滚轮 | `7a78a1d`,`dc16585`,`fd8c3bf` | `cui_charts.c`,`cui_viz.c` | viz无/charts小 | 图表稳定 |
| JSON select/max_nodes | `3e32dad`,`2698f97` | `cui_devviews.c` | 小 | 调试取值 |
| 新标点键 | `257b671` | `cui.h`/平台 | 追加式 | 快捷键 |
| 滚轮主轴路由 | `5beef8d` | `cui_core.c` | 需小合并 | 滚动体验 |
| 出窗拖拽不跳变/click计数/修饰键保留 | `#330`,`#241`,`#253` 系列 | `cui_core.c` | 需小合并 | 输入稳定 |

### B 级 · 高价值但需手工合并（落在本地定制区）
| 功能 | 上游 commit | 本地定制冲突源 | 冲突 | 建议 |
|---|---|---|---|---|
| SW 渲染优化(Scroll-Blit/线程池/damage) | `2458b3d`,`66dcc38`,`2da21e7`,`3d1264e`,`d7a9385` | `cui_render_sw.c` 的 `CUI_WIN_TEXT` LCD 混合钩子 | 高 | 逐函数移植，保留 WIN_TEXT 分支 |
| win32 zero-copy DIB/局部BitBlt | `e8bcdc7` | `cui_app_win32.c` 定制 | 高 | 手工合并呈现路径 |
| shaped 测量跨帧缓存 | `5e29148` | `cui_text.c` DirectWrite 路径 | 高 | 仅移植缓存逻辑，适配 DW |
| `cui_focus_id`/click-on-press/栈溢出保护 | `e961d50`,`60f8253`,`f0c11d9`,`26e5c79`,`10cefa6` | `cui_core.c`(1504) | 高 | 追加式移植+回归 |
| `CUI_ALIGN_BASELINE` | `#301` | `cui_layout.c`(3027) | 高 | 可选，谨慎 |
| overlay 焦点归还/toast 堆叠 | `052629d`,`194b7b3`,`c1993e9`,`#276`,`#291` | `cui_overlay.c`(819) toast 定制 | 中高 | 合并时保留本地 description/自适应 |
| 系统 CJK 回退 | `8ffde94`,`67ed6ff` | DirectWrite 已自带回退 | 中 | 先评估，可能不需要 |

### C 级 · 可选（外观/体验，按需）
标题栏、backdrop、fullscreen、intercept_close、live_frame、click-on-press、Board、pinch。
> 注意：backdrop 在 **D3D12 渲染器下不可用**（上游明确保持不透明）；若启用需切 GL/SW。

### D 级 · 不同步
Wayland、SDL3、Android、iOS、macOS 平台代码；web/docs/CI/工具链；metal/vulkan。

---

## 四、本地自定义功能冲突检查矩阵

| 本地自定义 | 涉及文件 | 上游 1.6 触碰 | 冲突等级 | 处理 |
|---|---|---|---|---|
| DirectWrite 文本桥 | `cui_dw_bridge.*`,`cui_wintext.h`,`cui_text.c`,`cui_textedit.c`,`cui_render_sw.c`,`cui_render_gl.c` | text 缓存/RTL/控制字符、sw primitive | **高** | B级手工合并，保留 `CUI_WIN_TEXT` |
| D3D12 渲染器 | `cui_render_d3d12.c` | 无直接改动；backdrop 不支持 D3D12 | 低 | 保留；backdrop 需切渲染器 |
| win32 平台/应用层 | `cui_app_win32.c`,`cui_app.c`,`cui_platform.h` | +1052 win32（标题栏/背景/DIB/live） | **高** | 已整体升级v1.6超集(b60d2ad)，保留msg钩子/bench/renderer查询等本地定制 |
| toast/弹层定制 | `cui_overlay.c` | 焦点归还/toast 堆叠对齐 | 中高 | 合并保留 description/自适应 |
| core/layout/internal/cui.h | 同名 | focus/click/栈保护/baseline/新API | **高** | 追加式移植，逐项回归 |
| theme 定制 | `cui_theme.c` | spacing 微调 | 中 | 仅取 spacing 可选 |
| charts 定制 | `cui_charts.c` | 窄范围/滚轮 | 中 | 小合并 |
| regex（未定制） | `cui_regex.c` | 大改 | **低** | A级直接覆盖 |
| viz/treetable/data（未/小改） | 同名 | table/candlestick/json | 低 | A级直接同步 |

---

## 五、同步策略与实施步骤

1. **不整体 merge**。以官方 `v1.6.0` 为参考，按 A→B→C 顺序逐项 cherry-pick/手工移植。
2. A 级：直接以官方文件覆盖未定制文件（regex/viz/treetable），或小 diff 应用（data/strings/image/widgets）。
3. B 级：先移植**性能项**（SW Scroll-Blit、win32 DIB），用 `build/verify` 截图+基准对比；保留 `CUI_WIN_TEXT`/D3D12 分支。
4. 每移植一项：编译（`tools/build_app.sh`）+ 组件自检 + 真实界面回归，单独提交（模型身份 `Qwen4-Max`）。
5. 冲突项合并后跑 `widget/tests` 与 harness 截图，确认本地自定义（toast 换行、find 阴影、line_plot 等）不回归。
6. 全部完成后更新本记录"同步状态"列与 AGENTS.md。

## 六、验证计划
- 构建 0 错误、无新增自有警告。
- regex：病态pattern/UTF-8/命名组 用例。
- SW/DIB：大日志滚动帧率对比（GL/D3D12/SW 三渲染器）。
- 表格/tabs/toast/焦点：harness 截图 + 自检断言。
- 中文文本：DirectWrite 路径回归（确认 CJK 不需额外 face）。

## 七、同步状态跟踪
| 项 | 级别 | 状态 | 提交 | 备注 |
|---|---|---|---|---|
| regex 硬化 | A | ✅已同步 | 见git | 整文件覆盖v1.6；7项自测全过(命名组/[\b]/UTF-8点/回溯预算13ms/深度上限) |
| candlestick 焦点环 | A | ✅已同步 | 见git | cui_viz.c 覆盖v1.6(本地未定制) |
| table reveal/group/desc | A | ✅已同步 | 见git | d689724 reveal_row+3f07904/7a8c3ec/8dbc049 group_row(折叠/焦点/吞键)+8a7073a descending_first。data.c覆盖v1.6并重挂本地.f定制；grid.c点击块改cui__sort_header_click(保留本地CUI__GRID_HEAD=28)；internal.h加helper声明；头加table_column/grid_column.descending_first、table_opts.plain(8683d3e依赖)、reveal_row/group_row_opts/宏。table_sync_test 13项全过；line_plot 102断言全过 |
| tabs badges | A | ✅已同步 | 见git | 81027bd badges+size+icon_sz缩放、7f2c95a 徽标CUI_NF_KEEP_W挤压不截断、0cadc0b tab_bar胶囊改相对条左缘(r.x+p->x / ir.x-br.x)。本地segments已有pad/gap/size/no_rule定制保留；pill full_width仍按本地定制强制MD；头tabs_opts加badges。tabs_sync_test 2项+徽标截图(MD/SM/pill)正常；line_plot 102断言全过 |
| image load_memory | A | ✅已同步 | 见git | 双分支+头声明；构建0错误 |
| day_first | A | ✅已同步(单独批) | 见git | 结构+3helper+10调用点(devtools/devviews/files/month/overlay/pickers/planning;viz批1已含;flame本地无时钟尺不适用)；dayfirst_test 3项全过；补cui__least_span声明消C4013 |
| charts 窄范围/donut/spark/pm | A | ✅已同步 | 见git | least_span+nice_range；line_plot 102断言回归全过 |
| SW Scroll-Blit/池 | B | ✅池/prim/damage已同步;Scroll-Blit待layout | 见git | 反向合并:以1.6 sw为基线重挂CUI_WIN_TEXT/lcd_blend钩子;补additive核心支持(cui_scroll_blit/draw_data/draw_list/reset/core赋值)。**Scroll-Blit发射需layout移植,当前count=0休眠**。软件渲染截图+102断言(software)全过,DirectWrite中文正常 |
| win32 DIB | B | ✅已同步 | 见git | 持久DIB section零拷贝(sw_surface钩子)+局部BitBlt(present_part)；app.c渲染改零拷贝target；保留SetDIBitsToDevice回退；shutdown释放DIB。软件渲染滚动截图正常+102断言(software)全过 |
| text 测量缓存 | B | ✅已同步(shaping parity) | 见git | 移植5e29148跨帧固有宽度缓存:paragraph增metrics_*字段+cui__text_intrinsics+layout measure_w钩子(均CUI_TEXT_SHAPING守卫)。**本地active为DirectWrite(CUI_WIN_TEXT),shaping编译关闭,该缓存休眠**;DW路径已有跨帧字形advance缓存(adv_ascii[128]+dw advances[256])故无回归。shaping-ON编译验证rc=0;102断言+中文截图全过 |
| focus_id/栈保护 | B | ✅已同步 | 见git | e961d50 cui_focus_id(公共API+core)；f0c11d9 id栈溢出计数(id_overflow+共享push helper)；26e5c79 disabled栈溢出(disabled_overflow)；10cefa6 clip栈溢出(clip_overflow+draw reset)；begin_frame/draw_reset清零。click-on-press(60f8253)属C级未移植。focus_stack_test 10项全过；line_plot 102断言全过(需按新cui_ctx ABI重编译widget) |
| overlay 焦点/toast | B | ✅焦点归还已同步;toast堆叠上游无对应提交 | 见git | 052629d/194b7b3/c1993e9/97dd3e6/c90f976：modal_state.opener+__modal_return_focus+__focus_index；core新增4参cui__layer_in_modal(closed_popups)并让tab helper委托；modal_begin开/闭挂钩+归还时request_redraw。**本地toast换行/自适应/CLIP定制未触碰**(diff仅+30/-1模态焦点)。v1.5..v1.6无toast堆叠/对齐提交,#276/#291不在跨度内。modal_focus_test 5项+focus_stack 10项+line_plot 102断言全过 |
| C1 关闭前询问 intercept_close | C | ✅已同步 | 见git | a26971f/f40f13c：platform.h加intercept_close/close_requested+__app_request_close；app.c三公共函数；win32 WM_CLOSE改走request_close；头加set_intercept_close/close_requested。intercept_test 8项全过(真实WM_CLOSE)；line_plot 102断言全过 |
| C2 全屏 fullscreen/restore | C | ✅已同步 | 见git | ae8df2d：头加CUI_WINDOW_FULLSCREEN+desc.fullscreen+cui_app_fullscreen；app.c set_size/maximize/set_position全屏guard+fullscreen/restore+window_state；platform.h set/is_fullscreen；win32加full结构+cover_monitor+set_fullscreen(去WS_CAPTION/THICKFRAME/MAXIMIZEBOX/MAXIMIZE铺monitor)+placement返回saved+show desc.fullscreen+WM_SYSCOMMAND/DPICHANGED/DISPLAYCHANGE/GETMINMAXINFO guard。**本地win32无layered/composition/custom-frame,故省略上游对应hunk,用默认frame计算**。fullscreen_test 8项全过(含可见窗口desc.fullscreen)；line_plot 102断言全过 |
| C3 app级 set_sw_threads | C | ✅已同步 | 见git | d7a9385/35eba19：app.c加cui_app_set_sw_threads(转发cui_sw_set_threads,含0/负→1夹取)+头声明。本地已有renderer级cui_sw_set_threads(1..32夹取+池重建)。sw_threads_test 4项全过(跨帧0/1/4/100/2 mid-run重建池、NULL解析、非软件no-op) |
| 标题栏 cui_title_bar + backdrop | C | ✅标题栏已同步;backdrop已屏蔽 | b60d2ad→71e9265 | 平台层整体升级v1.6超集：chrome.c标题栏(begin/end/hit_test+窗口按钮glyph)、win32 custom caption(WM_NCCALCSIZE/NCHITTEST/set_style)、app.c window_frame/window_button+desc.custom_title_bar+set_custom_title_bar、backdrop enum/API+DWM(Mica/Acrylic/blur)+DComp composition(新增cui_win32_composition.c/.h)+layered alpha DIB；core补click_on_press簇+hit_test+on_danger；internal补title_bar_list/building.title_bar/click_on_press字段；cui.h补window_frame/button/platform钩子/title_bar opts/宏/标点键/ctx.load_system_cjk。**保留本地定制：msg钩子(register/unregister/dispatch,串口热插拔)、bench/CUI_NO_VSYNC、renderer查询、DIB零拷贝、fullscreen、intercept**。补本地status_fits_node/sep适配上游status_build(加row字段)。**backdrop后续按用户要求屏蔽：CUI_NO_BACKDROP宏,composition.c不编译,win32 backdrop函数体空转,API恒NONE**(alpha_dib属零拷贝DIB不可屏蔽)。line_plot 102断言全过 |
| CIMTools 标题栏改造 | 应用 | ✅已改造(最终布局) | 668fafa→71e9265/9afa393→b86146b | **最终布局：左=竖直sidenav整列；右上=自绘标题栏(内嵌当前页doc_tabs+主题切换+系统窗口按钮)；右下=内容区**。标题栏不跨左导航。**无程序图标/无CIMTools文本/无搜索框**。各页doc_tabs抽为公共`*_page_draw_tabs`(logview/uartview/term/http/mqtt/tools)由main在标题栏内调用,页面本体不再画标签条。设置菜单锚侧栏条目、placement=RIGHT。**backdrop屏蔽(CUI_NO_BACKDROP)**：DComp composition.c不编译(vcxproj排除)+头文件inline空实现+win32 backdrop函数体#ifdef空转。关闭叉X笔画=t*0.5(细一倍)。新增platform.app_icon钩子+opts.app_icon(渲染exe图标RGBA,备用未启用)。截图lay_home/lay_term验证 |
| doc_tabs 自动堆标签 bug | bug | ✅已修复 | a697eea | 平台层升级后上游chrome不初始化本地`cui_doc_tabs_result.new_tab`(栈垃圾=true)→终端/HTTP/MQTT/工具页每帧误新建标签。修复：res.new_tab=false初始化+恢复本地new_tab契约(Ctrl+T、条带末尾+按钮cui__dtf_build_new_tab、包装行槽位、shortcuts条件count>0\|\|new_tab)。验证：四页各仅1标签；点+恰好+1；line_plot 102断言全过 |
| 标题栏单线/拖动区/置顶 | 应用+库 | ✅已修复/新增 | 49564d5 | ①**消双线**：doc_tabs嵌入标题栏时(`ui->building.title_bar`)sb.height=FILL+cn->justify=CENTER撑满栏高,条带底边与标题栏底边重合,由doc_tabs接管其所占区域底部直线；②**拖动区**：嵌入时sb.width/wb.width=FIT(按内容),main在标签条后加cui_spacer(FILL)→标签右缘与系统按钮间留≥一个按钮宽的空白caption供拖动；③**窗口置顶**：新增cui_app_set_topmost/cui_app_topmost(app.c+platform.h topmost/set_topmost钩子+win32 SetWindowPos HWND_TOPMOST/NOTOPMOST),标题栏主题按钮左加图钉按钮(CUI_CODICON_PIN/PINNED,置顶时SECONDARY填充)来回切换。截图fx_home/fx_pin验证；line_plot 102全过 |
| 单线 refinement:开口/滚动淡出/实心细叉 | bug | ✅已修复 | dd560cb | ①**选中开口恢复**：49564d5的justify=CENTER使标签底(36)与栏底边(40)分离→开口被实线盖掉；改justify=END贴栏底,且**嵌入时doc_tabs不画自己的bar_edge**,底边交标题栏自身(在scroll外)→选中标签bg盖住其下栏底边=开口；②**滚动淡出断线**：原bar_edge在scroll col内随ss->fade边缘淡出→底线断段；底边移到标题栏(不随滚动淡出)后连续实线；③**实心细叉**：0.5px宽cui_draw_line靠AA半透明→发虚；改逐物理像素(px=1/scale)画两条对角rect,颜色g->c不混合→1物理像素实心清晰细叉。截图gx_home/gx_many(16标签滚动)验证；line_plot 102全过 |
| 淡出仅线上/拖隙1.5x/叉晕边 | bug+应用 | ✅已修复 | 43f4bd9 | ①**右端底线仍被淡出**根因：col撑满栏高后横向fade渐变罩覆盖到栏底边行；scroll_state加`fade_bottom`(internal.h)，widgets横向fade的fy1减去它，doc_tabs嵌入时置1→淡出只作用分割线以上,底线连续(MQTT多标签实测)；②**拖动区1.5x**：mainspacer改cui_box(width=FILL,min_width=69=46*1.5)保证≥1.5系统按钮宽；③**叉仿系统**：核心两对角1物理像素实心不混合,仅左右邻像素加cui_alpha(g->c,0.35)晕边(先画晕边后画核心)→清晰+平滑系统观感。截图mq_many/mq_home；line_plot 102全过 |
| 加号与关闭中心对齐 | bug | ✅已修复 | 3dc2761 | 嵌入标题栏后条带贴栏底(标签行顶=栏高-DTAB_H=8),而+基线仍按旧顶内边距算→中心偏上8。修复：build_new_tab嵌入时ybase+=(vr.h-DTAB_H)且rest=0(不再要顶内边距补偿)→+中心=标签关闭X中心。截图al_term验证；line_plot 102全过 |
| 首页标签关闭X（显示→隐藏） | bug | ✅已修复(最终隐藏) | 218fea4→559e2af | **真正根因**：上游v1.6 chrome只看`opts.no_close`、**丢了per-tab`tb->no_close`**（本地备份有`closed=!o->no_close&&!tb->no_close`），平台同步后首页X意外出现；218fea4改no_close=false实为无效表象修改。559e2af在chrome恢复per-tab no_close（build_tab的sr/中键/want_x/pad/build_close/tooltip+Ctrl+W/Delete守卫），四首页保持`no_close=true`→**不显示X**。截图nx_uart；line_plot 102全过 |
| 标题栏/标签条底色+焦点tint | 应用+库 | ✅已实现 | da3fb1f | 新增主题token`CUI_TOKEN_CHROME`/`CUI_COLOR_CHROME`：**亮=#F4F4F4(gray 244/255,比白背景暗一点)、暗=BACKGROUND(0.18,保持原暗色观感)**；标题栏bar.bg与doc_tabs条带col.bg/fade均用CHROME(嵌入时取title_bar->bg含tint)；**选中tab=SURFACE(亮纯白/暗0.21)**与内容连通。**焦点tint**：亮聚焦更暗(mix chrome→black .035)/失焦更淡(mix→white .5)，暗相反(聚焦mix→white .10/失焦mix→black .17)，cui__tween平滑；title_bar_build加bg字段供doc_tabs共享。harness加`winfocus:0/1`测试钩子。截图fc_light_foc/light_unf/dark_foc/dark_unf四态；line_plot 102全过 |
| 底色引入断线（改坏旧功能） | bug | ✅已修复 | da3fb1f→a79a523 | **根因**：给doc_tabs条带col加不透明bg后，col bg在绘制顺序上盖住了标题栏底边(bar的paint回调先于子节点)→未选中标签下方底线消失/断段。**修复**：条带始终自画`cui__bar_edge(col)`——paint回调在bg之后、子节点(标签)之前→线在底色之上、选中标签之下(开口保留)；与栏底边重合=单线。**教训入B.1#12/B.3#6/B.4**：给容器加不透明底色前必须核对它是否盖住依赖"透明穿透"的边线/内容。截图ln_light/ln_dark(4标签)；line_plot 102全过 |
| Wayland/SDL3/移动端 | D | 不同步 | | |

---

## 附录 B：同步 / 新增需求引入 bug 复盘与回归防护清单

> 目的：把本轮「平台层同步 v1.6 + 标题栏/标签重构」中**实际踩过的坑**固化成核对清单与必跑回归，
> 下次同步上游或改标题栏/标签几何时先对照本附录，避免改坏既有功能、避免同类 bug 复发。

### B.1 bug 复盘表（现象 → 根因 → 修复 → 防护规则）

| # | 现象 | 根因 | 修复提交 | 防护规则（下次如何避免） |
|---|---|---|---|---|
| 1 | 终端/HTTP/MQTT/工具页点开自动堆出大量标签 | 整体替换上游 chrome.c 后，上游不写本地扩展字段 `cui_doc_tabs_result.new_tab` → 栈垃圾=true，页面 `if(r.new_tab)` 每帧误新建 | a697eea | **替换上游文件前逐字段核对本地扩展的 opts/result**；凡本地新增字段，上游实现必须显式初始化（不要依赖 memset 调用方） |
| 2 | 标题栏程序图标不显示 | win32 设了新平台钩子 `app_icon`，但 app.c 会**重建 pi 并 cui_set_platform**，未拷贝的钩子被丢弃 | 71e9265 | **新增平台钩子必须同时在 app.c 的 pi 合并处拷贝**；加钩子后跑一次真实窗口截图确认生效 |
| 3 | 标题栏底部出现两根线 | doc_tabs 高 32 在 40 高栏里垂直居中，底边 36 与栏底边 40 分离 | 49564d5 | 嵌入容器改变高度/对齐时，**底边归属与重合关系要一起重算**（见 B.3） |
| 4 | 选中标签底部开口消失（整条实线） | 修双线时用 justify=CENTER，标签底与栏底边分离，开口被实线盖掉 | dd560cb | 贴底用 justify=END；**底边交标题栏（scroll 外）**，选中标签 bg 盖栏底边才形成开口 |
| 5 | 标签溢出滚动时底线右端被模糊断段 | 横向 fade 渐变罩覆盖整个 viewport 高（含栏底边行） | dd560cb→43f4bd9 | scroll viewport 撑满容器高时，**fade 必须用 `fade_bottom` 在底部留出不淡出带**；任何画在 viewport 内的底线都会被 fade 侵蚀 |
| 6 | 关闭叉发虚/发灰 | 0.5px 宽 `cui_draw_line` 靠 AA 半透明呈现 | dd560cb→43f4bd9 | **细笔画要"物理像素实心"而非半像素 AA**；仿系统=核心实心+邻像素低 alpha 晕边（先晕边后核心） |
| 7 | 「+」新建按钮与标签关闭 X 中心不对齐 | 嵌入贴底后标签行顶=栏高−DTAB_H，但+基线仍按旧顶内边距算且 rest 补偿未去掉 | 3dc2761 | 改条带垂直布局时**同步重算+基线与 rest**（嵌入：ybase+=栏高−DTAB_H、rest=0） |
| 8 | 首页标签不显示关闭 X | 首页 tab `no_close=true`（常驻设计） | 218fea4 | 显示 X 与"常驻"可共存：靠各页 close 守卫忽略首页关闭请求；**改 no_close 前先确认 close 处理有守卫** |
| 9 | 布局做成"导航横排进标题栏/去掉左导航"，与需求不符 | 需求歧义时自行发挥 | b86146b | **严格按用户字面空间描述实现**（左竖导航整列/右上标题栏/右下内容）；每页截图确认后再交付 |
| 10 | Mica 默认让未画背景的标题栏透出白桌面 | backdrop 激活时 clear alpha=0，标题栏无 bg | 71e9265(默认NONE)→屏蔽 | 透明/backdrop 与"未画 bg 的区域"组合会露桌面；**默认不透明**，材料仅作可选体验 |
| 11 | 首页标签意外出现关闭X；改 no_close 字段无效 | 上游 v1.6 chrome 只读 `opts.no_close`，**per-tab `tb->no_close` 被同步丢弃**；只改页面字段不恢复库侧语义=无效修改 | 559e2af | **同步后逐语义核对"字段是否仍被消费"**：no_close/new_tab 等本地语义要在 chrome 恢复（closed=!o->no_close&&!tb->no_close + Ctrl+W/Delete/中键守卫）；改字段前先确认库侧读它 |
| 12 | 加底色后 doc_tabs 底部分割线断段（新功能改坏旧功能） | 给条带 col 加**不透明 bg** 后，绘制顺序 bg→paint→children 使 col bg 盖住标题栏底边（原先靠条带透明穿透显示） | a79a523 | **给任何容器加不透明底色前，核对它是否盖住依赖透明穿透的边线/下层内容**；条带须自画 bar_edge（paint 在 bg 后、标签前，开口保留）。改底色/背景类需求后必跑 B.4 的"亮+暗多标签底线连续"检查 |

### B.2 同步上游文件时的强制核对清单（防改坏既有功能）

1. **先备份再替换**：`cp` 原文件到 /tmp/local_backup；替换后 `diff` 逐块核对，本地定制必须重挂。
2. **本地扩展字段/钩子清单**（替换 chrome/app/win32/internal 时逐项确认仍在）：
   - chrome：`doc_tabs_result.new_tab`、`doc_tabs_opts.new_tab/new_tab_width`、**per-tab `tb->no_close`（closed=!o->no_close&&!tb->no_close + Ctrl+W/Delete/中键守卫）**、`cui__dtf_build_new_tab`、`status_fits_node/sep`、标题栏嵌入分支（in_bar）。
   - app.c：msg 钩子(register/unregister/dispatch)、bench/CUI_NO_VSYNC、renderer 查询、`set_sw_threads`、intercept_close、fullscreen、**pi 合并处拷贝所有 win32 钩子(window_frame/window_button/app_icon/…)**。
   - win32：DIB 零拷贝(sw_surface/present_part)、fullscreen、intercept、custom caption、**alpha_dib 属零拷贝不可当 backdrop 屏蔽**。
   - internal：title_bar_list/building.title_bar/click_on_press/active_clicked/scroll_state.fade_bottom。
3. **static/extern 一致性**：chrome 内 static 函数（如 `cui__status_fits`）不要在 internal.h 留 extern 声明（C4211）。
4. **编译宏屏蔽要"真不编译"**：vcxproj 排除 .c + 头文件 inline 空实现 + 函数体 `#ifdef` 空转；**共享资源（alpha_dib）不得随功能一起屏蔽**。
5. 替换后必跑 B.4 回归，全过才提交。

### B.3 标题栏 / doc_tabs 几何耦合清单（改一处必须全查）

标题栏高 `CUI__TITLE_BAR_H=40`、条带高 `CUI__DTAB_H=32`、系统按钮宽 `CUI__WINDOW_BUTTON_W=46`。
改动任一（高度/对齐/底边归属/宽度策略）时，以下五项**一起**验证：
1. 底线单线且连续（含溢出滚动右端）——底边在 scroll 外 + `fade_bottom`。
2. 选中标签底部开口——justify=END 贴底 + 标签 bg 盖栏底边。
3. 「+」与关闭 X 中心对齐——嵌入 ybase+=栏高−DTAB_H、rest=0。
4. 拖动区 ≥1.5×46=69（main `cui_box(min_width=69)`，**min_width 是 float 点数非 cui_size**）。
5. 关闭叉核心实心+晕边、主题/图钉/窗口按钮顺序与置顶态。
6. **不透明底色 vs 边线穿透**：条带/容器加不透明 bg 会盖住下层边线（绘制顺序 bg→paint→children）；条带必须自画 bar_edge，且选中标签 bg 盖线形成开口。改任何背景色后亮+暗两态都要看底线连续与开口。

### B.4 回归必跑清单（每次同步或改标题栏/标签后）

```bash
# 1) 组件断言（需按当前 cui ABI 重编译 widget 后链接）
./build/tests/test_line_plot_thin.exe --selftest        # 期望 checks=102 fails=0
# 2) 构建 0 错误 0 自有警告
bash tools/build_app.sh && bash tools/build_app.sh --harness
# 3) 逐页截图（harness）：首页关闭X / 标签条在标题栏 / 左竖导航 / 右上栏右下内容
#    CIM_SCRIPT="70:click:30,<tileY>;110:nodes:0"  tileY: 串口30 日志95 终端160 HTTP225 MQTT290 工具355
# 4) 溢出滚动：进入某页后连发 key:t,ctrl 十余次 → 底线连续、仅线上淡出、+与X对齐
# 5) 交互：点+恰好+1标签；点首页X首页常驻；点图钉置顶态切换；主题切换
# 6) 底线连续+开口（亮+暗各一次，多标签）：进页后 key:t,ctrl ×3 → 未选中标签下方有线、
#    仅选中标签下方开口、线穿过+右侧拖动区；winfocus:0/1 各看一次焦点 tint
```

### B.5 测试/工具坑（避免误判）

- harness 按键语法是 `key:t,ctrl`（逗号分隔修饰），**不是** `ctrl+t`。
- `CIM_SCRIPT` 经 getenv 按 ANSI 解码，**注入中文会乱码**；搜索/文本类测试用 ASCII。
- 截图坐标以 1200×800 客户区为准；导航瓦片中心 y 见 B.4。
- `min_width` 为 float 点数；`width/height` 才是 cui_size（CUI_PX/FILL）。
- 半像素细线发虚 ≠ 颜色问题；要物理像素实心（见 B.1#6）。
- 验收焦点/主题多态：harness `winfocus:0/1` 置焦点态；**主题会落盘 config，跨 run 复用同一 CIM_CONFIG_DIR 会继承上次主题**→每个状态用独立配置目录，别靠"点主题按钮"推断初始态。