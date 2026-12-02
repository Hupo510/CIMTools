# CIMTools 架构与实现细节

本参考用于深入修改页面、串口链路或日志视图。普通业务修改通常只需读 `SKILL.md`。

## 1. 顶层模块

```text
src/main.c         应用外壳、导航、页面路由、主题同步、生命周期
src/logview.*      多标签日志查看器页面，持有日志规则
src/uartview.*     串口调试器页面，串口收发和独立日志视图
widget/            可复用 CUI 组件，其中 cui_logview* 是日志引擎
serial/            Windows SetupAPI 枚举和重叠 I/O 串口实现
cui/               CUI 1.5 子集、Win32 平台、DirectWrite 与示例
pcre2/             静态 PCRE2，用于日志规则
win32/             VS2022 x64 工程和显式源文件清单
assets/fonts/      Inter、Geist、Lucide、Codicon 等字体
```

## 2. `main.c`

`app_state` 持有：

- `cui_app *app`
- `lv_page *logview`
- `uv_page *uartview`
- 当前导航下标 `page`
- 侧栏形态 `nav_mode`
- 主题意图 `light` 及 `light_push`

`k_nav` 前两项是页面：日志查看器、串口调试器；“设置”是底部固定 ACTION。
`PAGE_LOGVIEW`、`PAGE_UARTVIEW` 与 `k_nav` 前两项顺序一致。

每帧主题合流规则：

- 设置菜单写入 `light_push`，再把主题推给日志页。
- 日志页自身变化则让宿主跟随。
- 串口页通过 `uartview_page_set_light()` 同步。
- 最后通过 `cui_set_theme()` 切换 CUI 主题。

生命周期：

```text
cui_app_create
  -> logview_page_create
  -> uartview_page_create
  -> frame loop
  -> uartview_page_destroy
  -> logview_page_destroy
  -> cui_app_destroy
```

页面借用 CUI 字体和绘制上下文，必须先于 `cui_app` 销毁。

## 3. `logview` 页面

`lv_page` 管最多 12 个标签。视图是延迟创建的：

- 新建/关闭/切换标签只修改队列和数组。
- `lv_apply()` 在下一帧开头统一创建或销毁视图。
- 建立视图会注册字体并启动后台线程；销毁必须在本帧渲染结束后进行。

公共高亮规则是静态 `k_rules`，通过：

```c
logview_shared_rules_create(&rules, error, cap);
cui_logview_rules_attach(rules, ui, view);
```

日志页和串口页各自持有独立规则对象，但规则定义完全相同。

销毁顺序：

```text
所有 logview views -> cui_logview_rules
```

## 4. `cui_logview` 组件

- 公共接口：`widget/cui_logview.h`
- 视图实现：`widget/cui_logview_view.c`
- 文件 worker：`widget/cui_logview_store.c`
- 扫描/搜索/词法：`widget/cui_logview_scan.c`
- 排版：`widget/cui_logview_layout.c`

关键约束：

- `cui_logview_view_create` 在 UI 线程注册字体并启动 worker。
- `cui_logview_view_append` 只提交任务并复制输入。
- 最多 32 个追加任务未完成；任务满返回 `WOULD_BLOCK`。
- 同一视图每帧最多绘制一次。
- 视图只能在帧结束后销毁。
- `cui_logview_view_reveal(..., true)` 会请求后台重排。持续数据流不应每帧调用。

串口页的批处理目标是避免每个 UI 帧都生成新的排版世代。

### 词法规则（`cui_logview_rule`）

规则表只有一份真源：`cim_config_rules()`。日志页和串口页各自编译一份
`cui_logview_rules`，但定义都来自配置，所以设置面板改一次，两边同时生效。

- **优先级 = 数组下标，越靠前越高**。扫描时按规则**倒序**逐条盖章（后画的覆盖先画的），
  所以下标 0 的规则最后落笔，能压住所有重叠片段；同一起点时更不必说。
  实现见 `widget/cui_logview_scan.c` 的 `lv_rules_stamp` / `lv_rules_stamp_merge`。
- **区分大小写 / 全词匹配只对字面量生效**。`regex = true` 时这两位一律不看，模式原文
  决定一切（`(?i)` 表示不区分，`\b` 表示边界）——打开正则不会悄悄改写用户的模式。
  查找栏（`cui_logview_find.c` 的 `ls_compile`）用的是同一套口径。
- 字段是正向语义：`case_sensitive = true` 才区分大小写，**默认 false（不区分）**。
  旧配置里的反义键 `ignore_case` 在读盘时取反迁移，写盘只写 `case_sensitive`。
- 开关的互斥只由调用方维护：正则开 ⇒ 另两位清掉；大小写/整词开 ⇒ 关正则；大小写与
  整词可以同时开。设置面板（`src/lexer_settings.c`）与查找栏的按钮、Alt+C/W/R 都是这么写的。
- 上限 64 条：`CIM_CONFIG_RULE_MAX` 与 `CUI_LOGVIEW_RULE_LIMIT`
  （= `CUI_LOGVIEW_STYLE_COUNT - 1`）必须一致。

## 5. `uartview` 串口页

```text
cui_column
  cui_dockspace
    串口设备面板
    接收日志面板
    发送面板
  [竖排模式] 底部串口配置条
  cui_status_bar
```

竖排布局：

```text
dock1 h0.17([uart_ports],v0.78([uart_receive],[uart_send]))
```

- 左侧完整设备列表。
- 参数位于工作区底部横向配置条。

横排布局：

```text
dock1 v0.10([uart_ports],v0.78([uart_receive],[uart_send]))
```

