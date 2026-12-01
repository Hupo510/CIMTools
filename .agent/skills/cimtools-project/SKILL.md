---
name: cimtools-project
description: "快速熟悉并修改 CIMTools 这个 Windows/CUI 桌面工具，覆盖页面路由、日志查看器、串口调试器、串口 I/O、停靠布局和 MSVC 构建验证；涉及 CUI 自定义组件底层实现时同时使用 cui-component-dev 技能，涉及 JSON 配置与 Jansson 时同时使用 jansson 技能。"
metadata:
  short-description: "CIMTools 工程架构与开发导航"
---

# CIMTools 工程导航

## 使用时机

在 `D:\Hupo\CIMTools` 中处理应用功能、页面、串口、日志视图、构建或排障时使用本技能。

- 修改 `widget/` 下的 CUI 自定义组件、内部节点、主题绘制或像素级验收时，再读取
  `.agent/skills/cui-component-dev/SKILL.md`。
- 涉及 JSON 配置、设置持久化或 `jansson.h` 时，再读取 `.agent/skills/jansson/SKILL.md`。
- 只改业务页面或串口调用时，不必先扫描 `cui/src/` 和 `widget/` 的全部实现。
- 先读根目录 `AGENTS.md` 和本文件；只有在需要深入机制时再读
  `references/architecture-details.md`。

## 工程事实

- Windows 桌面应用，主构建为 MSVC x64，不提供 Linux/macOS 主程序构建。
- C 使用 C17，C++桥接使用 C++17；编译选项包含 `/utf-8`。
- UI 基于仓库内裁剪的 CUI 1.5 Win32 渲染树；每帧显式重建节点，状态通常按控件 ID 持久化。
- 应用外壳是 `src/main.c`，业务页面在 `src/`，可复用组件在 `widget/`，Windows 串口层在 `serial/`。
- `cui/` 是 UI 框架和示例，`pcre2/` 是静态 PCRE2，`jansson/` 是静态 Jansson 2.15.1
  （公开头在 `jansson/include/`，内部实现在 `jansson/src/`），`assets/fonts/` 是运行时字体范围。
- 工作树可能存在用户未提交修改。开始前看 `git status --short`，不要重置或覆盖无关改动。

## 最少阅读顺序

1. 根目录 `AGENTS.md`。
2. 本技能。
3. 根据任务只读相关入口：

| 任务 | 首选文件 |
|---|---|
| 启动、导航、页面切换、主题 | `src/main.c` |
| 配置读写（主题、规则、历史、波特率、最近串口） | `src/appconfig.c`、`src/appconfig.h` |
| 日志查看器外壳、标签页、规则入口 | `src/logview.c`、`src/logview.h` |
| 串口调试器页面 | `src/uartview.c`、`src/uartview.h` |
| 日志视图公共 API/限制 | `widget/cui_logview.h` |
| 日志视图实现 | `widget/cui_logview_view.c`，按搜索符号局部读取 |
| 串口打开/读写/实时配置 | `serial/win_serial.h/.c` |
| 串口枚举 | `serial/win_listports.h/.c` |
| 侧栏组件 | `widget/cui_sidenav.h`；实现细节转 `cui-component-dev` |
| 工程源文件清单 | `win32/CIMTools.vcxproj`、`.filters` |
| 抓整窗截图（含标题栏） | `tools/cap_window.ps1` |

需要完整数据流、模块边界、停靠布局和验收命令时读
[references/architecture-details.md](references/architecture-details.md)。

## 运行链路

0. `cim_config_load()` 读 `%LOCALAPPDATA%\CIMTools\config.json`：主题与强调色在建窗口
   之前就要定下来（否则第一帧会闪一下默认配色）。
1. `main()` 解析 `--light` 和可选的日志文件路径（命令行优先于配置）。
2. `cui_app_create()` 建窗口，默认 1200×800，最小 900×420。
3. 创建 `logview_page` 和 `uartview_page`。
4. 每帧先统一主题，再绘制 `cui_sidenav`，最后按 `selected` 下标路由页面。
5. 退出时先销毁页面，再销毁 `cui_app`。

页面对象借用 CUI 字体、绘制和状态上下文，销毁顺序不能反转。

## 页面边界

- `main.c` 只管理窗口、导航、设置菜单、主题合流和页面生命周期。
- `logview.c` 管日志文件标签、视图建销、拖放、状态栏和文件操作。
- `uartview.c` 管串口枚举、连接、后台接收、发送、共享高亮规则和串口状态栏。
- 页面内部不要依赖 `main.c` 的私有状态；通过页面 API 暴露必要能力。

## 配置（appconfig）

- **所有**持久化状态只在 `src/appconfig.c` 里：主题 `theme`、强调色 `accent`、
  词法规则 `lexer.rules`、查找历史 `find.history`、自定义波特率 `uart.bauds`、
  默认波特率 `uart.last_baud`、最近串口 `uart.ports`。页面只调 getter/setter，
  不要自己 fopen + json_pack。
