# CIMTools 工程协作说明

## 语言与沟通

- 全程使用简体中文回复，包括方案、进度、代码审查和总结。
- 代码、命令行、路径、变量名、函数名、API、日志和编译器错误保持原文。
- 专业术语首次出现写成「中文（English）」，后文可以只用中文。
- 先给结论，再解释原因、修改位置和验证结果。
- 不确定的内容明确写“不确定”，不要猜测成事实。

## 快速进入工程

处理本仓库前按以下顺序读取，避免全量扫描：

1. 本文件。
2. `.agent/skills/cimtools-project/SKILL.md`。
3. 只读取任务直接涉及的入口文件。
4. 涉及 CUI 自定义组件、节点、绘制或像素验收时，读
   `.agent/skills/cui-component-dev/SKILL.md`。
5. 需要日志视图、串口线程、停靠布局的深入数据流时，读
   `.agent/skills/cimtools-project/references/architecture-details.md`。

优先使用 `rg` 按符号定位。不要为了“熟悉项目”而遍历 `cui/src/`、`widget/` 和
`pcre2/` 的全部源码。

## 项目定位

CIMTools 是一个 Windows x64 桌面工具，使用仓库内裁剪的 CUI 1.5 作为即时模式 UI（IMGUI）
框架，目前包含两个主要页面：

- 日志查看器：多文件标签页、日志搜索、词法高亮、状态栏。
- 串口调试器：串口枚举、连接、实时参数、后台接收、日志显示和发送。

工程使用 MSVC，C17，C++桥接 C++17，UTF-8 源码，Release x64 是主要构建目标。

## 目录职责

| 路径 | 职责 |
|---|---|
| `src/main.c` | 应用外壳、侧栏导航、页面路由、主题同步、页面生命周期 |
| `src/logview.c/.h` | 日志查看器页面、多标签、文件操作、共享规则入口 |
| `src/uartview.c/.h` | 串口调试器页面、串口状态、接收线程、发送、共享日志规则 |
| `widget/` | 可复用 CUI 组件；`cui_logview*` 是日志引擎 |
| `serial/` | Windows SetupAPI 串口枚举、重叠 I/O 读写、设备通知 |
| `cui/` | CUI 框架、Win32 平台、DirectWrite、示例和组件参考 |
| `pcre2/` | 静态 PCRE2 源码 |
| `assets/fonts/` | 应用字体和图标字体 |
| `win32/CIMTools.vcxproj` | VS2022 主工程和显式源文件清单 |
| `.agent/skills/` | 项目技能和深入开发资料 |

## 启动与页面结构

启动链路：

```text
main()
  -> cui_app_create()
  -> logview_page_create()
  -> uartview_page_create()
  -> cui_app_frame() 循环
  -> uartview_page_destroy()
  -> logview_page_destroy()
  -> cui_app_destroy()
```

`main.c` 只负责壳层。新增页面时需要同步：

- `k_nav` 条目
- `nav_index`
- `page_id`
- `draw_page()` 路由
- 页面创建和销毁

页面借用 CUI 的字体和绘制上下文，必须早于 `cui_app_destroy()` 销毁。

## 核心约束

### CUI 生命周期

- `cui_logview_view` 只能在帧外或 `cui_end_frame` 之后创建/销毁。
- 日志页把结构性变化排到下一帧帧首的 `lv_apply()` 执行。
- 同一日志视图每帧最多绘制一次。
- 状态栏文本只保存指针，传入的字符串必须活到本帧结束。
- 普通控件也应避免依赖函数栈上的临时字符串。

### 停靠面板

- 串口页使用 `cui_dockspace` 和 `cui_dock_panel`。
- 面板标题中的 `###name` 是稳定身份；布局字符串使用 `name`。
- 串口设备面板有竖排完整列表和横排单行工具栏两种停靠布局。
- 动态切换使用 `cui_dock_load()`，不要直接修改 CUI 内部停靠树。

### 日志视图

- 串口页和日志页必须通过 `logview_shared_rules_create()` 使用同一套词法规则。
- `cui_logview_view_append()` 会复制输入并异步提交，返回 `WOULD_BLOCK` 时数据必须保留重试。
- 不要每帧 append；串口页当前约每 80 ms 批量提交。
- 不要每次 append 都强制跳尾。持续 following 状态会自然跟随，用户向上滚动时不应被拉回。

### 串口