- 设备面板横跨顶部。
- 单行顺序：开关、端口下拉框、波特率、数据位、停止位、校验位、刷新、布局切换。
- 该模式隐藏独立底部配置条，避免重复控件。

切换通过 `cui_dock_load()` 在下一帧重载布局。

### 接收线程

`uv_reader_main()`：

1. 用 `win_serial_in_waiting()` 检查输入。
2. 有数据时最多读取 4096 字节，等待上限 50 ms。
3. 写入 4 MiB 有界环形缓冲。
4. 溢出时丢弃最旧数据并累计丢弃字节。

UI 帧最多从环形缓冲取 256 KiB，放入 1 MiB 的待提交缓冲。

### 日志提交

默认约每 80 ms 调用一次 `cui_logview_view_append()`：

- `OK/PENDING`：待提交数据被复制，缓冲清空。
- `WOULD_BLOCK`：保留数据，约 20 ms 后重试。
- 其他错误：累计丢弃并更新状态消息。

不要恢复“每次 append 后强制跳尾”的写法。视图处于 following 状态时，新增数据会自然跟随；
用户向上滚动后也不应被强制拉回底部。需要重新跟随时使用状态栏“跳到末尾”。

### 实时串口参数

打开时从当前选择生成波特率、数据位、停止位、校验位并调用 `win_serial_open()`。
打开后控件仍可操作，对应调用：

- `win_serial_set_baud_rate`
- `win_serial_set_byte_size`
- `win_serial_set_stop_bits`
- `win_serial_set_parity`

失败时恢复上一次成功值，并在状态栏/日志显示原因。

### 临时日志文件

`cui_logview_view` 以文件作为后端。串口页用 `GetTempFileNameW()` 创建唯一临时文件，
以可写方式打开视图；页面销毁时先销毁视图，再删除文件。

## 6. Windows 串口层

`win_serial_list_ports_get()` 使用：

```text
SetupDiGetClassDevsW(GUID_DEVCLASS_PORTS, DIGCF_PRESENT)
SetupDiOpenDevRegKey(... DIREG_DEV ...)
RegQueryValueExA(..., "PortName", ...)
```

`PortName` 必须保持此大小写。读取 `port_name` 会导致所有设备被跳过。

设备描述使用 `SetupDiGetDeviceRegistryPropertyW(SPDRP_DEVICEDESC)`，再
`WideCharToMultiByte(CP_UTF8, ...)`。不要改回 ANSI API 后直接显示。

排障命令：

```powershell
pnputil /enum-devices /class Ports /connected
```

注册表中存在 COM 名并不代表设备是 present；应用只枚举活动设备。

读写要点：

- `win_serial_open()` 创建重叠 I/O 事件并应用 DCB。
- `win_serial_read()` 的 timeout 为 0 表示无限等待，非零是本次等待上限。
- 关闭前停止接收线程并取消未完成读取。
- 写与读使用不同的 OVERLAPPED 结构。

## 7. 构建与验证

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" `
  -latest -products * -requires Microsoft.Component.MSBuild `
  -find "MSBuild\**\Bin\MSBuild.exe"

& $msbuild .\win32\CIMTools.vcxproj `
  /p:Configuration=Release /p:Platform=x64 /m
```

工程必须显式包含 `cui_data.c`、`cui_dock.c`、`src/logview.c`、`src/main.c`、
`src/uartview.c`、串口、日志组件和 PCRE2 源文件。新增源文件时同步修改
`CIMTools.vcxproj` 和 `CIMTools.vcxproj.filters`。

UI 截图：

```powershell
$env:CUI_SCREENSHOT = (Join-Path (Get-Location) "shot.png")
$env:CUI_SCREENSHOT_FRAMES = "150"
& .\win32\x64\Release\CIMTools.exe
```

程序达到指定帧后保存 PNG 并退出。检查后删除测试截图。

`serial/tests/test_loopback.c` 接受：

```text
<端口A> <端口B> <轮数> <每次字节数>
```

成对虚拟串口可用时编译该测试，验证双向数据完整性。没有第二活动端口时不要伪造通过结论。

## 8. 诊断顺序

### 串口列表为空

1. `pnputil /enum-devices /class Ports /connected` 确认设备活动。
2. 检查注册表项是否为 `PortName`。
3. 检查 `SPDRP_DEVICEDESC` 失败是否被错误当作设备无效。
4. 检查 DESCRIPTION 是否从宽字符转为 UTF-8。

### 日志刷新卡顿

1. 检查是否每帧 append。
2. 检查是否每次 append 都强制 `reveal(..., true)`。
3. 检查待提交缓冲和 `WOULD_BLOCK` 背压。
4. 检查词法规则是否被重复编译而非复用共享定义。
5. 检查 UI 线程是否存在同步串口读或长阻塞。

### 页面布局被裁切

1. 检查 `CUI_FILL` 下的最小内容高度。
2. 检查发送面板动作行是否在配置条或状态栏上方完整显示。
3. 检查横排设备面板的顶部停靠比例和 `min_panel_height`。
4. 用默认窗口和最小窗口各截图一次。

## 9. 已知决策

- 保持 `cui_dockspace`/`cui_dock_panel` 作为串口页主体。
- 竖排是完整设备列表；横排是紧凑设备工具栏。
- 串口日志规则必须与日志查看器一致。
- 串口实时参数失败时允许回滚，避免状态栏显示与实际 DCB 不一致。
- 性能优先采用批量提交和游标跟随，不修改 `cui_logview` 核心语义来迁就单页。