- 路径：`%LOCALAPPDATA%\<CIMTOOLS_APP_NAME>\config.json`，宏在 `appconfig.h`。
  写盘是"临时文件 + `MoveFileExW` 原子替换"，每次修改立即写。
- `uart.bauds` 与 `uart.last_baud` 不是一回事：前者是候选表（能选的档，只收设备
  接受过的自定义值），后者是"上次真正用过的速率"这一个数，任何档都记（内置档也记），
  主页「打开串口」预填的就是它。串口成功打开、实时改速率成功、或在主页改速率都会
  调 `cim_config_set_baud_last()`；主页在 `uv_draw_setup()` 开头用
  `uv_setup_baud_sync()` 每帧对齐配置——所以别的实例连上设备后，这边没做任何操作
  的首页就已经显示新速率（编辑中的下拉除外）。
- 查找历史由组件在用户导航到结果时维护，宿主拿不到回调：`main.c` 每帧调
  `cim_config_tick()`，比 `cui_logview_history_revision()`，变了才写。
- 查找历史是全局共享对象：`cim_config_history()` → 每个视图
  `cui_logview_view_set_history()`（借用，不转移所有权，视图销毁时不会释放它）。
- 规则表同理全局一份：`cim_config_rules()`，`logview_shared_rules_create()` 只负责编译。

### 多开与同步（改 appconfig 前必读）

- 程序允许同时跑多个实例，它们共享同一份 `config.json`，所以**写盘是读-改-写**：
  `cfg_commit()` 拿锁 → 重读盘 → 只覆盖本次 `CFG_DIRTY_*` 的那几个子树 → 原子替换。
  新增配置项 = 加字段 + 加一个 dirty 位 + 写一段 `cfg_patch_*`；**不要**重新生成整棵 root。
- 互斥是锁文件 `config.lock`（独占打开），不是命名互斥量（`Local\` 按会话隔离、
  `Global\` 要权限）。等锁上限 200 ms，超时就跳过、dirty 留到下一帧。
- 列表（历史/波特率/串口 MRU）写入时做并集：本地顺序在前，盘上多出来的接在后面；
  因此目前加不了"删除"语义（要删得加墓碑）。
- 同步进来：`cfg_watch_proc` 用 `ReadDirectoryChangesW` 盯 `config.json`，命中就
  `PostMessage(WM_NULL)` 唤醒主循环；`cim_config_tick()` 在 `draw()` 最前面吸收改动，
  返回 `cim_config_changes`，`main.c` 据此增量刷新（主题/强调色、规则重编、波特率表）。
- 换规则表必须"先接新表、再放旧表"（视图里是裸指针），延迟销毁队列里的视图也要接。
- 手工改坏的 JSON 只报一次、保留当前设置，不要去覆盖用户的文件。
- 调试：`CIM_CONFIG_DIR=<目录>` 换配置目录，多实例验收用它隔离。

### 主题与窗口标题栏

- 主题只有一个施加点：`main.c` 的 `draw()` 开头把两个写入口（侧栏设置菜单、日志页
  工具栏按钮）的意图合流，每帧最多 `cui_set_theme` 一次。别在别处再调。
- 窗口标题栏是非客户区，由 DWM 画，`cui_set_theme` 管不到。CUI 平台层在
  `cui__app_render()` 末尾调 `cui__plat_sync_theme(app)`：比较 `app->ui->mode` 与
  上次发给 DWM 的值（缓存在 `cui__win32.title_dark`），变了才发
  `DWMWA_USE_IMMERSIVE_DARK_MODE` + `SWP_FRAMECHANGED`。每帧都发会让标题栏闪。
- 新增后端/自建窗口时必须实现等价逻辑，否则切主题后"客户区浅了、标题栏还深着"。
- 验收要看整窗：内置截图只有客户区，用 `tools/cap_window.ps1`（PrintWindow）。

## 两个关键约定

### 日志视图

- `cui_logview_view` 的创建和销毁必须发生在帧外或 `cui_end_frame` 之后。
- `cui_logview_view_append()` 只提交异步任务，输入会被复制；任务槽满返回
  `CUI_LOGVIEW_WOULD_BLOCK`，调用方必须保留数据并稍后重试。
- 不要每次追加都调用 `cui_logview_view_reveal(..., true)`。持续尾随时视图会跟随长度自动重排；
  频繁强制跳尾会反复取消/重建排版并造成卡顿。
- 日志查看器和串口调试器必须通过 `logview_shared_rules_create()` 使用同一套词法规则。

### 串口调试器

- 串口接收在工作线程完成，UI 线程只消费有界环形缓冲，避免阻塞主循环。
- 接收数据约每 80 ms 批量提交给日志视图；继续保留背压和丢弃计数。
- 串口打开后，波特率、数据位、停止位、校验位仍应可调，并立即调用对应的
  `win_serial_set_*`；失败时回滚控件选择。
- “串口设备”面板有竖排列表和横排工具栏两种停靠布局，通过
  `cui_dock_load()` 切换。
- Windows 串口注册表项名是大小写敏感的 `PortName`，不是 `port_name`。
- 设备描述使用宽字符 API 读取后转 UTF-8，避免中文和蓝牙串口名称乱码。

## 修改流程

1. 查看 `git status --short`，保留用户现有改动。
2. 用 `rg` 定位符号和最近似的现有实现，不做全仓盲扫。
3. 修改页面/组件时同步检查生命周期、主题、焦点状态和最小窗口尺寸。
4. 新增 `.c/.h` 时同步更新 `win32/CIMTools.vcxproj` 和 `.vcxproj.filters`。
5. 构建 Release x64，目标为 0 警告、0 错误。
6. UI 改动至少做一次内部截图检查；串口改动优先用本机活动端口或成对虚拟串口验证。

## 构建

本机（沙箱）首选 `bash tools/build_app.sh`：它直接调 `cl`/`link`，用工程文件的源
文件清单，中间物全部进 `build/`。**根目录不许出现 `*.obj`/`*.log`/测试 exe。**

```bash
bash tools/build_app.sh                # 正式 → win32/x64/Release/CIMTools.exe
bash tools/build_app.sh --harness      # 注入版调试构建 → build/harness/CIMTools.exe
bash tools/build_app.sh --check src/uartview.c   # 只语法检查
```

需要走 MSBuild 时，如果 `msbuild` 不在 `PATH`，用 VS Installer 查找：

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" `
  -latest -products * -requires Microsoft.Component.MSBuild `
  -find "MSBuild\**\Bin\MSBuild.exe"

& $msbuild .\win32\CIMTools.vcxproj `
  /p:Configuration=Release /p:Platform=x64 /m