- 串口读取必须在后台线程，不能阻塞 UI 主循环。
- 接收环形缓冲、待提交缓冲都有上限，溢出的数据必须计入丢弃统计。
- 串口打开后，波特率、数据位、停止位和校验位仍可实时调整。
- 实时配置失败时恢复上次成功值，避免 UI 与 DCB 状态不一致。
- 波特率既可从常用值里选，也可自定义输入：下拉末尾的「自定义…」或双击触发器进入编辑，回车校验后提交，失败时轻提示并回退到进入编辑前的值。提交设备失败时文本也一起退回，避免显示值与实际 DCB 不一致。
- Windows 串口注册表项是大小写敏感的 `PortName`。
- 串口描述使用宽字符 API 后转 UTF-8；不要用 ANSI 字符串直接交给 CUI。
- 只枚举 `DIGCF_PRESENT` 的活动设备；历史注册表项不代表设备存在。

### 选择器的自定义输入

- `cui_select_opts` / `cui_status_select_opts` 的 `editable` 会让列表末尾多出「自定义…」，双击触发器同样进编辑；`custom_value` 必须给够 `custom_value_cap`。
- 下标语义：表内项落在 `[0, count)`，自定义值用 `*index == count` 表示，文本在 `custom_value` 里。读值时两者都要看，不能只把 `*index` 当下标查表。
- 校验回调 `custom_check(text, custom_user)` 收到的是已去首尾空白的文本；返回 false 时控件自己弹轻提示并把下标和文本一起回退，业务侧不用再补救。
- 进入编辑要「延迟一帧」：选中「自定义…」的那一帧弹层正在收场，会在 `cui__popup_end` 里清焦点，同帧接管输入框必失效。控件内部用 `want_edit` 标记推到下一帧。
- 编辑期间不要再调 `cui__popup_begin`，否则列表的弹簧动画会冻在半路；进编辑时把弹簧就地归零。
- 内联编辑器用 `CUI__FIELD_BARE` 样式，靠 `cui_input_opts.height > 0` 在单行时也能压到指定高度，不要新建一种输入控件。

## 构建

`msbuild` 可能不在 `PATH`。使用 `vswhere` 查找 VS2022：

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" `
  -latest -products * -requires Microsoft.Component.MSBuild `
  -find "MSBuild\**\Bin\MSBuild.exe"

& $msbuild .\win32\CIMTools.vcxproj `
  /p:Configuration=Release /p:Platform=x64 /m
```

输出：

```text
win32\x64\Release\CIMTools.exe
```

新增 `.c/.h` 时必须同步修改：

- `win32/CIMTools.vcxproj`
- `win32/CIMTools.vcxproj.filters`

不要用简单 `gcc` 命令代替正式工程构建。

## 验证

最低验证要求：

1. Release x64 全量构建，0 警告、0 错误。
2. UI 改动使用 CUI 内置截图检查实际渲染。
3. 串口改动使用本机活动端口或成对虚拟串口验证。
4. 测试结束后删除临时截图、测试程序和中间文件。

截图：

```powershell
$env:CUI_SCREENSHOT = (Join-Path (Get-Location) "shot.png")
$env:CUI_SCREENSHOT_FRAMES = "150"
& .\win32\x64\Release\CIMTools.exe
```

串口设备诊断：

```powershell
pnputil /enum-devices /class Ports /connected
```

成对串口可用时，可编译并运行 `serial/tests/test_loopback.c` 做双向完整性测试。

## 常用陷阱

- `CUI_FILL` 在空间不足时会冻结到最小尺寸；紧凑布局必须检查最小窗口。
- 设备横排模式需要固定紧凑高度，避免控件被配置条或状态栏裁切。
- C4819/C4474 与中文格式串相关时，优先使用 `u8"..."` 并确认 `/utf-8` 生效。
- 修改 `cui/src/` 中 vendored（随仓库提供）的源码前，先确认确有必要。
- 工作区可能已有用户改动。不要执行 `git reset --hard`、`git checkout --` 或覆盖无关文件。
- 不要因为构建需要而删除用户已有的 `.vscode/`、脚本或未提交修改。

## 当前功能基线

- 侧栏长名称“串口调试器”，短名称“串口”。
- 串口配置包含波特率、5/6/7/8 数据位、1/1.5/2 停止位、无/奇/偶/标记/空格校验。
- 串口设备面板支持竖排和横排切换。
- 串口接收日志与日志查看器共用词法规则。
- 串口页底部状态栏会根据当前焦点面板显示设备、接收或发送状态。
- 波特率支持自定义输入（主页配置卡片与状态栏两处），选择器末项为「自定义…」，双击触发器也可直接编辑。
