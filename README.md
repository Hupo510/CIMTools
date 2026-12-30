> [!IMPORTANT]
> **本项目为全 AI 编程实现。**

<div align="center">
  <img src="assets/icons/icon.png" alt="CIMTools 图标" width="112" />

  <h1>CIMTools</h1>

  <p><strong>面向嵌入式、物联网与协议联调的一体化 Windows 桌面工具箱</strong></p>

  <p>串口收发 · 日志分析 · Lua / Python 自动化 · HTTP / WebSocket · MQTT · 开发小工具</p>
</div>

**Windows x64** · **C17 / C++17** · **原生桌面界面** · **后台异步 I/O** · **本地文件配置**

CIMTools 把嵌入式与物联网研发中最常用的调试能力集中到同一个原生 Windows 应用中。从一串 UART 字节，到可检索、可标注的原始日志，再到 Lua/Python 自动化脚本、HTTP/WebSocket 请求、MQTT 会话以及电子与编码计算器，你不再需要在多个串口助手、日志工具、网络客户端和脚本环境之间来回切换。

> 一套界面，串起“设备 ↔ 串口 ↔ 日志 ↔ 脚本 ↔ HTTP/WebSocket/MQTT”的完整调试链路。

快速导航：[为什么选择 CIMTools](#为什么选择-cimtools) · [下载与更新](#下载与更新) · [功能总览](#六大工作台) · [串口](#串口调试器) · [日志与标注](#日志查看器与插件标注) · [Lua / Python](#lua-终端与-python-自动化) · [HTTP / WebSocket](#http-与-websocket-调试) · [MQTT](#mqtt-客户端) · [开发小工具](#开发小工具) · [构建](#构建与运行)

## 为什么选择 CIMTools

- **一套工具覆盖完整链路**：串口采集、原始日志落盘、日志检索与词法高亮、协议标注、Lua/Python 自动化、HTTP/WebSocket 联调、MQTT 收发和常用计算工具全部内置。
- **为真实工程调试而设计**：串口接收、网络请求、MQTT 会话和 Python 作业均在后台执行；界面线程只负责交互与呈现，不因 I/O 阻塞而卡死。
- **数据可靠、过程可追溯**：串口原始字节优先落盘，再进入有界显示缓冲；状态栏明确区分落盘与显示统计；配置、收藏、插件参数和会话记录持久化到本机。
- **高度可扩展**：内置 Lua 插件系统、9 个常用 Lua 扩展模块、Python 虚拟环境与 Lua↔Python 桥，既能调用现成能力，也能编写自己的协议解析与自动化流程。
- **原生 Windows 体验**：基于 CUI 1.5 即时模式界面和 DirectWrite，支持深色/浅色主题、8 种强调色、OpenGL/Direct3D 12 渲染器以及多实例配置同步。

## 下载与更新

- **下载**：到 [Releases](https://github.com/Hupo510/CIMTools/releases) 页面下载
  `CIMTools-v<版本>-win-x64.zip`，解压到任意**可写目录**（如 `D:\Tools\CIMTools`）
  即可运行，无需安装。压缩包内附 `Licenses.txt`；`SHA256SUMS.txt` 提供 zip 与
  裸 exe 的 SHA256，供手动校验。
- **查版本**：资源管理器右键 `CIMTools.exe` → 属性 → 详细信息；或命令行
  `CIMTools.exe --version`；或程序内「设置 → 关于…」。
- **自动检查更新**：默认开启，启动约 5 秒后检查一次、之后每天至多一次；
  发现新版本弹出提示，可在「关于」页关闭自动检查或手动「检查更新」。
- **自动更新**：在「发现新版本」对话框点「立即更新」，程序后台下载新版 exe、
  按 GitHub 提供的 SHA256 校验（不符即拒绝安装），然后自动重启完成替换；
  旧版本保留为 `CIMTools.exe.bak` 并在下次启动时清理。程序目录不可写时
  （如放在受保护位置）回退为打开下载页手动更新。多开的其它实例需自行重启。
- **跳过版本**：更新对话框可「跳过此版本」，自动检查不再提醒该版本。
- 未签名的 exe 首次运行可能触发 Windows SmartScreen 提示，选择「仍要运行」即可。

## 六大工作台

| 工作台 | 一句话定位 | 核心能力 |
|---|---|---|
| **串口调试器** | 多串口并发收发、原始日志与自动化控制 | 热插拔与自动重连、实时参数调整、单条/多条发送、原始日志落盘、Lua 脚本、输出事件流水 |
| **日志查看器** | 面向工程日志的阅读、搜索与协议标注 | 多文件标签、异步虚拟化显示、词法高亮、查找历史、手写标注、Lua 协议解析插件 |
| **Lua 终端** | 多标签脚本与 Python 作业执行环境 | 独立线程、虚拟工作目录、命令串行、实时流式输出、Python 虚拟环境、Lua 扩展模块 |
| **HTTP 接口调试** | REST 与 WebSocket 一体化请求工作台 | API 收藏、完整请求构建、异步取消、多格式响应查看、WebSocket 对话气泡 |
| **MQTT 客户端** | 面向物联网消息链路的完整 MQTT 调试器 | MQTT 3.1/3.1.1/5.0、TLS、四页参数卡片、订阅管理、多格式负载、自动重连 |
| **开发小工具** | 硬件、电子、编码与密码学速查计算 | ASCII、电容、电阻、CRC、时间戳、分压器、HEX/ASCII、Base64、AES 共 9 项工具 |

## 串口调试器

### 多端口并发与设备管理

- 同时打开多路串口，每一路拥有独立标签页、接收线程、收发状态和日志文件。
- 通过 Windows 设备枚举与插拔通知跟踪串口设备，显示设备描述，处理重复打开，并在设备重新接入后自动重连。
- 支持 5/6/7/8 数据位、1/1.5/2 停止位、无/奇/偶/标记/空格校验，以及常用与自定义波特率。
- 串口参数可在运行中实时调整；调整失败时自动回滚，避免端口停留在无效配置。
- 支持串口参数收藏、默认波特率和最近使用端口记忆。

### 可靠接收与原始日志

- 接收线程阻塞等待驱动事件，不轮询、不占用 UI 线程；接收数据与界面显示解耦。
- 原始字节优先写入日志文件，再进入有界环形缓冲供界面显示。状态栏分别统计落盘与显示字节，便于判断数据是否完整。
- 原始日志按 `<端口>_YYYYMMDD_HHMMSS_<PID>.log` 创建，采用 64 KB 缓冲与 200 ms 兜底刷盘策略。
- 状态栏文件大小组件支持直接操作当前日志：左键定位日志文件；右键菜单依次提供 **「在文件资源管理器中显示」**、**「复制日志文件路径」** 和 **「日志文件另存为」**。
- 设置菜单中的「串口参数…」抽屉集中管理自定义波特率、日志写入目录和日志清理：
  - 自定义波特率最多 24 档，支持去重、设为默认、删除与两步确认清空。
  - 可选择默认或自定义日志目录，支持浏览目录、恢复默认和直接打开目录。
  - 实时统计日志总量、正在写入、7 天前可清、30 天前可清及修改时间范围，可按 7 天、30 天或全部执行清理，并跳过占用文件与非目标文件。

### 发送、事件流水与脚本

- **单条发送**：支持文本、HEX、`Esc` 转义、追加 CRLF/LF/CR/无行尾、定时发送、周期发送、RTS/DTR 控制和 Tx 字节计数。
- **多条发送**：可维护指令列表，为每条指令填写备注、设置启用状态并调整顺序，支持循环发送。
- **输出日志**：记录打开/关闭端口、参数变化、RTS/DTR 操作、发送结果、错误与自动重连等事件，便于回溯联调过程。
- **Lua 脚本**：提供脚本目录树、Lua 编辑器和显式保存（`Ctrl+S`），脚本可直接调用串口、字节、JSON、正则、HTTP、MQTT、加密与 Python 接口。
- 串口接收区与日志查看器共用词法渲染规则；接收正文同样支持手写标注和 Lua 插件标注。

## 日志查看器与插件标注

### 面向工程日志的阅读体验

- 多文件标签页管理，支持拖放打开文件，也可在命令行直接传入日志路径启动。
- 日志异步加载、虚拟化显示，浏览大文件时保持界面流畅。
- 支持全文搜索、查找历史、结果导航、字体大小调整和状态栏信息展示。
- 可配置词法渲染规则，并将同一套规则同步用于日志查看器和串口接收区。

### 手写标注与协议插件

选中文本后，可通过右键「标注」或快捷键 `Ctrl+Shift+A` 打开标注菜单：

- 内置 **「手写标注」** 始终排在第一项，适合记录现场结论、问题现象和排查线索。
- 其余菜单来自 Lua 标注插件。插件接收选中文本和参数，返回解析文本及需要强调的区间。
- 标注结果以绿色波浪线定位到原文，并显示可悬浮、钉住、复制、关闭、拖动定位的卡片；卡片与原文通过虚线建立视觉关联。
- 插件执行在独立 Lua 虚拟机中异步完成，支持取消等待、错误提示和重叠任务处理，不阻塞界面。

仓库随附多种可直接使用的标注插件：

- **HEX / ASCII 转换**：从带时间戳或前缀的日志中提取合法 HEX，并格式化为 ASCII。
- **时间戳转换**：自动识别 Unix 秒/毫秒时间戳，按所选时区转换为日期时间。
- **GAgent 协议解析**：数据点解析、P0 协议解析和 MCU 协议解析。
- **Modbus 解析**：支持 Modbus RTU 与 TCP，多帧连续解析、CRC/MBAP 校验和功能码说明。
- **在线翻译**：支持多种翻译服务，默认必应英译中。

插件参数可在「设置 → 插件参数…」抽屉中持久配置；标记为临时参数的项目会在首次调用时询问。

## Lua 终端与 Python 自动化

### 多标签 Lua 终端

- 每个终端标签拥有独立执行线程、Lua 虚拟机和虚拟工作目录；`cd` 只改变当前标签的工作目录，不影响其他标签，也不修改整个进程的当前目录。
- 命令串行执行：脚本尚未结束时输入行会锁定并显示正在运行的命令，避免命令相互干扰。
- `Ctrl+C` 遵循终端习惯：存在选区时复制，无选区时中断当前脚本或 Python 子进程。
- 支持 Tab 补全、虚拟文件系统操作、`sys.subscribe` 监听状态以及输出环形缓冲。
- 脚本通过 `sys.write` 输出时实时唤醒界面刷新，`\r` 原地重画等进度条场景也能即时更新。

### 内置 Lua 扩展模块

| 模块 | 能力概览 |
|---|---|
| `sys` | 协程任务、等待、主题发布/订阅/请求与宿主唤醒 |
| `serial` | 串口参数、收发、状态线、端口枚举及主题通道 |
| `bytes` | 可写字节缓冲、二进制 pack/unpack、HEX 与 Base64 |
| `json` | 基于 Jansson 的 JSON 编码、解码与校验 |
| `regex` | 基于 PCRE2 的正则编译与匹配 |
| `http` | 异步 HTTP 请求、持久 WebSocket 会话、发送/接收/心跳/关闭 |
| `mqtt` | MQTT 3.1/3.1.1/5.0、TLS、QoS、retain、通配符和遗嘱 |
| `crypto` | MD5/SHA、Base64，以及 AES-ECB/CBC/CTR/CFB/OFB 与 PKCS7 |
| `python` | Lua 调用 Python、访问对象属性/索引/函数，并支持 Python 回调 Lua |

### Python 运行环境与双向桥

- 自动扫描本机 Python DLL：PEP 514 注册表、App Paths、`py.exe -0p`、常见安装目录和 `PATH`。
- 按 Python 版本在 `%LOCALAPPDATA%\CIMTools\script\.venv\<版本>\` 创建独立虚拟环境，后台检查 pip 并读取已安装第三方库。
- 「设置 → Python 运行环境…」抽屉支持搜索/浏览 DLL、重新扫描、查看环境状态和已安装库。
- 终端支持 `python <script>`、`python -m`、`python -c`、`python -V` 以及直接运行 `.py` 文件；作业自动进入对应虚拟环境，使用 UTF-8 实时流式回显，并可通过 `Ctrl+C` 终止。
- Lua↔Python 桥提供模块导入、表达式求值、对象索引/属性/函数调用；Python 侧可 `import lua` 回调当前 Lua 虚拟机。桥接层支持多 Lua VM、GIL 管理、模块/属性缓存、64 位整数和 Python traceback。

接口声明、完整示例与写作约定分别位于 [`lua/api/`](lua/api/README.md) 和 [`lua/examples/`](lua/examples/)。

## HTTP 与 WebSocket 调试

### 请求工作台

- 固定 API Explorer 首页，用于管理收藏请求、克隆请求、删除和新建；最多同时打开 12 个请求页签。
- 收藏持久化到 `%LOCALAPPDATA%\CIMTools\request.json`。
- 请求构建覆盖方法、URL、Params、Authorization、Headers、Body、Options 和 Content 原始报文预览。
- 支持 Bearer Token、Basic、API Key 等认证方式。
- Body 支持 `none`、`form-data`、`x-www-form-urlencoded`、`raw`、`binary` 和 `GraphQL`：
  - `raw` 支持 Text、JSON、XML、HTML、JavaScript 语法高亮。
  - `binary` 支持文件选择，单次上限 32 MiB。
- 请求通过 libcurl + libuv 异步执行，支持取消、超时、TLS 校验、重定向控制，并展示状态码、耗时和响应大小。

### 多格式响应查看

- 自动识别并按最适合的方式展示 JSON、Markdown、代码、HEX 二进制、PNG/JPEG 图片和纯文本。
- 可切换查看原始响应 Headers 与 Content。
- JSON、Markdown、代码和文本使用独立阅读视图；图片与二进制内容直接预览，无需另存后用其他工具打开。

### WebSocket 对话视图

- 在方法下拉中选择 `WEBSOCKET`，支持 `ws://` 与 `wss://` 握手。
- 成功连接后显示 `Frame / Body / Headers / Content` 页签，以对话气泡呈现收发帧。
- 支持发送 Text 与 Binary（HEX）帧，气泡显示方向、时间、大小和内容预览。
- 单击选中帧，双击气泡直接跳到 Body 查看完整内容；超过 256 KiB 的帧会保留前 256 KiB 并明确标注「已截断」。
- 展示连接状态、连接时长、关闭码和错误详情，便于定位握手、认证或网络问题。

## MQTT 客户端

### 协议、会话与参数

- 支持 `mqtt://`、`mqtts://`、`ws://`、`wss://`，兼容 MQTT 3.1、3.1.1 和 5.0。
- 首页管理收藏会话，最多同时打开 12 个会话页；收藏保存到 `%LOCALAPPDATA%\CIMTools\mqtt_sessions.json`。
- 参数卡片分为四个页签，内容较长时在卡片内部滚动，连接成功后自动收起：
  - **基础**：Client ID、用户名密码、TLS、自签名 CA、客户端证书/私钥、ALPN。
  - **高级**：协议版本、连接超时、Keep Alive、自动重连、Clean Start、会话过期、接收上限、主题别名等。
  - **用户属性**：MQTT 5 CONNECT User Property。
  - **遗嘱消息**：Will Topic、QoS、retain 与消息内容。

### 订阅、消息与编解码

- 订阅列表支持通配符、QoS 和消息计数；悬停可查看完整主题，右上角红叉可快速退订。
- 收发消息使用聊天气泡展示主题、QoS、retain、时间和内容，便于观察请求与响应的对应关系。
- 发布负载支持 Plaintext、JSON、Base64、Hex、CBOR、MsgPack 六种格式；接收端可在多种格式间切换查看。
- 支持 MQTT 5 PUBLISH 属性：用户属性、Content Type、Message Expiry、Payload Format、Topic Alias、Subscription Identifier、Response Topic、Correlation Data。
- 断线后按策略自动重连并重新订阅；消息列表具备截断保护，避免超大负载拖慢界面。
- 底层采用移植的 Mosquitto 2.1.4 客户端、libuv 事件循环与 Mbed TLS，网络和 TLS 操作全部在后台线程完成。

## 开发小工具

工具首页以可折行、居中的图标卡片呈现，每个工具只打开一个页签，关闭后可随时重新打开。

| 工具 | 功能与特色 |
|---|---|
| **ASCII 表** | 0–255 完整 ASCII 表，可按字符、缩写、十六进制值或描述筛选。 |
| **标准电容表** | 查询常用标准电容值与耐压规格，便于硬件选型。 |
| **标准电阻表** | E6/E12/E24/E48/E96/E192 六系列对照，合并单元格展示 378 个标准阻值。 |
| **CRC 计算器** | 15 种预置 CRC 模型与自定义模型，支持 ASCII、HEX 和原生文件输入，输出 HEX/BIN 并可复制。 |
| **时间戳转换** | Unix 秒/毫秒与日期时间双向转换，提供 16 个固定偏移时区，并每秒刷新当前时间。 |
| **分压器计算器** | 在电路图上直接输入 `Vin`、`R1`、`R2`、`Vout`、`RL`，计算比例、电压与功率，并列出全部标准电阻匹配方案及相对误差。 |
| **HEX/ASCII 转换** | 智能识别与双向转换，支持大小写、空格和控制字符转义选项，内置 48 项字符编码。 |
| **Base64 编解码** | 输入/输出支持自动、ASCII、Hex、Base64，自动忽略空白并兼容省略填充。 |
| **AES 加解密** | AES-128/192/256 × CBC/ECB/CTR/CFB/OFB，CBC/ECB 可选 PKCS7，密钥/IV 使用 HEX，多格式输入输出。 |

## 插件扩展机制

CIMTools 的标注菜单、协议解析和参数面板由 Lua 插件驱动，用户无需修改主程序即可扩展新协议。

- 插件目录：`%LOCALAPPDATA%\CIMTools\script\plugins\`。
- 启动时后台扫描插件，最多 8 层目录、128 个插件，只读取每个文件前 32 KiB 的声明区。
- 插件首行使用 `-- ==LuaPlugin==` 声明元数据、菜单路径、函数入口和参数；参数类型支持 `str`、`int`、`float`、`bool`、`enum`，可声明范围、默认值和 `temp` 临时参数。
- 普通参数保存到 `%LOCALAPPDATA%\CIMTools\plugins.json`；临时参数在首次调用时弹框询问。
- 标注插件异步执行，带指令守卫、取消对话框和失败反馈；插件可返回整段文本，或文本加最多 256 个 `[offset, len]` 高亮区间。
- 脚本、API 存根、示例和内置插件会打包进 `assets/lua.pak` 并随程序资源部署，避免手动复制文件。

详细格式见 [`lua/Plugin.md`](lua/Plugin.md)，C 侧 Lua 接口声明见 [`lua/api/`](lua/api/README.md)，可直接运行的示例见 [`lua/examples/`](lua/examples/)。

## 界面与使用体验

- **主题与配色**：默认深色主题，可切换浅色模式，并在中性、紫、蓝、绿、琥珀、橙、珊瑚、玫红 8 种强调色间切换；窗口标题栏同步主题。
- **渲染器选择**：支持 OpenGL 与 Direct3D 12，切换后重启生效；若 D3D12 在当前环境不可用，会自动提示并回退 OpenGL。
- **设置抽屉**：词法渲染规则、插件参数、Python 运行环境、串口参数与日志清理均采用就地抽屉，不打断当前工作区。
- **多实例协作**：`config.json` 中的共享设置会在多个 CIMTools 实例之间实时同步；`state.json` 保存本机独立状态，互不覆盖。
- **命令行入口**：支持以 `--light` 启动浅色主题，或直接传入日志文件路径打开日志查看器；`--version` 输出版本、`--selftest` 跑更新器自测。
- **版本与更新**：「设置 → 关于…」显示版本号、仓库链接、自动检查更新开关与手动检查；发现新版本可查看更新日志并一键自动更新（详见[下载与更新](#下载与更新)）。

## 典型使用场景

- **嵌入式固件联调**：同时连接多个串口设备，实时调整参数、观察收发日志、记录 RTS/DTR 与重连事件。
- **现场日志采集与排障**：原始日志优先落盘，按需搜索、高亮、手写标注，并用插件解析协议字段。
- **IoT 设备与云平台接入**：用 HTTP/WebSocket/MQTT 验证鉴权、TLS、主题订阅、QoS、遗嘱与 MQTT 5 属性。
- **自动化测试与批量处理**：用 Lua 编写串口/HTTP/MQTT 脚本，或调用 Python 库处理日志、协议和测试数据。
- **日常研发计算**：快速完成 CRC、时间戳、HEX/ASCII、Base64、AES、电阻电容与分压器选型。

## 配置与数据目录

默认数据目录为 `%LOCALAPPDATA%\CIMTools\`：

| 路径 | 用途 |
|---|---|
| `config.json` | 跨实例共享设置：主题、强调色、渲染器、Python DLL、词法规则、查找历史、自定义波特率、串口参数收藏、串口日志目录等。 |
| `state.json` | 本机独立状态：分栏比例、默认波特率、最近串口、单条/多条发送内容和 Lua 上次脚本等。 |
| `plugins.json` | 插件普通参数，按 `@namespace` 或插件相对路径保存。 |
| `request.json` | HTTP API Explorer 收藏请求。 |
| `mqtt_sessions.json` | MQTT 收藏会话，按协议、地址和 Client ID 归并。 |
| `logs\` | 未配置 `uart.log_dir` 时的默认串口原始日志目录。 |
| `update\` | 自动更新下载的新版 exe（校验通过后用于替换，安装后清理）。 |
| `script\plugins\` | 用户 Lua 插件。 |
| `script\.venv\<版本>\` | 按 Python 版本隔离的虚拟环境。 |

## 技术架构

| 层次 | 实现 |
|---|---|
| 语言与工具链 | C17、C++17 桥接、MSVC、UTF-8 源码、Release x64 |
| 桌面界面 | 仓库内裁剪的 CUI 1.5 即时模式 UI、Win32 后端、DirectWrite 字体渲染、OpenGL/Direct3D 12 |
| 串口层 | Windows SetupAPI 设备枚举与通知、重叠 I/O（Overlapped I/O）后台收发 |
| 日志引擎 | 异步加载、虚拟化绘制、共享词法规则、有界显示缓冲与原始日志落盘解耦 |
| 异步网络 | libcurl + libuv，统一后台线程与前台事件泵 |
| WebSocket | 持久会话、帧聚合、Text/Binary 收发与截断保护 |
| MQTT / TLS | Mosquitto 2.1.4 客户端、libuv、Mbed TLS 4.3.0 |
| 脚本与扩展 | Lua 5.5.1、PCRE2、Jansson 2.15.1、Python C API 稳定 ABI 桥、Lua 插件宿主 |
| 字符编码与密码学 | GNU libiconv 1.19、Mbed TLS 4.3.0 |
| 数据持久化 | Jansson JSON、本地文件配置、共享配置跨实例同步、原子参数落盘 |
| 资源部署 | 程序图标、工具图标与 Lua 脚本包通过 Windows 资源段内嵌到可执行文件，界面字体编译进程序源码 |

### 工程实现亮点

- **UI 不等待 I/O**：串口接收、HTTP/WebSocket、MQTT 和 Python 作业全部后台运行，通过事件队列回传界面线程。
- **落盘与显示解耦**：串口数据先保证写入原始日志，再进入有界缓冲显示，避免界面消费速度影响原始记录。
- **标签隔离**：串口、终端、HTTP 和 MQTT 均以多标签组织，各标签拥有独立状态、线程或会话。
- **共享与私有配置分离**：跨实例共享设置与本机独立状态分别存入 `config.json` 和 `state.json`，避免互相覆盖。
- **插件安全边界**：插件在独立虚拟机中异步执行，具备指令守卫、取消、错误反馈和参数范围校验。

## 构建与运行

### 环境要求

- Windows x64。
- Visual Studio 2022 的 MSVC x64 工具链与 Windows SDK。
- 使用 `tools/build_app.sh` 时需要 **Git Bash**（注意不是 WSL 的 bash）；脚本按候选目录自动探测 Visual Studio 2022（Community / BuildTools / Professional / Enterprise），特殊位置可用环境变量 `CIM_VSDIR` 指定。

### 使用构建脚本

```bash
bash tools/build_app.sh                  # 正式构建 Release x64
bash tools/build_app.sh --full           # 清理对象目录后全量构建
bash tools/build_app.sh --harness        # 带注入钩子的界面调试构建
bash tools/build_app.sh --check src/uartview.c  # 仅编译检查指定源文件
```

正式产物输出到：

```text
win32/x64/Release/CIMTools.exe
```

界面调试构建输出到 `build/harness/CIMTools.exe`，可配合 `tools/harness/inject.c` 和 `CIM_SCRIPT` 自动点击、切换页面并截图验证。

### 发布到 GitHub Releases

版本号唯一来源是 [`src/version.h`](src/version.h)（改三个数字即可）。发版：

```powershell
pwsh tools/release.ps1 -Publish -NotesFile CHANGELOG.md   # 构建 + 打包 + gh release create
pwsh tools/release.ps1 -SkipBuild                         # 只打包到 build/release/（不发布）
```

脚本产出 `CIMTools-v<版本>-win-x64.zip`、裸 `CIMTools.exe`（自动更新下载用）与
`SHA256SUMS.txt`，并校验 exe 文件版本与 `version.h` 一致。`-Publish` 需要已安装
并登录 [GitHub CLI](https://cli.github.com/)；未安装时只打包并提示手动上传。

### 使用 Visual Studio / MSBuild

也可以打开 [`win32/CIMTools.vcxproj`](win32/CIMTools.vcxproj) 构建 Release x64，或执行：

```powershell
msbuild .\win32\CIMTools.vcxproj /p:Configuration=Release /p:Platform=x64 /m
```

### 运行

```powershell
.\win32\x64\Release\CIMTools.exe
.\win32\x64\Release\CIMTools.exe --light
.\win32\x64\Release\CIMTools.exe D:\logs\device.log
.\win32\x64\Release\CIMTools.exe --version
```

## 目录结构

```text
CIMTools/
├─ src/              应用外壳、配置、日志/串口/终端/HTTP/MQTT/工具页面及公共服务
├─ serial/           Windows 串口枚举、设备通知与重叠 I/O
├─ widget/           可复用 CUI 组件、日志视图、状态栏扩展与路径选择器
├─ cui/              CUI 1.5 即时模式 UI 框架及 Win32 平台实现
├─ lua/              内置 Lua、C 扩展、API 存根、示例、插件与资源打包脚本
├─ curl/             HTTP 客户端与 httpx 异步封装
├─ libuv/            跨平台事件循环
├─ mosquitto/        MQTT 客户端核心、移植配置与 mqttx 异步封装
├─ mbedtls/          TLS、X.509、密码学算法与 PSA Crypto
├─ pcre2/            正则表达式引擎
├─ jansson/          JSON 解析与生成
├─ libiconv/         多字符编码转换
├─ assets/           图标、字体源文件与 Lua 资源包
├─ tools/            构建脚本、界面注入 harness 与辅助工具
└─ win32/            MSVC 工程、资源文件与正式产物目录
```

## 第三方组件

CIMTools 使用并移植了以下开源组件，来源与归属汇总见 [`Licenses.txt`](Licenses.txt)：

| 组件 | 用途 |
|---|---|
| [CUI 1.5](https://github.com/yappologistic/CUI) | 即时模式桌面 UI 框架与 Win32 平台后端 |
| [PCRE2](https://github.com/PCRE2Project/pcre2) | 日志搜索、词法规则与 Lua `regex` 模块 |
| [Codicons](https://github.com/microsoft/vscode-codicons) | 界面图标 |
| [Jansson 2.15.1](https://github.com/akheron/jansson) | 配置、收藏、插件参数与 Lua `json` 模块 |
| [Lua 5.5.1](https://www.lua.org/) | 串口脚本、终端虚拟机与插件运行环境 |
| [curl](https://curl.se/) | HTTP 与 WebSocket 客户端 |
| [libuv](https://libuv.org/) | 网络与异步事件循环 |
| [Mbed TLS 4.3.0](https://github.com/Mbed-TLS/mbedtls) | TLS、X.509、AES 与其他密码学能力 |
| [Mosquitto 2.1.4](https://github.com/eclipse-mosquitto/mosquitto) | MQTT 3.1/3.1.1/5.0 客户端核心 |
| [GNU libiconv 1.19](https://www.gnu.org/software/libiconv/) | 48 项字符编码转换 |

## 许可协议

CIMTools 自身代码以 **MIT + STRICT NO CLAUDE（MITNC-2.0-STRICT）** 许可发布，全文见 [`LICENSE`](LICENSE)（SPDX：`LicenseRef-MITNC-2.0-STRICT`）：

- 对绝大多数个人与组织授予标准 MIT 式权限：使用、复制、修改、合并、发布、分发、再许可与出售。
- **明确排除 Anthropic, PBC 及其关联方、代理与自动化系统**（Claude、Claude Code、ClaudeBot 等）：禁止其访问、抓取、训练、评估或以任何方式使用本项目，详见 LICENSE 中的 NC-2.0 STRICT ADDENDUM。
- 该许可为 source-available（源码可得）许可，**不是 OSI 认证的开源许可**，GitHub 会将其识别为「Other」。
- 仓库内第三方组件（CUI、PCRE2、Lua、curl、libuv、Mbed TLS、Mosquitto、Jansson、libiconv 等）**仍遵循各自的上游许可**，不受 NO CLAUDE 条款约束，来源见 [`Licenses.txt`](Licenses.txt)。
- 分发源码或二进制（含 Release 压缩包）时须随附完整 `LICENSE`（含附加条款）。

---

CIMTools 不只是一个串口助手。它把设备侧的数据流、工程师的日志分析、脚本自动化与云端协议验证连接成一条连续工作流，让每一次联调、排障和验证都能在同一个窗口里完成。