```

产物：`win32\x64\Release\CIMTools.exe`；中间物按工程 `IntDir` 落在
`build\x64\Release\`。

不要用简单 `gcc` 命令代替正式工程构建；主工程依赖 DirectWrite、SetupAPI、CUI 源码和 PCRE2。

## 验证

CUI 支持无人工值守截图（截图是逻辑点 1:1，1200×800）：

```bash
timeout 30 env CUI_SCREENSHOT=build/verify/shot.png CUI_SCREENSHOT_FRAMES=150 \
  ./win32/x64/Release/CIMTools.exe
```

应用到指定帧后保存 PNG 并自行退出。需要打开特定页面或点某个控件时，**不要改代码
切页面**，改用注入 harness：

```bash
timeout 30 env CIM_SCRIPT="40:click:634,563;60:dclick:365,786" \
  CUI_SCREENSHOT=build/verify/shot.png CUI_SCREENSHOT_FRAMES=80 \
  ./build/harness/CIMTools.exe
```

先 `CIM_SCRIPT="69:nodes:700"` 打出命中表拿控件坐标，再填 `click`。细节见
`.agent/skills/cui-component-dev/references/debug-harness.md`。

**所有 GUI 运行都要 `timeout` 包一层**：界面静止时 `cui_app_frame` 会阻塞等事件，
脚本帧号到不了就会一直挂着。

串口诊断：

```powershell
pnputil /enum-devices /class Ports /connected
```

只有 `DIGCF_PRESENT` 的活动设备应出现在应用列表。历史注册表项不代表设备当前可用。

## 常见陷阱

- 不要把普通控件字符串只放在函数栈变量中传给延迟绘制的状态栏；状态栏只保存指针。
- 状态栏条目报宽度必须报**节点最终宽度**：扩展控件（`widget/cui_status_ext.c`）一律
  走 `cui__status_fits_node`，只有纯文字条目才走 `cui__status_fits`。后者会再加一遍
  12 点条目内边距，拿整块宽度去调它会让栏提前省条目（"中间有空位、右边却少显示几个"）。
- `cui_get_rect()` 是"上次排到哪儿"，被省掉的节点仍会返回陈旧矩形；判断节点在不在
  要用节点树（测试里是 `node_exists`）。
- `cui_dock_panel` 标题中的 `###name` 是稳定身份，布局字符串使用 `name`。
- `CUI_FILL` 在空间不足时会冻结到最小尺寸；紧凑布局要同时验证最小窗口。
- 中文格式串触发 C4819/C4474 时，优先使用 `u8"..."`，并确认 MSVC 实际带 `/utf-8`。
- 串口日志不要在主线程同步等待设备；不要在 UI 线程无限等待读操作。
- 修改 `cui/src/cui_data.c` 等 vendored 文件前先确认确有必要，并记录原因。
- 不要删除或重排无关用户修改；不要使用 `git reset --hard`。

## 深入资料

- [references/architecture-details.md](references/architecture-details.md)：模块数据流、关键结构、构建和验收细节。
- `.agent/skills/cui-component-dev/SKILL.md`：CUI 节点、布局、绘制、主题、滚动和像素验收。
- `.agent/skills/jansson/SKILL.md`：仓库内 Jansson 2.15.1 的静态链接配置、引用计数、pack/unpack 与 MSVC 注意事项。
