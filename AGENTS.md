# CIMTools 工程协作说明

## 语言与沟通

- 全程使用简体中文回复，包括方案、进度、代码审查和总结。
- 代码、命令行、路径、变量名、函数名、API、日志和编译器错误保持原文。
- 专业术语首次出现写成「中文（English）」，后文可以只用中文。
- 先给结论，再解释原因、修改位置和验证结果。
- 不确定的内容明确写“不确定”，不要猜测成事实。

## 文档维护（硬规则）

**本文件是唯一的工程说明书，改代码就必须同步改它。** 每一轮改动在提交之前完成下面三件事，
缺一件就算这轮没做完：

1. **功能**：新增/改名的文件、函数、选项、页签、配置键，写进「目录职责」表和对应章节。
   表里的描述要能被 `rg` 到真名（文件名、函数名、宏名），不要只写"某某功能"。
2. **需求**：用户提的每条新需求（哪怕只是一句"圆圈太粗了"）记一条：要求是什么、
   最终怎么实现的、验收口径是什么。需求被推翻或改口径时**不要删掉旧条目**，在后面补
   "后来改成…"，这样才能看出为什么代码长这样。
3. **避坑经验**：这轮踩到的坑（根因 + 现象 + 修法）写进「常用陷阱」或对应章节。
   **只写"改好了"没有价值**，要写清"为什么以前是错的、怎么判断它错在哪"。踩坑记录是
   这份文档最贵的部分——代码能重写，排查路径不能。

其它约定：

- 组件级改动（`widget/` 下的文件）必须在「目录职责」的 `widget/` 行里有条目，且在
  「验证」一节写清怎么跑它的自测（exe 名、`--selftest`、当前断言数）。
- 断言数、线宽、上限这类**易变数字**要跟着代码更新；写文档时以代码为准，不要抄旧文档。
- 提交信息里带"文档"字样（`docs:` 或在正文写"同步 AGENTS.md"），方便回溯哪次改动
  补了文档。

## 快速进入工程

处理本仓库前按以下顺序读取，避免全量扫描：

1. 本文件。
2. `.agent/skills/cimtools-project/SKILL.md`。
3. 只读取任务直接涉及的入口文件。
4. 涉及 CUI 自定义组件、节点、绘制或像素验收时，读
   `.agent/skills/cui-component-dev/SKILL.md`。
5. 涉及 JSON 配置、设置持久化或 `jansson.h` 时，读
   `.agent/skills/jansson/SKILL.md`。
6. 需要日志视图、串口线程、标签页布局的深入数据流时，读
   `.agent/skills/cimtools-project/references/architecture-details.md`。
7. 要构建、要截图、要用脚本点界面 → 直接看本文件「构建」和「调试」两节，
   脚本是 `tools/build_app.sh` 与 `tools/harness/inject.c`。

优先使用 `rg` 按符号定位。不要为了“熟悉项目”而遍历 `cui/src/`、`widget/`、
`pcre2/`、`jansson/` 和 `lua/` 的全部源码。

## 项目定位

CIMTools 是一个 Windows x64 桌面工具，使用仓库内裁剪的 CUI 1.5 作为即时模式 UI（IMGUI）
框架，目前包含六个主要页面：

- 日志查看器：多文件标签页、日志搜索、词法高亮、状态栏。
- 串口调试器：串口枚举、连接、实时参数、后台接收、日志显示和发送。
- Lua 终端：多标签虚拟工作目录与脚本执行环境。
- HTTP 接口调试：API Explorer 收藏管理、请求构建（Params/Authorization/Headers/Body/Options/
  Content）与响应多格式查看（JSON/Markdown/代码/HEX/图片/文本）；方法下拉含 **WEBSOCKET**，
  Connect 握手后响应区页签为 `Frame / Body / Headers / Content`，Frame 页签以对话气泡展示收发帧
  （气泡预览超过 200 字节文本 / 32 字节 HEX 截断并标注大小），点击选中帧、双击气泡直接跳到 Body
  查看完整详情（超 256 KiB 的帧只保留前 256 KiB 并显示「已截断」）。
- MQTT 客户端调试：`mqtt://` / `mqtts://` / `ws://` / `wss://` 会话；可展开参数卡片（基础 / 高级 /
  用户属性 / 遗嘱消息四个页签，高度不超过窗口一半、内部滚动，连接成功自动收起）；订阅主题列表
  （悬停显示完整主题、右上角悬停红叉退订、平时显示消息计数）；`cui_chat_message` 收发消息气泡
  （主题 / QoS / 时间 / 内容）；订阅 / 发布 / 退订、QoS 0/1/2、retain、通配符、遗嘱、MQTT 3.1 /
  3.1.1 / 5.0、TLS（自签名 CA / 客户端证书 / ALPN）、MQTT 5 CONNECT 属性与用户属性；断线自动
  重连并重新订阅；收藏会话存 `%LOCALAPPDATA%\CIMTools\mqtt_sessions.json`。
- 开发小工具（导航短名「工具」）：从 `C:/Programs/tktools` 移植的 6 个小工具——ASCII表、
  标准电容表、CRC计算器、标准电阻表、时间戳转换、分压器计算器，以及仿
  `NoteSerial/frontend/Hex_Ascii/hex_ascii.html` 的 HEX/ASCII 互转工具；`cui_doc_tabs` 固定首页用
  `cui_image_card` 定宽卡片（折行、每行居中）展示（左 PNG 图标、右大字标题+小字说明），点击卡片打开对应工具页签。

工程使用 MSVC，C17，C++桥接 C++17，UTF-8 源码，Release x64 是主要构建目标。

## 目录职责

| 路径 | 职责 |
|---|---|
| `src/main.c` | 应用外壳、侧栏导航、页面路由、主题同步、页面生命周期；`--version` / `--selftest` 查询即退出（`has_flag`/`console_out`，GUI 子系统先 `AttachConsole` 到父控制台写 stdout，无父控制台退化 MessageBox）；`--apply-update <旧路径> <旧pid>` 更新器模式（`apply_update_mode`，早于配置加载：等旧进程退出≤30 s → 旧 exe 改名 `.bak` → 新 exe 移入（跨盘退化为复制）→ 重启旧路径，失败回滚）；设置菜单「关于…」对话框（`about_open`：版本号 + 仓库链接 + 自动检查更新开关 + 检查更新按钮）；「发现新版本」对话框（`update_open`：changelog + 立即更新/打开下载页/跳过此版本/稍后）；updater 状态翻转 toast（`up_toast`/`up_prev_state`，`UP_READY` 自动带出对话框）；下载中对话框体显示 `cui_progress`（`dl_now/dl_total`，无 Content-Length 走 indeterminate）；「后台更新」按钮（`update_background` 置真并关对话框，下载继续）；下载中点对话框右上角叉/Esc 关闭也自动置 `update_background`；`update_background` 且 `UP_DOWNLOADING` 时右下角 `cui_overlay_canvas`（id `up.ring`，56×56，`up_ring_paint` 画底圆+轨道+进度弧+百分比）浮动圆环，点击重开更新对话框；`UP_READY` 清后台标志；harness 测试钩子 `cim_test_open_update_dialog`/`cim_test_updater_state`/`cim_test_apply_update`/`cim_test_bg_download`（仅 CIM_HARNESS，供注入脚本 `updlg`/`upstate`/`upinst`/`upbg` 调用）；GitHub 加速器：`ghaccel_init(app_wake, s.app)`（updater_init 之后）、`ghaccel_tick()`（draw 每帧、`updater_tick()` 之前）、`ghaccel_shutdown()`（退出时）；`--selftest` 同时输出 `ghaccel selftest: N fails`（`ghaccel_selftest`） |
| `src/version.h` | **程序版本号唯一来源**：`CIM_VER_MAJOR/MINOR/PATCH` 三个数字 + 拼接宏 `CIM_VER_STR`（"1.0.0"）。消费方：`assets/app.rc` 的 `VS_VERSION_INFO`、`--version` 与「关于」页、`src/updater.c` 的版本比较、`tools/release.ps1` 的 tag/资产名。发版只改这一个文件 |
| `src/appconfig.c/.h` | **全部程序配置**的读写与多实例同步，分两份文件：`config.json`（共享设置：主题/强调色、渲染器 OpenGL/D3D12、Python DLL（`python.dll`）、词法规则、查找历史、自定义波特率、串口参数收藏、串口日志目录 `uart.log_dir`、更新检查 `update.auto_check`/`update.skip_version`）实时同步；`state.json`（本机状态：分栏比例、默认波特率、最近串口、单条发送、多条发送、Lua 上次脚本、正则绘图历史 `uart.regex_plot`、上次成功检查更新时间 `update.last_check`）只在启动读一次 |
| `src/updater.c/.h` | **GitHub Releases 检查更新 + 下载安装**：`updater_init/tick/shutdown/check/download/apply/snapshot`，自己的 `httpx_client`（wake 挂 `cui_app_wake`），GET `api.github.com/repos/Hupo510/CIMTools/releases/latest`（Accept + UA 头、15 s 超时）；jansson 解析 `tag_name`（只认 `v?数字.数字.数字`，`ver_parse`/`ver_cmp` 三段整数比较）、`body`（changelog）、`html_url`、名为 `CIMTools.exe` 的裸 exe 资产（`browser_download_url`/`size`/`digest` 的 `sha256:`），以及可选的 `CIMTools.exe.deflate`（raw DEFLATE 压缩的同一 exe，记录 `deflate_url`/`deflate_size`/`deflate_sha256`，无则走裸 exe）；状态机 `UP_IDLE/CHECKING/AVAILABLE/UPTODATE/ERROR/DOWNLOADING/READY`，`updater_info` 快照供 UI 逐帧读；自动检查在 `updater_tick` 里调度（启动 5 s 后一次、`update.auto_check` 开关、`update.last_check` 24 h 节流），手动不受节流；跳过 `update.skip_version` 只对自动检查生效；成功检查才记 `last_check`。`updater_download`（步骤 15/16）：优先下 `.deflate`（用 `cui_inflate_raw` 解压，解压后长度必须等于 `exe_size`）否则下裸 exe；用 `httpx_opts.sink` 流式写 `<配置目录>\update\CIMTools-<版本>.exe.part`（压缩资产 `.deflate.part`），`.meta` 记录载荷身份（`<sha> <size> deflate|bare\n`）；重启/重试时 `.part` 长度 < 总长且 meta 匹配 → `Range: bytes=<len>-` 续传，206 需校验 `Content-Range` 起点与总长，服务器忽略 Range 回 200 或范围不符则清空重下；完成核对长度后校验 SHA256（mbedtls，`up_sha256_hex`）才落最终 `CIMTools-<版本>.exe`（压缩资产校验失败回退裸 exe 一次）；网络失败保留 `.part` 自动重试（`UP_DL_RETRIES=3`、间隔 2 s），用尽转 `UP_ERROR`（界面「重试」可再调 `updater_download`）；`.part` 以 `FILE_SHARE_READ` 独占写充当跨进程锁。`updater_apply`：探测本 exe 目录可写（临时文件试写）→ `CreateProcessW` 新 exe 的 `--apply-update` 模式 → 返回 true 由调用方 `cui_app_quit`；不可写回退手动下载。`updater_init` 顺带清理：删 exe 旁 `.bak`；`update\*.part`/`*.meta` 是续传数据必须保留，只清 7 天没动过的陈旧文件（`UP_PART_MAX_AGE_SEC`）。下载进度：`dl_total`/`dl_now` 由 uv 线程的 `up_progress` 经 `InterlockedExchange64` 写入、UI 逐帧读（`httpx_opts.progress`）；`updater_check` 在 `UP_DOWNLOADING`/`UP_READY` 期间直接返回（避免 memset 快照与进度写/安装路径冲突）。`updater_selftest()` 版本解析/比较 + SHA256 已知答案 + raw DEFLATE 解压已知答案（含容量不足必须失败；`--selftest` 跑，16 项）。**不画 UI**：toast/对话框在 `main.c` 按状态翻转画。**加速（步骤 17）**：`updater_check` 先 `ghaccel_probe` 四个常用主机，等 api 路由最多 6 s（`check_waiting`/`check_wait_tick`，超时或 `ghaccel_enabled()` 为假回退直连）；`up_check_request(bool accel)` 在 accel 时把 URL 改成 `https://<sni>/repos/...`、加 `Host: api.github.com`、`CURLOPT_RESOLVE=<sni>:443:<ip>`、`follow=0`；`up_done` 在加速请求失败/3xx/5xx 时回退直连一次（`check_tried_direct`）。`updater_download` 在 api 有路由时优先用 API 资产地址（`exe_api_url`/`deflate_api_url`，`Accept: application/octet-stream` 触发 302），`up_dl_start` 按当前 `dl_url` 的主机取路由（`dl_accel`），`up_dl_done` 手动跟随 Location（`up_location`，`dl_redirects<5`，`up_dl_truncate_to(dl_base)` 清掉跳转响应体）并在加速失败时置 `dl_force_direct` 直连当前 URL；下一跳（存储域名）重新取路由 |
| `src/ghaccel.c/.h` | **GitHub 访问加速**（步骤 17）：`ghaccel_init/tick/shutdown/probe/route/snapshot/selftest`，自己的 `httpx_client`（wake 挂 `cui_app_wake`）；DoH 并发查阿里 `dns.alidns.com` 与腾讯 `doh.pub`（每域名 3 个 ECS 子网取 A 记录，jansson 解析 `Answer` 中 `type==1`）；对每个 IP 用 `httpx_opts.connect_only` 做 TCP 443 测速（`httpx_result.connect_ms`，libcurl multi on libuv），按延迟选最优，缓存 30 分钟（`GH_TTL_MS`）；`ghaccel_route(host,ip,sni)` 返回路由，SNI 规则 `gh_sni_for`：api.github.com→`github.com`，其余→`www.github.com`；`ghaccel_probe` 正在解析/测速时忽略重复调用，最多 8 主机×12 IP。**不画 UI**：工具页 `tv_ghaccel.c` 与 updater 只读快照/路由 |
| `src/logview.c/.h` | 日志查看器页面、多标签、文件操作、共享规则入口 |
| `src/annotate.c/.h` | **标注菜单与标注会话**（串口页 / 日志页共用）：每页内嵌一份 `annot_session`；按 `lua_plugin` 注册表里 `type=annotate` 的菜单建多级菜单树（`cui_context_menu` + `cui_menu_submenu`，内置「手写标注」永远排在第一项，其余菜单全部来自插件；插件菜单项图标用 `CUI_ICON_PACKAGE`，只能展开子项的父菜单用 `CUI_ICON_FOLDER`，内置「手写标注」用 `CUI_ICON_PENCIL`），点击后按插件 `@param` 弹参数对话框（str/int/float/bool/enum + 范围校验）或内置多行输入对话框（`cui_dialog` + `cui_textarea_ex`），再经 `cui_logview_view_read_range` 异步读取选中原文 → `lua_plugin_call_async` 调用插件函数 → 按三种返回（nil 失败 / 字符串整段 / 字符串+区间数组）建卡片并归还请求槽位；等待期间显示取消对话框，失败弹「标注失败」 |
| `src/lua_plugin.c/.h` | **Lua 插件注册表与异步运行宿主**（独立于串口脚本 VM）：启动时后台线程递归扫描 `%LOCALAPPDATA%\CIMTools\script\plugins\` 下所有 `.lua`（≤8 层、≤128 个、只读文件前 32 KiB），解析首行 `-- ==LuaPlugin==` 头部（`@name/@version/@author/@description/@namespace/@type`、`@menu[:类型] "菜单/路径":"函数名"`、`@param[:名] 类型[:约束] [default=值] 说明`），扫描完成经 waker 唤醒界面；调用时懒加载插件脚本（模块返回表或全局函数，按 `.` 查表，≤32 个模块缓存），在 `sys.task` 协程里 `pcall` 执行并推进 `lua_ext_pump`，宿主屏蔽插件输出、指令守卫 2000 条/次、`host.wake` 唤醒帧循环；`lua_plugin_tick` 每帧推进，结果经 `lua_plugin_call_poll` 交回（nil / 字符串 / 字符串+最多 256 个 `[offset,len]` 区间）。格式说明见 `lua/Plugin.md` |
| `src/uartview/` | 串口调试器页面。**一个导航模块一个目录**：`uartview.c`（页面骨架与生命周期 + 对外 API）、`uartview.h`（对外头，外部只 include 它）、`uartview_internal.h`（内部头：常量、`uv_port`/`uv_page`、跨文件静态表与函数原型）。功能按页面分区拆成 `uv_setup.c`（主页与收藏）、`uv_logview.c`（接收日志页与右键菜单）、`uv_send.c` / `uv_send_multi.c`（两个发送页签）、`uv_event.c`（输出日志页签）、`uv_lua.c`（Lua 页签 + 脚本宿主）、`uv_status.c`（底部状态栏）、`uv_layout.c`（分栏与中段骨架）、`uv_tabs.c`（标签条）、`uv_port.c`（串口生命周期与收包）、`uv_device.c`（枚举与插拔）、`uv_params.c`（参数取值）、`uv_common.c`（消息/格式化等小工具）、`uv_regexplot.c/.h`（「正则绘图」页签：PCRE2 逐行匹配串口**原始**字节流 → 捕获组取值 → `cui_line_plot` 画折线；状态在 `uv_port::rp`，编译/测试在 tick、匹配在 `uv_rp_feed`） |
| `src/lexer_settings.c/.h` | 设置菜单里的「词法渲染规则」抽屉：草稿列表、拖动排序、试编译后才落盘 |
| `src/char_encoding.c/.h` | **共享字符编码模块**（HEX/ASCII 与 Base64 工具共用）：48 项 VSCode 编码列表（`ce_encodings`，编码名 + libiconv 规范名）、`ce_encoding_select` 下拉封装（默认 UTF-8）、`ce_decode_bytes` / `ce_encode_text`（libiconv 1.19 流式编解码，返回 `CE_ERR_ENCODING/INVALID/OVERFLOW/OTHER`）、`ce_hex_parse` / `ce_hex_format` / `ce_looks_like_hex` / `ce_is_blank` / `ce_is_space`、`ce_base64_encode` / `ce_base64_decode` / `ce_looks_like_base64`（去空白、可省填充；自动识别时无显式 `=` 要求含数字或 `+ /` 以免把 `Hello AES` 这类英文误判为 Base64）、`ce_render_ascii`（转义控制字符、保留 tab/LF/CR、其余「·」并统计可打印数）。HEX/ASCII、Base64、AES 三个 UI 页面通过 `#include "char_encoding.h"` 复用，不再各自维护编码表与编解码逻辑 |
| `src/plugin_settings.c/.h` | 设置菜单里的「插件参数…」抽屉（720 宽）+ 持久参数存储：抽屉内左右分栏——左侧 `cui_nav_item`（`cui_scroll` id `ps.nav`，宽 190，同组 `ps.nav` 共享滑动高亮）列出"声明过 `@param` 的插件"，点击切换 `sel_plugin` 并把右侧 `cui_scroll`（id `ps.detail`）滚回顶部；右侧显示选中插件的名称/相对路径·版本/描述与普通参数控件（输入框/数字/开关/下拉，id `ps.<插件下标>.<参数下标>`），临时参数（`@param` 带 `temp`）只列灰字"（临时参数，首次调用时询问）"。修改只写草稿并去抖 250 ms 落盘，关闭抽屉立即补写，写到 `%LOCALAPPDATA%\CIMTools\plugins.json`（`{"version":1,"plugins":{"<@namespace|相对路径>":{"<参数>":<按类型存的值>}}}`，写临时文件再原子替换）；插件目录后台扫描完成后自动同步（扫描中显示 spinner 占位），无任何参数插件时显示空提示 |
| `src/python_env.c/.h` | **Python 运行环境管理**：扫描本机 Python DLL 候选（PEP 514 注册表 32/64 位、App Paths、`py.exe -0p`、常见安装目录、PATH）；按所选 DLL 文件名解析版本（`python314.dll` → 3.14），在 `%LOCALAPPDATA%\CIMTools\script\.venv\<版本>\` 下用对应 `python.exe -m venv` 创建虚拟环境（目录无效时 `--clear` 重建）；后台线程通过子进程检查/安装 pip（`ensurepip --upgrade`，离线）并执行 `python -X utf8 -m pip list --format=json` 解析已安装库及版本（jansson）；输出上限/轮询读取/关闭时终止子进程避免退出卡死；对外提供锁保护的快照、库列表拷贝、候选列表与同步路径推导（`venv_dir`/`venv_python`/`venv_usable`）。目录布局与 `%LOCALAPPDATA%` 见本文件「Python 运行环境与 Lua↔Python 桥」 |
| `src/python_settings.c/.h` | 设置菜单里的「Python 运行环境…」抽屉（`cui_sheet`，宽 700）：Python DLL 候选 `cui_select`（可搜索）+「浏览 DLL…」（`cui_app_file_dialog` 过滤 `.dll`）+「重新扫描」；虚拟环境状态（未配置/准备中/就绪/失败、消息、venv 目录与版本、已加载运行时与所选 DLL 不一致时的重启提示）；已安装第三方库表格（库/版本，`cui_table` 独立滚动，带数量徽章、刷新按钮、准备中 spinner）。选中 DLL 即写 `config.json` 的 `python.dll` 并调用 `python_env_set_dll` 触发后台准备；抽屉只读 `python_env_snapshot` / `python_env_copy_packages` 按 `revision` 刷新，后台完成时经 `python_env_set_waker` 叫醒界面 |
| `src/serial_log.c/.h` | **串口原始日志目录/统计/清理**（不依赖界面）：`serial_log_dir_default` / `resolve`（配置 `uart.log_dir` 为空时用默认 `<配置目录>\logs`，统一 `GetFullPathNameW` 规范化、去末尾反斜杠）、`serial_log_dir_ensure_w`（递归建目录，支持 UNC 前缀跳过 `\\server\share`）、`serial_log_dir_prepare`（要求盘符或 UNC 绝对路径、校验目标不是文件、建目录 + `FILE_FLAG_DELETE_ON_CLOSE` 临时文件写入测试，返回规范化 UTF-8 路径与错误说明）；`serial_log_stats_scan`（只统计目录直属 `*.log` 普通文件的数量/字节/最旧最新修改时间、用 `GENERIC_WRITE`+`FILE_SHARE_READ` 试开探测写占用并统计 7/30 天前未占用文件的体积）；`serial_log_clean(days)`（`days>0` 按最后修改时间早于 cutoff 删，`days<=0` 删全部未在写入的日志，失败计入 skipped；不递归子目录、跳过 reparse point、不动非 `.log` 文件） |
| `src/serial_settings.c/.h` | 设置菜单里的「串口参数…」抽屉（`cui_sheet` 宽 700，内部 `cui_scroll`）：①自定义波特率卡片（计数徽章 `N / 24`、输入添加/回车、内置 11 档提示与去重、超 24 档提示、行内「设为默认」与垃圾桶删除、「清空自定义」用 `cui_confirm_button` 两步确认 + `cui_disabled_scope` 禁用）；②串口日志写入目录卡片（默认/自定义徽章、当前生效路径展示、输入框 +「保存路径」/Enter 提交、「浏览目录…」用 `cui_app_file_dialog` 的 `CUI_FILE_FOLDER`（CUI Win32 后端 `cui_dialogs.c` 用 `IFileOpenDialog` + `FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR` 资源管理器目录选择器，带地址栏/文件名输入框，支持直接粘贴完整路径与新建文件夹；`serial_settings.c` 示例文件名已同步为不带 `_p` 的新格式）、「恢复默认」、「打开目录」用 `ShellExecuteW`，保存后对新打开的串口与「清理」新建文件生效）；③日志统计与清理卡片（累计大小/正在写入/7 天前可清/30 天前可清/修改时间范围、分段选 7 天/30 天/全部 + `cui_confirm_button` 确认清理，完成后立即重扫并显示结果 `cui_alert` 与 toast）。抽屉打开、应用路径、清理后都重扫统计；`uart.log_dir` 被其它实例改动时若输入框未聚焦自动刷新草稿与统计 |
| `src/httpview/` | **HTTP 接口调试工作台**（导航第四项，短名「HTTP」）。`hv_page.c`（doc_tabs 骨架：固定首页 + 最多 12 个请求槽位、httpx 回调与槽位生命周期）、`hv_home.c`（首页 API Explorer：收藏列表、Try it 克隆请求、删除选中、新建请求）、`hv_request.c`（请求页上段 request_bar + 收藏星标、中段 Params/Authorization/Headers/Body/Options 页签、发送与取消）、`hv_response.c`（下段 Body/Headers/Content 页签 + WebSocket 成功后的 Frame 页签、状态/耗时/大小、自动响应格式检测与 JSON/Markdown/代码/HEX/图片/文本查看器）、`hv_ws.c`（WebSocket 前端：`hv_ws_prepare` 握手参数/认证、`hv_ws_connect/disconnect`、`hv_ws_on_event` 维护会话与消息聚合、Frame 对话气泡列表/发送条、Body 单帧详情文本/HEX）、`hv_store.c`（`hv_spec` 与 `%LOCALAPPDATA%\CIMTools\request.json` 收藏持久化）、`hv_common.c`（Base64/URL 编码/字节格式化/标签名推导）；底层请求用 `curl/ext/httpx.h`（libuv + libcurl multi 异步；`httpx_ws.c` 提供持久 WebSocket 会话） |
| `src/mqttview/` | **MQTT 客户端调试工作台**（导航第五项，短名「MQTT」）。`mqttview.h` / `mqttview_internal.h`（对外头与内部共享：`mv_cfg` / `mv_session` / `mqtt_page` 结构、枚举与上限）、`mv_page.c`（doc_tabs 外壳：固定首页 + 最多 12 个会话页、事件泵、自动重连调度）、`mv_home.c`（首页收藏列表：单击选中、双击打开、删除、新建）、`mv_session.c`（会话页连接行、订阅面板自绘标签与悬停卡片/红叉退订/计数、`cui_chat_message` 消息列表、发送窗口、mqttx 事件处理与重连状态机）、`mv_params.c`（`cui_expandable_card` 四页签参数卡片：基础/高级/用户属性/遗嘱消息；左标题（按文案实测最小宽）+ 右控件的紧凑行、按内容自适应高度（上限半窗、超出滚动）；卡片标题栏用 `.header` 回调内嵌连接行，与齿轮/箭头同一行）、`mv_store.c`（`%LOCALAPPDATA%\CIMTools\mqtt_sessions.json` 读写与按协议+地址+Client ID 去重）、`mv_common.c`（地址解析/主题通配符/预览/状态文案）、`mv_codec.c`（发布负载 6 种格式编解码：Plaintext/JSON/Base64/Hex/CBOR/MsgPack，含接收多格式解码与格式切换转换）；底层用 `mosquitto/ext/mqttx.h`（MQTT 3.1/3.1.1/5.0、TLS/ALPN/客户端证书、内置 WebSocket ws/wss、CONNECT 属性与用户属性、PUBLISH 属性 `mqttx_publish_v5`、遗嘱） |
| `src/toolview/` | **开发小工具页面**（导航第六项，短名「工具」）。`toolview.h` / `toolview_internal.h`（对外 API `toolview_page_*` 与内部状态）、`tv_page.c`（doc_tabs 外壳：固定首页 + 10 个工具页签（同一工具只开一个，可关闭/拖动排序）、Win32 RCDATA 读取 PNG 资源（10 个工具图标 101..106/108..111 + 分压器电路图背景 107）并解码为 CUI 纹理、公共工具标题行）、`tv_home.c`（首页：`cui_image_card` 定宽卡片 280×78、可折行行容器居中排列）、`tv_tables.c`（由 tktools 的 Python 数据生成的 ASCII 0..255 全表、标准电容/耐压表、E6/E12/E24/E48/E96/E192 系列、电阻表 378 个合并单元格、`tv_vol_serie` 分压器原脚本 ResSerie.SERIE）、`tv_ref.c`（ASCII表可筛选 + 标准电容表两个表 + 标准电阻表六列合并单元格对照表（canvas 自绘、192 行滚动、表头固定））、`tv_crc.c`（15 种预置 CRC（下拉标签保留多项式公式）+ 自定义模型、ASCII/HEX/原生文件导入、HEX/BIN 结果与复制）、`tv_time.c`（Unix 秒/毫秒时间戳 ⇄ 日期时间、16 个固定偏移时区、当前秒/毫秒/所选时区时间每秒刷新、结果复制）、`tv_voltage.c`（按 tktools 画布坐标叠加在电路图 PNG 上的 Vin/R1/R2/Vout/RL 输入框与复选框、R1/R2、Vout/Vin、功率；Enter/离开输入框触发计算；右侧与画布等高结果面板列出全部标准电阻匹配结果与误差（序号/R1/R2/实际比例/相对误差，表内滚动，点击行应用或「下一组」））、`tv_hex.c`（HEX/ASCII 互转，仿 `hex_ascii.html`：智能识别/HEX→ASCII/ASCII→HEX 三模式、输入即转换、大小写/空格/转义选项、清空/粘贴/复制与状态行）、`tv_base64.c`（Base64 编解码：输入自动/ASCII/Hex/Base64（Base64 自动忽略空白），输出自动/ASCII/Hex/Base64（Hex 直接用 `cui_hex_view` 显示），共享字符编码；自动输出：输入 Base64 时解码显示 ASCII（不可打印回退 Hex），输入 ASCII/Hex 时编码为 Base64）、`tv_aes.c`（AES 加解密，Mbed TLS 4.3.0 Aes：AES-128/192/256 × CBC/ECB/CTR/CFB/OFB，CBC/ECB 可选 PKCS7、流模式不填充；密钥/IV 为 HEX；输入自动/ASCII/Hex/Base64、输出自动/ASCII/Hex/Base64，Hex 用 `cui_hex_view`；自动输出加密优先 Hex 视图、解密 ASCII/回退 Hex）、`tv_ghaccel.c`（github加速器：读 `ghaccel_snapshot()` 显示 api.github.com / github.com / release-assets.githubusercontent.com / objects.githubusercontent.com 的解析 IP、TCP 延迟、最优 IP 与伪造 SNI；「开始测速/重新测速」按钮只调 `ghaccel_probe`，非阻塞；`TV_RES_GHACCEL=111` 图标取自 `D:/Hupo/GithubProxy/assets/icon.png`） |
| `src/term/` | **lua 终端页**（导航第三项，短名「终端」）。`term_page.c`（页面：doc_tabs 多标签 + `cui_terminal` 输出区 + 命令分派 + Tab 补全 + 状态栏）、`term_fs.c`（**虚拟工作目录**：`cd` 只改自己那份字符串，绝不调 `_chdir`/`SetCurrentDirectory`；路径归一化、列目录、读写、建/删/改/复制、补全、`rm` 护栏）、`term_vm.c`（一条标签一个执行线程：Lua 作业队列 + Python 子进程作业队列 + 输出环形缓冲 + 中断；Python 作业自动加 `-X utf8 -u`，并在子进程环境块里设 `VIRTUAL_ENV`、前置 `venv\Scripts` 到 `PATH`、前置脚本根目录到 `PYTHONPATH`、设 `PYTHONUTF8=1`（不改本进程环境；不设人为 32K 上限），stdout/stderr 经管道实时流回终端，Ctrl+C 用 `TerminateProcess` 中断子进程）。三条约束写在各自文件头：① 命令只改虚拟机的执行环境，不改进程环境；② 虚拟机"谁建谁用"，界面线程只做 submit/interrupt/drain；③ Ctrl+C 有选区=复制、无选区=中断。**命令串行**：脚本没结束（`term_vm_alive`：正在跑、排队、还有没跑完的 `sys.task`）时输入行用 `cui_terminal` 的 `input_locked` 锁住，并以灰字显示正在跑的那条命令（`locked_text`）——不接受键入/Enter/Tab、不闪插入符，但仍可聚焦，Ctrl+C 照样能中断。**只挂 `sys.subscribe` 不锁输入**（脚本已结束，`term_vm_watching` 单独给状态栏显示"监听中"）。**输出实时刷新靠唤醒**：`term_page_set_waker` 把 `cui_app_wake` 挂到每条标签的 `term_vm` 上，终端线程每次写输出/推进协程/作业结束都投一条空消息叫醒帧循环——不挂的话界面静止时不出帧，`progress.lua` 这种 `sys.write` + `'\r'` 原地重画就只在光标闪烁（0.53 s）时跳一下，看着像"一秒才刷新一次"。投递是**合并**的（缓冲没被取空之前不重投），狂打印也灌不满消息队列。**每条命令结束补一个空行**：`term_exec` 返回"要不要补"，`term_page_tick` 在下一帧（脚本还要等 `term_vm_alive` 变假 + 输出搬干净）调 `term_gap`，让下一条命令的回显不会贴着上一条的输出 |
| `widget/` | 可复用 CUI 组件；`cui_image_card.c/.h`（左侧 PNG 图标 `cui_texture` + 右侧大字标题/小字说明的圆角卡片，基于 `cui_card` 悬停/点击/焦点，返回点击；工具首页用），`cui_select_input.c/.h`（可输入 + 选项下拉选择的单行输入框：输入框内嵌箭头、选项弹层、聚焦边框高亮与四角完整、四周统一 `pad` 内边距默认 4、支持多实例 ID 隔离；MQTT 发布主题复用；**`cui_select_input_insert()` 在光标处插入文本、有选区则替换选区**（取 `<id>.in` 的 `cui_edit_state`，改完光标落到插入内容末尾、聚焦输入框并请求重绘，带撤销点；必须与绘制同 id 同 id 作用域调用）），`cui_logview*` 是日志引擎，`cui_status_ext` 是状态栏紧凑控件，`cui_path_select` 是路径栏式的文件选择器（`cui_path_bar` 的皮 + `cui_tree_table` 的列表，支持多级目录与「大小/修改时间/类型」详情列），`cui_line_plot.c/.h` 是可追加的多系列折线图（**完整说明见「折线图组件（widget/cui_line_plot）」一节**：视图/交互沿用 `cui_candlestick`；默认不丢历史、`set_limit` 可选封顶；`X_INDEX` / `X_TIME`（`append_ts` 允许不等间隔）；绝对 X 坐标视图；**折线走自绘胶囊光栅器 `lp_rast_polyline`（不用 `cui_draw_polyline`）**；点间距≥8px 画空心样本圆圈、十字线二维吸附并把该点画成实心；头部顺序固定为「锁定Y轴 → ΔX/ΔY 区间读数 → 图例 → 导出CSV → 自定义 actions → 自动滚动」；X 自动缩放 `auto_fit`（上限 `CUI_LINE_PLOT_AUTO_FIT_MAX`）；`cui_line_plot_export_csv()` 全量导出 UTF-8 带 BOM；测试 `widget/tests/test_line_plot.c`，`--selftest` 现 **134 项**断言） |
| `serial/` | Windows SetupAPI 串口枚举、重叠 I/O 读写、设备通知 |
| `cui/` | CUI 框架、Win32 平台、DirectWrite、示例和组件参考。**`cui/src` 是按需裁剪的**：`vcxproj` 只列用到的组件，用到新产品（例如 `cui_code_editor` 要 `cui_editor.c`、它依赖的语法表在 `cui_code.c`；`cui_tree_table` 要 `cui_treetable.c`，它建在数据网格上，所以还要 `cui_grid.c`）时，两处都得手动加进 `ClCompile`，否则 `--check` 单个文件能过、链接时才报 `LNK2019`。Win32 后端的自绘标题栏窗口缩放边与光标见「自绘标题栏与窗口缩放边（Win32 后端）」（`cui_app_win32.c` 的 `cui__win32_top_resize_band` / `cui__win32_set_cursor` / `cui__win32_frame_message`） |
| `pcre2/` | 静态 PCRE2 源码 |
| `libiconv/` | **GNU libiconv 1.19 静态源码**（LGPL-2.1，`Licenses.txt` 已登记）。仅移植库本体：`lib/iconv.c`（编码表/别名/转换循环）、`lib/compat.c`、`libcharset/lib/localcharset.c`（Windows 走 `GetACP`/`GetOEMCP`）及 `lib/*.h|*.def` 表（281 个）。`include/iconv.h` 由 `iconv.h.build.in` 填值生成（`HAVE_VISIBILITY=0`、`DLL_VARIABLE` 空、`ICONV_CONST` 空、`USE_MBSTATE_T=1`、`BROKEN_WCHAR_H=0`、`EILSEQ=42`）；`lib/config.h` 为手工 MSVC 配置（`WORDS_LITTLEENDIAN=1`、`ENABLE_EXTRA=0`、`ICONV_CONST` 空、`HAVE_MBRTOWC/WCRTOMB/MBSINIT=1`、`USE_DOS` 由 `_MSC_VER` 自动开）。唯一上游源改动：`localcharset.c` 的 `<config.h>` → `"config.h"` + `libcharset/lib/config.h` 转发头，避免与 `mosquitto/config.h` 争抢 include 路径。构建：`vcxproj`/`build_app.sh` 追加 include 目录（`libiconv/include`、`libiconv/lib`、`libiconv/libcharset/include`），3 个 `.c` 显式列在工程，脚本归 `1i/4 C(iconv)` `/W0`、obj 子目录 `_iconv`；详见 `libiconv/README.md` |
| `jansson/` | 静态 Jansson 2.15.1 源码；`include/` 放公开头与 MSVC 配置头，`src/` 放内部实现 |
| `mbedtls/` | **Mbed TLS 4.3.0 源码**（算法来自其 TF-PSA-Crypto 1.3.0 子模块）。最初只给 `crypto` 扩展拷了 8 个算法文件；加入 MQTT over TLS 后从 `D:/Hupo/CUI-Serial/mbedtls-4.3.0` 补齐了 TLS / X.509 / RSA / ECC / PSA 全套（`src/` 共 109 个 `.c` + 完整公开/私有头），`include/psa/crypto_config.h` 已恢复上游完整默认配置（116 项全开）。`lua_crypto.c` 仍用 `mbedtls/private/` 头；`mosquitto/lib/net_mosq.c` 用 mbedTLS 实现 TLS 1.2/1.3 客户端（`psa_crypto_init`、证书链 + 主机名校验、系统证书库 / `ca_file` / `ca_path`、客户端证书、`insecure`/`verify` 开关）。编译：`..\mbedtls\src\*.c` 通配 `/W0`、obj 子目录 `$(IntDir)mbedtls\`（`build_app.sh` 为 `1f/4 C(mbedtls)`）。详见 `mbedtls/README.md` |
| `mosquitto/` | **从 Mosquitto 2.1.4 移植的 MQTT 客户端库**（只客户端+`libcommon`，去掉 broker/WebSocket/SOCKS/SRV/OpenSSL；TLS 改接 `mbedtls/`，`random_common` 改 `BCryptGenRandom`）。`include/` 是对外头、`lib/` 客户端核心、`config.h` 本工程配置、`ext/mqttx.c/.h` 是 **libuv 后台线程封装**（一个 client 一个线程 + uv_async 作业队列 + 每会话 uv_poll/uv_timer 200 ms 驱动 mosquitto 非阻塞 socket 与 mbedTLS 握手，事件经线程安全队列回前台 `mqttx_client_pump`；回调只在后台线程调 mosquitto，Lua/UI 只在前台线程）。`net__try_connect_tcp` 非阻塞连接改为多地址并发探测（解决 `localhost` 先解析出 `::1`、服务只监听 IPv4 时连不上的问题）。构建：`vcxproj` / `build_app.sh` include 路径放最前（优先于 `pcre2/src/config.h`）、`/DLIBMOSQUITTO_STATIC`、通配 `lib/*.c`、`libcommon/*.c`、`ext/*.c`（前两组 obj 分目录），链接用 `build/obj/app/link.rsp` 响应文件避开 32K 命令行上限。详见 `mosquitto/README.md` |
| `mosquitto/ext/` | `mqttx.h` / `mqttx.c`：MQTT 的 libuv 线程模型封装（`mqttx_client_new/pump/free`、`mqttx_connect/publish/subscribe/unsubscribe/disconnect/conn_destroy`，事件 `MQTX_EV_CONNECTED/DISCONNECTED/MESSAGE/PUBLISHED/SUBSCRIBED/UNSUBSCRIBED`）。**所有 mosquitto/mbedtls 调用只在后台线程，所有用户回调只在前台线程**（同 `curl/ext/httpx` 的铁律） |
| `lua/` | 静态 Lua 5.5.1 源码（`src/`）。**只编 32 个文件，`lua.c` / `luac.c` 必须排除**——那两个是解释器与编译器的 `main()`，链进 GUI 会撞 `mainCRTStartup`。运行时已链进 exe，调用点是串口页的「Lua脚本」页签（经 `lua/ext/`，见下） |
| `lua/ext/` | 脚本扩展：`lua_sys.c`（`sys` 模块 + MQTT 风格主题总线 + 协程调度，含 `LEX_TASK_WAIT_MQTT` 超时与 `lua_ext_alive` 的 `mq_busy`）、`lua_serial.c`（`serial` 模块：`serial/win_serial.h` 与 `win_listports.h` 的封装——线路参数、状态线、收发、端口枚举——外加 `serial/tx`、`serial/rx`、`serial/rts/*`、`serial/dtr/*` 主题通道）、`lua_bytes.c`（`bytes` 模块：可写字节缓冲 + 二进制 pack/unpack + hex/base64）、`lua_json.c`（`json` 模块：jansson 包装的编码/解码/校验）、`lua_regex.c`（`regex` 模块：pcre2 包装，编译一次反复匹配）、`lua_http.c`（`http` 模块：`curl/ext/httpx` 包装，协程里同步写、后台异步跑，等网络时 `yield` 出让；含 `http.websocket(url, opts)` 持久 WebSocket 会话与 `ws:send/send_binary/recv/ping/close/state/headers`，复用 `httpx_ws`，`LEX_TASK_WAIT_WS` 等待握手/帧，`stop_all` 关闭所有连接）、`lua_mqtt.c`（`mqtt` 模块：`mosquitto/ext/mqttx` 包装，`mqtt.connect` 返回 `conn`，支持 `publish/subscribe/unsubscribe/recv/disconnect/state`、QoS 0/1/2、retain、通配符、will、TLS（`ca_file/ca_path/cert_file/key_file/verify/insecure/tls_version`）、MQTT 3.1/3.1.1/5.0；`LEX_TASK_WAIT_MQTT` 挂起协程，事件由 `lex_mqtt_pump` 派发，`stop_all`/`shutdown` 收尾）、`lua_crypto.c`（`crypto` 模块：mbedtls 的 md5 / sha1 / sha256 / sha512 / base64 / AES-ECB·CBC·CTR·CFB·OFB + PKCS7）、`lua_python.c/.h`（`python` 模块：内嵌 CPython 稳定 ABI 桥，动态加载所选 Python DLL；多 Lua 虚拟机/多线程 GIL、venv 自动进入、Python stdout/stderr 路由到 Lua 宿主 print，以及属性名驻留/模块导入缓存/operator 缓存/64 位整数/递归 GIL 等优化；详见「Python 运行环境与 Lua↔Python 桥」）、`lua_ext.h`（宿主接口）、`README.md`（接口与主题的完整说明）。**一个串口一个虚拟机**；lua 终端页每条标签也各有一个（跑在标签自己的线程里，见 `src/term/`） |
| `lua/api/` | **C 侧 Lua 接口的声明存根**（LuaLS `---@meta` 格式：`---@class` + `---@param` + `---@return` + 结尾 `return`）。一个 C 模块一个文件（`sys.lua` / `serial.lua` / `bytes.lua` / `json.lua` / `regex.lua` / `http.lua` / `mqtt.lua` / `crypto.lua` / `python.lua` / `globals.lua`）。**每新增一个 C 实现的 Lua 接口，必须在对应文件里补声明**，否则外部编辑器里全是红线。标注插件不走 `annot.register` 注入（`lua/api/annot.lua` 已删），改由脚本头部 `-- ==LuaPlugin==` 声明，见 `lua/Plugin.md` |
| `lua/examples/` | **接口说明对应的示例脚本**，一个主题一个文件（回显、总线、request 超时、RTS/DTR、发字节帧、JSON 报文、正则解析日志、HTTP 拉取与 POST、WebSocket 双向通信、MQTT 明文收发与 MQTT over TLS、进度条 + 命令行参数、Python 模块接口 `python-call.lua` 与 Python 日志统计 `python-log-stats.lua`）。要求能独立跑、头注释写清用途与接口，新手直接打开就能学着用。写作约定见 `lua/api/README.md` |
| `lua/plugins/` | **现成插件**（不是接口存根，也不是最小示例）：拿去就能解决一个具体问题的脚本，带命令行参数、能被别的脚本 `dofile` 当模块用。现有：`gagent/datapoint.lua`（按 pk 从云端拉数据点定义，把一帧数据点 Hex 解析成 `{name = 值}`，从 Gagent_Debugger 的 `datapointproess.cpp` 移植；同时是 `annotate` 插件「GAgent解析/解析数据点」入口 `annotate_datapoint`，经 plugins 根目录 `hexbase.lua` 从带日志前缀的选中文本提取 Hex 与合法区间再解析、返回 `JSON, 区间数组`，`api`（enum）/`pk` 声明为 `temp` 临时参数，首次调用弹框询问）、`gagent/`（GAgent 协议解析系列，从 NoteSerial `script/gagent/` 的 Python 实现翻译：`gagent/gatbase.lua` 公共模块 `GType`/`GDir`/`GData`/`GCmd` 字段与命令解析、`from_hex`/`to_hex`/`utf8_clean`；`gagent/gatp0.lua` P0 协议命令表 45 条 + `GatP0.parse`/`parse_p0`，同时是 `annotate` 插件「GAgent解析/P0协议解析」入口 `annotate_p0`（`@namespace gagent.p0.plugin`）；`gagent/gatmcu.lua` MCU 协议命令表 104 条 + `GatMCU.parse`/`parse_mcu`（FF FF 帧头、FF55 去转义、校验和），同时是 `annotate` 插件「GAgent解析/MCU协议解析」入口 `annotate_mcu`（`@namespace gagent.mcu.plugin`）；两者经 `hexbase.decode` 从带前缀选中文本提取 Hex 并返回 `解析文本, 区间数组`）、`translate.lua`（5 家在线翻译——alibaba / bing / caiyun / iciba / iflyrec，从 NoteSerial 的 `lite_translators.py` 移植；爱词霸要 MD5 + AES-128-ECB，走 C 侧的 `crypto` 模块（原先自带纯 Lua 实现，已删）；同时是标准 `annotate` 插件，头部 `-- ==LuaPlugin==` 声明「翻译/翻译选中文本」菜单与 `translator/from/to` 参数，默认必应英译中）。`lua/plugins/` 下的 `*.lua` 只要带 `-- ==LuaPlugin==` 头部就会随资源包部署到 `script\plugins\` 并被登记（普通 `@param` 在设置抽屉里配置并存进 `plugins.json`，带 `temp` 的临时参数按 Lua 虚拟机首次调用时弹框询问）；`hexbase.lua` 既是普通模块也是 `annotate` 插件（`@namespace hexbase.plugin`，菜单「字符串格式转换/HEX转ASCII」→ `annotate_ascii`；模块接口 `decode(text)` → 字节串, `[[offset,len],...]` 区间, 错误；空白/逗号/分号切字段，跳过任意每行前缀/时间戳/非 Hex 文本，只收整段合法 Hex：两位、偶数位连续、可带 `0x`，同行相邻字段合并区间、换行/非 Hex 断开、超 256 段自动合并，供 `datapoint.annotate_datapoint` 等标注插件解带前缀的 Hex 流并让波浪线只画 Hex 部分；`format_ascii(raw)` / 标注入口 `annotate_ascii(input, params)` 把 Hex 字节格式化为 ASCII：`0x20~0x7E` 原样、其余含 NUL `0x00` 写成 `\xHH`（大写两位），遇 NUL 不中止继续转换，返回 `文本, 区间`；`gagent/datapoint.lua` 改用 `require("hexbase")` 加载，插件 VM 与终端 VM 的 `package.path` 已补上 `script\plugins\?.lua` 等路径）、`timestamp.lua`（Unix 时间戳转日期 `annotate` 插件，`@namespace timestamp.plugin`，菜单「字符串格式转换/时间戳转日期」→ `annotate_timestamp`；9~10 位按秒、11~13 位按毫秒自动判断，秒输出 `%Y-%m-%d %H:%M:%S`、毫秒追加 `.mmm`，保留其他文本并返回时间戳数字区间；普通参数 `timezone` 默认 `Asia/Shanghai`，另有 `Asia/Tokyo`、`Asia/Singapore`、`Europe/London`、`America/New_York`、`America/Los_Angeles`、`UTC`，欧美时区按 IANA 夏令时规则换算；模块接口 `format(value, timezone)`、`convert_text(text, timezone)`）、`modbus.lua`（Modbus RTU / TCP 协议解析 `annotate` 插件，`@namespace modbus.plugin`，菜单「通用协议解析/Modbus解析」→ `annotate_modbus`；RTU 按 CRC16 定位帧边界并校验、TCP 按 MBAP 长度切帧，均支持选中多帧连续解析；功能码 0x01~0x18 与 0x2B/MEI 0x0E 的请求/响应自动判断，异常响应 0x81~0xAB 显示异常码说明，输出操作命令、起始地址/数量、寄存器偏移或绝对地址与十六进制/十进制/有符号值、线圈位值与置位地址、文件记录、FIFO、读设备标识对象等；模块接口 `crc16`、`parse`、`format`、`parse_hex`）；`lua/plugins/annotate/` 已删除，内置「手写标注」由宿主提供，不再需要插件文件。插件格式规范与完整示例见 `lua/Plugin.md`，各脚本用法写在各自文件头 |
| `lua/tests/` | **脚本侧自测**，一个模块一个文件（`bytes_test.lua` / `json_test.lua` / `regex_test.lua` / `sys_test.lua` / `serial_test.lua` / `http_test.lua` / `ws_test.lua` / `mqtt_test.lua`），各自打 `ALL OK` 或 `FAILS n`。**不进资源包**（只留在仓库）：要跑就手动拷到 `script\tests\` 在串口页选中，或按 `lua/tests/README.md` 里那几十行 `main` 拼一个控制台宿主（`lua_ext_open` → `lua_ext_run` → 循环 `lua_ext_pump`；`--harness` 是 GUI 注入版，不是这个用途）。改完 `lua/ext/` 里的实现就跑一遍对应文件；约定与统计见 `lua/tests/README.md` |
| `lua/resource/` | **随 exe 打包的脚本文档资源**：`make_pack.py`（把 `lua/api` + `lua/examples` + `lua/plugins` 压成 raw DEFLATE，产出 **`assets/lua.pak`**；源文件摘要存 `lua/resource/.lua_pack.digest`，**没变就直接退出不重打**，该摘要文件不入库）、`lua_pack.c/.h`（用 **`FindResourceW(h, L"LUA_PACK", RT_RCDATA)`** 从 exe 资源段取包，**按文件增量**部署到 `%LOCALAPPDATA%\CIMTools\script\`，清单是 `script\.lua-pack.txt`；包里已移除的旧条目若盘上仍是上次部署版本且用户没改过，部署时自动删除旧副本并去掉记录，用户改过的保留，避免插件移动/改名后残留重名插件）。资源声明在 `assets/app.rc`。改了 `lua/api`、`lua/examples` 或 `lua/plugins` 不必手动做什么：`Makefile` 的 `pack` 目标与 `tools/build_app.sh` 都会跑 `make_pack.py`，没变就跳过 |
| `curl/` | **libcurl 8.24.0 源码 + 异步 HTTP 客户端**。`lib/` 是 libcurl 本体（含**手工维护的 `curl_config.h`**，由 curl 自己的 CMake 在 MSVC 下生成，**构建时不跑 CMake**）；`src/` 是 curl 命令行工具源码，**不参与编译**；`ext/` 是本工程封装的 `httpx`（libuv 事件循环 + curl multi）；`examples/` / `tests/` 是能独立编成控制台 exe 的例子与自测；`README.md` 是编译条件与线程模型的完整说明 |
| `curl/ext/` | **异步 HTTP 客户端**：`httpx.h`（公开 API）、`httpx_client.c`（线程 / 作业队列 / 完成队列 / 生命周期）、`httpx_multi.c`（socket / timer 回调、`uv_poll` 生命周期、完成收割）、`httpx_request.c`（一次性请求：setopt / 收数据 / 结果翻译）、`httpx_ws.c`（持久 WebSocket：`CURLOPT_CONNECT_ONLY=2` 握手、`uv_poll` 驱动 `curl_ws_recv/send`、事件队列；WS 握手 DONE 不摘 easy）。`httpx_opts.progress/progress_user` 可选下载进度回调（在 `httpx_request.c` 的 `on_xferinfo` 里调用，**uv 线程**，NULL 时零影响；调用方自己保证线程安全）；`httpx_opts.sink/sink_user`（`httpx_sink_fn`）可选流式接收回调，数据到达即在 uv 线程交付、不再进 `body_buf`，返回 0 中止传输（`HTTPX_ERR_WRITE`）；`httpx_opts.resolve/nresolve`（`host:port:ip` 条目 → `CURLOPT_RESOLVE`，拷贝进请求）；`httpx_opts.connect_only`（`CURLOPT_CONNECT_ONLY`，只建连不发 HTTP，测速用）；`httpx_result.connect_ms`（建连耗时毫秒，在 `httpx_multi.c` 的 `check_done` 里于 easy 释放前用 `CURLINFO_CONNECT_TIME_T` 读取并存进 `httpx_req.connect_ms`）。铁律：**所有 libcurl 调用只在 uv 线程**，**用户回调只在创建线程**（`httpx_client_pump` 的调用线程） |
| `libuv/` | **libuv 1.53.0 源码**（只编 `src/*.c` + `src/win/*.c`，`src/unix/` 不参与）。`curl/ext` 的事件循环就是它 |
| `tools/build_http.sh` | 把 `curl/tests`、`curl/examples` 下的单文件程序编成**控制台** exe（`build/http/*.exe`）。第三方库按目录分组缓存 `.obj`，改一行测试只重编那一个文件。`--run` 编完直接跑 |
| `assets/app.rc` | **资源脚本**：`1 ICON "icons\\icon.ico"`（ID 1 同时是 PE 程序图标与窗口图标，换图标只替换 `assets/icons/icon.ico`）、`LUA_PACK RCDATA "lua.pak"`（内嵌脚本包）、10 个工具 PNG 图标 `101..106` / `108` / `109` / `110` / `111 RCDATA "images\\tool_*.png"`，以及分压器电路图背景 `107 RCDATA "images\\tool_voltage_bg.png"`（均由 `src/toolview/tv_page.c` 用 `FindResourceW` + `LockResource` 取出、经 CUI `cui__png_decode` 解码为纹理）；`VS_VERSION_INFO` 版本信息（`#include "../src/version.h"`，简体中文 `080404b0`，文件/产品版本、描述、版权；**UTF-8 源必须配 rc `/c65001`**，`build_app.sh` 与 vcxproj `ResourceCompile` 都已加，`AdditionalInputs` 含 `version.h`） |
| `assets/images/` | 工具卡片 PNG 图标（`tool_ascii.png` / `tool_cond.png` / `tool_crc.png` / `tool_res.png` / `tool_timestamp.png` / `tool_voltage.png`），从 `C:/Programs/tktools` 各脚本的 `ICON`（b85 编码 PNG）原样还原；`tool_voltage_bg.png`（138×228）由 `voltage_divider.py` 的 `PNG` 变量还原，作为分压器电路图背景；`tool_hex.png`（64×64 RGBA，透明底：蓝底 `0x41` + 青色 `A` + 双向箭头）为 HEX/ASCII 工具图标（由用户提供 `Hex-ASCII.png` 复制而来）；`tool_base64.png`（64×64 RGBA，透明底：蓝色 Base64 底牌 + 右上/左下箭头）为 Base64 编解码工具图标（由用户提供 `Base64-v2.png` 复制而来）；`tool_aes.png`（64×64 RGBA，透明底：蓝色 AES 锁 + 底部双向箭头）为 AES 加解密工具图标（由用户提供 `AES.png` 复制而来）；`tool_github.png`（64×64 RGBA，取自 `D:/Hupo/GithubProxy/assets/icon.png`）为 github加速器图标。改图后重新还原并构建即可（app.rc 的 RCDATA 101..111 自动编进 exe） |
| `assets/icons/` | 图标源文件：`icon.png`（256×256 源稿，**改图标只改它**）、`icon.ico`（由 `tools/make_icon.py` 生成，9 档 16/20/24/32/40/48/64/128/256；≤64 走 BMP 兼容老外壳，128/256 走 PNG）、`icon.svg`（矢量源） |
| `tools/make_icon.py` | `icon.png` → `icon.ico` 的生成器。`--dry-run` 只打印尺寸表与体积，`--sizes 16,32,256` 可裁。**不要手工往 .ico 里塞尺寸**，改源稿后重跑它 |
| `assets/fonts/` | 应用字体和图标字体 |
| `win32/CIMTools.vcxproj` | VS2022 主工程和显式源文件清单 |
| `tools/build_app.sh` | 命令行全量构建（cl/link 直编），中间物一律进 `build/`；VS 目录按候选探测（Community/BuildTools/Professional/Enterprise，`CIM_VSDIR` 可覆盖）；rc 步骤带 `/c65001`（app.rc 是 UTF-8）。**要用 Git Bash 跑**，PATH 里的 `bash` 是 WSL 会失败，见「构建」 |
| `tools/release.ps1` | **发布脚本**：从 `src/version.h` 读版本 → `build_app.sh` 构建（`-SkipBuild` 复用产物）→ 校验 exe `FileVersion` 与版本一致 → 打包到 `build/release/`：`CIMTools-v<ver>-win-x64.zip`（exe + Licenses.txt）、裸 `CIMTools.exe`（**资产名是与 updater 的约定**）、`CIMTools.exe.deflate`（`python -c` 生成 raw DEFLATE，`cui_inflate_raw` 解压）、`SHA256SUMS.txt`（zip、exe、deflate 三行哈希）→ `-Publish` 时 `gh release create v<ver>`（`-Draft` 草稿、`-NotesFile` 更新日志，缺省生成 notes.md 模板）。无 gh 只打包并提示手动上传 |
| `.github/workflows/build-release.yml` | **CI 构建与发布**：push main / PR 触发 `msbuild win32/CIMTools.vcxproj /p:Configuration=Release /p:Platform=x64` 并上传 exe 产物；push tag `v*` 时先校验 `src/version.h` 与 tag 一致（含 exe FileVersion）→ 打包 `CIMTools-<tag>-win-x64.zip` / 裸 `CIMTools.exe` / `CIMTools.exe.deflate` / `SHA256SUMS.txt` → `gh release create --generate-notes`。**先跑 `python lua/resource/make_pack.py`**（`assets/lua.pak` 被 `assets/.gitignore` 忽略、不入库） |
| `tools/harness/inject.c` | 调试用的点击/键盘注入器，只在 `--harness` 构建里参与编译 |
| `tools/cap_window.ps1` | 抓整窗（含标题栏/边框）截图；内置截图只有客户区 |
| `tools/memwatch.ps1` | 长时间挂机采样内存/CPU/句柄/线程/临时文件，出 CSV；可选 cdb 快照 |
| `tools/memwatch-report.ps1` | 读上面的 CSV 出趋势、线性拟合、阶跃与判读 |
| `build/` | 全部编译中间物与临时产物（已在 `.gitignore`，可随时删） |
| `.agent/skills/` | 项目技能和深入开发资料：`cimtools-project`、`cui-component-dev`、`jansson` |
| `LICENSE` | 项目自研代码许可：**MIT + STRICT NO CLAUDE（MITNC-2.0-STRICT）**，SPDX `LicenseRef-MITNC-2.0-STRICT`，版权行 `Copyright (c) 2026 Hupo510@github.com`；文本原样取自 `Taku0org/no-claude-licenses` 的 `MITNC/LICENSE`，只替换版权行。README 有「许可协议」一节；第三方组件许可不受影响（`Licenses.txt`）。详见「开源许可（MIT + NO CLAUDE）」 |

## 启动与页面结构

启动链路：

```text
main()
  -> cim_config_load()           读两份配置（config.json + state.json，顺带起监听线程）
  -> lua_pack_deploy()           从 exe 资源段取 LUA_PACK（assets/lua.pak），增量部署到 script\
  -> cui_app_create()
  -> cim_config_attach_window()  把 HWND 交给监听线程（用来唤醒主循环）
  -> logview_page_create()
  -> uartview_page_create()
  -> term_page_create()
  -> httpview_page_create()      读 request.json、起 httpx 客户端
  -> cui_app_frame() 循环        draw() 开头调 cim_config_tick()，每帧 httpview_page_tick() 泵 httpx
  -> httpview_page_destroy()
  -> term_page_destroy()
  -> uartview_page_destroy()
  -> logview_page_destroy()
  -> cim_config_shutdown()       先停监听线程（CancelIoEx+回收+join）并释放共享历史对象
  -> cui_app_destroy()           后销毁窗口/渲染后端，避免监听线程再向已销毁 HWND 发消息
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

### 原生窗口消息（CUI 的 `cui_app_register_msg`）

- 应用需要系统消息（`WM_DEVICECHANGE`、`WM_POWERBROADCAST` 等）时，登记
  `cui_app_register_msg(app, msg, fn, user)`，**不要**去子类化窗口过程：CUI 的
  窗口类是全进程共用的，子类化会把自己的过程串进所有窗口，退出时还得记得摘。
- 回调只在后端**没有自己处理**的消息上被调用（鼠标、键盘、绘制、主题这些后端
  已经消化了，登记它们没有意义）。返回 `true` 表示已处理，`*result` 就是消息
  结果；返回 `false` 继续交给 `DefWindowProc`。回调在事件循环线程、帧之间同步
  执行，可以改应用状态，但不要在里面画界面或做长时间阻塞的操作。
- 热路径代价是一次整数比较：没登记任何消息时窗口过程连表都不看；登记后在
  `default` 分支里按登记顺序比对 `msg`。上限 `CUI_APP_MSG_MAX`（8）条，满了
  返回 `false`；同一 `(msg, fn)` 重复登记是幂等的，只更新 `user`。
- 注销用 `cui_app_unregister_msg(app, msg, fn)`，成对调用放在"窗口销毁之前"
  （本工程里是 `uartview_page_destroy`），否则回调可能在页面数据已经释放之后
  被触达。

### 文档标签页

- 串口页的上段用 `cui_doc_tabs`（与日志页同一个组件）：主页 + 每路串口一个标签，
  正文只画选中的那一页。不要再改回 `cui_dockspace`——那里能分栏、能拖出去停靠，
  但对"一个串口一页"来说是多余的复杂度，两页的标签条外观也会不一致。
- 标签标题里的 `###name` 是稳定身份（`cui_doc_tab::title` 按整串算 id），改名不换标签。
  主页那张带 `no_close`，没有 x，Ctrl+W 也关不掉。
- 顺序存在 `uv_page::tab_order`（`-1` = 主页，其余是槽位号），`uv_tab_sync` 每帧对齐：
  摘掉已关的槽位、补回主页、新开的追加在末尾。`cui_doc_tabs` 只报告 `move_from/to`，
  顺序表得自己挪——**主页也要能被拖动**，否则控件挪了、我们没挪，下一帧会弹回去。
- 关闭标签 = `uv_port_stop(p, a, true)`：线程、句柄、视图一起收，状态栏报"已关闭"。
- 选中项不另存：每帧从 `active_slot` 现算下标，避免两份状态对不上。

### 主题（含窗口标题栏）

- 主题有两个写入口（侧栏设置菜单、日志页工具栏按钮），`main.c` 的 `draw()` 每帧把
  意图合流后只调一次 `cui_set_theme`。不要在别处再调，否则会出现"半深半浅"的帧。
- **客户区变了标题栏也得变**。标题栏/边框是非客户区，由 DWM 画，`cui_set_theme`
  管不到。CUI 的做法是平台层每帧比一次：
  `cui__app_render()` 末尾调 `cui__plat_sync_theme(app)`，对比
  `app->ui->mode` 与上次发给 DWM 的值，变了才发 `DWMWA_USE_IMMERSIVE_DARK_MODE`
  （Win10 20H1 是 20，1809 是 19）并补一次 `SWP_FRAMECHANGED` 强制重绘非客户区。
  缓存在 `cui__win32.title_dark`，**每帧都发会让 DWM 反复合成、标题栏闪**。
- 新增后端（或别的地方自己建窗口）时，必须实现 `cui__plat_sync_theme` 并在渲染
  结束时调用，否则主题一改就是"客户区浅色、标题栏还是深色"。
- 标题栏是浅色时用的是 Windows 的窗口颜色（个性化里的主题色），不是我们的
  `BACKGROUND`，所以它会带一点点系统色偏，这是系统行为，不要去追。

### 自绘标题栏与窗口缩放边（Win32 后端）

- `main.c` 用 `desc.custom_title_bar = true` 打开 CUI 的自绘标题栏（`cui_title_bar`，id `main/tb`）：
  标题栏里放当前页文档标签条（`draw_page_tabs`）+ 窗口置顶/主题按钮 + 系统的最小化/最大化/关闭按钮。
  Win32 后端（`cui/src/platform/cui_app_win32.c`）在 `cui__win32_frame_message` 的
  `WM_NCCALCSIZE` 里把上边框让给内容，只在左右和底部保留系统缩放边框
  （`cui__win32_frame_at`：`SM_CXSIZEFRAME/CYSIZEFRAME + SM_CXPADDEDBORDER`）。
- **上边界缩放带**：上边框成了内容，`DefWindowProc` 的命中测试找不到它，`WM_NCHITTEST` 里用
  `cui__win32_top_resize_band` 显式给出 `HTTOP`：屏幕点落在窗口顶部 `SM_CYSIZEFRAME +
  SM_CXPADDEDBORDER` 像素内（与左右/底边框同宽；layered 窗口没有系统边框，仍只用
  `SM_CYSIZEFRAME`），最大化/全屏/无 `WS_THICKFRAME` 时不返回。
- **光标归属**：`cui__win32_set_cursor` 每帧末尾被 `cui_end_frame` 调用，指针在客户矩形内就
  `SetCursor`。上边界缩放带在客户矩形内（内容从窗口顶开始），所以同样用
  `cui__win32_top_resize_band` 跳过，把 `IDC_SIZENS` 留给 Windows；否则每帧都会把它覆写成箭头。

**需求记录**

1. 标题栏上边界很难触发上下缩放，鼠标上下箭头闪一下就消失 →
   上边界命中带从只有 `SM_CYSIZEFRAME`（100% 缩放 4 px）加宽到 `SM_CYSIZEFRAME +
   SM_CXPADDEDBORDER`（8 px，与左右/底边一致）；`cui__win32_set_cursor` 在上边界带内不调
   `SetCursor`。验收：窗口顶部中央逐像素发 `WM_NCHITTEST`，y=0..7 返回 `HTTOP(12)`、y=8
   起不再返回；指针移入该带并跨帧/静止 0.5 s 后 `GetCursorInfo` 的 `hCursor` 仍等于
   `IDC_SIZENS`，移到标题栏拖动区/客户区恢复箭头。

### 渲染器（OpenGL / Direct3D 12）

- 默认 OpenGL；`config.json` 的 `"renderer"` 取 `"opengl"`（默认/缺省）或 `"d3d12"`
  （读取兼容 `"d3d"` 别名，写盘统一 `"d3d12"`）。配置 API 在 `appconfig.c`：
  `cim_config_renderer()`（0=OpenGL，1=D3D12）与 `cim_config_set_renderer()`，dirty 位
  `CFG_DIRTY_RENDERER`，`cim_config_changes::renderer` 只用于同步选择项。
- 设置入口：侧栏「设置」→「渲染器」二级面板，`cui_menu_submenu` + `cui_segmented`
  两选项 `OpenGL` / `D3D12`，与「主题」二级面板同样是 `full_width + CUI_SIZE_SM` 的
  二选一分段样式（选项文字要短，「Direct3D 12」在 85 点宽里会被截断，所以用 `D3D12`）。
- **选择只写配置、重启后生效，不做运行中热切换**：选 `D3D12` 时先调
  `cui_app_renderer_available(app, CUI_RENDERER_GPU)` 真实建一次 D3D12 设备与交换链
  再释放，不可用则 toast「当前环境不可用 D3D12，未保存切换」且不改配置；可用才
  `cim_config_set_renderer(1)` 并 toast「渲染器已保存，重启后生效」。配置中的渲染器
  与当前进程实际渲染器不一致时，二级面板下方显示 `重启后生效（当前：OpenGL/D3D12）`。
  外部改了 `config.json` 的 `renderer` 也只同步菜单选择项，不热切换。
- 启动：`main.c` 读 `cim_config_renderer()` 填 `desc.renderer`（`CUI_RENDERER_OPENGL` 或
  `CUI_RENDERER_GPU`）；若配置要 D3D12 但启动时创建失败，CUI 回退 OpenGL，`main` 随即把
  配置改回 `"opengl"` 并在菜单记下「当前环境不可用 D3D12」。`cui_app_renderer(app)` 返回
  本进程实际渲染器（OpenGL / GPU / SOFTWARE），`main` 的 `active_renderer` 与实际一致。
- 为什么不做热切换：GL/GPU 纹理句柄都是各自渲染器的槽位下标（`slot + 1`），换后端要
  销毁/重建窗口上下文与设备，还要让所有宿主缓存纹理（工具页 10 张 PNG、HTTP 响应图片等）
  重新加载并避免一帧旧句柄混用；对话框/导航状态虽能保留，但收益小、跨渲染器纹理生命
  周期风险大（实测未重建纹理时会黑块/错用字体图集槽位）。重启生效把复杂度留在启动路径，
  切换成本只是一次正常启动。
- CUI 侧改动：`cui/src/render/cui_render_d3d12.c` 实现 `cui_gpu_*`（Direct3D 12：一个
  HLSL 像素/顶点着色器对应 GL 着色器的各绘制模式、UNORM flip-model 交换链 3 缓冲、
  waitable 帧延迟、每帧命令分配器/上传缓冲环、纹理槽与延迟释放）；`cui_app.c` 增加
  `app->renderer`、公开 `cui_app_renderer()` 与 `cui_app_renderer_available()`（GPU 探测
  先查当前是否已是 GPU，否则 `cui_gpu_create` 后立即 `cui_gpu_destroy`）。`cui_gpu_destroy`
  不再因 `lost` 且设备仍存活（Reset/Close/Signal 失败）而提前返回跳过释放：先做有界收尾
  （补一次 `Signal` + 最多等 2s fence，确认此前提交的工作都已结束），随后无论设备是否
  被移除都完整 `Release` 所有 COM 对象并 `CloseHandle(waitable/event)`，避免运行期重建
  渲染器时泄漏资源。`CUI_D3D12`
  定义与 `d3d12/dxgi/d3dcompiler/dxguid` 链接加入 `win32/CIMTools.vcxproj`、
  `tools/build_app.sh`、`cui/hello.vcxproj`（含新 `.c` 进工程与 filters）。`d3dcompiler.h`
  在 `/W4` 下的 C4115 用局部 `#pragma warning(push/disable/pop)` 抑制，不关全局。
- 调试/性能脚本：`CUI_RENDER_BENCH=1`（+`CUI_RENDER_BENCH_FILE`）在 `cui_app.c` 销毁时输出
  `renderer=… frames=… render_ms=… frame_ms=…`；`CUI_RENDER_BENCH_WARMUP=N` 跳过前 N 帧
  （日志索引/首帧字形等预热）后才开始计数；`CUI_NO_VSYNC=1` 关垂直同步，且同时开启
  `CUI_RENDER_BENCH` 时基准循环不套 120 Hz 帧率帽，直接测最大吞吐（正式交互不设）。
  `tools/benchmark_renderers.ps1` 用隔离的 `build/bench_cfg` 配置目录与
  `CUI_RENDERER=opengl|d3d12` 跑 Release exe、对比两者（`CUI_RENDERER` 是 CUI 的启动时
  覆盖，会先于配置生效；用 `Start-Process -Wait` 等每个进程结束）；参数：
  `-Frames N`、`-Warmup N`、`-NoVSync`、`-Runs N`、`-LogFile <路径>`、`-Exe <路径>`；
  输出每次 `render_ms/frame_ms` 及平均值与相对变化。
- 渲染器性能对比（本机 Release，默认 1200×800；数据为生成合成日志，含时间戳/级别/HEX/
  IP/浮点等触发默认 11 条高亮规则）：
  - 84 MB / 50 万行大日志静态重绘、`-NoVSync -Warmup 300 -Frames 1000 -Runs 5`：
    OpenGL 平均 `render_ms=1.010`、`frame_ms=2.095`（477.4 FPS）；D3D12 `0.674` / `1.947`
    （513.7 FPS）→ render 耗时约 -33%，整帧约 -7%，FPS +7.6%（有一次 D3D12 偏高离群；
    取中位数则 render -33.6%、整帧 -11.8%、FPS +13.4%）。
  - 同一 84 MB 大日志开启垂直同步（`-Warmup 120 -Frames 300 -Runs 3`）：OpenGL
    `render=15.648ms / frame=17.569ms / 56.9 FPS`，D3D12 `14.055 / 17.038 / 58.7 FPS`
    （render 调用约 -10%；两者都被 60 Hz 垂直同步封顶，整帧差约 3%）。
  - 252 MB / 150 万行超大日志（`-NoVSync -Warmup 600 -Frames 800 -Runs 3`）：OpenGL
    `render=0.896ms / frame=1.940ms`（515.5 FPS），D3D12 `0.646 / 1.818`（550.0 FPS）→
    render -28%、整帧 -6%、FPS +7%；与 84 MB 日志同量级，说明日志组件虚拟化后每帧成本
    不随文件大小增长，渲染器差异随每帧绘制命令/文字量显现。
  - 84 MB 日志滚轮连续滚动（harness 1280×900，300 次滚轮穿插 1300 测量帧，`-NoVSync`）：
    OpenGL 中位 `render_ms=1.020 / frame_ms=2.244`（445.6 FPS），D3D12 `0.450 / 1.845`
    （542.0 FPS）→ render -56%、整帧 -18%、FPS +22%。
  - 串口首页轻量界面（无日志，`-NoVSync -Warmup 300 -Frames 1200 -Runs 5`）：两者
    `frame_ms` 约 1.2~1.3 ms（~800 FPS），差异在测量噪声内且 GL 略低（D3D12 没有优势）；
    大日志/重绘制场景下 D3D12 的固定/逐命令开销更低，才有明显收益。

### Python 运行环境与 Lua↔Python 桥

- **组成**：`lua/ext/lua_python.c/.h`（Lua 侧 `python` 模块 + Python 侧 `lua` 模块，移植自
  `D:/Hupo/NoteSerial/luaiup/luapython.c`）、`src/python_env.c/.h`（DLL 扫描 / venv / pip /
  库列表）、`src/python_settings.c/.h`（设置抽屉）、`src/appconfig.c/.h`（`python.dll` 配置）、
  `src/term/term_vm.c` + `term_page.c`（终端 `python` 命令子进程作业）。
- **首次使用 / 虚拟环境**：`%LOCALAPPDATA%\CIMTools\script\.venv\<版本>\`，每个 Python
  版本（`python314.dll` → `3.14`，`python38.dll` → `3.8`）独立目录，由该版本
  `python.exe -m venv <目录>` 创建（等同手工命令；无效目录会 `--clear` 重建）；随后检查
  `<venv>\Scripts\python.exe -m pip --version`，不可用则执行 `-m ensurepip --upgrade`
  （离线，不联网），再执行 `-X utf8 -m pip list --format=json` 取已安装库与版本。
  目录/状态/库列表都在后台线程完成，界面只读快照；关闭程序时用 `g_abort` 终止在途子进程。
- **自动进入环境**：首次初始化 Python（主线程 `lex_python_prewarm`，所有 Lua 虚拟机在
  任何 Python 调用前都先走这一步）时由 `lua_python.c` 的引导脚本把
  `<venv>\Lib\site-packages` 通过 `site.addsitedir` 加入 `sys.path`（处理 `.pth`）、设置
  `sys.prefix = sys.exec_prefix = venv`、`sys.executable = venv\Scripts\python.exe`、
  `VIRTUAL_ENV` 与 `PATH`；并把脚本根目录 `%LOCALAPPDATA%\CIMTools\script` 追加进
  `sys.path`。首帧初始化时若 venv 尚在后台创建，路径由所选 DLL 同步推导，venv 就绪后
  `lex_python_refresh_paths` 再补一次 `addsitedir`/prefix/executable。Python 的
  `stdout`/`stderr` 替换为写入当前 Lua 宿主 `host.print` 的 writer（`lua._write`）。
- **配置**：`config.json` 新增 `{"python":{"dll":"<UTF-8 路径>"}}`，
  `cim_config_python_dll()` / `cim_config_set_python_dll()`、dirty 位 `CFG_DIRTY_PYTHON`、
  `cim_config_changes::python`（共享设置，多实例同步；另一实例改了会触发本进程重建环境）。
- **设置抽屉**：侧栏「设置」→「Python 运行环境…」打开 `cui_sheet`（宽 700）：自动检测
  候选 DLL（注册表 PEP 514 32/64 位、App Paths、`py.exe -0p`、常见目录、PATH）以下拉选择，
  支持搜索、浏览 `.dll`、重新扫描；展示当前虚拟环境状态（准备中 spinner / 就绪 / 失败原因、
  venv 目录与版本）以及已安装库表格（库/版本，`cui_table` 独立滚动、数量徽章、刷新）。
  选中 DLL 立即写 `config.json` 并触发后台建环境。已初始化 Python 后切换 DLL 不热切换，
  抽屉提示「Lua 内置 Python 当前已加载 …（切换 DLL 需重启生效）」；终端 `python` 命令直接
  启动所选版本的 venv 解释器，不需重启。
- **Lua 调用接口**：`python.import(name)`（按 Lua VM 缓存模块 userdata）、`python.execute(code)`、
  `python.eval(expr)`、`python.asindx(obj)`、`python.asattr(obj)`、`python.asfunc(fn)`、
  `python.locals()/globals()/builtins()`；Python 包装对象支持 `obj.attr` / `obj[k]` /
  `obj[k]=v` / `obj(...)`（`{x, y, key=val}` 关键字风格）/ `tostring` 与 `+ - * / ^`
  运算符。Python 侧 `import lua` 后 `lua.execute(code)` / `lua.eval(expr)` 可回调当前 Lua
  虚拟机（错误抛 `RuntimeError` 带 traceback）。Lua API 存根见 `lua/api/python.lua`。
- **终端 `python` 命令**：`python <脚本.py> [参数...]`、`python -m <模块> [参数...]`（含
  `python -m pip install/list/...`）、`python -c "代码"`、`python -V`、裸 `.py` 文件直接执行。
  使用当前版本的 `<venv>\Scripts\python.exe`，子进程工作目录沿用终端虚拟 cwd，参数自动加
  `-X utf8 -u` 保证流式 UTF-8 输出，stdin 接 NUL。`-m` 原本随「首词以 `-` 开头直通」就能跑，
  现补齐了环境块与参数容量使其更可靠：
  - 参数上限从 8 提高到 32（`s_py_argv` 静态数组，不占大栈）；`term_run_python_script` 同步放大。
  - 显式给缺参的 `python -m` / `python -c` 友好提示；`-i` 与单独的 `-`（从 stdin 读代码）直接报错说明，
    因为子进程 stdin 接的是 NUL，交互式输入不可用（`python` 不带参数仍打印当前环境与用法）。
  - 原版 `python.exe` 其余非交互选项（`-B/-O/-OO/-E/-s/-S/-I/-P/-q/-u/-v/-X/-W/-b/-h/--help` 等）原样透传
    给解释器；`-S` 会跳过 `site`，因而找不到 venv 的 `site-packages`（与原版语义一致，按需使用）；
    `-E` / `-I` 会忽略 `PYTHON*` 环境变量（脚本根目录注入自然失效，与原版语义一致）。
  - **子进程环境块**（`term_vm.c` 的 `tv_build_python_env`）：复制父环境但改四项——`VIRTUAL_ENV=<venv>`、
    `PATH` 前面加 `<venv>\Scripts`、`PYTHONPATH` 前面加脚本根目录 `script`（`python -m` / `python -c` 在
    `cd` 到别处后仍能导入 `script` 下的模块）、`PYTHONUTF8=1`；只传给 `CreateProcessW`（加
    `CREATE_UNICODE_ENVIRONMENT`），不改本进程环境。注意 WorkBuddy 启动器给进程的原始环境块已近
    3.3 万字符，不能按 32767 字符做丢弃判断（Windows Unicode 环境块实测可容纳更大）。
  - `term_vm.c` 在终端线程轮询管道并用 `PeekNamedPipe` 流式输出，`Ctrl+C` 通过 `TerminateProcess`
    终止子进程；完成/非零退出码/中断提示与 Lua 作业一致，输入行同样在运行期间锁定。
- **示例脚本**：`lua/examples/python-call.lua`（`import/eval/execute/asindx/asattr/asfunc/globals`
  走一遍、`__main__` 变量共享、列表字典下标读写、关键字参数 `{3, b=10}`、Python print 到终端、
  Python `import lua` 回调、pcall 捕获 traceback 异常）与 `lua/examples/python-log-stats.lua`
  （`python.execute` 注入预编译正则 + `Counter` 的 `analyze_log`，`asfunc` 调用统计样例日志）。
  内嵌多行 Python 代码用 `[=[ ... ]=]`，避免代码里 `d["x"]]` 出现 `]]` 提前闭合 Lua 长字符串。
  两个示例随 `make_pack.py` / `tools/build_app.sh` 自动打入 `assets/lua.pak` 部署到 `script\examples\`。
- **正确性与线程模型（相对原实现的修正）**：
  - 原实现把 `lua` 回调模块绑死在一个 `lua_State` 上，且 `pyLua_run` 回调时
    `lua_settop(L, 0)` 会清掉外层 C 函数的参数栈。这里用线程局部 `t_active_L` 记录
    当前 Lua 虚拟机（支持多个终端/插件/串口 VM 并发），`pyLua_run` 保存并恢复栈顶。
  - 全局唯一 CPython 解释器 + GIL；线程局部递归计数避免同一线程嵌套 Ensure/Release；
    所有 Python C API 在 GIL 内调用，`luaL_error` 都在释放 GIL 后抛出，避免 longjmp 泄漏 GIL。
  - 初始化在界面主线程预热并 `PyEval_SaveThread`，退出时在所有 Lua VM 与终端线程销毁后
    `lex_python_shutdown` 恢复主线程状态并 `Py_FinalizeEx`/`FreeLibrary`。
  - 异常统一抓取为带 Python traceback 的中文错误（`PyErr_GetRaisedException` 3.12+ 优先，
    旧版回退 `PyErr_Fetch/Normalize`）；修正多处引用泄漏；lazy import 改为直接导入 + 缓存。
- **调用性能优化**：
  - 属性名驻留缓存（最多 128 个名字，缓存 `PyUnicode` key，命中时用 `PyObject_GetAttr`
    避免每次分配字符串对象）；`lex_python_shutdown` 在 `Py_FinalizeEx` 前（仍持有 GIL）
    通过 `py_keys_clear(true)` 逐个 `Py_DecRef` 缓存 key 并 `free` 名字字符串，再清零条数，
    避免退出/重初始化时泄漏；
  - 模块导入按 Lua VM 在 registry 缓存，重复 `python.import` 直接复用同一 userdata；
  - 运算符改为调用初始化时缓存的 `operator.add/sub/mul/truediv/pow`，不再每次编译 lambda，
    也不再有原实现静态 registry ref 跨 Lua 状态串号问题；
  - 整数用 `PyLong_AsLongLong` / `PyLong_FromLongLong`（原 32 位 `long` 在 Windows 会溢出）；
  - 字符串参数直接从 `PyTuple_GetItem` + `PyUnicode_AsUTF8AndSize` 取，绕开
    `PyArg_ParseTuple("s#")` 的 `Py_ssize_t`/int 格式差异；
  - 实测（Release harness，Python 3.14 venv）：`m.sqrt(i)` 属性调用 20000 次约 18.0 ms
    （0.9 µs/次），`python.asfunc(m.sqrt)` 闭包 20000 次约 6.0 ms（0.3 µs/次），
    `python.eval` 2000 次约 28.0 ms（14 µs/次）。
- **验证**：
  - 首次选 `python314.dll` 后后台创建 `.venv\3.14`（`pyvenv.cfg`、Scripts、pip 26.2.1），
    抽屉显示就绪及库列表；`python38.dll` 独立创建 `.venv\3.8`（pip 21.1.1 + setuptools 56.0.0）；
  - 终端 `python hello.py a "b c"` 输出 argv（含 `b c`）、prefix 为 `.venv\3.14`、
    cwd 为 script 根、stdin EOF；`python -V` → `Python 3.14.7`；`python -c "print(6*7)"` → `42`；
    `sleep_long.py` 运行中 Ctrl+C → `^C 已中断` 并解锁输入；创建中退出程序约 2.8 s 返回；
  - Lua 冒烟（Python 3.14 与 3.8）：`python.import/eval/execute/asindx/asfunc`、关键字参数、
    索引赋值、缺失属性 nil、异常捕获、`import lua` 回调 `lua.eval` / `lua.execute`（含嵌套）、
    脚本根 `pyhelper` 导入、`site-packages` `.pth` 注入、Python `print` 进入终端输出全部通过；
    首次启动 venv 不存在（预热在创建前）待 venv 就绪后 `prefix/executable/site-packages`
    自动切换正确；
  - 截图核对抽屉/候选下拉/库表格布局无截断；构建 Release 4,706,816 字节、harness 4,714,496 字节、
    0 错误（仅 11 条既有 pcre2 警告）。

### 日志视图

- 串口页和日志页必须通过 `logview_shared_rules_create()` 使用同一套词法规则。
- `cui_logview_view_append()` 会复制输入并异步提交，返回 `WOULD_BLOCK` 时数据必须保留重试。
- 不要每帧 append；串口页当前约每 80 ms 批量提交。
- 不要每次 append 都强制跳尾。持续 following 状态会自然跟随，用户向上滚动时不应被拉回。

### 标注（卡片 + 插件）

用户需求：选中日志文本 → 右键「标注 Ctrl+Shift+A」（或正文内直接 Ctrl+Shift+A）→
弹出标注插件菜单（至少一个「手写标注」）→ 多行输入对话框 → 确认后在选中文本所在行
的**上方**显示自绘悬浮卡片；选中文本下方画绿色细波浪下划线；指针在标注文本上**静止
300ms** 才触发显示卡片（滑过不触发），离开文本或卡片后延时 1 秒再隐藏（未钉住时，便于
把指针移到移动后的卡片上继续操作）。
卡片左侧 6 点手柄可拖动并记住相对锚点的偏移（拖动位置夹在当前 logview 画布矩形内，
不允许拖出 logview 窗口范围），中间多行正文可折行、可框选复制，
右侧悬停时显示 close / pinned / copy 三个按钮（单行横排并垂直居中、左→右顺序为
copy / pin / close，两行及以上竖排且贴右上角对齐、上→下 close / pin / copy，高度随
卡片高度收缩，不溢出卡片，按钮悬停有简短 TIP 提示）；卡片与
对应波浪下划线之间画一条单像素虚线连接线（1 物理像素、像素对齐、主体原色、4×4 面积覆盖率抗锯齿；
实段 3 DIP / 空段 2.5 DIP，避免实线穿过正文时与文字混淆）：
默认位置（未拖动）优先匹配卡片左侧头部（左边缘，卡片在文字上方时即左下角），拖动后按两者
矩形/线段的最短路径连接；波浪线一端只连整段波浪线的开头或结尾（首字素左缘/末字素右缘），不连中间。卡片默认位置底部紧贴选中文本首行的文字上边缘。
卡片底色/描边走日志主题 `annotation_card_background` / `annotation_card_border`（与 logview
背景区分并随明暗主题适配）：深色 `#2b374a`（90% 不透明）、浅色 `#e4ecf7`（90% 不透明），
底色带 alpha 让下方正文轻微透出，卡片文字与按钮图标仍用不透明前景色；渲染仍只多一次
同一 SDF 圆角四边形的逐像素混合（无离屏层/模糊），开销与不透明底色相同量级。

分层与文件：

- **组件数据层** `widget/cui_logview_note.c` + `widget/cui_logview_internal.h`：备注树
  `ln_node` 在原有 `id/start/end/text` 上增加 `card / pinned / dx / dy`。同一个 id 要么
  是旧式普通备注（`card=false`，直线下划线），要么是卡片标注（`card=true`，波浪下划线）。
  `set_card` 创建成功后把 `v->card.active=id; sticky=true; inside=false`，所以宿主写完
  即显示，不需要再驱动。`set_card`/`set_card_ranges` 会先自动取消其它标记区间与之相交的
  旧卡片（普通备注 `card=false` 保留）。新接口：`cui_logview_view_annotation_card_set/get`（只改 pinned
  与偏移）、`lv_annotations_marks`（bit0 普通 / bit1 卡片，绘制逐字素用）、
  `lv_annotations_cards`（按 `start ∈ [lo,hi)` 收集可见卡片快照）、`lv_annotations_card`、
  `lv_annotations_card_write`、`lv_annotations_card_at`（覆盖 offset 的卡片 id，优先
  active）。约束：card 正文必须非空合法 UTF-8，`dx/dy` 必须有限（否则 INVALID），预算与
  普通备注共用（4096 条 / 单条 4096 B / 合计 1 MiB）。
- **组件绘制与交互** `widget/cui_logview_view.c`：`lv_annotation_ui` 里先做旧备注悬停，
  再调 `lv_cards_ui`（位于旧 tooltip 之前）。卡片是正文画布内的 `cui__float_begin(..., CUI__Z_HOVER, ...)`
  自绘层，**必须留在 `CUI__Z_FIND` / `CUI__Z_TIP` / `CUI__Z_LAYER` 之下**，不要改成
  裸数字 z 或独立窗口。卡片节点带 `CUI_NF_HIT_OPAQUE`，悬停卡片时不会穿透命中下层文本；
  位于卡片矩形外时仍由画布命中给出字素偏移 `offset`。
  - 几何：锚点 = 选中文本 `start` 所在**可见**显示行的首字素 x 与**文字上边缘** y（用
    `lv_card_anchor`：行顶 + `s->baseline - ascent(text_pad)`；行不在当前快照内直接不收集
    不绘制；Peek 面板展开时该行后的 `zone_gap` 要加上）。卡片坐标 = 锚点 + `(dx, dy)`，
    其中 `(dx, dy)` 是卡片**左下角**相对文字上边缘的偏移，默认 `(0, 0)`
    （`CUI_LOGVIEW_ANNOTATION_CARD_DEFAULT`），即卡片显示在选中文本上方且底部紧贴文字
    上边缘。夹到视口内缩 8 DIP 后 `roundf`，与 CUI float 布局的取整一致。拖动手柄时用
    "新位置 - 锚点"反算 `dx/dy` 写回备注树，所以文档滚动、折行、窗口缩放后卡片自动跟着
    锚点走，不需要存像素位置。
  - 尺寸与折行：宽按正文自然宽紧贴文字（不设下限；仅超过 `LV_CARD_MAX_TEXT` 才封顶
    折行），高度 = 行数 × 行高 + 上下各 `LV_CARD_PAD`，不再为按钮预留额外高度；行高
    `max(font_size*1.25, line height)`，字号 `cui__fs(ui, body)`。正文 `cui__text_wrap`
    最多 `LV_CARD_MAX_LINES` 行，超出在右下画 `...`。右侧按钮单行时横排（占 3 按钮 +
    间隙的总宽，左→右 copy / pin / close），两行及以上竖排（占 1 列宽，上→下
    close / pin / copy）；对齐规则分两种：单行横排垂直居中
    （`y = f->y + (h - LV_CARD_BTN_H)/2`），多行竖排贴右上角对齐
    （`y = f->y + LV_CARD_BTN_EDGE`），竖排按钮高度按
    `(h - 2*LV_CARD_BTN_EDGE - 2*1)/3` 动态收缩并夹到 `LV_CARD_BTN_H`，确保 3 个按钮
    完整落在卡片内。按钮矩形与槽位动作映射 `act[3]` 由 `lv_card_button_geom` 统一生成，
    命中/绘制/提示共用同一份几何与动作映射，不会出现焦点与图标错位。
  - 拖动边界：`lv_card_build` 拖动手柄时按当前画布矩形 `rect`（logview 窗口范围）
    夹取卡片左上角，卡片始终完整留在 logview 内，偏移照常写回备注树。
  - 连接线：卡片显示时在 `CUI__Z_HOVER - 1`（正文之上、卡片之下）用专用 `lv_draw_link_1px`
    按 4×4 子采样面积覆盖率绘制单像素直线（`lv_card_link_geom`）。按卡片标注的 `[start,end)`
    收集当前可见行内的波浪线段，但连接线在波浪线一侧只允许连到整段波浪线的**开头或
    结尾**（首段波浪左缘 / 末段波浪右缘，跨行选区即首行起点与末行终点），不允许从波浪
    线中间引出；两个端点候选分别求到卡片矩形的距离取更近者。默认位置（`dx == 0 && dy == 0`）
    优先匹配卡片左侧头部——终点取卡片左边缘（`qx = rx0`，卡片在文字上方时即左下角）；
    拖动后走最短路径（端点横向落在卡片范围内时取竖直线，否则连到卡片最近角/边）。
    卡片与波浪线重叠（距离 < 0.5 DIP）时不画。颜色跟 `annotation_wave`。
  - 交互：手柄按住拖动（`grip_drag`，光标 MOVE）；正文按住拖动做字符选区（`cui__text_hit`，
    光标 TEXT，选中底色 accent 28%），`Ctrl+C` 复制选区（帧内存切片）；三按钮仅
    `ir.hovered || ir.active` 时绘制：close → `annotation_remove`，pinned → `card_write`
    切换并同步本地 `ref.pinned`，copy → 整段正文写剪贴板并让图标 `copied_at` 亮 0.9 s。
    按钮悬停时把 `ui->last_id` 设为卡片节点并调 `cui_tooltip`，提示分别为
    「删除标注 / 钉住标注(取消钉住) / 复制标注」，气泡由 CUI 按卡片顶部锚定。
    光标优先级：拖动 > 正文选区 > 按钮 HAND > 手柄 MOVE。
  - 显示状态机（`lv_cards_ui`）：`pinned` 常驻；指针在标注文本上（`lv_annotations_card_at`）
    需**静止满 `LV_CARD_HOVER_DELAY`（300ms）**才把 active 指向该卡片并清 `hide_at`——
    指针移动超过 `LV_CARD_HOVER_SLOP`（1.5 DIP）就重置 `v->card.hover_since` 重新计时，
    因此鼠标滑过不触发；已显示的卡片（active 即 hover_id）保持显示不再计时，指针压在
    卡片矩形上直接 active；按住左键（拖手柄/选正文）或 `sticky` 保持期也不计时；指针
    离开文本与卡片后进入 `v->card.hide_at` 倒计时，满
    `LV_CARD_HIDE_DELAY`（1 秒）才清 active（非钉住），期间指针重新进入卡片/文本立即
    取消倒计时。新建时的 `sticky` 让卡片在指针尚未交互前保持；拖手柄松手后清 sticky
    并按 1 秒延时收尾；点击画布别处（`hit.pressed` 且不在卡片/文本上）立即清 active；
    active 锚点滚出可见区时清掉。只要 active/sticky/inside 还在或 hover 正在等待
    300ms 到点（`hover_waiting`）就 `cui_request_wakeup(ui, .05f)`。
  - 下划线：`lv_rows_paint` 里 `lv_annotations_marks(v, c->start)`，bit0 画直线，
    bit1 画正弦小波浪（周期 7 DIP、振幅 1 DIP），由专用 `lv_draw_wave_1px` 按物理
    像素列做 4×4 子采样面积覆盖率绘制；相位按全局 x 对齐，颜色走
    `v->appearance.theme.annotation_wave`（深色 `#7ee38f` / 浅色 `#1a7f37`，浅色底用更深绿保证对比度）。
    单像素线专用绘制：
    - CUI 新增 `cui_draw_pixel_samples`（`cui/src/cui_draw.c`）：按整数物理像素
      坐标直接填充 1×1 实心方块，无羽化扩展、不经过 UI 坐标取整；`coverage`
      以线性 alpha 乘到颜色上做面积覆盖率（0.999+ 保持颜色字节原值输出）。
      不再使用 `cui__polyline_px` 的亚像素线宽压 alpha 或 1px 硬边 Bresenham。
    - `lv_draw_wave_1px`：逐物理像素列在波峰/波谷附近取候选行，4×4 子采样统计
      “采样点到正弦曲线的垂直距离 ≤ 0.5px”的面积覆盖率；线宽严格 1 物理像素
      垂直法向、不增粗，边缘按线性覆盖率柔和过渡（不做 gamma 提亮，避免把线
      加宽/发糊），主体像素按主题原色实心输出。
    - `lv_draw_link_1px`：沿主轴逐列（陡线逐行）在候选像素内 4×4 子采样统计到
      线段的距离 ≤ 0.5px 的覆盖率，同样恒为 1 像素宽、主体原色、边缘平滑；
      虚线掩码 `lv_link_dash_on` 按采样点在线段上的投影弧长对 `LV_LINK_DASH_ON`(3 DIP)
      + `LV_LINK_DASH_GAP`(2.5 DIP) 取模，仅实段内采样计入覆盖率（虚线段端点也自然抗锯齿）。
      水平/垂直连接线（副轴差 < 0.25 物理像素）会把线中心吸附到像素中心
      （`floor + 0.5`），避免线落在像素边界上时两侧各 50% 覆盖而显示成 2 像素。
    效果对齐参考线（细、连续、柔和但清晰），纯黑/纯白可保持完整对比度。
    同段可同时有两种标记（掩码 3）。
  - 旧式 hover tooltip 拼装**跳过卡片**（`lv_annotations_tooltip` 里 `if (n->card) continue`）：
    卡片自己负责显示全文，两套提示同时弹出会叠在一起。
- **插件框架** `src/lua_plugin.h/.c`：独立 Lua VM（`lua_ext_open` 开标准库 + `sys`/`bytes`/
  `json`/`regex`/`crypto`/`http`，不绑串口；`host.print` 空实现、`host.write` 返回 -1，
  `host.wake` 调注册表 waker 唤醒界面）。启动时 `lua_plugin_registry_start` 起后台线程扫描
  `%LOCALAPPDATA%\CIMTools\script\plugins\` 递归所有 `.lua`（跳过重解析点、≤8 层、按相对
  路径排序、最多 128 个、读前 32 KiB），解析 `-- ==LuaPlugin==` … `-- ==/LuaPlugin==` 头部：
  `@name`（必需）、`@version`/`@author`/`@description`/`@namespace`、`@type`（逗号分隔多类型，
  当前支持 `annotate`）、`@menu[:类型] "菜单/路径":"函数名"`、`@param[:名] 类型[:约束]
  [default=值] [temp] 说明`（`str`/`int`/`float`/`bool`/`enum:候选1,候选2`，int/float 可写
  `a..b`/`a~b` 范围；独立单词 `temp`/`temporary`/`临时` 标记临时参数——不进取设置抽屉，
  首次调用时按当前 Lua 虚拟机弹框询问并记在 VM registry 表 `plugin_temp_params` 里，随 VM
  销毁）；缺 `@name`/`@type`/结束标记的文件静默忽略。另导出 `lua_plugin_param_normalize` /
  `lua_plugin_param_default_text` / `lua_plugin_runtime_ensure` / `lua_plugin_temp_get/set/missing`。格式完整说明见
  `lua/Plugin.md`。调用走 `lua_plugin_call_async`：懒加载插件脚本（模块返回值缓存进
  registry，≤32 个；函数名按 `.` 查模块表再回退全局表），把入口函数塞进 `sys.task` 协程
  `pcall(fn, input, params)`，结果写进 box；`lua_plugin_tick` 每帧推进 `lua_ext_pump` 并检查
  box，`lua_plugin_call_poll` 把结果交给调用方（PENDING/TEXT/NIL/ERROR）；指令守卫
  `lua_ext_set_guard(vm, ..., 2000)` 防死循环；`lua_plugin_call_abandon` 放弃在飞任务；
  `lua_plugin_tick()` 在 `main.c` 每帧绘制时调一次，退出时 `lua_plugin_registry_shutdown` +
  `lua_plugin_runtime_shutdown`。
- **标注会话** `src/annotate.h/.c`：`annot_session` 维护菜单树（`annot_menu_node`，按 `/`
  拆层、同标签合并、最多 160 节点 / 96 指令）、参数编辑值、阶段 `NONE/PREP/READ/RUN` 与
  `request/start/end/plugin/action`。`annot_session_begin` 记录选区与请求槽位并打开菜单
  （未扫描完显示「正在扫描插件…」，扫完遍历 `type_annotate` 插件建树，末尾加内置「手写
  标注」）；点中插件后 `ann_collect_values` 先凑齐生效值：普通参数读 `plugin_settings_get`
  （`plugins.json`，缺省用 `@param` 默认值），临时参数读 `lua_plugin_temp_get`；检查临时参数
  缺失直接用 `lua_plugin_temp_get` 逐项查（**不创建 VM**），缺失时用 `ann_init_temp_dialog`
  只对缺失的临时参数弹「… · 临时参数」对话框（字符串不能为空、越界/非法阻止提交）。
  **不在菜单点击或临时参数确定回调里同步建 VM / 执行脚本顶层**：首次需要建 VM 或模块未加载
  时先进入 `ANNOT_STAGE_PREP`（显示带 spinner 的 loading 框，状态文字分 `正在准备插件运行环境…`
  / `正在加载标注插件…`），由 `prep_frames` 保证 loading 框至少上屏 2 帧后再执行 `prep_step`
  （0：`lua_plugin_runtime_ensure` + `lua_plugin_temp_set` 写入临时参数；1：`lua_plugin_module_ensure`
  加载并缓存脚本模块），随后 `ann_start_action` 调 `cui_logview_view_read_range` 异步读原文；
  若 `lua_plugin_module_loaded` 已为 true 且临时参数已齐，直接 `ann_start_action` 不闪 PREP。
  READ 完成拿 `cui_logview_view_take_range` 调 `lua_plugin_call_async`，RUN 阶段轮询结果：
  返回字符串建卡片（第二项为区间数组时各区间加上选区起始字节位置换算绝对坐标后
  `cui_logview_view_annotation_set_card_ranges`，否则 `set_card` 整段画波浪线），返回 nil / 报错弹
  「标注失败」对话框（透传插件第二返回的失败原因）；**失败插件带临时参数时（`s->plugin` 仍有指针，
  `ann_plugin_has_temp`）失败窗口额外显示「重置临时参数」按钮**：`lua_plugin_temp_reset(pl)` 清掉当前
  VM 里该插件的 `plugin_temp_params[key]` → 立即 `ann_init_temp_dialog` 弹出全部临时参数的填写框
  （`default` 初值）→ 确认后若模块已加载直接写 VM 并 `ann_start_action` 用原 `s->start..s->end` 重跑。
  无临时参数的插件失败框只显示「确定」。PREP/READ/RUN 期间均显示 loading 框，PREP 取消直接同步
  清 `running/stage` 归还请求槽。会话的 `view` 在视图销毁前必须 `annot_session_detach`。
- **标注区间相交自动取消（在 `ln_set` 组件层统一处理）**：`cui_logview_view_annotation_set_card[_ranges]`
  新建 `card=true` 卡片时，`ln_overlap_walk` 用 treap `max_end`/`start` 剪枝找出**实际标记文本区间**
  （`range_count>0` 取 `ranges[i]`，否则整段 `[start,end)`）与新卡片有非空交集的其它卡片
  （半开区间相交 `a0<b1 && b0<a1`，首尾相接不算；`n->id == id` 自身跳过；`card=false` 普通备注
  完全不受影响）。预算检查（条数 4096 / 合计 1 MiB）按扣除待取消卡片后的 `after_count/after_bytes`
  计算；新节点与 `victims[]` 指针数组**全部 malloc 成功后**才摘除 `old` 与重叠卡片（释放
  `text/ranges`、减 `count/bytes`），保证分配失败时旧卡片原样不动，最后插入新卡并设 `active/sticky`。
  顺带修了 `cui_logview_view_annotation_remove` 原先漏 `free(node->ranges)` 的内存泄漏。
  `lua_plugin.c` 还新增只读查询 `lua_plugin_runtime_ready()` / `lua_plugin_module_loaded(pl)` 与
  不启动任务的 `lua_plugin_module_ensure(pl, err, cap)`。
- **页面接线**：`uv_page` 与 `lv_page` 各内嵌 `annot_session annot;`，创建时
  `annot_session_init`（`menu_id` 分别是 `"uv.annot.menu"` / `"logview/annot/menu"`），页面
  draw 末尾（浮层）调 `annot_session_draw`，destroy 时 `annot_session_detach`。视图创建后
  注册 `cui_logview_view_annotation_handler`（串口页 user = `uv_port*`，经 `a->owner` 找页；
  日志页 user = `lv_page*`，取当前选中标签视图），回调里 `annot_session_begin(...,
  q->request, q->start, q->end, -1, -1)`。右键菜单在「查找」下面加
  `cui_menu_item(ui, "标注", .icon=CUI_ICON_TAG, .shortcut="Ctrl+Shift+A",
  .disabled=!has_selection)`，点击时用 `cui_logview_view_get_state` 归一化选区并以鼠标位置
  作为菜单弹出点（`request=0`）。视图销毁点（`uv_port_stop`、`uv_view_reset`、
  `lv_close_tab`、`lv_apply` 的 dying 队列、两页 destroy）都要先摘掉会话：
  `if (p->annot.view == v) annot_session_detach(&p->annot);`。
- 触发回调 `cui_logview_view_annotate` 只做同步通知（占用 16 个请求槽之一），宿主必须
  立刻返回且不能销毁视图；Ctrl+Shift+A 在 `cui_logview_view_draw` 键盘块调用，旧的 Ctrl+M
  保留为同一入口。提交成功不一定要走 `annotation_complete`：这里直接 `set_card` 后
  `annotation_cancel` 归还槽位（旧式 `annotation_complete` 仍给异步业务方保留）。
- 测试：`widget/tests/test_logview.c` 的 `F 标注卡片` 段覆盖默认参数、四种拒绝约束、
  marks 掩码、cards 区间与 capacity、card_at 的 active 优先级、tooltip 隔离、删除清 active、
  destroy 安全；`F2`（`test_card_overlap`）覆盖卡片重叠自动取消、首尾相接不取消、普通备注
  保留、钉住卡也取消、自定义 `ranges` 精确区间相交、同 id 替换与删除带 ranges 卡片。
  `cmd //c "build_logview.bat"` 后跑 `test_logview.exe`；应用构建用
  `bash tools/build_app.sh`（自动跑 `make_pack.py` 把 `lua/plugins/translate.lua` 等打进
  `assets/lua.pak`）。

### 帧内执行：可见性、资源与数据泵

立即模式下「绘制函数 = 每帧跑一遍」，所以帧内代码要按代价分三档，不能一律平铺：

1. **状态读取 / 局部变量声明**：随便写，代价可以忽略。
2. **资源获取**（字体、纹理、句柄、布局字符串）：只能**取一次**并缓存；取的位置
   必须落在"真正要画"的作用域里。`cui_logview_mono_font()` 这类 API 首帧会真的
   加载，之后才便宜，不能放在绘制路径的顶部。
3. **资源创建 / 磁盘 IO / 全量扫描**（`*_load`、`*_create`、`malloc`、`fopen`、
   `GetTempFileName`、`pcre2_compile`、遍历整份文档）：**禁止出现在绘制路径**。
   要么提前到初始化，要么由事件触发，要么交给后台线程。

判断方法只有一条：**「闭包在外、使用在内」就是要挪的信号**。某个值只在
`cui_sheet(...) { }` / `cui_popover(...) { }` / `cui_dock_panel(...) { }` 的 body 里
被用到，却写在 `begin` 之前，就一定在面板隐藏时白算。这几个容器在不可见时
`begin` 直接返回 false（`CUI__SCOPE_IF`），body 与 `end` 都不执行 —— 把重活挪进去
就等于免费获得"不可见不执行"。抽屉的进出动画期间 body 仍会执行，这是对的（要画）。

**反向约束同样重要：数据通路不能挂在绘制上。** 串口接收线程只往 1 MB 环形缓冲写，
满了就静默丢数据；把"从缓冲搬进日志"的泵放在 `uartview_page_draw()` 里，用户切到
日志页、或窗口最小化时就停泵（115200 下约 90 秒开始丢包）。所以泵是
`uartview_page_tick()`，由 `main.c` 的帧首无条件调用，与"画哪一页"无关；泵里发现
还有数据就 `cui_request_wakeup()`，否则界面闲着时帧循环会一直睡、泵也跟着停。

已踩过的坑（2026-12）：`lexer_panel_draw()` 在函数顶部取等宽字体，而它只在抽屉
body 里用 —— 抽屉关着也每帧加载 2 个 DirectWrite 字体（15 KB/帧），挂机一晚 6.8 GB，
CPU 还因为每帧遍历字体表从 0.4% 爬到 2.2%。修法两层：把取字体挪进 body（惰性）+
`cui_font_load_system()` 按 (家族, 字重, 等宽) 去重（兜底）。

自检：

```bash
# 1) 名字带 draw/paint 的函数里出现"创建型"调用，一律人工确认
grep -rnE '\b\w+_(load|create|open)[a-z_]*\s*\(|\b(malloc|calloc|realloc)\s*\(|\b(fopen|CreateFileW?|GetTempFileNameW?)\s*\(' src/*.c widget/*.c

# 2) 可隐藏容器的用法：检查 begin 之前有没有白算（重活要挪进 body）
grep -rn "cui_sheet(\|cui_popover(\|cui_modal(\|cui_dock_panel(" src widget

# 3) 定量验证：同一 exe 跑固定帧数，比较私有内存是否随帧数线性上涨
CUI_SCREENSHOT=build/verify/shot.png CUI_SCREENSHOT_FRAMES=1500 ./build/verify/<某个变体>.exe
#    （CUI_SCREENSHOT 会把 desc.continuous 打开，帧才会连续推进；见「调试」）
```

定量验证的标准很简单：**1500 帧前后私有内存应当持平**。线性上涨就是"每帧漏一点"，
斜率除以帧数就是漏掉的字节数。

### 串口

- 串口读取必须在后台线程，不能阻塞 UI 主循环。**每一路串口一个独立接收线程**
  （`uv_reader_main`），互不牵连；不要为了省线程把多路合并成一路轮询。
- **接收线程必须阻塞在驱动上，不能 Sleep 轮询**：`win_serial_wait_rx()` 等
  `EV_RXCHAR`，数据一到由驱动唤醒；清理/关闭用每槽的 `wake_evt`（`SetEvent`）
  叫醒它。两端都省，所以开着串口一个字节不收时收包线程一次都不醒。
  *不要*改成 `Sleep(10)` + 查 `win_serial_in_waiting`：那是每秒 100 次唤醒，
  静置也有 0.3% 单核（实测）。也*不要*只靠 `CancelIoEx` 叫醒：取消可能赶在
  `WaitCommEvent` 真正挂起之前到达，赶上了线程就要睡满一个超时，表现是点了
  "清理"半天没反应 —— 这正是 `wait_rx` 同时等两个句柄的原因。
  唤醒之后按 `in_waiting` 的实际字节数读：不要为了凑满 4 KB 而放大 `size`，
  `COMMTIMEOUTS` 的 `ReadTotalTimeout` 会给每批数据平白加 100 ms 延迟。
- 接收线程的硬错误（拔线、句柄失效）必须退一步 `Sleep(10)` 再重试：等
  `EV_RXCHAR` 会立刻失败，不退就是 100% CPU 的死循环（设备监视器随后收尾）。
- **`win_serial_open()` 失败分支必须释放已建的 3 个重叠事件**（`read/write/wait_overlapped.hEvent`）：
  `malloc` 与三次 `CreateEventA` 都要判空，`error:` 里保存 `GetLastError()` 后依次关闭非空事件、
  关闭已打开的 `port_handle` 再 `free`（此前只关串口句柄，配置失败一次漏 3 个事件）。
- **取消重叠 I/O 不能用无上限的 `GetOverlappedResult(..., TRUE)`**：`win_serial.c` 的
  `win_serial__cancel_and_reap()` 在 `CancelIoEx` 后以短切片轮询 + 有界总超时
  （`WIN_SERIAL_CANCEL_WAIT_MS=300ms`）确认操作收尾；超时仍没收尾就把对应 `wait_abandoned` /
  `read_abandoned` 置位，之后 `win_serial_wait_rx/read` 直接返回 `ERROR_IO_DEVICE`
  （收包线程据此退出），`win_serial_close/destroy` **不关闭被 abandon 的事件、也不 free 该
  `win_serial` 对象**（内核可能仍引用其 OVERLAPPED，防释放后使用）。`win_serial_close` 可重入
  （第二次调用时句柄已置 NULL/`INVALID_HANDLE_VALUE`）。
- **reader 线程生命周期（`uv_port_stop_serial` / `uv_port_reap_reader` / `uv_port_stop_step`）**：
  停止时 `stop_reader=1` + `SetEvent(wake_evt)` + `win_serial_cancel_wait/read`，再
  `WaitForSingleObject(reader, 2000)`；**返回 true 才能销毁 `serial`/`rawlog`/复位 `stop_reader`**。
  等待超时返回 false：保持 `serial`/`rawlog`/`wake_evt`/`rx`/`rx_lock`/`uv_port` 全部原样
  （`reader_pending_stop=true`，`stop_reader` 保持 1），由 `uartview_page_tick` 每帧调
  `uv_port_stop_step` 用 `WaitForSingleObject(reader, 0)` 轮询，线程退出后再补完清理：
  `stop_deferred_full`（`uv_port_stop` 挂起，补完关虚拟机/视图/rules/log、`uv_tab_sync`、
  `active_slot` 归主页）、`stop_deferred_power_off`（补"已临时关闭"公告）、`wait_insert`
  （拔线重插态再 `uv_wait_resume_scan` 自动重连）。`uv_port_open_serial` 在
  `reader_pending_stop` 为真时必须返回 false（不能把仍被旧线程用的 serial 当已打开，也不能重开）。
  `uartview_page_destroy` 若发现某槽线程仍未退出：不销毁该槽资源也**不 free 整个 `uv_page`**
  （进程即将退出，故意留给系统回收，避免释放后使用）。
- **数据面与显示面必须分离（硬性要求）**：接收线程拿到字节后先写原始日志
  （`rawlog_write`，目录由 `uv_raw_open` 经 `serial_log_dir_resolve_w` 解析：默认 `%LOCALAPPDATA%\CIMTools\logs\`，
  若配置了 `uart.log_dir` 则用自定义目录），再进 1 MB 环形
  缓冲给界面。落盘路径上不允许出现"面板可见吗""视图队列满吗""这一帧画了吗"
  之类的条件 —— 显示可以滞后、可以少一段，原始数据一个字节都不能丢。
- 原始日志每次打开串口新建一份，关串口只 flush 不删；文件名格式为
  `<端口>_YYYYMMDD_HHMMSS_<PID>.log`（例如 `COM3_20261224_172429_4404.log`，
  **去掉末尾 `_p0` 槽位段**），同一秒内撞名时把**最后一个数字（PID 段）依次加 1**
  规避（`4404 → 4405 → 4406…`，最多尝试 100000 次，找不到空位报错返回，绝不走
  `CREATE_ALWAYS` 覆盖已有日志）。自然关闭且一字节没收到才删空文件。
- **状态栏「文件」项右键菜单**（`uv_status.c`）：左键仍是 `uv_reveal_path` 在资源
  管理器中定位；右键（`cui_context_menu_begin` 紧贴 `cui_status_bar_item` 调用，靠
  `p->file_menu_port` 记下右键点中的是哪一路）弹出两个菜单项：
  - `复制日志文件路径`：经 `cui_set_clipboard_text` 复制**带英文双引号**的完整路径
    （如 `"D://...//COM36_....log"`），并 toast 确认；无可用文件时两项 `.disabled`。
  - `日志文件另存为`：调用 `uv_raw_save_as`（`uv_port.c`）弹系统保存框（`CUI_FILE_SAVE`，
    `default_name` 传当前完整路径，对话框直接开在源目录并预填文件名；无扩展名补 `.log`），
    然后把当前原始日志**移动并重命名**（`MoveFileExW` 带 `MOVEFILE_REPLACE_EXISTING |
    MOVEFILE_COPY_ALLOWED`，跨盘也能移动；覆盖目标已由系统保存框 `OFN_OVERWRITEPROMPT` 确认）。
    **绝不能复用「清理」的 `raw_reset`**——那会丢显示环字节并清空界面日志。做法是独立的
    `raw_reopen`/`raw_reopen_ack`：串口正在写时收包线程执行 `rawlog_close(&a->raw, false)`
    并立刻 `uv_raw_open` 开新文件继续落盘（UI 先 `SetEvent(wake_evt)` 叫醒 `win_serial_wait_rx`），
    置 `raw_reopen_ack` 后由每帧 tick（不依赖页面可见）里的 `uv_raw_save_move_step` 用
    `MoveFileExW` 移动旧文件——**界面日志和显示环完全不清**。串口已关闭时直接同步移动并把
    `a->raw.path`/`path_w` 更新为移动后的新路径；`uv_port_stop_serial` 里对仍在 pending 的
    移动兜底执行（句柄已随线程退出关闭），5 秒超时则放弃并保留原文件。注意判「旧句柄已关」
    不能看 `a->raw.file == NULL`（reader 已开新文件时它非空），要看 `raw_reopen_ack`。
- 落盘是 64 KB 缓冲 + **200 ms 时间兜底**：低速串口（115200 下 64 KB 要 5.7 秒）
  不能等填满，否则状态栏一直显示"落盘 0"、崩溃还整段丢。缓冲只由接收线程访问，
  关串口时在读线程 join 之后由 UI 线程 flush 一次。
- 状态栏的文件信息一格说两件事：`文件 落盘/字节 单位`（两个数强制同一单位，
  按较大的定），点击即定位原始日志。所有"打开它所在位置"的入口（状态栏、
  右键菜单）都走 `uv_reveal_path()`（`explorer /select,`），不要再各写一份
  `ShellExecute` 打开目录 —— 用户要的是"选中这个文件"，不是"打开 logs"。
- **设备列表是事件驱动的，不要加回定时轮询**：启动时
  `uartview_page_watch_devices()` 注册 `win_serial_register_device_notify`，并在
  CUI 里登记 `WM_DEVICECHANGE` / `WM_POWERBROADCAST`；插拔时用
  `win_serial_device_id_from_notify` 取设备实例 ID，`uartview_page_device_changed()`
  只增删受影响的那一项（同一设备换了 COM 号 = 先删旧项再插入）。页面销毁时
  `uartview_page_unwatch_devices()` 负责注销句柄，它挂在窗口上，窗口必须先于
  句柄活着。唤醒（`WM_POWERBROADCAST`）只置一个"重查"标记：睡眠期间的插拔
  不会补发通知，下一帧整表重查一次；除这两种情况外不做任何周期性枚举。
- **打开着被拔掉**：收掉线程与句柄（再读只会是错误），面板/日志/参数都留着，
  进入"等它插回来"的状态（`uv_port.wait_insert` + `wait_id` 记设备实例 ID）。
  拔掉的**那一刻**弹一条 `cui_toast`，与"已重新接入"那条同版式：第一行
  `<COMx:描述> + 结果`、第二行一句下一步，都是两行，**不带时间戳**（毫秒时间对
  用户没用，只会让两条提示长得不一样）。重插后 `uv_wait_resume()` 按实例 ID 认人，
  COM 号变了就先改名再自动打开；打不开就留在等待态，下次插入还会再试。
  别用端口名判断"是不是同一台设备"——换 COM 号是常事。
- 状态栏第一格是这一路的连接状态，**三态一个开关**（`cui_status_bar_power`）：
  `已打开`（轨道绿、滑块靠右）/ `待插入`（**和"开"同一个样子**，只是滑块停在正中
  并画成三个小点）/ `已关闭`（轨道灰、滑块靠左）。等待态不要另画一套图标——它是
  "开"这条路走到一半停住，不是另一个控件。点击语义按状态走：打开时=关闭，
  等待时=放弃等待（串口本来就断了，只清标记），关闭时=打开。id 固定写
  `uart.bar.power`（状态在 id 上，动画/悬停底才不丢）。
- 状态栏的「清理」图标（`###uart.bar.clear`，codicon `CLEAR_ALL`）在
  HEX/ASCII 之后、两侧各一条分隔线：清空界面日志，并换一份新的原始日志从 0
  接收。换文件必须由**收包线程**做（`rawlog` 的写者约定），所以走
  `raw_reset` / `raw_reset_ack` 两个标志：界面挂请求，收包线程关旧文件（一字节
  没收到就顺手删掉）、清环形缓冲、开新文件、置 ack；界面见到 ack 才重建视图。
  **环形缓冲不要在界面侧清**——那会把已写进新文件的头几个字节从显示侧吃掉
  （界面第一行会比文件第一行晚）。同理，视图的销毁/重建必须在帧首
  （`uartview_page_tick` 里），不能在状态栏的绘制回调里做（同一帧只能画一次、
  销毁要等这一帧结束）。视图换了要把 `p->ctx_view` 摘掉并收起右键菜单。
  **查找栏要跨过这次重建**：清理换的是内容，不是用户正在找的东西。重建前用
  `cui_logview_view_find_state_capture()` 取，`uv_view_create()` 之后
  `cui_logview_view_find_state_restore()` 装回去——它与 Ctrl+F 走同一条提交路径，
  新文档从头重扫、命中随数据长出来。restore **不抢焦点**（焦点该留在刚点的清理
  按钮上）。"条件"是**整条查找栏**，不是一个输入框：状态里带的是全部有文本的
  槽位（`conds[]` + 输入框那条在其中的下标 `active`），从历史里勾出来的 tags
  也在里面。只带输入框那条，清理就等于替用户删掉所有标签（勾了"同时满足"几条
  的人，换文档正是还要接着筛的时候）；更糟的是勾选当前条件会把输入框那条转成
  tag、输入框变空，只认非空文本的话连整条栏都会消失。输入框原本为空时
  `active = -1`，装回去要在末尾另开一个空槽位，别把某条 tag 顶进输入框。
  栏关着但槽位里还有条件时也一并带过去，但**不**替用户把栏重新展开。
  图标按 `icon_size = 16`、`pad = 3` 画：条目行高固定 22 点，**状态栏高度由行高
  定，图标放大不会把栏撑高**；16 + 上下各 3 正好顶满，左右收到 3 之后整块是
  22×22 的方形。12 号的字形笔画会落在半个像素上发虚，16 才是这套图标字体的整数
  栅格点（墨迹 14×10 个实心像素——codicon 的 clear-all 本身就是宽扁形，不填满
  方框，别拿"墨迹不是正方形"当尺寸没生效）。这两个字段是
  `cui_status_item_opts` 的通用项，传 0 时仍是 12 / 6，其它条目一点不变。
- 状态栏右侧的 `文件: 落盘/显示` 是**常显读数**，不跟串口的电源状态走：临时关闭
  串口只会让 `rawlog` 收尾（`file = NULL`、字节数定格），日志、面板都还在，读数
  凭什么消失。四个分支都要有交代：写失败（红字）→ 正在写（可定位文件）→ 开着却
  建不出文件（红字"无文件"）→ 已关闭（有文件就显示路径提示"已收尾保存"；一字节
  没收到、空文件按约定删掉时显示 `文件: 0/0 B` 并说明"未生成原始日志文件"）。
  别只留前三个分支：`a->serial` 一置空，最后一格就整条没了。
- 串口页的日志视图建的时候带 `desc.no_probe = true`：这份临时日志只有本进程的
  收包线程在写，**不要**再按 200 ms 去"探测外部追加"。那条探测是给"别的程序在
  追加"的查看器（日志页）准备的；不关的话，开着串口一个字节都不收，界面也会每
  200 ms 排一次文件探测、并在探测在飞时以 20 ms 的节奏醒来重绘（实测 0.47% 单核，
  关掉后 0.03%）。文件长度照常随 append 的完成项更新，状态栏不会漏数。
- 右键菜单的「展开查找结果」必须和正文 Ctrl+点击**走同一个组件入口**
  （`cui_logview_view_search_peek()`），锚点取最近匹配、不移动光标；可点与否
  用 `cui_logview_view_search_peek_ready()` 判断（栏没开/条件为空/没有命中都
  置灰）。不要在宿主里自己判定"有没有结果"，那会和组件内部的快照世代不一致。
  **"条件为空"要逐槽位看**（`lf_find_has_condition()`），不能只看
  `rules[active]`：输入框那一条之外，从历史勾出来的 tag 各占一个槽位，把当前
  条件勾成 tag 之后输入框本来就是空的——此时栏里挂着 `0/126`，展开/导航正该
  可用。只认 active 会让这一项在用户唯一想用它的时候置灰。
  它在菜单里的快捷键列写 `Ctrl+单击`：这个手势组合的是鼠标，不进 `cui_shortcut`，
  只在菜单里说明，别写成 `Ctrl+Click` 之类的英文或干脆留空。**日志页与串口页
  必须有这一项，且文案/图标/置灰条件一致**——两个页面的正文是同一个组件，
  用户不该在两个地方看到两套菜单。
- Peek 结果面板的三条几何约定（改任一条都要一起看）：
  1. **上沿和下沿都能拖**。下沿拖的是高度（top 不动），上沿拖的是 top（下沿钉住，
     高度由 `fixed_bottom - top` 反算），所以两处都要维护 `zone_user_offset`
     （面板 top 相对锚点行下沿的偏移，默认 0）。上沿的上界是锚点行下沿——再往下
     就等于"把面板从命中行上撕下来"，中间会出一条白带；缩小交给下沿。
  2. **正文里插入的空隙必须算到面板下沿**：`zone_top + zone_height - zone_y`。
     不是"高度 + 偏移"——上沿往上拖之后面板整体高于锚点行，按高度算会多留一条
     死白（面板底边和下一行正文之间）。这条在 `cui_logview_view.c` 的正文绘制里。
  3. **首行永远是当前命中那一行**：展开时 `result_center = false`（居中会让第一行
     变成命中上方半屏的上下文），`search_next()` 成功后也要把 `near_byte` 跟过去，
     否则 F3 之后正文跳到第 87 条、面板还停在 22。列表到底（`out->eof`）且末页
     不足一屏时，`lv_build_results` 把 top 贴到底边，别在面板下方留空带——拖高
     面板、跳到末尾附近的命中都走这条。
- 状态栏的 `行n, 列n` 一格可点击：把光标所在行**居中**（`cui_logview_view_reveal_center`），
  不动光标、不改选区，并退出跟随末尾 —— 跟随开着的话居中当帧就会被数据拽回底部。
  行列文字用 `cui_logview_view_caret_hint()`：光标滚出视口后那一格必须还在
  （离屏沿用上次算出的值），否则"把光标找回来"的入口正好在最需要它时消失。
  有选区时同一格追加 `(已选择N)`，N 是**原文字节数**——串口页与 `src/logview`
  必须用同一个单位，否则同一个选区在两个页面里显示两个数，复制上限就对不上了。
  用 `state.selection_bytes` 而不是自己算 `caret - anchor`：那个字段已经剪掉了
  选区**靠后那一端**连续的行尾 CR（CR 是零宽字素，End/拖到行尾会把它圈进选区，
  用户眼里没有这个字；`\r\r\n` 连着几个就剪几个）。只剪尾部：靠前那一端的 CR
  本来就不在范围里，多行选区中段的 CRLF 是真正的换行，照常计入。
  `cui_logview_view_copy` 用同一条规则剪贴板内容，状态栏的数字与复制出的字节数
  才对得上。
- 正文有焦点时只为**光标闪烁**出帧：光标是 1 秒周期、亮 65% 的硬闪，`draw` 收尾
  时算到下一个翻转点再预约唤醒（`fmod(cui_time, 1) < .65`，多给 20 ms 余量）。
  **不要改回每 100 ms 醒一次**：那是 10 fps 的整窗重绘，日志有几万行时每一帧都
  不便宜，宿主就永远醒着（实测 0.63% → 0.21% 单核）。
- 选区的两个端点都是**字节坐标**，行尾那个不可见的 CR 会被顺手圈进来，所以
  "选区 → 查询词"不能直接拿原文：`lv_find_open_selection` 走 `lf_query_text()`
  去两端空白、只取第一行再右截空白。逐行引擎没有跨行匹配，带着 `\r`/`\n`
  的查询必然 0 结果——这正是"选到行尾按 Ctrl+F 查不到"的根因。
- 正文绘制顺序里，**选区之后**还要补一层 `lv_find_selection_marks()`：选区整块
  不透明，会把压在下面的查找/同词标记全吃掉，看起来就像"选中就把结果删了"。
  补的那层只重描"与选区相交的那一段"，颜色是命中色 3:1 混进选区色（`lf_over`），
  两个信息同时可见；选区之外不受影响。
- 右侧滚动条（10 DIP）两条规则：① 一屏放得下时**不画滑块**（`lv_scrollbar_geometry`
  的 `scrollable` 为 false，结果面板看 `span`），只留轨道——满高的滑块和轨道一样
  长，整条糊成一块，看不出"没有可滚的东西"；轨道照画，右侧宽度不会跳。② 轨道、
  滑块、概览标记的右边界统一走 `lv_scrollbar_box()` **向下对齐到物理像素**，不要
  再写 `rect.w - pixel`：那样滑块比轨道窄一列，右边露出一条轨道色的缝，看着像
  "缺了一个像素"。③ 滑块的总长度和可见长度必须取自**同一份排版快照**
  （`s->size`，不是 `v->info.size`）：追加时 `info.size` 先涨、快照晚一两帧才
  跟上，拿新长度配旧快照会算出并不存在的溢出，滑块就随着每次追加闪一下。
- 页面级浮动（查找栏、Peek 层、悬停提示）的 z 从 `cui_internal.h` 的分带里取
  （`CUI__Z_CONTENT` / `_PEEK` / `_HOVER` / `_TIP` / `_FIND`），**不要写裸数字**：
  分带以 `CUI__Z_LAYER`（1000，弹出层与模态框的起点，按打开顺序递增）为界，
  越过它的数字会让抽屉再也盖不住浮动控件。丢的不只是外观——`cui__paint` 按 z
  排序后同一趟建命中表，那个控件连鼠标也一起抢走，"点抽屉外面关闭"随之失效。
- 日志页状态栏的 `N px` 可点击：向上弹一个 `cui_popover(..., .plain = true)`，
  里面只有一个 `cui_scrub`。`plain` 让浮层不画自己的面板（背景/边框/圆角/阴影），
  因为 scrub 本身带边框——套一层就是两层框，且浮层圆角半径更大，边上会露一圈。
  拖动的值放在页面里（`lv_page::font_draft`）而不是 `state.requested_size`：
  scrub 要一个活得比本帧久的 `float*`，`requested_size` 是排版完成后回写的只读结果。
  scrub 的区间必须和组件夹取区间一致（8..24），否则拖到 48 只生效到 24，像"拖不动"。
- 菜单的二级面板（`cui_menu_submenu`）是**嵌套弹出层**：子层在父层的构建过程里
  打开，`cui_popup.parent_layer` 记下父层 id。父层一收必须连带收子层（`cui__popup_shut`
  递归做这件事）——父层不画了，就再没人调用子层的 `begin`，留着 `open` 会在下次
  打开父层时"诈尸"。所以 `cui__popup_begin` 的两个关闭点（Esc、点外面）都走
  `cui__popup_shut`，**不要**直接写 `p->open = false`。
  子面板要贴父面板的**外缘**：锚点是那一行，而行的右缘还缩在面板内边距里，
  所以间距由 `cui__popup_begin_gap` 现算（面板右缘 + 6），别用默认的"行 + 6"，
  否则子面板会压住父面板的边框。
- 接收环形缓冲、待提交缓冲都有上限，溢出的数据必须计入**显示丢弃**统计，
  不能和"落盘失败"混为一谈：前者只是界面缺一段（文件完整），后者才是真丢。
- **后台标签必须推进视图 IO**：`cui_logview_view_append` 只提交任务，完成项由
  `draw` 里的 `lv_poll` 回收。标签页在后台不绘制时，32 个写槽会被"已完成但
  没取走"的任务占满，之后所有 append 都返回 `WOULD_BLOCK`，宿主只能丢显示
  数据 —— 这就是"多开时后台串口丢很多"的直接原因。所以
  `uartview_page_tick()` 每帧对**所有**已打开面板调 `cui_logview_view_pump()`，
  与它是不是前台标签无关。
- 串口打开后，波特率、数据位、停止位和校验位仍可实时调整。
- 实时配置失败时恢复上次成功值，避免 UI 与 DCB 状态不一致。
- 波特率既可从常用值里选，也可自定义输入：下拉末尾的「自定义…」或双击触发器进入编辑，回车校验后提交，失败时轻提示并回退到进入编辑前的值。提交设备失败时文本也一起退回，避免显示值与实际 DCB 不一致。
- Windows 串口注册表项是大小写敏感的 `PortName`。
- **重复打开同一个设备不是"错误"，走轻提示**（`uv_port_start` 里的 `uv_find_slot`
  分支）：`cui_toast` 说一句"串口已经打开 · COM3 已经在标签页里打开了"，状态栏
  一个字都不改。状态栏那条写的是设备怎么了（打不开、拔掉了），"你点重了"不属于
  这类；把它塞进状态栏还会顶掉真正有用的那一条。
- 串口描述使用宽字符 API 后转 UTF-8；不要用 ANSI 字符串直接交给 CUI。
- 只枚举 `DIGCF_PRESENT` 的活动设备；历史注册表项不代表设备存在。

### 串口页的文件拆分（按功能区）

- `src/uartview/` 是**一个导航模块一个目录**的第一个实例，后续加导航页照此办理：
  目录内按「窗口布局」与「功能分区」拆文件，文件名带 `uv_` 前缀，一个页签 / 一块
  界面一个文件。现在的划分见「目录职责」表里 `src/uartview/` 一行。
  `src/term/` 是第二个实例（文件少，按"职责"而不是"页签"拆：页面 / 文件系统 / 虚拟机）。
- **两个头**：`uartview.h` 是对外接口（`main.c` 只 include 它，页面生命周期、设备
  通知、配置联动这几个 `uartview_page_*` 函数）；`uartview_internal.h` 是内部头，
  只有同目录的 .c 能 include——`uv_port` / `uv_page` 结构、全部常量宏、跨文件的
  `extern` 静态表、以及**全部函数原型**都在这里。
- 原型集中在内部头的理由：拆开之后文件互相调用，C 不允许调用未声明的函数；每
  个 .c 各写一遍原型会在改签名时漏掉一处。新加的函数（哪怕只在一个文件里）只要
  跨文件可能被调，就把原型补进内部头；`static` 只留给确实只在本文件用的东西。
- **静态表跨文件时，`extern` 声明要写完整长度**：
  `extern const char *const k_data_bits[4];`。写成 `[]`（不完整类型）会让别的文件
  里的 `sizeof k_data_bits / sizeof k_data_bits[0]` 算成 0（C4034 警告，下拉项数变
  0，界面直接空掉）。长度写错不会悄悄过：与定义项数不一致时编译器报类型冲突。
  定义只留在原来那个 .c 里，别在头里写定义（会多重定义）。
- 新增 / 改名 / 删除 .c 时，**三处一起改**：`win32/CIMTools.vcxproj` 的
  `ClCompile`、`win32/CIMTools.vcxproj.filters`（`源文件\src\uartview` 与
  `头文件\src\uartview` 两个筛选器）、以及上面的目录职责表。`tools/build_app.sh`
  的源文件清单是从 vcxproj 抓的，漏了就是 `--check` 单文件能过、链接才报
  `LNK2019`（和 `cui/src` 按需裁剪同一个坑）。
- 拆分只搬代码、不改行为：`strip_static` 去掉跨文件函数的 `static`，其余一行不动。
  所以"某个函数在哪"按功能找——显示排版在 `uv_logview.c`，串口生命周期在
  `uv_port.c`，页面骨架在 `uartview.c`。

### 串口页的三段布局（接收日志 / 功能面板 / 状态栏）

- 三段自上而下：`cui_logview` 接收区、功能面板（`cui_tabs`：单条发送 / 多条发送 /
  输出日志 / Lua脚本 / 正则绘图，共 5 个页签，`fn_tab` 0..4）、底部状态栏。前两段的高度是**同一份比例**分出来的，状态栏固定高度不参与。
- **中段只属于一路具体的串口，首页没有它。** 每路串口各记一份比例与页签
  （`uv_port::fn_permille` / `uv_port::fn_tab`），互相独立；`uv_active_port()` 返回 NULL
  （停在「主页」标签）时，`uartview_page_draw()` 里**整块中段与分隔条都不建**，
  上段直接吃满状态栏以上的高度。不要为了"看起来完整"在首页画一块灰掉的发送区：
  首页没有"发给谁"这个对象，灰控件只会让人以为哪一步漏做了。
- 比例存 `uv_port::fn_permille`：**功能区占整个串口页高度的千分比**，
  `split = 1000 * 功能区 / 串口页总高度`，整数不记小数，0 = 收起（隐藏）。
  分母是**整页**（上半页 + 状态栏：`avail` 加上 `UV_STATUS_ID` 那一块的高度，
  两者在外层列里直接相接），不是"上半页"——窗口缩放时两个分母差一个常数，
  只有按整页算，"占页面的几成"这个数与用户看到的才对得上。
  上段用 **`CUI_PX` 定
  像素**、中段 `CUI_FILL` 吃剩下的，**不要用两个 `CUI_GROW` 分权重**：引擎会先给
  每个子项它的 `min_height`、剩下的才按权重分，权重比与实际像素差一个截距
  （实测 62% 的权重只画出 60% 的高度），拖起来就是"手到了、线还没到"。
- **比例落盘（`uart.fn_split`）只在三个时刻写**：松手（`sep_drag` 消失的那一帧）、
  拖到收起、以及展开的那一帧。拖动过程中每帧都会算出新值，**别每帧写盘**——
  setter 的"没变就不写"挡不住"确实在变"，一个拖拽就能把磁盘点亮上百次。
  千分比在 800 点高的页面上是 0.8 px 一档，拖动看不出台阶；**存比例而不是像素**，
  窗口拉大时功能区跟着按比例长，而不是停在某个绝对高度。
- 收起要写 **0**（不是保留原比例）：0 就是"隐藏"，于是"上次退出时收着"能被记住；
  内存里的 `fn_permille` 仍留着上次的比例，拖回来时先落到最小高度再按新手势走。
  新开一路串口时从配置取初值（`uv_slot_alloc`），0 则先收着，且
  `fn_permille` 补成 `CIM_CONFIG_FN_SPLIT_DEF`，否则展开那一帧要从 0 高度算钳位。
- 别的实例拖过**不会**推过来：分栏比例在 `state.json`（本机状态），不参与多开同步。
  以前有个 `uartview_page_apply_fn_split()` 专门做这件事，随拆分一起删了——
  `uv_page::sep_drag` 那个"本窗口正在拖时不跟"的判断也就没用了。
- 换法则是：想让两个窗口一起变的，放 `config.json`；只描述"本机这次"的，放
  `state.json`。分栏比例属于后者：两个窗口各看各的比例，拖谁的不影响另一个。
- `avail` 从**视口**算：`cui_viewport_size().y - stack.y - 状态栏高`（`stack.y` 是
  上半页容器 `UV_STACK_ID` 上一帧的 y，页面顶上若还有标签条已经被它扣掉；状态栏高
  取 `UV_STATUS_ID` 上一帧的 h，没有就按 28 兜底）。**不要拿 stack 自己的上一帧
  高度当 `avail`**：两段是像素定高，而像素高度在测量里就是子项的 `minc`
  （`CUI_SIZE_FIXED` 的 pref = minc = 值），于是 stack 的 `minc` 恰好等于上一帧
  两段之和。窗口缩小的那一帧，父列按 GROW 只肯给新高度，GROW 子项却被自己的
  `minc`（旧的大值）顶住 —— 这一列比页面高出一截，后面的状态栏整条被挤出窗口；
  下一帧再从被顶大的 stack 矩形算 `avail`，值又回到旧的大小，**永远退不回来**
  （实测缩到 900×560 后 stack 仍是 922 高、状态栏 y=922，面板与状态栏全在窗口外）。
  改成从视口算之后 `avail` 只取决于窗口本身，缩放当帧就收敛。
  也别用"上段 + 中段矩形相加"——展开/收起的那一帧中段还没画出来，会抖一下。
  首帧视口还没量到时用 `UV_MIN_TOP + UV_MIN_BOTTOM` 兜底一次。
- **两段都用像素定高，中段别用 `CUI_FILL`**（`.height = CUI_PX(fn_px)` + `.clip = true`）。
  中段不设 `min_height` 是对的，但只做到这一步不够：`CUI_FILL` 的子项收缩的**下限是
  它自己的最小内容高度**，而功能面板的最小内容高度比 `UV_MIN_BOTTOM` 大（输出日志那页
  = 页签 + 日志组件的工具条 + 列表的 80 点下限 ≈ 152）。拖到下限时中段缩不到
  `UV_MIN_BOTTOM`，这一列于是比容器高出一截——被顶出去的是同一列后面的**状态栏**，
  它整条掉到窗口外面（用户报的正是这个）。给像素高度 + `clip`：分给它多少就占多少，
  装不下的内容裁掉，状态栏永远在窗口里。
  `fn_px` 要用"`avail` - 夹过之后的 `top_px`"回算，不能直接用 `uv_fn_px_from_split()`
  的返回值：上段被 `min_height` 顶回去时，中段必须跟着让，否则又是同一列溢出。
- **`UV_MIN_BOTTOM` 要按内容算，别拍整数（现在是 156）**：页签 30 + 内容区内边距与
  间距 8 + 选项行 30 + 输入框一行 45 ≈ 113；「输出日志」那页要 页签 + 工具条 + 列表
  80 点下限 ≈ 152，是三个页签里最高的，所以取 156——拖到底时三个页签都还装得下工具条
  和一行内容，不会出现"按钮只剩半截"。这个数只是经验值（字体、缩放变了会漂），硬保证
  在上一段：像素定高 + clip。
  两个发送区的输入框都传 `cui_input_opts::min_height = -1`（"一行字 + 内边距"），
  面板才收得下来。改这个常量前先量一遍三个页签的控件行是不是都装得下：多条发送是
  "列表 + 固定设置栏"，设置栏那行有 30 点的按钮，比单条的 24 点复选框高；列表本身
  有滚动区，压矮了只是少显示几行，不会溢出。
- **收起**：往下压到最小高度（`max_top = avail - UV_MIN_BOTTOM`）之后还继续拖
  `UV_FOLD_SLACK`（28 点），就把整块中段收掉（`uv_port::fn_fold`），上段吃满；
  分隔条落在底边、画成 2 点强调色，当把手用。展开的判据是同一个数：线的位置回到
  `max_top` 以内就展开。"同一次拖拽里折回去"与"松手后重新抓把手"共用这一条——
  后者天然要往上拖够 `UV_MIN_BOTTOM` 才够得着 `max_top`，正是"得超过最小高度"。
- **拖拽用"抓取偏移"（`uv_page::sep_grab` = 按下时的 pointer - boundary），不要用
  "起点 + 累计位移"，也不要每帧拿指针绝对位置当高度**。位移法的问题是越界的那截
  会被永远吞掉：拖到底时手比线低 70 点，回到界内后线比手高 70 点，来回几次偏移
  就攒成"线离手很远"（实测拖三轮之后差半屏）。偏移法下越界只是把线夹在下限上，
  手一回界内立刻接着跟，怎么来回都不会攒误差。
- 拖拽期间**别用画布的 `pressed` 判断"还在拖"**：折叠时线会整条跳到最底下，指针
  早就不在带子上，`pressed` 一帧就没了，手势被丢掉之后重新抓会把当前高度当新起点，
  又是一份偏移。改成看 `cui_mouse_down(ui, CUI_MOUSE_LEFT)`，并在指针离开带子时
  仍然保持 `sep_hot`（线要一直是高亮的，否则拖到一半线就"熄"了）。
- **分隔条是覆盖层，不是布局里的一行**（`cui_overlay_canvas`，不要改回 `cui_split`
  或自绘 `cui_canvas`）：要求"1 点细线、悬停加粗、都不挤占上下布局"。占一行高度的话
  两段之间就有留白，加粗还会把两段挤开；`cui_split` 的拖拽带虽然绝对定位，但没挂
  `CUI_NF_OVERLAY`，在父节点里**先于**普通子节点绘制、也先登记命中，停靠空间的面板
  正文压掉带上半截（实测 9 点带子里 4 点抢不到），鼠标放上去抓不住。
  `cui_overlay_canvas` 用绝对节点 + `CUI_NF_OVERLAY`，排在最后一轮绘制/命中，既不占
  空间又压得住两侧窗格；它的绘制回调**不按自身矩形裁剪**，所以 2 点粗线能画到带外。
  抓取带 `UV_SEP_BAND`（9 点）以分界线为中心，收起时贴底（`band_y` 上收，否则一半
  伸进状态栏被它抢走命中）。
- 线该在的位置算出来之后，夹到 `UV_MIN_TOP .. avail - UV_MIN_BOTTOM`、再除以
  `avail` 写回 `split`。样式照侧栏那根：平时 1 点 BORDER，悬停转 ACCENT、加粗到
  2 点、光标换 `CUI_CURSOR_RESIZE_NS`——"这里能拖"不靠用户猜。线的 y 用 `floorf`
  对到整点，否则 1 点线糊成 2 行灰。
- 页签行是"左边页签 + 右边工具区"：页签套在 `CUI_GROW(1)` 的 `cui_row` 里吃掉
  剩余宽度，工具区是 `CUI_FIT` 的 row，靠右成组。以后要加的清屏/复制/更多都往
  那个 row 里排——**别塞进 `cui_tabs` 内部**，页签的宽度会被挤掉。现在里面是
  一个 `CUI_CODICON_CHROME_CLOSE` 图标按钮，动作与"拖到底"相同（收起中段）。
- 页签条走**紧凑**一档：`cui_tabs_opts` 新增了 `size` / `pad` / `gap` / `no_rule`
  （都默认关，老调用点零初始化即原样）。这里用 `.size = SM, .pad = 8, .gap = 2,
  .no_rule = true`——它上面不接日志区、下面就是内容区，那条下缘基线在这里只是
  凭空多一道灰线，还让标题条比正文更重。`no_rule` 只对下划线页签有效，胶囊页签
  本来就没有基线。
- 两个发送区的多行输入框都用 **`cui_input_opts::borderless = true`**：四周那道
  圆角边框会把输入区切成一张"卡片"，和上面的日志区、下面一排小控件都不搭。它只
  去掉边框与圆角（底色仍是 `SURFACE`），聚焦环在键盘操作时仍然画。
- **多行输入框的末尾空行只留一份**（`cui__edit_lines`）：折行本身已经为"以换行
  结尾"的文本给出了那一行（`start == len`），再补一行就多出一个幽灵空行 —— 插入
  符按 `cui__line_of` 落到"再下一行"，看起来就是回车之后光标掉到下一行下面去了。
  补行的条件是 `lines[n-1].start < len`。
- **多行输入框的滚动条是覆盖式的**（`cui_edit_state::bar_*`）：不占排版宽度、画在
  文字上层（`cui__paint_scrollable_edit` 里画，`cui__text_field` 里补间与预约唤醒）。
  **什么时候在场只由"滚动/拖动"决定**（`bar_open`）：滚过一次才开始显示，停手 0.9
  秒淡出；指针挪到条上**不会**把它叫出来——它压在右边缘那一列字上，一 hover 就冒头
  的话末行的字既点不着也选不中。已经在场时指针停在条上就一直留着（不因超时消失），
  指针离开才关。因此**它的命中带（右侧 12 点）只在 `bar_open` 时才先于
  `cui__edit_pointer` 处理**——不在场时这块区域必须还给文字，否则按下去是抓拇指而
  不是定位插入符。拖拽用"抓取偏移"（`bar_grab`），和分隔条那套一致：按在拇指哪一点
  就保住那一点。别把宽度从文本区里扣出去：扣了就会在滚动条出现/消失时重新折行，
  文字整段跳。
  另：`last_scroll` 只在 `scroll_y` **真的变了**时才记（滚轮、跟随插入符、拖拇指三
  条路），已经到顶/到底还接着搓不该把条子叫出来。
- **收藏卡**（`uart.favorites`）：主页设备卡片下面那层。星标把当前的一组参数
  （波特率 + 数据位 / 停止位 / 校验位；后两项存的是界面下标）存成一张卡，描述在
  以星标为锚点的气泡里填（`cui_popover`，回车即保存）。卡片版式照
  `cui_ai.c` 的 `cui_prompt_suggestions_ex`：去掉左侧图标，两行文字（描述 /
  `115200 · 8N1`），右上角 x（tip "删除"）。紧凑取值：卡片 `pad_x 8 / pad_y 3 /
  radius 8`、两行 `line_height 1.15` 且 `gap 0`（默认 1.45 的行框会把卡片撑到 56
  点高，纯留白比字还多）、网格 `gap 6 / min_column_width 180 / 最多 5 列`，x 用
  `cui_icon_button(..., .pad = 2)`（按「图标 + 2×pad」定成 18 见方，默认 24 太大）。
  - 卡片在滚动区里，**`no_lift = true`**：`cui_card` 悬停默认上浮 2 点，贴顶那张会
    被滚动区裁掉上边框（看起来像被切了一刀）。悬停反馈留给阴影与边框。
  - 每张卡在 `cui_card_begin` 之后 `cui_push_id(ui, cid)`、`cui_card_end` 之前
    `cui_pop_id`：x 的 id 是「图标 + 提示」，不隔开的话所有卡的 x 是同一个控件
    （实测点第一张的 x 会删掉最后一张）。
  - 高度：容器按上一帧矩形切两段（`UV_SETUP_PAGE_ID`），卡片区最多
    `UV_SETUP_CARD_H`，剩下的全给收藏区（`UV_FAV_MIN_H` 是它的下限），两段各带
    自己的滚动区。别用两个 `CUI_GROW` 分权重——引擎会先扣子项最小高度，实际像素
    与权重对不上。
  - 点卡片 = 载入参数（`uv_fav_apply`）并记下"载入的是哪一组"；打开串口**成功后**
    按参数（不是按下标）找回那张卡并 `cim_config_favorite_promote`，于是常用配置
    自然浮到最前。中间手改过参数就认不出、也不置顶——顺序不能骗人。
  - 气泡里的"保存/取消"**不能在气泡内部 `cui_popover_close`**：`cui_popover` 把
    自己的 id 压进了作用域，同一个字符串会算成另一个 id，气泡关不掉。做法是
    `uv_fav_dialog` 返回动作码，由调用点（星标的同一层作用域）关闭并发轻提示。
- **单条发送面板的状态存在 `state.json` 里**（`send.single`：text / append / hex /
  esc / rts / dtr，**没有 period_ms**），`uv_send_restore` 在分配槽位时铺回来，
  `uv_send_persist` 每帧推一次（`cim_config_set_send_single` 自己逐字节比对，
  变了才置 pending，配置模块去抖 0.6 秒再落盘）。它在状态文件里，所以多开时
  两个窗口各记各的草稿。**定时/循环的开关不存**：一启动就往串口上自动发数据
  不是用户想要的。
- **多条发送的指令条存在 `state.json` 里**（`send.multi.items[]`：text / note /
  enc / append / on），顺序即数组顺序；**它属于本机状态**，多开时各摆各的，别的
  实例改了这边不会跟着变。周期是**一份**：`send.multi.period_ms`（state.json）是
  唯一落盘的地方，内存里的 `cim_send_state.period_ms` 是镜像；在单条页签改周期也
  写同一个文件。设置栏每帧只调 `cim_config_set_send_period`，别顺手把整张表写一遍。
- **RTS/DTR 在每次打开串口（含临时关掉再接回、拔插后自动重连）后从串口读回来**：
  `win_serial_read_rts/read_dtr` 读 DCB 的 `fRtsControl`/`fDtrControl`。以前是反
  过来的——把界面记着的值硬写进线路，等于用上次的界面状态盖掉设备现在的状态；
  现在界面上的勾永远等于"线路现在是什么样"。配置里的 rts/dtr 只在串口关着的时候
  有意义，打开一次就会被真实电平覆盖。
- **选项行的小控件统一 24 点高**（`UV_ROW_CTRL_H`）：周期输入框 `.height = 24`、
  追加下拉也吃同一个 `cui_compact_select_opts::height`、发送按钮 `UV_SEND_BTN_H =
  24`。每种控件默认各按自己的 size 取高度（SM 是 30，勾选框一行 24），不逐个压过
  就会高高低低差几点，"齐平"是压出来的，不是 size 选出来的。
- 勾选框的图标与文字之间默认 10 点（`cui_check_opts::gap` 可改），在塞满小控件的
  一行里太松：Hex/Esc 传 `UV_CHECK_GAP = 3`。只改这两个，别全局改默认值——表单
  里的勾选框留 10 点才不像"文字贴着框"。
- `cui_card_opts` 新增 `radius`（0 用主题的 `radius_surface`，紧凑网格传 8）与
  `no_lift`（悬停时不上浮：贴住滚动区顶端时那 2 点会被裁成一条硬切口）。
  `cui_button_opts` 新增 `pad`：纯图标按钮按「图标 + 2×pad」定宽高（不传仍是控件
  高度，默认 24），`cui_icon_button(..., .pad = 2)` 就是 18 见方的 x。
- **底部状态栏与左侧导航条同一个底色**（`cui_surface_sidebar(ui)`，背景向强调色
  偏 8%）：两块在窗口左缘/下缘接成一条，各写各的混合比例迟早会漂。侧栏面板与
  两个页面的状态栏都调这一个函数，别再出现第二份 `cui_mix(BACKGROUND, ACCENT,
  0.08f)`。
- 发送选项（Hex/Esc/追加/定时/周期/RTS/DTR）是**每一路串口一份**，跟着面板走；
  切标签就是切那一路的发送习惯，不做全局设置。
- 编码顺序固定：先按 Hex/Esc/原文得到字节，**再**追加 CRLF/LF/CR。所以
  `uv_encode` 的缓冲要给它留 2 字节（`cap - 2`），别等追加时才发现越界。
  Hex 与 Esc 互斥（同时勾上没法解释"十六进制串里的 `\r`"），勾一个就取消另一个。
- **Esc 转义照参考实现（NoteSerial `coding/escape.c`）**：`\r \n \t \b \f \v \a
  \\ \' \"`、八进制 `\0..\377`（1~3 位，超过报错）、`\xHH`、`\uXXXX` / `\UXXXXXXXX`
  （码位按**大端** UTF-16/32 落字节，不是 UTF-8）、反斜杠 + 换行 = 续行。
  **不认识的转义当场报错并指出第几个字符**，不要"原样发出去"：悄悄发一个 `q`
  出去，等设备不响应才回头查，比拦下来难查得多。末尾孤零零一个 `\` 不算错。
- **定时/循环发送在"按下去"那一下要校验周期**（`uv_period_accept`）：空或 0 落成
  1000 并回写输入框，越界（10–600000）直接拒绝、勾不上去，面板里的发送反馈说明
  范围（`uv_note`，不走窗口状态栏）。
  跑起来之后周期输入框 `read_only`（换节奏先停、改、再开）——这是参考实现的
  规矩，也让"下一次是几毫秒后"不会在计时中途被改掉。
  `uartview_page_tick()` 里读周期用的是宽容的 `uv_period_ms`（越界夹取），因为
  用户可能正打到一半，不能因此停掉发送。
- **定时/循环发送失败就停**：`uv_send` / `uv_send_multi_next` 返回 false（编码报错、
  内容为空、写失败）时清掉开关，面板里的反馈说一句"已停止"。不然同一个错误会按
  周期无限刷。
- **发送的反馈显示在功能面板的 `Tx:` 后面**（`uv_port::io_note` / `io_note_until`，
  3.6 秒后自己退场），**不上窗口底部的状态栏**：状态栏那条是"设备/窗口怎么了"
  （打开、断开、切参数），全窗口共用一句；一个窗口能同时开好几路串口，发送是
  **这一路**的动作，混进公共那条之后切个页签就分不清是谁发的。`uv_note()` 负责
  写，`uv_note_shown()` 只在绘制时读；到期由 `uartview_page_tick()` 清空并预约
  那一刻的帧，否则这句话会一直挂到下次鼠标动。
- **面板上的每个操作都走 `uv_note`，一条都不许上状态栏**：编码转换、追加、定时/
  循环开关、周期校验、RTS/DTR 置位（"RTS 已置 1"）、发送成功/失败。它们都是"这
  一路刚做了什么"，和 `Tx:` 是同一类话，放在同一格里才对得上。状态栏只留设备级
  事件（打开/关闭/切参数/拔插）与日志操作（复制、查找、滚动）。
- **RTS/DTR 的反馈别图省事用 `uv_msg_at(p, a->slot, …)`**：它看起来"带 slot、只
  对当前页签有效"，但落点仍是全窗口状态栏那条 `<p->message>`，切个页签就变成别人
  的提示，正是上面要避免的。
- `Tx:` 只在 `win_serial_write` 真正成功后才累加，值是**实际写出的字节数**
  （含追加的换行）；编码失败、串口已关都不加。
- 选项行只有一行，**不设 `.wrap`**：中间那一块（`Tx:` + 发送反馈）用 `CUI_GROW(1)`
  撑开、`CUI_JUSTIFY_CENTER` 整组居中，左边的"编码/追加/定时"与右边的"RTS/DTR/
  发送"就被挤到两端。想要"读数居中、两组各靠一边"就这么写，别用两边各塞一个
  `cui_spacer`——那样读数会随左右控件长短漂。
- 「追加」用面板里的紧凑下拉 **`cui_compact_select`**（`widget/cui_status_ext.c`，
  与 `cui_status_bar_select` 共用弹出列表内核 `cui__select_menu`）：26 点高、
  `SURFACE` 底 + 1 点边、5 点圆角、`text_sm` 的字，标签与值在同一个框里。别用
  `cui_select`（36 点，会把整行撑高），也别再用状态栏那格（18 点的内联样式，
  在面板里显得比正文还轻）。
- **下拉列表必须套滚动框**（`cui__select_menu` 里已经套好，别再拆掉）：浮层只把面板
  夹到 `max_h = 420`，**不裁剪子节点**——项数一多（波特率 17 档 + 「自定义…」）多出来
  的行会直接画到面板外面，状态栏那格就变成"列表压在字上"。滚动框同时提供裁剪和右缘
  滚动条；最大高度取整行数（12×24 + 11×2 = 310），底边才不会挂半行。滚动条按"最近
  有活动"淡出，所以列表打开时要 `last_activity = ui->time` 让条淡入一次、指针停在
  列表里时把它钉住；键盘上下移动时按 `nav->highlight` 对应行的 `prev_rect` 调整
  `scroll_state.ty` 把高亮带进视野——被裁掉的"选中"等于没有选中。
- **周期输入框只收数字**（`cui_input_opts::digits_only`）：过滤做在编辑内核的
  `cui__edit_replace_selection` 里，键入、粘贴、输入法上屏一次覆盖；全被滤掉时
  连撤销点都不压。内边距另给了 `pad_x`（默认 12 太宽，"1000 ms" 中间会空一大截）。
- **Hex 勾选框同时是一次转换**：勾上把输入框文本按字节换成 `41 42`，取消换回
  文本；转不了（太长、不是合法十六进制、字节不可打印）就 `cui_toast` 报错并
  保持原状——勾选框读的是 `hex_send`，没改它界面自己就退回去了。转换前先用
  `uv_text_looks_hex()` 看一眼：输入框里已经是一串十六进制（"41 42"）就只开关，
  不再二次转换，否则用户手打的字节会被改成 "34 31 20 34 32"。
- 发送按钮是 `cui_status_button`（不是 `cui_icon_button`）：点下 → `CUI_STATUS_BUSY`
  转圈 → 到点回 `CUI_STATUS_IDLE`。**写串口是同步的、几毫秒就返回**，所以忙碌时长
  不能取"写没写完"，要自己给一个最短可见时长（`UV_SEND_BUSY_MS`），到期由
  `uartview_page_tick()` 收回并 `cui_request_wakeup()` 预约——否则帧循环一睡，按钮
  会一直停在"发送中"直到下次鼠标动。忙碌期间再点无效（该函数只在 IDLE 下返回
  true），不用额外加锁。**忙碌期只换图标**（转圈的环），文字仍写"发送"
  （`.busy_label = "发送"`）：换字会让按钮变宽、整行跟着跳，而且"发送中"三个字
  也不比一个转圈说得更清楚。高度用 `cui_status_button_opts::height` 单独压到
  28 点，和这一行的小控件齐平（`size = SM` 是 30，差 2 点肉眼看得出来）。
- 定时发送与循环发送的计时在 `uartview_page_tick()` 里，**不在绘制里**：
  切到日志页、面板不画了照样在发。到期比较用 `GetTickCount64()`，末尾按最近的
  到期时间调 `cui_request_wakeup()`（5ms 起、1s 封顶）——帧循环静止时会阻塞等
  事件，不预约唤醒就再也不会跳秒。串口关掉时只清 `next_*_tick`，**不清开关**，
  重新打开就接着按原设置发。
- `Ctrl+Enter` 发送只在焦点真在那个输入框时认（`cui_focused_id` 比对 id）：
  输入框里的回车是换行，别让在别处按的 Ctrl+Enter 也甩一条出去。它和发送按钮
  走同一个入口 `uv_send_now()`，所以两条路都会转那一圈。

### 折线图组件（widget/cui_line_plot）

`widget/cui_line_plot.c/.h`：可追加数据的多系列折线图，串口页「正则绘图」在用。
**改这个组件前先读完这一节**——它有过三次"看起来像玄学"的绘制问题，根因都不在数据。

**能力一览**

- 多系列（≤ `CUI_LINE_PLOT_MAX_SERIES` = 8）：`cui_line_plot_append` 一次追加一个点，
  `values[0..series_count)` 是各系列在该点的值；非有限值存 NAN，折线在此断开（缺测）。
- **默认不丢历史**：缓冲按需扩容，全部历史保留；`cui_line_plot_set_limit` 才是可选的
  环形内存封顶（满后丢最旧，`base` 记已丢点数）。长期采集靠导出 CSV 归档，不要习惯性
  加 limit。
- 两种 X 轴：`CUI_LINE_PLOT_X_INDEX`（一条数据一个 t 步）、`CUI_LINE_PLOT_X_TIME`
  （按时间戳规划，**允许不等间隔**；`append_ts` 传绝对时间戳，epoch 秒会画成
  `HH:MM:SS` 时钟刻度）。
- 视图用**绝对 X 坐标**：自动滚动关闭后追加新点视图与刻度都冻结；拖动以按下时的绝对
  坐标为锚点，越界夹在数据范围内，不会拖出空白区。
- Y 轴按可视窗口内全部系列的峰峰值自适应（7% 余量）；左上角「锁定Y轴」开关冻结当前
  那一档刻度。
- 交互沿用 `cui_candlestick`：滚轮以指针为中心缩放、拖动（或 Shift+滚轮）平移、
  Left/Right/Home/End 移十字线、`+/-` 缩放、`0` 显示全部。
- `cui_line_plot_export_csv()` 把**全部保留数据**写成 UTF-8（带 BOM，Excel 直接打开）
  表格：X 列 + 可选 label 列 + 各系列列，NAN 写空单元格。

**头部布局（顺序是用户定的，别改）**

```text
[锁定Y轴]  [ΔX / ΔY 读数]  <spacer>  [图例…]  [导出CSV]  [自定义 actions…]  [自动滚动]
```

- 图例在自定义按钮**左边**，「自动滚动」永远在**最右边**——用户明确要求"按钮在自动滚动
  的最边，图表的曲线说明在新增按钮的左边"。改顺序等于违背需求。
- 「ΔX / ΔY 读数」在「锁定Y轴」**后面**（左上角），显示当前画布可见区间大小：
  `ΔX: %d`（Index 模式取整）；Time 模式 `ΔX: <秒> s`（最多两位小数、去掉尾随 0）；
  后面跟 `  ΔY: <yhi-ylo>`（用 `opts.format` 格式化）。它跟着缩放/锁定/自动缩放实时变化，
  用 `cui_text(.size=11, TEXT_SECONDARY, nowrap)` 单行绘制（不参与点击；不要加 `###`）。
- 自定义按钮走 `opts.actions` / `action_count` / `action_disabled`（上限
  `CUI_LINE_PLOT_MAX_ACTIONS` = 4），点击结果按位写进 `result.action_clicked`
  （`1u << i`）。**按钮 id 用 `cui_push_id(ui, "actions")` + `cui_push_id_int(ui, i)`**：
  多个实例同帧绘制时 id 撞车会互相吞点击。
- 组件自带的「导出CSV」用 `opts.no_export` 隐藏（正则绘图就是这么做的：它自己用
  `actions` 传「导出CSV / 清空画布」，因为导出要弹保存框、默认值带时间戳，组件内做不了）。

**折线绘制：自绘胶囊光栅器（关键）**

折线**不走 `cui_draw_polyline`**，走本文件里的 `lp_rast_polyline`。原因（用户截图报的是
"斜率高的线段看起来变成虚线"）：

- `cui_draw_polyline` 把折线展开成"每顶点法线均值"的三角带。尖峰/尖谷处相邻线段近乎
  反向，两条法线的均值长度趋近 0，而它的斜接公式用 `1/d2`（`d2` 是均值长度的平方）并
  只把 `1/d2` 夹到 25 —— 夹完再乘一个本来就接近 0 的均值，外扩量仍然接近 0，**拐点处
  截面被捏成零**，陡峭线段就断成一节一节的虚线。
- 现在每条线段视作**圆头胶囊笔刷**（到线段距离 ≤ 线宽/2 即在笔刷内），相邻线段共享
  端点、圆头在拐点自然融合，180° 折返也不会缺口或斜接拉长；胶囊平移不变，**线宽严格
  恒定**。
- 覆盖率缓冲取 **max（并集）**而不是叠加，重叠线段不会重复变深；最后按物理像素交给
  `cui_draw_pixel_samples`（公开 API：主体像素实色、边缘按覆盖率线性过渡）。颜色用
  主题令牌/系列色原值，覆盖率只乘 alpha。
- 像素坐标按 `cui_dpi_scale` 换算成物理像素，与裁剪区一致；覆盖率缓冲用
  `cui__frame_alloc`（帧内内存，不 malloc），超过约 8M 像素直接不画折线（保护帧内存）。

**为什么覆盖率不能只靠固定网格子采样（第二个坑）**

第一版用 4×4 子采样，结果用户报"小角度的斜线粗细不均、有点糊"。根因：固定网格把覆盖率
**量化成 0.25 级台阶**，斜率一变相邻像素就整档跳变，视觉上就是忽粗忽细。

现在的做法分两段：

- **线段中段**（像素完整落在两端垂面之间）用**解析覆盖率**：把像素看作单位正方形，算它
  与"半宽 radius 的无限长条带"的面积交集。像素在法线方向的投影是两个独立均匀分布之和
  `U[-a,a] + U[-b,b]`（`a=|nx|/2`、`b=|ny|/2`），其 CDF 是分段二次函数
  （`lp_sum_cdf`），覆盖率随斜率**连续**变化，与斜率无关。
- **端帽/拐点**那少量像素用 8×8 子采样求圆头胶囊的精确覆盖率（`LP_CAP_SS`）。

两条路径都写进同一张覆盖率缓冲取 max。**别退回"整条线统一子采样"**：要么台阶回来，
要么采样数翻倍拖慢每帧。

**右侧 Y 轴宽度与对齐（别再用 ylo/yhi 格式串量宽）**

- 轴宽 = `lp_axis_tick_width()`（按 `cui__nice_range` 实际刻度值测出的最宽文字）+
  `LP_AXIS_GAP`（8），**不再用 `ylo`/`yhi` 的格式串量宽**：那两个值带 7% 余量、小数位长，
  比取整后的刻度（`14`/`13.5`）宽很多，加上原来的 `+22` 最少 `36` 下限，会在右侧凭空
  多出二三十像素空白（用户报的"右边 Y 轴刻度右侧还有很大空白"）。
- 刻度文字用 `CUI__AT_RIGHT` 画在 `r.x + r.w`（组件右边界），右对齐后所有刻度右缘都贴边，
  与绘图区贴左边界（`plot.x = r.x`，左 pad 0）对称。改回左对齐 + 固定偏移会把空白带回来。
- 悬停的水平读数标签（深色圆角方块）同样右对齐到 `r.x + r.w - tw`，保证不越过组件右边界
  （轴宽收紧后它可能比轴还宽，允许向左压进绘图区一点，但不能溢出组件）。
- `st->axis_w` 在 `cui_line_plot_ex` 布局阶段用 `rr`（上一帧画布矩形）算；`plot_h` 只取
  `rr.h - 4 - LP_AXIS_H`（不要与已有变量重名，函数里已有 `plot_h`）。

**样本圆圈与十字线吸附**

- 点间距 `cw >= 8px` 才画空心样本圆圈（`lp_marker_radius`，随点间距增大、有上限，缩小
  后隐藏）；画法是 `lp_draw_disc` 外圈系列色 + 内圈背景色，内圆半径 = 外半径 −
  `LP_LINE_W`。
- **圆圈描边与折线用同一个线宽常量 `LP_LINE_W`**：用户明确反馈过"圆圈画得太粗了，要和
  线条的粗细一致"。改线宽只改这一个常量，两处一起变。
- 十字线吸附：指针与某个圆心的**二维距离 ≤ 圆半径 + 5px** 时吸附到该点 —— 竖/横准线与
  右侧 Y 读数都对齐圆心、气泡跟随该点，该圆点画成**实心**。不在圆圈附近时仍按 X 方向
  更近的一侧样本定位（`lp_upper_bound - 1` 再与右邻比距离），避免准线永远偏左。
- 吸附到的实心圆**必须画在十字线之后**（绘制函数末尾单独画）：画在准线之前会被准线
  从圆心切过去，看着像圆被压暗。空心圆阶段要跳过这一个点（`p->hover_s == s &&
  p->hover == i0 + k` 时 `continue`），否则实心圆底下还会透出一个空心圈。

**X 自动缩放（`auto_fit`）**

- 默认**自动滚动 + X 自动缩放**同时开启：视图跨度等于全部数据范围，所有波形铺满画布，
  追加新数据时自动扩展跨度、右缘跟随最新。
- 手动滚轮 / 键盘 `+/-` / `0` 放大后 `auto_fit` 关闭；**缩放到最小**（跨度达到全部数据
  范围）且「自动滚动」仍开着、点数未超上限时重新开启，把所有波形呈现在画布中。
- 关闭「自动滚动」→ 视图冻结、`auto_fit` 一并关闭；重新打开时若已处于最小缩放且未超
  上限则恢复。手动把视图拖离右缘也会关掉自动滚动（随之关 `auto_fit`）。
- **有数据量上限**：默认 `CUI_LINE_PLOT_AUTO_FIT_MAX` = 10000，可用 `opts.auto_fit_limit`
  覆盖。超上限后不再开启自动缩放，退回默认滚动窗口（index 为 plot 宽/9，time 为 10 秒）
  自动滚动，避免每帧渲染全部数据；超上限后即使缩到最小也不再自动开。
- `result.auto_fit` 反映本帧结束后的状态。

**需求记录（按时间）**

1. 串口功能区新增「正则绘图」页，PCRE2 匹配日志取捕获组数值绘图，X 轴 index/time。
2. 折线陡峭段变虚线 → 不用 CUI 底层折线，自绘一个"不粗细不均、不连续"的光栅器
   （可借鉴 `cui_logview` 标注虚线的像素级画法）。
3. 小角度斜线粗细不均、发糊 → 中段解析覆盖率 + 端帽 8×8 子采样。
4. 十字线在数据圆圈附近自动定位到该圆圈，悬浮时圆圈变实心。
5. 圆圈描边与折线同粗（`LP_LINE_W`）。
6. plot 头部加「导出CSV」「清空画布」；**图例在按钮左、自动滚动在最右**。
7. 未手动缩放 X 时默认自动滚动 + X 自动缩放铺满全部波形；缩到最小且自动滚动开着则
   开启自动缩放；自动缩放有数据量上限，超限不再开启。
8. 右侧 Y 轴刻度右边不能留大块空白：刻度右对齐贴组件右边界（与绘图区贴左边界等 pad），
   轴宽只按"实际要画的刻度文字"算，不多留。
9. 头部左上角「锁定Y轴」后面显示画布当前区间大小：`ΔX: %d`，Time 模式带时间单位、最多
   两位小数；同时显示 `ΔY`（当前 Y 轴显示跨度）。

**验证**

```bash
cmd.exe //c "widget\\tests\\build_line_plot.bat run"   # 编 + 跑 test_line_plot --selftest
```

当前 **134 项断言全过**（含组件缩放、环形回绕冻结、拖动边界、历史不丢、时间戳不等间隔、
CSV 导出、`ΔX/ΔY` 读数格式、`test_x_auto_fit` 的默认铺满/放大关闭/最小恢复/追加扩展/
关自动滚动冻结/上限回退）。**改了默认窗口或缩放语义就要同步改用例里的旧假设**，否则自测会以"期望值过期"
的方式红一片。`--selftest` 的退出码 = 失败数。

### 串口页「正则绘图」页签（src/uartview/uv_regexplot.c）

功能面板第 5 个页签（`fn_tab` 0..4，页签表在 `uv_layout.c`）。上排水平依次是
**正则输入（`cui_select_input`，下拉是历史）→ 设置 → 运行/停止**；下排是 `cui_line_plot`，
点「设置」时换成同样占满下排的设置面板（与 plot 同一块空间）。**运行期间输入、历史、
设置全部禁用**（`.disabled = rp->running`）。

设置面板从上到下：
- 顶部第一行：正则测试（i/m/s 开关 + "i 忽略大小写 · m 多行 · s 点匹配换行"）→ 虚线分隔 →
  「常用示例」三个小按钮（正整数 `(\d+)`、整数 `(-?\d+)`、浮点数 `(-?\d+(?:\.\d+)?)`——
  点击经 `cui_select_input_insert()` **插入到顶部正则输入框的光标位置**；若正则框里有选中
  文本（anchor≠cursor）则直接替换选区；插入后光标落在新内容末尾并聚焦输入框，置
  `rp->dirty = true`；缓冲区放不下则弹 toast 且不改；文案保持 `\d` 写法，别改成 `[0-9]`）
  → spacer →
  右端 **X 轴 Index/Time 开关**（占原来"输入正则后在此测试"的位置；模式说明不再写行内文字，
  改用 `cui_tooltip` 悬停 TIP："Index：按匹配到的样本序号（等间隔）；Time：按每行到达时的
  本地时间（可不等间隔）"）。
- 测试文本编辑器（`cui_code_editor`，默认 **3 行**高度 `.height = 80.0f`：字号 12、行高
  `round(12*1.6)=19`，3 行 57 + 上下 inset 6×2 + 边框 2 ≈ 71；`cui_editor.c` 里 `min_h = 80`
  是下限，视图高 80-2-12 = 66 正好完整显示 3 行、第 4 行需滚动——别写小于 80 的值以为能更矮）
  → 错误/匹配状态行（"正则无效…" / "没有捕获组…" / "没有匹配" / "匹配 N 处" + 前 6 条匹配）
  → 捕获组启用/名称/单位。
- X 轴开关的 TIP 走 `cui_toggle_group_opts::tooltip`（在 CUI 公开结构末尾新增的字段）：
  `cui_toggle_group` 的组节点本身不可 hover，`cui_tooltip()` 挂在组 id 上不会弹；实现是在
  `cui_actions.c` 的逐项循环里把 `ui->last_id = iid` 后调 `cui_tooltip(ui, o->tooltip)`（同
  `icon_only` 标签提示的锚法）。别把 `cui_tooltip` 放到 `cui_toggle_group()` 调用之后。

**数据从哪来（别接错地方）**

`uv_port_drain` 把串口**原始接收字节**先喂给 `uv_rp_feed`，位置在**显示格式化与 Lua 接管
之前** —— 所以正则匹配的是设备原始行，不带界面时间戳、也不受 HEX 显示影响。按 `\r` /
`\n` 切行，每行用 PCRE2 匹配一次（**只取第一个匹配**），每个启用的捕获组把子串按
`strtod` 规则解析成一个样本点；非数值/未参与的组存 NAN（该系列在此断开）。一行里**一个
有限数值都没有就不占样本**。半行超过 `UV_RP_LINE_IDLE_MS`（250 ms）没后续字节就当一行
结束，否则不带换行的设备输出永远进不了图。

**编译与测试在 tick，不在 draw**

`uv_rp_tick`（由 `uartview_page_tick` 每帧调用，与页面是否可见无关）负责：pattern/flags
变了才重编一次、设置面板开着时按测试文本重算高亮与匹配结果、处理「运行」按钮的
`pending_start`、超时冲刷半行。draw 只读快照 —— 绘制路径上**没有 `pcre2_compile` 这类
创建型调用**，输入时也不会逐键编译卡界面。

**运行时的校验顺序**（`rp_try_start`，任何一步不过就展开设置面板 + toast，不启动）

空正则 → 正则无效 → 没有捕获组 → 一个组都没启用。启动成功后按启用的组
`cui_line_plot_init_ex` 建图、`set_limit(UV_RP_MAX_POINTS)`（10 万点），并把当前设置
写回历史（MRU 置顶）。

**历史持久化**：`state.json` 的 `uart.regex_plot`，最多 `CIM_CONFIG_RP_HISTORY_MAX` = 16 条，
每条存正则、X 轴模式、flags 与各组的启用/名称/单位。属**本机状态**，不参与多开同步。

**头部两个自定义按钮**

- 「导出CSV」：弹系统保存框，默认名 `regex_plot_YYYYMMDD_HHMMSS.csv`，用户没敲扩展名
  时自动补 `.csv`，成功后 toast 显示路径。
- 「清空画布」：`cui_line_plot_clear` + 计数与半行缓冲归零；**运行中继续采集**，不停止
  匹配。
- 无数据时两个按钮都禁用（`action_disabled`）；组件自带的导出用 `.no_export = true`
  隐藏，避免出现两个「导出CSV」。

**这一页的坑**

- `UV_RP_MAX_GROUPS` 必须等于 `CUI_LINE_PLOT_MAX_SERIES`（文件里有 `typedef char
  uv_rp_assert_series[...]` 静态断言），否则数组越界。改任一边都要看这个断言。
- pcre2 指针在 `uv_regexplot.h` 里留成 `void*`，免得内部头把 `pcre2.h` 带到每个页面文件
  里。
- 图表 `set_limit(UV_RP_MAX_POINTS)` 是 10 万点，但组件的 **X 自动缩放上限默认 1 万点**：
  采到 1 万点以上自动缩放会关掉、退回默认滚动窗口，这是组件的有意设计（避免每帧渲染
  全部数据），不是 bug。

### HTTP 接口调试页（src/httpview）

- 导航第四项：长名「HTTP接口调试」、短名「HTTP」，图标 `CUI_ICON_GLOBE`。接线五处都在
  `src/main.c`：`k_nav`、`nav_index`、`page_id`、`draw_page()` 路由、create/destroy；主循环
  每帧无条件调 `httpview_page_tick(ui, s.http)`（驱动 httpx 完成队列，与页面是否可见无关）。
- 文件按功能区拆：`hv_page.c`（页面骨架、`cui_doc_tabs` 标签、槽位生命周期、httpx 回调入口）、
  `hv_home.c`（首页 API Explorer + 收藏管理 + 空状态）、`hv_request.c`（上段请求栏/收藏星标 +
  中段六个参数页签 + 发送/取消）、`hv_response.c`（下段响应 Body/Headers/Content/Frame、自动格式
  检测与查看器、状态行）、`hv_ws.c`（WebSocket 握手参数、事件回调、消息列表与 Frame/Body 绘制）、
  `hv_store.c`（`hv_spec` 生命周期 + `request.json` 读写 + v1 迁移）、
  `hv_common.c`（Base64、查询参数追加、文件读取/大小查询、字节格式化、标签/收藏名推导）。
  对外只 `httpview.h`，内部共享
  `httpview_internal.h`（与 `uartview` 同一套拆分约定）。
- 标签页：`cui_doc_tabs` 固定首页（`no_close`，标题带 `##http.home`）+ 每个请求页一个槽位
  （`HV_MAX_TABS = 12`，标题：已收藏命名时显示收藏名称、否则 `方法 host/path`，后接 `##r<id>`，tooltip 为完整 URL），末尾 `+` 新建空白
  请求页。关闭标签时若请求在途：`httpx_cancel` 后把槽位标记 `used=false; closing=true; pending=true`，
  **不复用**直到 httpx 回调到达（回调里见 `closing/!used` 只清标记），否则回调的 `user` 会悬垂；
  页面销毁时先 `httpx_client_free`（未回调请求被静默丢弃）再释放所有槽位/纹理。
- 请求页三段：上 = `cui_request_bar`（loading 时变 Cancel，URL 输入框 Enter 也触发发送）+ 收藏
  星标按钮（`CUI_ICON_BOOKMARK`，已有 `fav_id` 时高亮；点击与串口页收藏一致弹出命名气泡
  `cui_popover`：已有收藏预填当前名、新收藏留空，`cui_input` 自动聚焦，回车/「保存」保存、
  「取消」或点外部关闭；保存后以用户输入为 `name`、host 为 tag 写入收藏并立即更新 `fav_id`，
  doc_tabs 标题随之显示收藏名称；输入框 id 带打开代数 `fav_dlg_gen`——CUI 的 `autofocus`
  只在控件首次建立状态时生效，每次重开弹层换新 id 才能再次自动聚焦）；中 = `cui_tabs`
  `Params / Authorization / Headers / Body / Options / Content`（固定 40% 页高、内部滚动；
  Params/Headers 用 `cui_kv_editor`，Authorization 按类型切换 Bearer Token / Basic 用户名密码 /
  API Key 键值+位置，Options 开关跟随重定向/校验 TLS + 总超时输入，Content 用只读代码编辑器显示
  原始 HTTP/1.1 请求包：请求行 + Host/User-Agent/Accept + 用户头/认证/自动 Content-Type/
  Content-Length + 空行 + 请求体，由 `hv_req_build_wire` 与发送共用同一份线格式拆解，用户已写
  Host/User-Agent/Accept/Content-Length 时不再重复列默认值）。**Body 页签对齐 Postman**：顶部
  `cui_radio` 一行六种类型 `none / form-data / x-www-form-urlencoded / raw / binary / GraphQL`：
  - `none`：不发送请求体（POST/PUT/PATCH 时仍显式空体 `Content-Length: 0`）；
  - `form-data`：`cui_kv_editor` 字段列表（`HV_MAX_BODY_FIELDS=16`，勾选且字段名非空才发送），
    发送时生成 `multipart/form-data; boundary=----CIMToolsFormBoundary7MA4YWxkTrZu0gW`（固定
    boundary 保证 Content 预览与实发一致，字段名引号/反斜杠转义）；
  - `x-www-form-urlencoded`：同样用 `cui_kv_editor` 字段列表，`key=value&…` 且 key/value 做
    百分号编码（非 unreserved 字节 `%HH`）；
  - `raw`：格式下拉 `Text/JSON/XML/HTML/JavaScript`（`raw_lang`）决定 `cui_code_editor` 高亮
    语言、占位符与默认 Content-Type（`text/plain; charset=utf-8` / `application/json` /
    `application/xml` / `text/html; charset=utf-8` / `application/javascript; charset=utf-8`）；
  - `binary`：路径输入框 + 「选择文件…」按钮（`cui_file_picker`，`cui_files.c`，打开状态存
    `hv_request::body_file_dlg`），显示文件大小/错误，发送时读取原始字节并默认
    `application/octet-stream`（上限 32 MiB）；
  - `GraphQL`：左右并排 Query（`lang="graphql"`）+ Variables（`lang="json"`，4 KiB 固定缓冲）
    双编辑器，发送时 jansson 校验 Variables 并组装 `{"query":"…","variables":…}`（空 Variables
    省略，非法 JSON 报中文错误），默认 `application/json`。
  所有类型自动补的 Content-Type 在 Headers 已有同名头时以用户为准；生成的请求体由
  `hv_wire::body_alloc` 持有（`hv_wire_free` 释放）；Content 页预览 binary 最多读 64 KiB 并按
  `\xHH` 转义 + 尾注（`Content-Length` 仍显示完整文件长度）。
  **WEBSOCKET 方法**：`CUI_HTTP_WEBSOCKET = 7`（`cui_http_method_name` 返回 `WEBSOCKET`）；
  `cui_request_bar` 增加 `busy / read_only / action_label / action_icon / busy_label / busy_icon`，
  WebSocket 时按钮空闲显示 `Connect`（Link 图标），连接中 `Cancel`，已连接 `Disconnect`，
  断开中 `Closing…`；连接中/已连接锁定方法下拉与 URL（`read_only`，避免误改握手目标）；
  `hv_req_send` 在 WEBSOCKET 分支走 `hv_ws_connect`，`hv_req_cancel` 走 `hv_ws_disconnect`。
  请求页其它页签复用：Params/Authorization/Headers 经 `hv_ws_prepare` 组装握手 URL（支持
  API Key Query）与请求头（Bearer/Basic/自定义头同名优先），Body 显示「WebSocket 模式不使用
  HTTP 请求体」，Options 隐藏跟随重定向并把超时说明改为握手超时，Content 改为说明握手由
  libcurl 生成；握手成功后 Headers 页签解析并展示 101 响应头。
  **libcurl WebSocket**：`curl/lib/curl_config.h` 已 `#undef CURL_DISABLE_WEBSOCKETS`（原构建
  裁剪项移除，`ws.c` 由 `curl/lib/*.c` 自动编入，`curl/README.md` 同步）；`httpx_ws_open` 在
  后台线程建 `ws:// / wss://` easy（`CURLOPT_CONNECT_ONLY=2`、自定义头、TLS 校验、握手超时
  `timeout_ms`/连接超时），`CURLMSG_DONE` 由 `httpx_multi.c` 按对象首字段 `kind == HTTPX_OBJ_WS`
  分支交给 `httpx_ws_handshake_done`：**保留 easy 在 multi 上**（不调用 `httpx_multi_remove`，
  否则 connect-only 连接会关闭）、清除总超时、`CURLINFO_ACTIVESOCKET` 建独立 `uv_poll`
  （`UV_READABLE`，有待发帧时加 `UV_WRITABLE`）驱动 `curl_ws_recv/send`。收帧按
  `CURLWS_TEXT/BINARY/CONT/CLOSE` 映射为事件（`message_start/message_done/more_fragments` 标记
  逻辑消息边界；大帧分块聚合上限 256 KiB，超出截断；libcurl 默认模式自动掩码、自动回 Pong）；
  发帧队列按 `curl_ws_send` 文档推进 `off`、`CURLE_AGAIN` 等可写重试；关闭先入队 Close 帧
  （1000 + 原因），发完或 600 ms 宽限后清理并推 `CLOSED`；对端关闭回 Close 帧；事件经
  `httpx_ws_push_event` 入队，由 `httpx_client_pump` 在创建线程回调 `hv_ws_on_event`
  （OPEN/TEXT/BINARY/CLOSED）。会话对象挂 `client->ws_all` 直到 `httpx_client_free` 释放（避免
  前台持悬垂指针）；客户端停机前 `httpx_ws_teardown` 摘 easy/关 poll/清队列。
  **低概率失败路径**：`httpx_req_build` / `httpx_ws_worker_open` 每次
  `curl_slist_append` 都检查返回值，失败时 `curl_slist_free_all` 已建部分再报
  「请求头内存不足」（不能把返回值直接赋回 `sl` 丢掉原链表头）；`httpx_push_done`
  完成槽 `calloc` 失败时接管所有权并 `httpx_req_free(req)`、同一把锁里 `pending--` 并
  唤醒前台；`lua_http.c` 的 `ws_event_enqueue` 不释放 `data`（所有权始终归调用方，成功
  后归队列，失败由调用方 free），避免调用方在返回 0 时再次 free 造成双重释放。
  **响应区 Frame 页签**：WebSocket 握手成功后（`ws_opened_once`，`resp_tab` 自动切 `HV_RESP_FRAME`）
  页签排列为 **`Frame / Body / Headers / Content`**（Frame 排第一；普通 HTTP 仍为 `Body / Headers /
  Content`，`hv_draw_response` 用 `names_ws/names_http` + `ws_order` 映射 `HV_RESP_*`）；使用
  `cui_chat_message` 气泡（对端左侧 `服务端`、本端右侧 `mine` + `已发送 HH:MM:SS`）展示每一帧的
  截断预览：Text 压成单行（换行/制表折成空格）最多展示 200 字节（UTF-8 安全截断），超出追加
  `…（共 X，双击查看全文）`；接收中追加 `…（接收中，已收 X）`；超过 256 KiB 追加
  `…（超过 256 KiB，仅保留前 X）`。Binary 显示 `[HEX N B]` + 最多前 32 字节十六进制，超出追加
  `…`。底部分隔条显示关闭码/原因或断开中；点击任一消息行选中该帧，双击气泡（`cui_mouse_double_clicked`
  = 本帧左键按下且 `click_count >= 2`）选中并自动切到 `Body` 页签查看完整内容（选中/悬停行有
  强调/悬停底色）；列表保留最近 100 条（超出丢最旧）。新消息到达把 `ws_scroll_bottom` 置真并
  连续两帧 `cui_scroll_to(…, 1e9f)`（`ws_scroll_settle`），等内容高度刷新后再停在真正底部。发送条：`Text / Binary (HEX)` 下拉 + `cui_input`（Enter 或「发送」）——
  Text 按 UTF-8 发 TEXT 帧；Binary 解析 `48 65 6C` / `0x48` 十六进制字节发 BINARY 帧（上限
  64 KiB）；未连接时显示禁用输入行与提示。选中帧后 `Body` 页签显示详情：方向/Text|Binary/
  接收中/截断徽标、字节数、时间、分隔线，文本用只读 `cui_code_editor`（`{`/`[` 开头自动按 JSON
  高亮），二进制用只读 `cui_hex_view`（偏移/十六进制/ASCII）。状态栏右侧：连接中 spinner、
  已连接 `Status: Connected / Messages: N / Duration: mm:ss`（tick 每 1 s 唤醒刷新时长）、
  断开中 spinner、已结束 `Status: Closed (1000)` 或 `Failed`（失败时 Body 显示 `cui_alert` 详细
  错误，如连接被拒绝或 HTTP 非 101；`ws_duration_ms` 保留最后时长），未连接「尚未连接」。
  关闭标签/页面销毁：标签关闭时先 `httpx_ws_close` 并把槽位 `pending=true/closing=true/used=false`
  冻结到 CLOSED 事件，回调见 `closing/!used` 只清状态并释放消息；页面销毁先 `httpx_client_free`
  （停机清理所有会话）再逐槽 `hv_ws_clear`。
  下 = `cui_tabs` `Body / Headers / Content`，页签行右侧固定显示三段带标签的状态：
  `Status: 200 OK`、`Duration: 180 ms`、`Size: 1.2 KB`（标题中字重前景色，结果按状态语义高亮：
  2xx `CUI_COLOR_SUCCESS`、3xx `CUI_COLOR_INFO`、4xx `CUI_COLOR_WARNING`、5xx/无响应
  `CUI_COLOR_DANGER`；耗时与大小用 `CUI_COLOR_SUCCESS` 高亮；加载中 spinner + 「请求中…」，
  未发送「尚未发送」）。Content 页显示原始 HTTP 响应包：`resp_heads`（状态行 + 响应头 +
  空行）+ 响应体（文本原样、二进制按可打印 ASCII + `\xHH` 转义，最多 2 MiB 并附截断提示），
  均放进共用按需扩容的 `http_page::raw_buf`（`hv_raw_buf`）。
- Params 与 URL 双向同步：URL 文本真的变化（`strcmp(prev_url, sp->url)`）才 `cui_url_params`
  重建参数表（只切方法不冲掉禁用/暂存行）；参数表 `cui_kv_editor` 返回 true 时
  `cui_url_set_params` 写回 URL；失败（URL 过长）`cui_toast` 警告。
- 发送 `hv_req_send`：URL 去首尾空白且必须以 `http://` 或 `https://` 开头；总超时取
  `spec.timeout_text`（100–600000 ms，非法按 30000 并回写）；认证自动附加（Bearer
  `Authorization: Bearer`、Basic `Authorization: Basic base64(user:pass)`、API Key 到头
  `<key>: <value>` 或追加为查询参数并百分号编码），用户手动写了同名请求头则以手动为准；
  Body 按六种类型生成（Content-Type 见上）；**POST/PUT/PATCH 且 Body=无** 时显式传空串
  （`Content-Length: 0`），并在没有用户头时加 `Content-Type:`/`Expect:` 抑制 libcurl 默认的
  表单 Content-Type 与 100-continue；`httpx_request` 会拷贝 URL/方法/体/头，调用后即
  `hv_wire_free` 释放生成的体。成功后记 `pending/loading/started_ms`，取消走 `httpx_cancel` 等回调
  `HTTPX_ERR_ABORTED` 回来统一走错误路径。发送与 Content 预览共用 `hv_req_build_wire`，
  避免两处请求行/认证/头/体拼装分叉。
- 响应 `hv_resp_apply`（由 `httpview_page_tick` 里的 `httpx_client_pump` 在 UI 线程执行）：
  先 `hv_resp_clear` 释放旧 body/heads/图片纹理（`cui_image_destroy`）并 `resp_gen++`，再复制
  body/heads 为 NUL 结尾副本、解析状态行 + 响应头（最多 64 条、续行折叠、提取 Content-Type）；
  耗时用 `GetTickCount64() - started_ms`；httpx 非 OK 写 `resp_err`，Body 用 `cui_alert` 显示、右
  侧显示 Status/Duration/Size（错误时 Status 为危险色的 No response）。Headers 页用只读
  `cui_kv_editor`（状态行单列一行）展示；Content 页使用响应清理后保留的
  `resp_heads`/`resp_body` 副本拼原始响应报文，更换响应时 `resp_gen` 变，Content 页编辑器 id
  随之更换以重置滚动与选区（同时销毁旧响应留下的图片纹理）。
- 自动格式检测（`hv_detect_cache`，每个响应只算一次缓存在 `view_gen`）：PNG/JPEG 魔数或
  `image/png|jpeg` → **图片**（`cui__png_decode` 解 RGBA → `cui_image_create`，按可用宽高自适应
  缩放并显示 `宽 × 高 · 大小`，解码失败提示仅支持 PNG/JPEG）；jansson 验证合法且 Content-Type
  含 json 或首字符 `{`/`[` → **JSON**（≤512 KiB 用 `cui_json_view`，超过退回代码编辑器）；
  Content-Type/URL 扩展名为 md 或纯文本启发式评分 ≥3 → **Markdown**（≤256 KiB 用 `cui_markdown`
  +滚动）；Content-Type/扩展名（js/ts/python/rust/go/sql/shell/lua/c/cpp/html/xml/svg/css/yaml/
  graphql 等）或 XML/HTML 开头嗅探 → **代码**（只读 `cui_code_editor`，语法高亮+行号）；
  NUL/控制字符比例 >8% 或 octet-stream/pdf/zip/image 等 → **二进制**（`cui_hex_view`，虚拟滚动）；
  其余 → **纯文本**（只读 `cui_code_editor` 无行号）。工具栏显示自动标签 + Content-Type，并给
  「视图」下拉手动覆盖（自动/JSON/Markdown/代码/HEX/图片/文本）。响应视图/滚动/编辑器 id 都带
  `resp_gen`，换响应自动重置滚动、选区与折叠状态。
- `request.json`（`%LOCALAPPDATA%\CIMTools\request.json`，由 `hv_store.c` 独立管理，不走
  `appconfig.c`）：`{"version":2,"selected":N,"favorites":[{"id","name","tag","method","url",
  "params":[...],"headers":[...],"auth":{"kind","a","b","in"},"body":{"kind","text","raw_lang",
  "fields":[{"key","value","enabled"}],"file","gql_vars"},"options":{"follow","verify",
  "timeout_ms"}}]}`（`kind`：0 none / 1 form-data / 2 urlencoded / 3 raw / 4 binary / 5 GraphQL；
  `raw_lang`：0 Text / 1 JSON / 2 XML / 3 HTML / 4 JavaScript；WebSocket 收藏即 `method:7` +
  `ws://`/`wss://` URL，无需额外字段）。兼容读 `version:1` 旧文件：
  旧 `body.kind` 1 JSON/2 Text/3 XML 映射为 raw + 对应 `raw_lang`，旧 4 Form 的 `text` 按 `&`/`=`
  拆分并百分号解码迁成 `fields`。写盘临时文件 + `MoveFileExW` 原子替换；
  读取失败保留空收藏并把原因放进 `store.err`（首页红字显示）。请求页星标：点击弹出命名
  弹层（`hv_fav_dialog`，返回 0/1 保存/2 取消，`cui_popover_close` 在弹层作用域外调用），
  保存时名称取用户输入（去首尾空白，空名称禁用保存），tag 仍按 host 自动推导；`fav_id`
  指向的收藏还在则更新（含 name），否则新增（最多 64 个），立即写盘并 toast；首页
  API Explorer 由收藏构造端点（path 高亮参数、query 参数值、Body 表单字段 `form-data`/
  `x-www-form-urlencoded` 的启用项以 `body` 位置列出（有值显示「值: …」）、请求头只列名称作为
  参数说明、tag 默认 host，
  收藏名称写入 `cui_api_endpoint::note` 在条目右侧右对齐显示，过滤也搜索 note；
  分组折叠由组件负责），`Try it` 克隆完整规格到新请求页并切过去，「删除选中」移除当前选中收藏，
  「新建请求」创建空白 GET 页；首页选中项变化经 `store_dirty` 去抖 300 ms 落盘（销毁时补写）。
- CUI 按需裁剪新增（`win32/CIMTools.vcxproj`）：`cui_devpanels.c`（request_bar / response_status /
  api_explorer / url_params）、`cui_devtools.c`（kv_editor）、`cui_files.c`（file_picker，binary
  Body 用）、`cui_social.c`（chat_message / chat_divider，Frame 页签与 MQTT 消息列表用；`cui_chat_opts::no_avatar` 隐藏头像列，HTTP WebSocket Frame 与 MQTT 接收气泡均传 `no_avatar=true`）、`cui_hex.c`、
  `cui_markdown.c`、`cui_pickers.c`、`cui_regex.c` 以及它们互引依赖（缺一个就是链接期
  LNK2019；`cui_ai.c` 的 chat_composer 依赖过多未引入，发送条由 `cui_input`+按钮自建）。新增源文件记得三处同步：`vcxproj`、`vcxproj.filters`、本文件
  目录职责表。
- 两个界面修正：① 首页两个「新建请求」按钮（头部与空状态 `.action`）显示文本相同会得到同一个
  CUI id，点一次两条 `cui_button` 都命中、一次开出两个请求页；用 `"新建请求###http.home.new"` /
  `"新建请求###http.home.empty"` 的 `###` 键分开身份（`##` 前仍显示「新建请求」）。②
  `cui_kv_editor` 的勾选框垂直居中：`cui__toggle_row` 建完控件叶后 `ui->last_node` 是控件叶，
  旧代码把 `pad[0]=6` 加在叶子上无效（叶子按矩形填绘）导致勾选框贴顶；改为在调用前记下
  `ui->node_count`（= checkbox 外层行下标），给该行的 `pad[0]` 设 6，使 18 点勾选框与 30 点输入框
  共用同一中线。
- 测试：`tools/build_app.sh --harness` + 本地 Python HTTP 服务 + `CIM_SCRIPT` 注入点击；已验证
  JSON/Markdown/JS/XML/文本/二进制/PNG/响应头/404/重定向/慢请求与取消/关闭在途标签/URL 非法/
  连接失败/三种认证/POST echo/Params↔URL 双向同步/收藏新增/更新/删除与 `request.json` 落盘；
  Body 六类型逐一实测：form-data multipart 报文、urlencoded 百分号编码、raw JSON/Text 的
  Content-Type、binary 原始 13 字节（hex 逐字节校验）、GraphQL 组包 JSON、none 的
  `Content-Length: 0`、v1 request.json 迁移、以及 GraphQL Variables 非法 / binary 文件不存在
  的错误提示；截图在 `build/verify/hv_body_*.png`。WebSocket 另用 `build/verify/ws_server.py`
  最小 RFC6455 服务（握手、欢迎文本、服务端 Ping、文本/二进制回显、Close 记录 `ws_received.log`）
  实测：WEBSOCKET 方法下拉/Connect、握手收到欢迎帧与服务端 Ping 自动回 Pong、Text 发送与回显、
  Binary HEX（00 01 41 42 FF）校验、点击帧在 Body 查看 Text/HEX 详情、Headers 101 响应头、
  Disconnect 发 Close(1000 用户断开) 并保留历史显示 Closed 分隔条、握手失败（连接被拒绝）显示
  Failed + 详细错误、关闭在途标签发送 Close(1000 页面关闭) 并回首页、普通 HTTP 无回归；截图在
  `build/verify/hv_ws_*.png`。

### MQTT 客户端调试工作台（src/mqttview）

- 导航第五项（排在 HTTP 之后）：长名「MQTT客户端」、短名「MQTT」，图标 `CUI_ICON_RADIO`。
  接线同样五处都在 `src/main.c`：`k_nav`、`nav_index`、`page_id`、`draw_page()` 路由、
  create/destroy；主循环每帧无条件调 `mqttview_page_tick(ui, s.mqtt)`（泵 mqttx 事件、自动
  重连计时，与页面是否可见无关），销毁顺序在 `httpview_page_destroy` 之前。
- 文件按职责拆：`mqttview.h`（对外只有 `mqttview_page_*` 五个函数）、`mqttview_internal.h`
  （上限常量、`mv_cfg`/`mv_fav`/`mv_store`/`mv_sub`/`mv_msg`/`mv_session`/`mqtt_page` 结构与
  跨文件原型）、`mv_common.c`（`mv_parse_address`、`mv_topic_match`、载荷预览/状态文案）、
  `mv_store.c`（默认值 + `mqtt_sessions.json` 读写 + 收藏 upsert/去重/删除）、`mv_page.c`
  （doc_tabs 外壳、槽位、事件泵、重连 tick）、`mv_home.c`（首页收藏卡片）、`mv_params.c`
  （参数卡片）、`mv_session.c`（会话页主体 + mqttx 事件处理）。
- 会话页上段：`cui_expandable_card`「MQTT 参数」的**标题栏本身即连接行**（`mv_conn_header`：
  `mqtt:// / mqtts:// / ws:// / wss://` 下拉、`host[:port][/path]` 输入、连接/断开/取消连接/
  停止重连、收藏星标，与左侧齿轮图标、右侧展开箭头同一行；不再单独画一条顶部连接栏，也不
  再画 title/description/badge）。点击齿轮、箭头或标题栏空白处展开/收起参数页签；栏内的
  下拉/输入框/按钮优先获得点击（CUI 命中按后绘制者优先，父行不会抢走子控件点击）。连接成功
  （CONNACK 0）自动收起卡片、自动保存会话（`mv_store_upsert(..., NULL)` 按「协议 + 地址 + Client ID」
  归并，反复连同一 Broker 不会堆重复收藏，且**不覆盖已有收藏名称**）并 toast 提示；连接活动期间
  参数与协议/地址只读。收藏星标点击弹出命名弹层（`mv_fav_dialog`，`fav_id` 已有收藏预填当前
  `fav_name`，新收藏留空，输入框自动聚焦，回车/保存/取消；`cui_popover_close` 在弹层作用域外
  调用）；保存用 `mv_store_upsert(..., fav_name)` 写入自定义名称并写盘，`doc_tabs` 会话页标题
  显示该收藏名称（无收藏名时回退「协议+地址」；名称含 `#`/控制字符显示为空格），首页卡片
  右侧居右显示收藏名称，地址不再 `CUI_GROW(1)`，版本/TLS 徽标紧随地址之后；命名输入框 id
  同样带 `fav_dlg_gen` 以便重开时重新聚焦。
- `cui_expandable_card_opts` 新增 `.header(ui, user)` / `.header_user`：在图标之后、徽标/箭头
  之前占满整行中间（行布局）绘制自定义标题栏内容，提供后不再绘制 `title`/`description`
  文本（标题仍作控件 ID）；无自定义头时保持「标题 + 说明」同一行（标题 `CUI_FIT`、说明
  `CUI_FILL` 单行省略）。标题栏 `pad` 上下 6（自定义头 4）/左右 12、图标 16×20、箭头 14、
  列间距 6（自定义头 8），内容区 `pad` 10/12。
- 紧凑布局：所有字段统一为「左标题 + 右控件」的行（`mv_row_*`，`.gap=8`、垂直居中；多行框
  标题顶部留 6 点对齐首行），左标题宽**按当前页签实际文案用 `cui_measure_text(CUI_FONT_BODY,
  12)` 现测取最大值**（`mv_labels_max_w`，`ceilf(max)+0.5`，最少 20；基础页把自签名区
  `CA 证书/客户端证书/客户端私钥` 也算进去，使上下两个网格输入框左缘一致），不再固定 104
  点；无 `label` 的 `cui_input` / `cui_select` / `cui_number` 走 `CUI_GROW(1)`；两列
  `CUI_GRID`（`gap=12`）。文件行右侧的文件夹图标按钮用 `cui_push_id(ui, 输入框id)` 包一层
  作用域——图标按钮 ID 由 tooltip/icon 推导，三行共用「选择文件」会撞同一 ID。
- 参数卡片四个页签（`cui_tabs` + `cui_scroll`；滚动区高度按上一帧实测的当前页签内容高度
  自适应——用带 `.id` 的包裹 `cui_box` 测 `cui_get_rect`，存 `mv_session::param_h[tab]`，
  显示高度 = 实测+3，钳制在 [48, 半窗]；首次进入未测到的页签先用上限，下一帧即收敛，
  内容少时不留大块空白、超出上限才内部滚动）：
  * 基础：Client ID / 用户名 / 密码 / ALPN（非 TLS 禁用）/ SSL/TLS 开关（与协议联动：
    勾选后 `scheme ^= 1`，mqtt↔mqtts、ws↔wss）/ SSL 安全（`verify`）/ 证书类型（服务器证书 ·
    自签名证书）；自签名时追加 CA 证书、客户端证书、客户端私钥三个文件框，右侧文件夹
    图标按钮直接调 `cui_app_file_dialog(NULL, {kind=CUI_FILE_OPEN, title, filter_name="证书文件",
    filter="pem;crt;cer;der" 等})` → Windows 原生 `GetOpenFileNameW`（不用页面内
    `cui_file_picker`，它在滚动/模态参数卡片里不能正常选文件）；返回的 UTF-8 路径写入
    `ca_file/cert_file/key_file`（`MV_FILE_CAP` 1024），取消保持原值；证书与私钥必须成对
    否则连接前校验报错。
  * 高级：MQTT 版本（3.1 / 3.1.1 / 5.0）、连接超时时长（秒）、Keep Alive、自动重连、重连
    周期（ms）、Clean Start、会话过期时间、接收最大值、最大数据包大小、主题别名最大值、
    请求响应信息、请求失败信息；MQTT 5.0 专属项在 3.x 下禁用并给提示。
  * 用户属性：`cui_kv_editor`，键值对作为 MQTT 5 CONNECT User Property 发送；非 5.0 给黄色
    提示。注意该编辑器「刚输入内容的新行自动置 enabled」，不要再手动去点勾选框（会关掉）。
  * 遗嘱消息：遗嘱主题、遗嘱 QoS（0/1/2）、保留标志开关、遗嘱内容多行框；主题留空则不发送遗嘱。
- **控件 ID 坑**：`cui_switch` / `cui_checkbox` 的 label 就是控件 ID；本页所有开关经
  `mv_row_switch` 统一传 `###<id>` 隐藏标签（`cui_make_id` 只看 `###` 之后），否则空 label
  会全部共用同一 ID，点一个开关把别的开关/协议状态一起翻了（实测点「SSL 安全」把 SSL/TLS
  开关的本地副本也翻掉，协议从 mqtts 掉回 mqtt，连接因此失败）。标签文字另用 `cui_text` 画。
- 会话页下段（左右结构）：左订阅面板宽 286：标题 + 计数徽标 + 「添加订阅」按钮，
  `cui_popover` 里填主题过滤器（`+` / `#`）和 QoS；未连接也可先加，连接成功后自动
  `mqttx_subscribe`。订阅列表 `cui_scroll` 内每行一块 `cui_canvas`（高 50）自绘主题标签：
  左侧主题（UTF-8 安全省略号截断）、右侧 `QoS n`（授权后显示 granted QoS）、右上角圆形
  徽标——鼠标落在徽标 11 点半径内画红底叉、点击退订；否则画主题色淡底 + 该订阅命中消息
  计数（>99 显示 `99+`）。每行标签上方挂 `cui_hover_card`（`delay=0.25s`，placement TOP）
  显示「完整主题」与等宽字体原文（`cui_tooltip` 在此场景不展开，改用 hover card）。
- 右侧上下结构：状态行（`cui_badge` 状态 + 地址/版本，或红色/黄色错误文本）→ 消息列表
  `cui_scroll`：空态提示；接收消息 `cui_chat_message`（作者 `Topic: …`，时间栏
  `QoS n[ · retained] · HH:MM:SS`，`.no_avatar = true` 不画左侧圆形头像、直接显示气泡：
  服务端只有单一角色），发送消息 `mine=true`（状态栏 `✓ Topic: … · QoS n ·
  HH:MM:SS`，本地立即追加 outgoing 气泡，broker 回显若已订阅匹配主题则再追加 incoming）；
  连接中/等待重连/断开用 `cui_chat_divider`；新消息自动滚到底（`cui_scroll_to` + 两帧 settle）。
  → 发送窗口（对照 MQTTX MsgPublish，自上而下）：工具栏（负载格式下拉 Plaintext/JSON/
  Base64/Hex/CBOR/MsgPack、QoS 0/1/2、Retain、Meta 按钮（非 MQTT 5.0 禁用）、负载历史
  ◀ i/n ▶）→ 多行 payload 编辑区（CUI_FONT_MONO，Ctrl+Enter 提交，placeholder 随格式变化）
  → 最底行（发布主题用 widget `cui_select_input`：输入框内嵌下拉箭头，倒序传入历史使最新在前，弹出「发布主题历史」
  最多 12 条，点选回填并关闭；右侧「发送」按钮，未连接或（主题空且无主题别名）时禁用；
  不再显示「发布」文字）。
  * 负载格式（`mv_codec.c`）：发送时 `mv_payload_encode` 按格式编码——Plaintext/JSON 原文
    （JSON 先 jansson 校验）、Base64 严格校验后 mbedtls 解码、Hex 去空白偶数位解码、
    CBOR/MsgPack 把编辑区 JSON 编码为 CBOR（RFC8949 子集）/ MessagePack 子集；空文本→
    0 字节（可配 Retain 清保留消息）；编码失败 toast 原因不发送。切换格式按 MQTTX
    convertPayload：旧 Base64/Hex 先解码，新 Base64/Hex 再编码，新 JSON/CBOR 用 jansson
    美化（缩进 2）；失败保持原格式并 toast。
  * 发送校验与历史：主题去首尾空白；MQTT 5 可为空但必须有主题别名（1..65535），禁止 `+`/`#`
    （后端 mosquitto_pub_topic_check 也校验）；发布成功用编码后的字节追加 outgoing 气泡，
    并记入负载历史（最多 20 条，文本 + 格式，◀/▶ 回填）与主题历史（去重、最多 12 条）；
    失败为 SYNCHRONOUS 发布 rc 或异步 PUBLISHED 失败 toast。
  * MQTT 5 发布属性 Meta 悬浮窗（`cui_popover` 锚定 Meta 按钮上方 `TOP_START`、宽 620，
    不占发送区布局；按钮激活时主色高亮）：标题行 + 「完成」关闭按钮；用户属性
    `cui_kv_editor`（`.no_auto_add = true`，新会话默认带 1 组启用的空 KV 行，标题右侧「+」追加按钮显式新增空行 `enabled=true`，
    最多 16 对）；2 列网格：内容类型、消息过期时间（秒）、载荷格式指示器开关、主题别名、
    订阅标识符、响应主题、关联数据（文本，写 Correlation Data 二进制）；留空/0 不发送。
    **`cui_popover_close` 必须在 `cui_popover` 块外调用**：块内被 `cui_push_id_int` 压了
    作用域，同名字符串算出的 pid 不同会关不掉。
  * 接收显示格式（状态行右侧「接收显示」下拉，对应 MQTTX received payload decoded by）：
    Plaintext/JSON/Base64/Hex/CBOR/MsgPack，只影响接收气泡预览：`mv_payload_decode_display`
    — JSON 美化、Base64/Hex 再编码为文本、CBOR/MsgPack 解码为 JSON 美化（字段/数组/整数/
    浮点/字符串/布尔/null，二进制转 0xHEX），失败回退通用预览（JSON 非法回退原文）；
    切换时 `mv_msg_apply_recv_fmt` 重算全部接收消息；新消息在 `mv_session_add_msg` 按当前
    `recv_format` 解码；预览超 640 字节 UTF-8 安全截断加 `…`。
  * 订阅白名单：添加订阅时若发送主题为空且不是通配符，自动把主题填入发布主题框。
- 数据流与事件（都在界面线程）：`mv_prep_opts` 把 `mv_cfg` 转 `mqttx_opts`（TLS=1 / ws=1、
  `ws_path` 默认 `/mqtt`、`verify`/`insecure=0`、自签名 CA/证书/私钥、MQTT 5 的
  `session_expiry_set/interval`、`receive_maximum`、`maximum_packet_size`、
  `topic_alias_maximum`、`request_response_information`、`request_problem_information`、
  启用的 `user_props`；遗嘱与协议版本照传）→ `mqttx_connect`。`mv_session_on_event`：
  * `CONNECTED`：state=CONNECTED，自动保存/归并收藏，自动收起参数卡片，重新 `mqttx_subscribe`
    订阅列表里的全部主题（granted 置 -1 等 SUBACK）；CONNACK 非 0 显示「连接被拒绝」并销毁连接。
  * `DISCONNECTED`：销毁连接对象；若是用户主动断开则回未连接；否则开启「自动重连」时进入
    `MV_ST_RECONNECTING`（`reconnect_at_ms = now + 重连周期`，tick 到点用原配置重连，成功后
    回到上面的重新订阅），未开启则显示错误并 toast。
  * `MESSAGE`：追加接收气泡并按 `mv_topic_match` 给每个匹配订阅计数 +1。
  * `PUBLISHED` / `SUBSCRIBED` / `UNSUBSCRIBED`：失败 toast；SUBSCRIBED 成功更新 granted QoS
    （mqttx 事件带回主题），被拒则移除该订阅；退订成功无需处理。
- 持久化：`%LOCALAPPDATA%\CIMTools\mqtt_sessions.json`（`cim_config_dir_w()` 有则用之）：
  `{"version":1,"next_id":N,"selected":下标,"sessions":[{"id","name","saved_at","config":{
  scheme,address,client_id,username,password,ssl_verify,alpn,cert_type,ca_file,cert_file,key_file,
  mqtt_version,connect_timeout_s,keepalive,auto_reconnect,reconnect_period_ms,clean_start,
  session_expiry,receive_max,max_packet_size,topic_alias_max,request_response_info,
  request_problem_info,will_topic,will_qos,will_retain,will_payload,user_props:[{key,value,
  enabled}]}}]}`；缺失/损坏按空列表继续，保存写 `.tmp` 后 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`
  原子替换，写失败在首页红字显示 `store.err`。
- 上限：12 个会话页、64 条收藏、每会话 64 个订阅、200 条消息（超出丢最旧）、单条消息保存
  256 KiB（超出标 `truncated`）、单条发布文本 64 KiB、16 条用户属性、地址 512、主题 256。
- mqttx 并发/失败细节：`mx_worker_main` 的 `uv_loop_init` / `uv_async_init` 失败会置
  `init_failed` 并 `uv_sem_post`，`mqttx_client_new` 在 `uv_sem_wait` 后检查到就 join 线程、
  销毁同步对象并返回 NULL（不再交出半初始化的 client）；`mqttx_connect` 的作业
  `kind/id` 必须在 `mx_push_job`（唤醒后台线程）之前写好；CONNECT 用户属性与
  `mqttx_publish_v5` 发布属性逐个拷贝时若 value 分配失败，要先就地释放该对 key/value
  （因为计数尚未递增，`mx_job_free` 不会扫到这一项）。
- 测试（`build/verify/mqtt_server.py` 已扩展：`--ws`、`--tls --ws`、CONNECT 属性 hex 与
  `will` 写入 `build/verify/mqtt_received.log`）：harness 注入实测通过——mqtt://、ws://、
  mqtts://（`verify=false` 与自签名 CA 文件、`SSL安全` 开启）、wss://、MQTT 5.0 用户属性
  （日志出现 `26 000d 'batch-publish' 0007 'ui-test'`）、遗嘱主题（CONNECT flags=6 且
  `will` 正确）、订阅标签省略与悬停完整主题、右上角红叉悬停与退订、计数徽标递增、收发
  气泡回显与状态栏文本、添加订阅后发布主题自动带入、broker 断线→`等待重连`→自动重连并
  重新 SUBSCRIBE（日志第二次 connect + subscribe）、首页收藏卡片与双击打开会话页；截图在
  `build/verify/mqtt_*.png`。

### 开发小工具（src/toolview）

- 导航第六项（排在 MQTT 之后、设置之前）：长名「开发小工具」、短名「工具」，图标
  `CUI_CODICON_TOOLS`。接线在 `src/main.c`：`k_nav`、`nav_index`（`NAV_TOOLS`）、`page_id`
  （`PAGE_TOOLS`）、`draw_page()` 路由、create/destroy；`toolview_page_tick(ui, s.tools)` 每帧
  无条件推进（仅时间戳页激活时每秒预约重绘刷新当前时间），无后台线程/waker。
- 页面外壳 `cui_doc_tabs`：固定首页（`首页##tv.home`，不可关闭）+ 已打开工具页签（同一工具只开
  一个页签，`tool##tv<tool>`，可关闭/拖动排序）；首页卡片点击调 `tv_open_tool`。
- 首页卡片布局（`tv_home.c`）：`TV_HOME_CARD_W = 280`、`TV_HOME_CARD_H = 78`、`TV_HOME_GAP = 14`；
  用 `cui_row(.wrap = true, .justify = CUI_JUSTIFY_CENTER)` 替代原 3 列网格，每张
  `cui_image_card` 传 `.width = CUI_PX(280)` 固定宽度；窗口变宽时每行自动增加卡片数，放不下的
  卡片换到下一行且每行整体居中（9 张卡：1280 宽 4+4+1、1600 宽 5+4、900 宽 2×4+1，节点 x 验证居中）。
- `cui_input_opts` 新增 `align`（`cui_text_align`，默认起点）：单行输入支持居中/右对齐显示与输入，
  文本绘制、占位符、点击定位、插入符/选区、输入法候选框位置均按对齐偏移计算；内容宽于输入框
  时退回从起点滚动。分压器 Vin 用 `.align = CUI_TEXT_CENTER`（对应 Python `justify=tk.CENTER`）。
- 新组件 `widget/cui_image_card.c/.h`：薄封装 `cui_card`，左图标（`cui_texture`，无纹理时灰块
  占位）+ 右两行文本（标题 `CUI_FONT_MEDIUM` 15、说明 12 次要/弱化色），默认 14/10 内边距、
  12 间距、12 圆角；`cui_image_card(ui, tex, title, desc, .id=..., .width=CUI_FILL, .height=CUI_PX(78))`
  返回点击。
- 图标资源：`assets/images/tool_*.png`（64×64 或 48×48）前 6 个来自 `C:/Programs/tktools` 的
  `ascii_tab.py` / `cond_std.py` / `crcsum.py` / `res_serie.py` / `timestamp.py` /
  `voltage_divider.py` 的 `ICON`（`base64.b85decode(ICON.replace(b"\n", b""))`）；第 7 个
  `tool_hex.png` 为 64×64 RGBA、透明底、蓝底 `0x41` + 青色 `A` + 双向箭头图标（`Hex-ASCII.png`）；
  第 8 个 `tool_base64.png` 为 64×64 RGBA、透明底、蓝色 Base64 底牌 + 双向箭头（`Base64-v2.png`）；
  第 9 个 `tool_aes.png` 为 64×64 RGBA、透明底、蓝色 AES 锁 + 底部双向箭头（`AES.png`）。
  `assets/app.rc` 声明为 `101..106`、`108`、`109`、`110 RCDATA`；`tv_page.c` 建页时用
  `FindResourceW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(res_id), MAKEINTRESOURCEW(RT_RCDATA))`
  + `SizeofResource` + `LoadResource` + `LockResource`，调用 `cui__png_decode` 得 RGBA 后
  `cui_image_create` 缓存 9 张图标纹理（另加 107 分压器电路背景），销毁时 `cui_image_destroy`。
  **注意 `RT_RCDATA` 宏在宽字符 API 下需包 `MAKEINTRESOURCEW`，否则 C4133 警告**。
- HEX/ASCII、Base64、AES 三个工具的输入/输出区自适应高度：外层 `cui_scroll` 的唯一子列
  用 `.height = CUI_FILL`（CUI 滚动列对唯一 GROW 子项取 `max(pref_h, 视口内高)`，内容超出时
  仍按自然高滚动）；输入卡片与输出卡片均 `.height = CUI_GROW(1), .min_height = 220`，按 1:1
  均分剩余高度；卡片内文本域 `.height = -1.0f, .min_height = 130.0f`（CUI 多行输入负高度填满
  父列剩余空间，下限 130），Hex 输出的 `cui_hex_view` 外层容器 `.height = CUI_FILL,
  .min_height = 130`、视图 `.height = -1.0f` 随卡片伸缩。窗口变高时两区等比例增高填满窗口，
  窗口变矮到最小高度以下时整页恢复滚动，控件不被压扁。
- 输出区滚动复位：CUI 新增公开 API `cui_textarea_scroll_to(ui, id, y)`（多行文本域垂直滚动位置，0 为顶部，
  下一帧绘制生效，不改变文本/焦点/选区；重置 `cui_edit_state::scroll_y`）。HEX/ASCII、Base64、AES
  三个工具在 `rerun` 重算时（输入内容/格式、选项或输出显示格式变化）调用它把输出文本域滚回顶部，
  避免输出区滚到底后修改输入区仍沿用旧 `scroll_y`、新结果较短时文字被画在视口上方而看起来为空。
- 工具实现（全部 C + CUI，数据来自 Python 原项目）：
  - ASCII表（`tv_ref.c` / `tv_tables.c`）：0..255 全表（十进制/OCT/HEX/二进制/字符/HTML 代码/
    转义或实体/描述），顶部 `cui_input` 可按字符、缩写、十六进制、描述过滤；`cui_table` 固定高度
    滚动。
  - 标准电容表：标准电容值 24 行 × 11 列（pF/nF/μF）+ 常见电容耐压表 17 行 × 5 列（陶瓷/电解/
    钽/聚酯/金属薄膜），`cui_scroll` 内两张 `cui_table`。
  - 标准电阻表：复刻 `res_serie.py` 的 HTML 表格——6 列（E6 ±20% / E12 ±10% / E24 ±5% /
    E48 ±2% / E96 ±1% / E192 ±0.5%）共 192 行，同一基值纵向合并（`tv_res_cells` 378 个
    `{col,row,span,value}`，span 最大 34）。表头用 CUI 网格固定在上方，表体为 `cui_scroll`
    内的 `cui_canvas` 自绘（`tv_res_paint`：隔行浅条纹 + 1px 边框 + 居中文本，随主题取色），
    附 `Val = d × 10^(i/N)` 公式说明。
  - CRC计算器（`tv_crc.c`）：15 种预置模型（CRC-8/ITU/ROHC/MAXIM、CRC-16/IBM/MAXIM/USB/MODBUS/
    CCITT/CCITT-FALSE/X25/XMODEM/DNP、CRC-32/MPEG-2，默认 CRC-16/MODBUS）+「自定义」（宽度
    8/16/32、INIT/POLY/XOROUT 十六进制输入、REFIN/REFOUT 开关）；模型下拉标签与 Python
    `MODEL_NAMES` 一致，型号后保留多项式公式（如 `CRC-16/MODBUS x16+x15+x2+1`）；按位反射算法与原 Python
    `CRC.compute` 等价；输入 ASCII（UTF-8 字节）/ HEX（忽略空白、偶数位数）/ 原生文件对话框导入
    （512 KiB 上限、`_wfopen` UTF-8 路径）；输出 HEX/BIN 并支持 `cui_set_clipboard_text` 复制；
    两个复制按钮用 `cui_push_id` 区分 ID（label 相同会撞 ID）。
  - 时间戳转换（`tv_time.c`，参考 tool.lu/timestamp）：时间戳支持秒 (s) / 毫秒 (ms)（可选单位，
    可带小数），日期时间 `YYYY-MM-DD HH:MM:SS[.fff]`；时间戳→日期时间显示所选时区结果，日期时间
    →时间戳同时给出秒与毫秒；时区下拉 16 项（默认 Asia/Shanghai，UTC 偏移固定、不含夏令时），
    用纯算术 civil-from-days 换算，不依赖本机时区；当前时间戳（秒/毫秒）与所选时区当前时间每秒
    刷新；「填入当前」按当前单位填入时间戳；严格校验日期/格式并在输入框下方显示 `error`；各结果
    支持 `cui_set_clipboard_text` 复制。
  - 分压器计算器（`tv_voltage.c`）：复刻 `voltage_divider.py` 的 300×400 画布并放大 1.3 倍
    （390×520）：`cui_box(.dir=CUI_STACK)` 中先放电路图 PNG（原图 138×228 在 (81,40)，放大
    后 179×296），再用铺满画布、`pad_left/pad_top` 偏移的透明 BOX 层按 Python `create_window`
    坐标叠加真实 CUI 输入框（宽按 60×1.3）：Vin 坐标 (66,17) 且内容居中（`CUI_TEXT_CENTER`）、
    R1 (108,110)、R2 (108,193)、Vout (200,110)、RL (200,193)、负载复选框 (180,235)、
    R1/R2 (70,330)、Vout/Vin (210,330)、功率值 (171,365)；说明文字 (12,270) 宽 276 折行。
    输入框宽 60×1.3、高 22×1.3（`height` 显式覆盖为 28.6 点）。
    计算触发与 tktools 对齐：输入框改动只置 `st->dirty` 位，不即时计算；按 Enter
    （`CUI_SUBMITTED`）总是触发，离开输入框（`CUI_BLURRED`、焦点切到其他控件，或左键按下
    位置落在 `field_rect[i]` 之外——CUI 点空白不总是清焦点）仅在 dirty 时触发；触发后清 dirty，
    避免 Enter 后点结果行重复计算。语义：Vin/R1/R2/RL → 计算 Vout/比例/功率；R1/R2 → 比例匹配；
    Vout 或 Vout/Vin → 按输出电压比例匹配；勾选负载电阻立即重算 Vout。页面为左右两栏：左侧
    390×520 电路画布，右侧 `cui_box` 同高 520 的结果面板（`bg=SURFACE_MUTED`，标题+组数+
    「下一组」+ 目标说明 + 状态消息 + 结果表），未匹配时显示操作提示；结果表 `cui_table`
    `.height = CUI_FILL` 填满剩余高度并在表内滚动。
    SI 前缀解析（p/n/u/m/k/M/G + 可选 V/Ω，正则等价），`tv_format_size` 自动选前缀并保留合适
    位数（对齐 Python `format_result`）；计算 Vout、R1/R2、Vout/Vin 与回路功率
    `P = Vin²/(R1+R2_eff)`；按 R1/R2（`match_res`）或 Vout、Vout/Vin（`match_vol`）使用原脚本
    `ResSerie.SERIE`（`tv_vol_serie`，注意它与 res_serie.py 对照表的 E192 有少量差异）匹配
    **全部**可行组合（`TV_MATCH_MAX = 192`，按误差升序）；结果表列出序号 / R1 / R2 / 实际比例 /
    相对误差（%，`|实际−目标|/目标×100`），存储 `match_target` / `match_rl` / `match_rl_used`
    供误差重算；点击结果行或「下一组」应用该组（同一帧若刚重算则忽略行点击以免错位）。
  - HEX/ASCII 转换（`tv_hex.c`，`TV_TOOL_HEX`，资源 108，名「HEX/ASCII转换」；仿
    `NoteSerial/frontend/Hex_Ascii/hex_ascii.html`；字符编码转换依赖 `libiconv 1.19`）：
    模式分段控件（智能识别 / HEX → ASCII / ASCII → HEX）+ 当前模式标签；选项行左侧三个复选框
    `HEX 输出大写`（默认开）、`HEX 输出带空格`（默认开）、`控制字符显示为转义符`（默认关），
    同一行右侧居右 `字符编码：` + `cui_select`（宽 280；选项与编解码已抽离到共享模块
    `src/char_encoding.c/.h`；选项名称按用户提供的 3 张 VSCode 编码列表截图去重：重叠项按编码
    去重后 46 项 + UTF-8 / UTF-16 LE 共 48 项，默认 UTF-8；选项仅显示编码名、不重复短代码，
    Unicode 三项为 UTF-8 / UTF-16 LE / UTF-16 BE，其余为
    Western (Windows 1252)、Western (ISO 8859-1/3/15)、Western (Mac Roman)、DOS (CP 437)、
    Arabic/Baltic/Celtic、Central European、Cyrillic (Windows 1251/CP 866/CP 1125/ISO 8859-5/
    KOI8-R/KOI8-U/KOI8-RU)、Estonian、Greek、Hebrew、Nordic、Romanian、Turkish (Windows 1254/
    ISO 8859-9/CP 857)、Vietnamese、Simplified Chinese (GBK/GB18030/GB 2312)、Traditional
    Chinese (Big5/Big5-HKSCS)、Japanese (Shift JIS/EUC-JP)、Korean (EUC-KR)、Thai (Windows 874)、
    Latin/Thai (ISO 8859-11)、Tajik (KOI8-T)、Nordic DOS (CP 865)、Western European DOS (CP 850)；
    右侧映射 libiconv 规范名；下拉超出高度时内部滚动；不再显示编码说明文字）；编码选择调用
    `ce_encoding_select`、HEX 解析/格式化调用 `ce_hex_parse` / `ce_hex_format`、解码/编码调用
    `ce_decode_bytes` / `ce_encode_text`、显示渲染调用 `ce_render_ascii`；输入区（`cui_textarea` 8 KiB、清空、粘贴）与输出区（只读
    `cui_textarea` 24 KiB、复制结果），输入/模式/编码/选项变化即时重算（在画输出区前完成）；
    状态行错误/成功配色。算法：auto 去空白后非空、偶数长度且全为 0-9a-fA-F 判为 HEX；HEX→ASCII
    先校验解析字节（奇数长度/非 HEX 字符两类错误 + 输入提示），再用共享 `ce_decode_bytes`
    （`iconv_open("UTF-8", encoding)`）解码到 `st->decoded`（无效序列报「按 X 解码失败：输入含
    无效的 X 字节序列」），再经 `ce_render_ascii` 渲染：转义模式 00/07/08/09/0a/0b/0c/0d →
    `\0 \a \b \t \n \v \f \r` 且计不可打印；0x09/0a/0d 保留真实字符；>=0x20 且非 0x7F/C1
    控制输出 UTF-8 并计可打印字符；其余输出「·」并标不可打印；状态「共 N 字节，可打印 M 个。」
    （有不可打印时追加提示）；ASCII→HEX 用共享 `ce_encode_text` 编码为字节再由 `ce_hex_format`
    输出（大/小写与空格由选项控制；无法表示字符/溢出/无效编码报错，输出清空），状态「共 N 字节。」。
  - Base64 编解码（`tv_base64.c`，`TV_TOOL_BASE64`，资源 109，名「Base64编解码」）：
    输入区卡片标题后放 `输入格式` 分段控件（自动 / ASCII / Hex / Base64）+ `当前输入` 标签；
    输出区卡片标题后放 `输出显示` 分段控件（自动 / ASCII / Hex / Base64）+ `当前输出` 标签；
    同一选项行放 `HEX 输出大写`（默认开）、`HEX 输出带空格`（默认开）、`控制字符显示为转义符`
    （默认关）与右侧居右 `字符编码：` 选择框（复用 `char_encoding` 共享模块，默认 UTF-8）；
    输入区/输出区带清空、粘贴、复制结果与状态行（`st->in_status` / `st->out_status`）。
    输入解析：自动优先 HEX（`ce_looks_like_hex`），其次规范 Base64（`ce_looks_like_base64`：
    忽略空白，显式 `=` 要求长度 4 的倍数，无 `=` 要求长度 >= 8、4 的倍数且含数字或 `+ /`，
    避免把纯字母英文如 `Hello AES` 误判为 Base64），否则 ASCII；
    ASCII→字节用 `ce_encode_text`（所选编码），Hex→字节用 `ce_hex_parse`，Base64→字节用
    `ce_base64_decode`（忽略空格/制表/回车/换行等空白；允许省略 `=` 的 4n+2/4n+3 长度；显式 `=`
    只能在末尾 1~2 位且总长符合 4 的倍数；非法字符/长度/填充/溢出分别报错）。
    输出显示（4 项：自动 / ASCII / Hex / Base64）：自动在输入为 Base64 时按编码解码为 ASCII
    （有不可打印字符或解码失败回退 Hex），在输入为 ASCII/Hex 时用 `ce_base64_encode` 自动编码为
    Base64 文本；显式 ASCII 用 `ce_decode_bytes` + `ce_render_ascii` 显示；显式 Hex 在 300 点高
    圆角框内直接调用 `cui_hex_view` 显示 `st->bytes`（`cui_hex_selection hex_sel`，支持选区/复制），
    `st->output` 同时按大写/空格选项保留 HEX 供「复制结果」使用；显式 Base64 用 `ce_base64_encode`
    输出标准 Base64 文本。`resolved_out`：1 ASCII、2 Hex（`cui_hex_view`）、3 Base64；界面按
    `resolved_out == 2` 切换为 Hex 视图，其余显示只读文本域。缓冲区：输入 16 KiB、字节 32 KiB（密码/UTF-16 两倍）、
    UTF-8 文本约 64 KiB、输出 ~96 KiB，状态保存在 `tv_page.b64`。
  - AES 加解密（`tv_aes.c`，`TV_TOOL_AES`，资源 110，名「AES加解密」；界面参照 Base64 工具）：
    使用 `mbedtls/private/aes.h`（`#define MBEDTLS_ALLOW_PRIVATE_ACCESS`，与 `lua_crypto.c` 同源
    Mbed TLS 4.3.0 底层 AES API，无额外链接库）。参数卡片：`操作` 分段（加密/解密）、`模式`
    下拉（CBC 默认 / ECB / CTR / CFB / OFB）、`PKCS7 填充` 复选框（默认开；仅 CBC/ECB 可编辑，
    流模式自动不填充且复选框禁用）、`密钥（HEX）` 输入（16/24/32 字节 → AES-128/192/256，可带
    空格）、`IV（HEX）` 输入（16 字节；ECB 禁用并显示「ECB 模式不使用 IV」）；卡片底部状态行
    实时显示 `AES-128 · CBC · PKCS7 填充 · IV 16 字节` 或密钥/IV 格式/长度错误提示（参数有误且
    输入非空时红字并在输出状态提示先修正）。输入/输出格式与选项行沿用 Base64 工具：输入格式
    自动/ASCII/Hex/Base64，输出显示自动/ASCII/Hex/Base64（Hex 仍用 300 点高 `cui_hex_view`），
    `HEX 输出大写`、`HEX 输出带空格`、`控制字符显示为转义符`、`字符编码`（共享 48 项）。
    运算：CBC/ECB 块模式可 PKCS7（加密尾补 1~16 字节，解密校验末字节与全部填充字节，失败报
    「PKCS7 填充校验失败...」）；未启用填充时输入长度必须是 16 的倍数；CTR/CFB128/OFB 流模式
    无填充、输出与输入等长；流模式与解密 CFB 按 mbedtls 要求使用加密方向密钥表；CBC/CFB/OFB
    每次拷贝 IV（mbedtls 会原地修改）。输出自动：**加密优先以 Hex 视图显示**（`Hex（自动）`，
    `cui_hex_view`，`output` 保留 HEX 供复制，不再自动用 Base64）；解密尝试按所选编码解码，
    可打印则 `ASCII（自动）`，否则回退 `Hex（自动回退）`。显式 Base64 输出用 `ce_base64_encode`，
    显式 ASCII 输出用 `ce_decode_bytes` + `ce_render_ascii`，显式 Hex 同 Hex 视图。复用
    `tv_page.aes` 状态（输入 16 KiB、字节 ~32 KiB，work/cipher/text/output 各缓冲）。
- 验证：Release 4,742,656 字节、`--harness` 4,751,360 字节，构建 0 错误（仅 11 条既有 pcre2 警告）；
  日志文件名与状态栏菜单/另存为/目录选择器：`rawlog` 独立单测连续建 3 份得到
  `COM3_..._26928.log / _26929.log / _26930.log`（无 `_p0`、末尾数字依次 +1、字节互不覆盖）；
  com0com 虚拟串口对 COM36/COM37 实测：右击状态栏「文件」弹出「复制日志文件路径」「日志文件另存为」两项，
  复制后剪贴板为带双引号完整路径且文件存在；串口开着点另存为并保存为中文目标名后，旧文件 1740 字节原样移到新位置、
  新日志继续接收后续 1350 字节到 raw 目录新文件且界面日志行号未归零；串口关闭后另存为移动后，再复制状态栏路径得到新目标路径（带引号）；
  「浏览目录…」打开的是新式 `IFileOpenDialog`（地址栏/导航树/`选择文件夹`），在文件名框写入含空格中文完整路径后点击选择，
  `config.json` 的 `uart.log_dir` 精确写入该目录；串口参数设置抽屉：手动添加 `256000/500000/3000000` 写 `uart.bauds`，非法 `10` 与内置 `9600` 被拒；设 `500000` 为默认（`state.json` `last_baud=500000`）后删除它，`config.json` 同步移除且 `last_baud` 回退 `115200`；两步确认清空后 `bauds=[]` 且主页下拉只剩 11 档内置；自定义波特率在下拉里按数值排序且内置 `921600` 不被挤掉；自定义日志目录写入 `uart.log_dir`、相对路径拒绝且配置不变；放入 40 天/10 天/新日志、非 `.log`、子目录 `.log` 与模拟占用（`FILE_APPEND_DATA`+`FILE_SHARE_READ` 持句柄且 mtime 40 天）的 `active.log`：统计准确报出 `1` 个正在写入，30 天清理删 `old40.log` 并报告跳过 1 个（错误码 32），全部清理在锁定期间只删未占用的 `.log`，释放句柄后再清全部才删掉 `active.log`，非 `.log` 与子目录始终保留；恢复默认清掉 `uart.log_dir`；渲染器：默认 GL 启动（`renderer=opengl`），设置→渲染器二级面板为 OpenGL/D3D12 二选一分段（无截断），选 D3D12 写 `config.json`「"renderer":"d3d12"」且当前进程仍 GL（toast「渲染器已保存，重启后生效」、面板提示「重启后生效（当前：OpenGL）」），重启后实际 `renderer=d3d12` 且工具页 9 个 PNG 图标正常；从 D3D12 选 OpenGL 写回 `opengl`、进程仍 `d3d12`，重启后 `renderer=opengl`；D3D12 下窗口 900×600→1280×900 缩放渲染正常；`tools/benchmark_renderers.ps1 -Frames 20` 两侧均产出 bench 文件并对比（opengl/d3d12）；Python 运行环境（见上节）：3.14/3.8 venv 创建与库列表、设置抽屉 DLL 选择/浏览、`python` 终端命令（脚本/`-c`/`-V`/Ctrl+C）、`-m`（`pip --version`、脚本根模块跨 cwd 查找、缺参/`-i` 提示）、两个 python 示例脚本、Lua↔Python 调用与嵌套回调、venv 自动进入与 `.pth`、关闭时中断创建全部通过；
  harness 截图核对首页 9 卡片（1280 宽 4+4+1 居中、HEX/Base64/AES 图标透明底正常）、ASCII 表、电容表、电阻表 6 列合并单元格
  对照表（E6/E12/E24/E48/E96/E192 对齐）、CRC 下拉标签含多项式公式、CRC-16/MODBUS 计算
  （`123456789` → `4B37`）、HEX 模式；时间戳 1700000000123 ms → `2023-11-15 06:13:20.123`
  （Asia/Shanghai）、UTC 下 1700000000 → `2023-11-14 22:13:20`、`2023-11-15 06:13:20.123`
  → 1700000000 / 1700000000123、「填入当前」毫秒结果；分压器电路图叠加输入框布局、负载开关、
  标准电阻匹配 R1/R2=1.234 得 34 组（首组 39kΩ / 31.6kΩ、误差 0.0144%，与 Python 结果一致）、
  右侧同高结果面板（34/101 组表内滚动、点击行应用第 3 / 34 组联动 R1/R2）、Vin=5V 失焦
  触发计算 Vout=2.5V / 1.25mW、Vout=2.5V 失焦触发 Vout 匹配 101 组、Enter 触发 R1/R2 匹配；
  Vin 输入框 `3.3V` / `12` 居中显示、长文本溢出时收缩为起点滚动裁剪在框内；工具首页定宽卡片
  1280 宽 4+4+1、1600 宽 5+4、900 宽 2×4+1 且每行居中；自适应高度：Base64 900 高两输入域各
  243 高、AES 900 高各 154 高（对称等分）、HEX 启动 1080 高各 302 高、900→1100 实时拉伸后
  各 302 高，AES 700 高时两卡片保持 220 最小高且页面出现滚动；HEX/Base64/AES 输出滚动复位：输入 2400
  字符长文本生成超长输出，滚轮滚到底后点击输入区 Ctrl+A 替换为 `Hi`（AES 先填密钥/IV 并把输出显示切
  Base64），输出区分别在顶左显示 `SGk=`、`48 69`、24 字符密文 Base64（共 16 字节），不再因旧滚动位置
  显示空白；HEX/ASCII：`48 65 6C 6C 6F`→`Hello`
  （共 5 字节，可打印 5 个）、`Hello`→`48 65 6C 6C 6F`（大写带空格）、取消大写+空格→`48656c6c6f`、
  默认 UTF-8 下 `E4 B8 AD E6 96 87`→`中文`（6 字节可打印 2 个）、`D6 D0 CE C4` 报「按 UTF-8 解码
  失败：输入含无效的 UTF-8 字节序列」、切 GBK 后 `D6 D0 CE C4`→`中文`（4 字节可打印 2 个）、
  GBK 下粘贴 `中文`→`D6 D0 CE C4`（4 字节）、GBK 下含 emoji 报「按 GBK 编码失败：输入含无法用 GBK
  表示的字符」、UTF-8 中文→`E4 B8 AD E6 96 87`、CP1252 `E9`→`é`（1 字节可打印 1 个）、
  `41 09 0A 42 00 C3 BF` 开转义→`A\t\nB\0ÿ`（7 字节可打印 3）、`12 34`→`·4`（2 字节可打印 1）、
  手动 HEX→ASCII `123` 报奇数长度错误、`12GG` 报非 HEX 错误、清空重置；编码选择框已移至选项行
  右侧居右且与复选框同行；VSCode 标注选项 48 项去重、下拉可滚动，选 `Simplified Chinese (GBK)` 后 `D6 D0 CE C4`→`中文`（共 4 字节，可打印 2 个）；Base64 工具：输入 `Hello` 自动识别 ASCII 并自动编码 `SGVsbG8=`（共 5 字节，编码 8 字符）、粘贴含换行+空格的 `SGVs\n bG8=` 自动识别 Base64 并解码 `Hello`（5 字节可打印 5 个）、手动 Base64+Hex 用 `cui_hex_view` 显示 `0000 48 65 6C 6C 6F ... Hello` 且复制结果为 `48 65 6C 6C 6F`（5 字节）、显式 Base64 输出 `Hello`→`SGVsbG8=`（8 字符）、手动 Base64 `AAEC` 自动输出回退 Hex 视图 `00 01 02` 且显式 ASCII 显示 `···`（3 字节可打印 0 个）、自动识别 Hex `48 65 6C 6C 6F` 输出 ASCII `Hello`、GBK 下粘贴 `中文` 输出 HEX `D6 D0 CE C4`（4 字节）、GBK 下输入 Hex `D6 D0 CE C4` 输出 ASCII `中文`（4 字节可打印 2 个）、手动 Base64 `SGVsbG8*` 报非法 Base64 字符；AES：AES-128 ECB 无填充 `00112233445566778899aabbccddeeff`（密钥 `000102030405060708090a0b0c0d0e0f`）→ `69 C4 E0 D8 6A 7B 04 30 D8 CD B7 80 70 B4 C5 5A`（NIST 向量，Hex 视图逐字节一致）、AES-128 CBC PKCS7 加密 `Hello AES`（密钥 `0001...0e0f`、IV `1011...1e1f`）自动输出 Hex 视图 `89 54 3C 04 EC 8A 49 E2 2D 23 5D B5 C5 7E 95 B5`（16 字节）复制后切换解密+粘贴自动恢复 `Hello AES`（9 字节可打印 9 个）；CTR 流模式 `Hello CTR` 加密→解密自动恢复（9 字节，无填充、PKCS7 框禁用）；密钥 `0011` 过短时参数/输出红字提示；Base64 工具 `Hello AES` 自动识别 ASCII 并编码 `SGVsbG8gQUVT`（9 字节，12 字符）。

### 配置与 JSON 持久化

- **只有一个配置入口：`src/appconfig.c/.h`**。界面代码不碰文件、不拼 JSON，只调
  getter / setter；新增配置项就在这里加字段（读、写、默认值三处一起改）。
- **配置分成两份文件，按"要不要多开同步"划分**（这是最容易加错的地方）：
  | 文件 | 语义 | 存什么 |
  |---|---|---|
  | `config.json` | 共享设置，**实时同步** | theme、accent、renderer、python.dll、lexer.rules、find.history、uart.bauds、uart.favorites、uart.log_dir |
  | `state.json` | 本机状态，**只启动时读一次** | uart.fn_split、uart.last_baud、uart.ports、uart.lua_script、send.single（文本/编码/追加/RTS/DTR）、send.multi（指令表 + period_ms） |
  判据是"另一个窗口改了，这边该不该跟着变"：主题、规则、收藏是用户对这台机器的偏好，
  必须一致；"上次开哪个串口""输入框里那段命令""这屏摆着哪些指令条"只是上一个动作的
  残留，同步它只会互相打断（A 正在打字，B 启动把草稿换成自己的）。**加新字段时先回答
  这个问题再决定放哪**。
- **四张"键名相同的对象列表"按列式存**：`{"keys": [...], "values": [[...], ...]}`，
  即 `lexer.rules`、`find.history`、`uart.favorites`、`send.multi.items`。键名只写
  一次，值按列序逐行摆。这么做纯粹为体积：对象数组把 11 个键名重复 11 遍，光键名就
  一千多字节，占整个文件三分之一。读写统一走 `cfg_cols_open` / `cfg_cols_at`（按列名
  查，不依赖列序）/ `cfg_cols_pack`。
  **只认这一种形态，没有旧格式兼容层**：碰到对象数组就当这张表不存在、回默认值
  （`cfg_cols_open` 只认 `keys` + `values`）。新增同类表时照这四张写，**keys 数组的
  顺序必须与写值时 append 的顺序一一对应**，对不上就是把 foreground 读成 bold。
  短行按"字段缺失"处理（`cfg_cols_at` 越界返回 NULL），整行写成非数组则跳过该行
  （`cfg_cols_row_ok`）——手改坏了不该让程序崩。
- **排版自己做（`cfg_buf_json`），不要用 `JSON_INDENT`**：Jansson 对数组一视同仁
  "每个元素一行"，列式的 values 会被打回原形（实测只省 16%，等于白改）。规则两条：
  元素全是标量的数组写成一行（`["ERR",false,...]`），其余照缩进两格换行。转义、数字、
  非 ASCII 的 `\u` 仍然全部交给 Jansson（对子树用 `JSON_COMPACT | JSON_ENCODE_ANY`
  紧凑 dump 嵌进来）——**别在这条路径上手写引号/反斜杠转义**。`JSON_ENCODE_ANY`
  是必须的，少了它 dump 一个字符串键名会直接返回 0、整份配置写不出来。
- 目录：`%LOCALAPPDATA%\<CIMTOOLS_APP_NAME>\`，目录名由 `appconfig.h` 的
  `CIMTOOLS_APP_NAME` 宏决定（当前 `CIMTools`）。两份文件各自在第一次运行时整份写出
  （含默认值），方便手改。
- 写盘时机是"改了就写"，但两份的写法不同：`config.json` 是**读-改-写**（拿
  `config.lock` → 重新读盘 → 只覆盖本次改的子树 → 原子替换），`state.json` 是
  **整份覆盖**（它没有别人的字段要保）。都走 `xxx.json.tmp` +
  `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)` 原子替换。不要改成"退出时统一写"，
  用户会以为设置没保存。
- 老版本（单文件）升级：`state.json` 不存在时，从 `config.json` 里把状态字段读进内存、
  写进 `state.json`，再把它们从 `config.json` 删掉（`cfg_patch_shared` 末尾的 prune，
  无条件执行）。所以**别在 `config.json` 里重新加回那些字段**——会被下一次写盘删掉，
  而且 loader 也不会读。`send.multi` 是后搬过去的，另有一条"state.json 里没有这张表
  而 config.json 还留着就补搬一次"的判断（`cfg_has_send_multi`），搬完同样被 prune 清掉。
- 发送面板的**周期只有一个数**（两个页签说的是同一件事），它跟着 `send.multi` 存在
  `state.json` 里；state.json 的 `send.single` 没有 `period_ms`，内存里的
  `cim_send_state.period_ms` 只是镜像。改这条规则要同时改 `cfg_apply_send_multi` /
  `cfg_apply_send_state` / 三个 setter，四处必须一致，且 `cfg_apply_state` 里多条必须
  排在单条**前面**（镜像才有值可取）。
- 不落盘就得靠每帧 tick 的唯一一项是**查找历史**：它由组件在"导航到结果"那一刻
  维护，宿主拿不到回调。主循环每帧调 `cim_config_tick()`，比一次 revision 整数，
  变了才写。加其它"组件侧被动变化"的配置时照这个模式做。
- 字段缺失、类型不对、整份 JSON 解析失败，一律**保留默认值**并继续启动；默认值必须
  与改动前的硬编码值完全一致（老用户升级不该看到界面突变）。当前默认：深色主题、
  蓝色强调色、11 条高亮规则。
- 词法规则由配置提供、全程序共用一套：`logview_shared_rules_create()` 只是把
  `cim_config_rules()` 拿到的表编译成 `cui_logview_rules`，日志页与每个串口面板都走它。
  改规则就等于改配置，不要在别处再写一份正则表。
- 规则抽屉里的规则文本**失焦 / 回车才提交**（`CUI_BLURRED | CUI_SUBMITTED`），
  打字只改草稿、不写盘。别改回"按键即生效"：每按一个键就重编译整张正则表、让所有
  视图重扫一遍，正文会一直"失去高亮 → 补回来"，看起来就是日志在闪。抽屉关闭时
  要补一次提交（输入框跟着抽屉消失，不会再收到 BLURRED）。
- 换词法回调（`cui_logview_view_set_lexer`）**不能丢掉正文的样式快照**：丢了就等于
  下一帧整屏按默认前景色重画，实测改一条规则会连续两帧"整篇变灰"再恢复。旧快照
  持有缓存块的引用计数，是安全的；`lv_appearance_poll` 会在新样式补齐后换掉它，
  这期间看到的是"旧分段 + 新配色"，最多一两帧。结果面板里逐行抓的样式要照旧释放。
- 样式段容量 `LX_RUNS`（`widget/cui_logview_scan.c`）是**每块** 32 KiB 的上限，
  不是整个文件。4096 段只够 30 KiB 左右的文件：再大的文件整块按 LIMIT 丢弃，
  表现是"前几行有颜色、之后整篇灰掉"，改规则也救不回来（块级缓存里没有样式）。
  普通日志 70~90 字节一行就要十几段，所以留到 16384。遇到"大文件突然没高亮"，
  先看 `cui_logview_lexer_state.status` 是不是 `CUI_LOGVIEW_LIMIT`。
- 查找历史同样是全局一份（`cui_logview_history`，最多 `CUI_LOGVIEW_HISTORY_MAX`
  即 100 条，MRU + 文本/选项去重）：`cim_config_history()` 返回对象，
  每个视图用 `cui_logview_view_set_history()` 接上（borrowed，不转移所有权）。
- 自定义波特率只在**设备接受之后**才记：`uv_port_open_serial()` 成功、
  或 `uv_apply_param(UV_PARAM_BAUD)` 成功时写 `cim_config_baud_add()`；内置档不入库。
  设置抽屉也可手动增删。候选池容量 `UV_BAUD_POOL_MAX = 64`（内置 11 档 + 自定义最多
  24 档，旧值 24 会把大内置档挤掉）；配置增删后 `uartview_page_sync_bauds()` 调
  `uv_baud_pool_rebuild()` 按「内置表 + 当前自定义表」**完整重建**候选池，因此删掉的
  自定义波特率会立刻从主页/状态栏下拉消失（正在打开的某一路当前速率仍由 `uv_baud_field`
  补画出来）。删除的若是当前默认 `last_baud`，`appconfig` 会把 `last_baud` 回退到
  `115200`（写 `state.json`），防止 `uv_setup_baud_sync()` 下一帧把它又插回候选池。
- 默认波特率是另一个字段 `uart.last_baud`（`cim_config_baud_last()` /
  `cim_config_set_baud_last()`），与上面的候选表不是一回事：候选表是"能选的档"，
  这个只有一个值，是主页「打开串口」预填的那个。**每次成功打开/调整速率都写一次**
  （内置档也写），主页在 `uv_draw_setup()` 开头调 `uv_setup_baud_sync()` 每帧对齐
  它。它在 `state.json` 里，所以**别的实例连上设备后这边不会跟着变**——这是拆分之
  后的有意行为（以前是共享的）。编辑中的下拉不动（`cui_focused_id` 比对
  `UV_SETUP_BAUD_ID`）。
- 最近串口是 MRU 列表（`cim_config_port_add()`，`ports[0]` 即上次打开的那个）；
  首页在"当前没有选中项"时用它做默认值，设备不在了才退回列表第一项。同样在
  `state.json`，不同步。

### 串口参数设置抽屉（波特率 / 日志目录 / 日志清理）

- **入口**：侧栏「设置」→「串口参数…」（图标 `CUI_CODICON_PLUG`），打开 `src/serial_settings.c`
  的 `serial_panel_draw`；`main.c` 持有 `serial_settings` 与 `serial_settings_open`，
  抽屉内部用 `cui_scroll` 包裹三张 `cui_card`。
- **自定义波特率**（存 `config.json` 的 `uart.bauds`，上限 `CIM_CONFIG_BAUD_MAX=24`，MRU 在前）：
  支持手动输入添加（纯数字 50–4000000，内置 11 档去重提示不重复入库）、「设为默认」
  （写 `state.json` 的 `uart.last_baud`）、单条删除、「清空自定义」（两步确认）。
  单条/全部删除立即写盘并调 `uartview_page_sync_bauds()`。
- **串口日志写入目录**（存 `config.json` 的 `uart.log_dir`；空串/缺省 = 默认目录
  `<配置目录>\logs`）：`uv_port.c` 的 `uv_raw_open` 每次新建原始日志（打开串口、
  点状态栏「清理」换文件）时调 `serial_log_dir_resolve_w` + `serial_log_dir_ensure_w`，
  因此保存目录后**不需要重启**；已经打开的串口继续写自己手里已打开的句柄（抽屉里已写明）。
  保存时做规范化（盘符或 UNC 绝对路径、去首尾空白、去末尾反斜杠）、递归建目录和写入测试；
  与默认目录相同时写空串（`cfg_patch_shared` 从 `uart` 删掉 `log_dir` 键），保持「默认」语义。
- **统计与安全清理**（`src/serial_log.c`）：
  - 只统计/清理已生效目录**直属的 `*.log` 普通文件**：不递归子目录、跳过
    `FILE_ATTRIBUTE_REPARSE_POINT`、不碰 `.txt` 等其它扩展名。
  - 占用判断：用 `GENERIC_WRITE` + `FILE_SHARE_READ` 试开，失败码为 `ERROR_SHARING_VIOLATION`
    或 `ERROR_LOCK_VIOLATION` 记为正在写入。**不要改用 `dwDesiredAccess=0`**——Windows
    对 0 访问只查元数据、不做共享冲突检查，会误报空闲。
  - 删除安全：统计与「可清体积」排除正在写入的文件；清理按文件**最后修改时间**
    （7 天 / 30 天前，「全部日志」也始终排除正在写入的）执行 `DeleteFileW`。`rawlog_open`
    只给 `FILE_SHARE_READ`（不给 `FILE_SHARE_DELETE`），因此本进程或其它实例正在写的日志
    句柄在 Windows 层就删不掉，失败计入 `skipped_count`（通常错误码 32），删除结果通过
    toast / `cui_alert` 报告删除数、释放字节数与跳过数。删除由 `cui_confirm_button` 二次点击确认。
  - 文件 `rawlog` 里那个「打开串口失败无文件红字」逻辑不变；目录不可写时状态栏照样红显。

### 多开：同一台机器跑多个实例

程序支持多开（没有单实例互斥）。**同一台机器上有两份文件，但只有 `config.json`
参与多开协调**；`state.json` 各写各的（启动读一次、之后只写不读）。改这块代码前
必须先理解下面几条：

1. **共享配置的写盘是"读-改-写"，不是"整份倒出去"**。`cfg_commit_shared()` 的流程
   是：拿 `config.lock` → 重新读盘上的 JSON → 只覆盖本次 dirty 的那几个子树
   （`theme`/`accent`、`python.dll`、`renderer`、`lexer`、`find.history`、`uart.bauds`、`uart.favorites`、`uart.log_dir`）→
   临时文件 + 原子替换 → 放锁。所以另一个实例（或用户手工）写的
   字段、以及将来版本新增的未知字段都不会被抹掉。**新增共享项时要同时加一个
   `CFG_DIRTY_*` 位和对应的 `cfg_patch_*`**，不要图省事把整个 root 重新生成一遍。
   新增**状态**项则写进 `cfg_patch_state()`（它不看位，整份覆盖写）。
2. **互斥用锁文件** `%LOCALAPPDATA%\<APP>\config.lock`（`CreateFileW` 共享模式 0
   独占打开），不是命名互斥量：`Local\` 命名空间按会话隔离（同用户两个会话会拿
   到两把不冲突的锁，等于没锁），`Global\` 又要权限；文件锁还能在进程崩溃时由
   系统自动释放。等锁上限 200 ms，等不到就跳过、dirty 留着下一帧再试——配置晚
   一帧落地没关系，卡住界面才是大事。`state.lock` 同样存在，但它只解决"两个进程
   同时替换同一个文件"的竞争，不承担任何一致性职责。
3. **列表型配置写入时做并集**（`cfg_patch_history/bauds`）：本地 MRU 顺序在前，
   盘上有而本地没有的接在后面。并发下顺序只能近似；对**新增**而言一条都不能丢。
   **波特率删除用墓碑**实现：`cim_config_baud_remove` / `cim_config_baud_clear` 把删掉
   的速率记进 `g.baud_tomb[]`（同时从 `g.baud` 移除），`cfg_patch_bauds` 并集时跳过墓碑
   里的速率；`cfg_write_json` 成功落盘后清空墓碑（写失败保留墓碑下次重试），重新添加
   同一速率则经 `cfg_baud_untomb` 撤掉它的墓碑。查找历史仍只有并集/组件自管，无 tombstone。
   例外是**收藏**（`cfg_patch_favorites`，整表覆盖）：它有明确的删除动作，并集会让
   删掉的卡从盘上"复活"；写入又只发生在用户显式增删/置顶那一下，冲突窗口极小。
   别的实例改了收藏由 `cfg_reload_shared()` 整份吸收
   （`cim_config_changes::favorites`）。`uart.ports` 以前也在并集里，现在归状态文件，
   直接整表覆盖。

同步进来的一半：

- 后台线程（`cfg_watch_proc`）用 `ReadDirectoryChangesW` 盯住配置目录，只认
  `config.json`（`state.json` / `.tmp` / `.lock` 一律不理，否则自己写状态会把自己
  叫醒）；命中就置标志并 `PostMessage(hwnd, WM_NULL)` 把睡在消息循环里的主循环
  叫醒。窗口句柄由 `cim_config_attach_window()` 在 `cui_app_create()` 之后交给它。
- **监听线程停止必须取消并回收挂起的重叠 I/O**：`cfg_watch_proc` 的 `OVERLAPPED`/缓冲区
  堆分配（`cfg_watch_io`），循环退出时若还在 `ReadDirectoryChangesW` 等待中，先
  `CancelIoEx` + `cfg_reap_overlapped()` 有界等待其收尾（500ms 轮询），再关事件与目录句柄；
  超时则故意保留 `io`/事件/目录句柄（防内核随后写已释放内存）。`cfg_watch_stop` 先清
  `g.wake`，`WaitForSingleObject(watch_thread, 1000)` **必须检查是否 `WAIT_OBJECT_0`**：
  超时时不能关线程仍可能访问的 `g.watch_stop` 事件（线程句柄也保留不关）。
  `cim_config_shutdown()` 先 `cfg_watch_stop()` 再落盘/释放历史；`main()` 退出顺序是
  **先 `cim_config_shutdown()` 后 `cui_app_destroy()`**（监听线程可能 PostMessage 到主窗口）。
- 主循环在 `draw()` 的**最前面**调 `cim_config_tick()`（早于任何绘制，本帧就用
  最新值）。它按顺序做三件事：补写上一帧没写成的（两份都补）→ 把组件侧的新查找
  历史落盘 → 盘上内容哈希与"自己上次写下的字节"不同就整份吸收，并返回
  `cim_config_changes`。
- `cim_config_changes` 只报"真的变了的部分"，`main.c` 据此增量刷新：
  `theme` → 改 `s->light` + `cui_set_accent`；`renderer` → 只同步 `s->renderer` 菜单选择项
  （重启生效，不热切换）；`lexer` → `logview_page_reload_rules()` +
  `uartview_page_reload_rules()`；`bauds` → `uartview_page_sync_bauds()`（完整重建候选池，
  新增和外部删除都生效）；`uart_log`（`cfg_sig_uart_log` 哈希变化）→ `main` 不用额外动作，
  `uv_raw_open` 每次开文件直接读最新配置，设置抽屉自己比对 `cim_config_uart_log_dir()`
  同步草稿与统计。`history` 不用管（共享对象就地替换，视图手里的指针一直有效）；
  `favorites` 由卡片区每帧从配置读。
  **结构体里没有 `baud_last` / `ports` / `fn_split`**——它们在状态文件里，不会从
  别人的改动里来，`uartview_page_apply_fn_split` 就是为此删掉的。
- 标量型配置（`theme`）没有并集语义：后写的就是最新值。别给它们套 MRU 那套合并
  逻辑。
- 兜底：`ReadDirectoryChangesW` 在网络盘或某些安全软件下会丢通知，所以 tick 里
  每 1 秒还会 `GetFileAttributesExW` 一次（只比 mtime + 尺寸），丢了最迟 1 秒也能同步。
- 换词法规则必须**先接新表、后放旧表**：视图里存的是 `cui_logview_rules*` 裸指针
  （painter 与 lexer 回调的 user），顺序反了就是 use-after-free。延迟销毁队列里的
  视图也要一起接（`logview_page_reload_rules` 已处理）。
- 整份文件解析失败（用户在编辑器里改到一半）时**保留当前设置、不覆盖他的文件**，
  记下这份坏内容的哈希避免每帧报错；等下一份干净的内容再吸收。刚启动时读不到
  可用文件才是"写一份默认值出来"。

调试开关：`CIM_CONFIG_DIR=<目录>` 可把配置目录换到任意位置。多实例验收就拿它
把两个进程圈在 `build/verify/cfgX` 里，不污染开发机的真实配置。

### 状态栏的宽度预算（条目为什么会被省掉）

- 栏放不下时不会把条目挤成「Sa…」，而是**从后往前整条省掉**（手机/窄窗口里先
  只留图标、连文字也去掉）。判定只用上一帧的数据：`avail`（栏宽 − 左右内边距）
  与 `need`（所有条目宽度之和），这是立即模式布局决定的，本帧量不到本帧的宽度。
- **每个条目报的必须是它节点的最终宽度**，含自己的内边距、但不含与前一项的间距；
  间距（`CUI__STATUS_GAP`）由栏统一记。两种报法：
  - 只有文字和一个图标 → `cui__status_fits(ui, 文字宽, has_icon, extra, &icon_only)`；
  - 自己算得出整块 → `cui__status_fits_node(ui, node_w)`。**扩展控件一律用这个**：
    它们的宽度里已经包含了自己的内边距，再走 `cui__status_fits` 会被当成"文字宽"
    多补 12 点，一个控件白占 12 点，几个下来栏就会在还剩一大截空位时提前省条目
    （这就是「窗口缩小时中间明显有空、右边却少显示几个」的成因）。
- 分隔线也占宽度（1 点线 + 两侧间距），`cui_separator` 在栏里会自己记账；只认栏
  那一行的直接子节点，浮层里的分隔线不归栏管。
- 省条目不是"一刀切"：某条太宽被跳过，它后面窄的条目仍可能放下。自测里有回归项
  把这条规矩钉住（`widget/tests/test_status_ext.c` 的「宽度预算」组）。

### 选择器的自定义输入

- `cui_select_opts` / `cui_status_select_opts` 的 `editable` 会让列表末尾多出「自定义…」，双击触发器同样进编辑；`custom_value` 必须给够 `custom_value_cap`。
- 下标语义：表内项落在 `[0, count)`，自定义值用 `*index == count` 表示，文本在 `custom_value` 里。读值时两者都要看，不能只把 `*index` 当下标查表。
- 校验回调 `custom_check(text, custom_user)` 收到的是已去首尾空白的文本；返回 false 时控件自己弹轻提示并把下标和文本一起回退，业务侧不用再补救。
- **失焦 = 提交，Esc = 取消**：用户填完速率最常见的收尾动作是直接去点旁边的按钮，没人会先按回车。所以 `CUI_BLURRED` 只有在按了 Esc（这一帧的 `kpressed` 里还有它）时才还原，否则校验通过就按 `*index == count` 收下、返回 changed。**别改回"失焦即取消"**：那样刚打的值会被悄悄还原，接着用的是上一个速率，这一档也永远不进候选表（下拉里找不到它）。失焦的非法输入静默还原，不弹提示——那是用户已经放弃的输入。
- 进入编辑要「延迟一帧」：选中「自定义…」的那一帧弹层正在收场，会在 `cui__popup_end` 里清焦点，同帧接管输入框必失效。控件内部用 `want_edit` 标记推到下一帧。
- 编辑期间不要再调 `cui__popup_begin`，否则列表的弹簧动画会冻在半路；进编辑时把弹簧就地归零。
- 内联编辑器用 `CUI__FIELD_BARE` 样式，靠 `cui_input_opts.height > 0` 在单行时也能压到指定高度，不要新建一种输入控件。

## 构建

### 产物落点：中间物一律进 `build/`（硬规则）

**不许把编译中间产物放到仓库根目录，也不许散落在 `src/`、`widget/`、`cui/` 里。**
根目录出现 `*.obj`、`*.pdb`、`*.ilk`、`*.log`、测试用 `.exe` 都算违规——它们会
被误提交、会让 `git status` 变吵、也会让下一次构建拿到过期的对象文件。

固定布局（`build/` 已在 `.gitignore`，整个目录可以随时删掉重建）：

```text
build/
  obj/app/         Release 全量构建的 .obj
  obj/harness/     --harness 构建的 .obj（与 app 分开，避免 main.obj 撞车）
  obj/check/       --check 语法检查的 .obj
  log/*.log        cl / link 的完整日志（GBK，看之前先 iconv）
  harness/         注入版调试 exe
  verify/          验收截图（要找证据就翻这里）
```

三条约束一起保证这件事：

1. `win32/CIMTools.vcxproj` 的 `IntDir` 是 `$(Platform)\$(Configuration)\obj\`
   （落在 `win32\x64\Release\obj\`），下面再按模块分子目录：
   `app\`（`src` + `src\uartview`）、`cui\`、`widget\`、`serial\`、`lua\`（`lua/src`
   + `lua/ext` + `lua/resource`）、`pcre2\`、`jansson\`、`uv\`、`curl\`（`lib` + `ext`）。
   这些都被 `.gitignore` 的 `*.obj` / `obj` 挡住，不进仓库；要清就 `make clean`。
2. `Makefile` 的 `all` 编完会把 exe 拷一份到仓库根目录（`./CIMTools.exe`，同样被
   `*.exe` 忽略，方便直接双击）；`make rebuild` 不拷。
3. `tools/build_app.sh` 的 `OBJDIR` / `LOG` / 调试 exe 全在 `build/` 下。

唯一允许出现在源码目录树里的产物是最终可执行文件 `win32\x64\Release\CIMTools.exe`。

### 快速构建（本机首选，不需要 msbuild）

**必须用 Git Bash，不能用 PATH 里的 `bash`**：本机 `C:\Windows\system32\bash.exe`
是 WSL（Linux 环境，看不到 `/c/…` 的 Windows 路径，也没有 cl.exe），脚本会在
"找不到 MSVC" 处退出。正确调用：
`& 'C:\Program Files\Git\bin\bash.exe' tools/build_app.sh`（PowerShell 里）。
脚本按候选目录探测 VS（Community / BuildTools / Professional / Enterprise，
含 x86 安装路径），本机命中的是
`C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`；
特殊安装位置用环境变量 `CIM_VSDIR`（Git Bash 风格路径）显式指定。

**GitHub 走 PAC 系统代理**：本机直连 `github.com` 间歇不通；系统 PAC
（`http://127.0.0.1:1182/proxy.pac`）把 `*github.com` / `*githubusercontent.com`
指向 `PROXY 127.0.0.1:1181`。gh（Go）与 git 不读 PAC，命令行操作 GitHub 前设
`HTTPS_PROXY=http://127.0.0.1:1181`（`HTTP_PROXY` 同），否则设备码/推送会
超时或被重置。

```bash
bash tools/build_app.sh                # 正式构建 → win32/x64/Release/CIMTools.exe
bash tools/build_app.sh --harness      # 注入版调试构建 → build/harness/CIMTools.exe
bash tools/build_app.sh --full         # 先清 build/obj/app 再全量编
bash tools/build_app.sh --check src/uartview.c   # 只语法检查，不链接
bash tools/build_app.sh --symbols      # Release 也带 PDB（UMDH/cdb 要调用栈时用）
```

脚本做的事：定位最高版本 MSVC 与 Windows SDK → 从 `win32/CIMTools.vcxproj`
读源文件清单（工程文件是唯一权威，新增文件不会漏）→ `cl /c` → `link`。
参数与工程保持一致（`/W4`、`/utf-8`、`/MD`、`/O2`、`CUI_WIN_TEXT`、pcre2 三个宏）。
Jansson 的 `jansson/include`、`jansson/src` 也在头文件搜索路径中，源文件清单同样来自
`win32/CIMTools.vcxproj`。Lua 的头在 `lua/src`（没有单独的 `include/`，`lua.h` /
`lualib.h` / `lauxlib.h` 与实现同级），调用方直接 `#include "lua.h"`。

判读输出：最后一行 `[ok] … 警告 N 错误 0` 才算过。11 条警告是 vendored
`pcre2`（11 条，`C4267`/`C4244`）的既有噪声（脚本已过滤掉它们，剩下的都是自己的
告警，要当真）。

**源文件清单分五批编，第三方各自 `/W0`**（脚本里的 `1/4` … `1e/4`）：

| 批 | 目录 | 级别 | obj 子目录 |
| --- | --- | --- | --- |
| `1/4 C` | 自有代码（`src/`、`widget/`、`cui/`、`serial/`、`lua/ext`、`curl/ext`…） | `/W4` | 根 |
| `1b/4 C(uv)` | `libuv/src` | `/W0` | `_uv` |
| `1c/4 C(curl)` | `curl/lib` | `/W0` | `_curl` |
| `1d/4 C(jsn)` | `jansson/src` | `/W0` | `_jsn` |
| `1e/4 C(lua)` | `lua/src`（`C4701` 三十条全在 `lvm.c`，`C4310` 在 `lcode.c`） | `/W0` | `_lua` |
| `1i/4 C(iconv)` | `libiconv/lib` + `libiconv/libcharset/lib`（GNU libiconv 1.19） | `/W0` | `_iconv` |
| `2b/4 rc` | `assets/app.rc` → `$(IntDir)res/app.res`，链接时一起喂给 `link` | — | `res` |

`.rc` 里的路径相对 **`.rc` 文件所在目录**解析（`icons\\icon.ico` → `assets/icons/icon.ico`），
不是相对工作目录；脚本那条路额外给了 `/I<assets>` 兜底。两条路（`make all` 与
`tools/build_app.sh`）都要带上 `.res`，漏了就是"图标没了但不报错"。

**obj 必须按库分子目录**：`cl /c a.c b.c /Fo<dir>\` 的 `.obj` 名只取 basename，而
`version.c` 在 curl / jansson / libuv 里各有一份，`error.c` 在 jansson 与 libuv 里
各有一份。扔一个目录会互相覆盖，症状是"源文件编过了、链接时一片符号找不到"。链接
时脚本递归 `find`。改过目录结构后第一次构建要加 `--full`，否则老 `.obj` 会撞出
`LNK2005 已经在 xxx.obj 中定义`。

`vcxproj` 里第三方库用 `*` 通配符列（`..\curl\lib\*.c`、`..\libuv\src\win\*.c`），
新增文件不用改工程。`build_app.sh` 先用 `compgen -G` 在 POSIX 相对路径上展开、
再逐个 `cygpath`——**不要把通配符直接喂给 `cygpath -m`**，它会把 `*` 吃掉。

只想编 HTTP 相关的测试/例子时用 `tools/build_http.sh`（见 `curl/README.md`），
不要为了跑一个例子去全量编 GUI。

### 正式工程构建（MSBuild）

用户机器上可以走 MSBuild；沙箱里 `msbuild` / `.bat` 被拦，只有 `cl`/`link` 能直接调。

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" `
  -latest -products * -requires Microsoft.Component.MSBuild `
  -find "MSBuild\**\Bin\MSBuild.exe"

& $msbuild .\win32\CIMTools.vcxproj `
  /p:Configuration=Release /p:Platform=x64 /m
```

输出：`win32\x64\Release\CIMTools.exe`（中间物在 `win32\x64\Release\obj\`）。

本机更常用仓库根目录的 `Makefile`——它先按需探测 MSVC 环境（`export_msvc.bat`
生成 `msvc_env.bat`），再 `call` 环境跑 msbuild，省得自己开开发者命令行：

```bash
make all        # 增量构建 → win32\x64\Release\CIMTools.exe，并拷一份到 .\CIMTools.exe
make rebuild    # /t:Rebuild：清完再编（改过 obj 目录结构、或撞 LNK2005 时用）
make clean
make env        # 只验证环境加载（where msbuild）
```

输出详细程度用 `V` 控制（改的是 msbuild 的 `/v:`，不是 make 自己的回显）：

| 命令 | msbuild 级别 | 每个源文件打什么 |
| --- | --- | --- |
| `make`（默认） | `minimal` | 只有一行文件名，如 `  uv_lua.c` |
| `make V=1` | `normal` | 文件名 + 完整命令行（`/I` `/D` `/Fo` … 一屏） |
| `make V=2` | `detailed` | 再加任务级细节，排 msbuild 自身问题时用 |

`/v:minimal` 下警告和错误照常打，只是不再回显编译命令行。

工程里有几处**不能动**的元数据，删了就是链接期一片未解析：

- `..\libuv\src` 必须在包含目录里。`src\win\*.c` 里的 `"internal.h"` 靠同目录相对
  包含能找到，但 `core.c` / `pipe.c` / `getaddrinfo.c` 要的是上一级的 `queue.h`、
  `uv-common.h`、`idna.h`，少了就是 `C1083`。
- 每个模块的 `ClCompile` 条目都必须带 `ObjectFileName`，落到 `$(IntDir)<模块>\`。
  msbuild 默认把 obj 拍平，而 `version.c`（libuv/curl/jansson）、`error.c`
  （libuv/jansson）、`snprintf.c` 与 `winapi.c`（libuv/curl）同名，覆盖后
  症状是"源文件都编过了、链接时 `uv_version_string` / `curl_version_info` /
  `pNtQuery*` 找不到"（配 `MSB8027` 警告）。`build_app.sh` 那条路是靠 obj 子目录
  解决的，两条路必须一致。
- 厂商宏（`_WIN32_WINNT=0x0A00`、`WIN32_LEAN_AND_MEAN`、
  `_CRT_NONSTDC_NO_DEPRECATE`）挂在 libuv 与 curl 的四个条目上（item 级），
  不污染自有代码。

新增 `.c/.h` 时必须同步修改：

- `win32/CIMTools.vcxproj`
- `win32/CIMTools.vcxproj.filters`

例外：`curl/lib/`、`curl/ext/`、`libuv/src/` 下用通配符统一收，新增文件不用改工程；
但**别在 `curl/include`、`libuv/include` 之外新增目录层级**，通配符只覆盖一层
（`..\curl\lib\*\*.c` 不含更深的子目录）。

不要用简单 `gcc` 命令代替正式工程构建。`tools/build_app.sh` 之所以可信，是因为
它逐字复用了工程里的编译选项与源文件清单。

## 验证

最低验证要求：

1. `bash tools/build_app.sh` 全量构建 0 错误；自己的文件 0 警告。
2. UI 改动必须有截图，并且**看一眼**（`ViewImage` / `measure_png.py zoom`），
   不要只看"构建通过"。
3. 组件级改动跑对应自测，退出码 = 失败数：
   `widget/tests/test_status_ext.exe --selftest`（38 项断言）、
   `widget/tests/test_line_plot.exe --selftest`（134 项断言，编 + 跑用
   `cmd.exe //c "widget\\tests\\build_line_plot.bat run"`）。
   改默认窗口/缩放语义时**必须同步更新用例里的旧期望值**，否则自测会以"期望过期"红一片。
4. 串口改动用本机活动端口或成对虚拟串口验证；成对串口可用时也可以编
   `serial/tests/test_loopback.c` 做双向完整性测试。
5. 验收截图放 `build/verify/`，临时脚本与中间文件随手删（`build/` 整个可删）。

内置截图（不需要改一行代码）：`cui_app` 会按帧号存 PNG 后自行退出。

```bash
timeout 30 env CUI_SCREENSHOT=build/verify/shot.png CUI_SCREENSHOT_FRAMES=90 \
  ./win32/x64/Release/CIMTools.exe
```

- 截图是**逻辑点 1:1**（1200×800），不是放大后的像素，所以 `ui->hits` 里的
  `rect` 可以直接当鼠标坐标用，省掉 DPI 折算。
- 帧数别小于 40：弹簧动画约 0.4 秒收敛，前 30 帧布局还在稳。

像素量测：`python3 .agent/skills/cui-component-dev/scripts/measure_png.py`

```bash
python3 …/measure_png.py build/verify/shot.png info          # 尺寸与角落颜色
python3 …/measure_png.py build/verify/shot.png zoom \
        --x0 300 --y0 770 --x1 430 --y1 800 --scale 10 \
        --out build/verify/zoom.png                          # 放大看细节
```

抓**整窗**（含标题栏/边框）：内置截图只有客户区，`DWMWA_USE_IMMERSIVE_DARK_MODE`
这类非客户区的改动必须整窗才看得见。用现成的 `tools/cap_window.ps1`
（`PrintWindow` + `PW_RENDERFULLCONTENT`）：

```powershell
$env:CUI_SCREENSHOT="$PWD\build\verify\never.png"; $env:CUI_SCREENSHOT_FRAMES="1000000"  # 让它一直跑
$p = Start-Process "$PWD\win32\x64\Release\CIMTools.exe" -PassThru; Start-Sleep -Milliseconds 2000
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\cap_window.ps1 -ProcessId $p.Id -Out build\verify\shot_full.png
# 改 config.json 里的 theme 再抓一张，量标题栏中点颜色就能定论
```

- 本机默认执行策略禁止直接 `.\tools\cap_window.ps1`，要用上面 `-File` 的形式调用；
  抓取和"改配置"最好在同一段命令里完成，命令结束子进程会被回收。

- PNG 尺寸 = 窗口像素尺寸，**客户区从 y ≈ 32 开始**（100% 缩放），标题栏在 0..31。
- 判据：标题栏中点像素深色约 `(29,34,32)`、浅色约 `(236,247,242)`，与客户区角落
  的颜色同步变化。标题栏浅色时带系统窗口色（个性化里的主题色），不是我们的
  `BACKGROUND`，不要按 RGB 精确值去断言。

串口设备诊断：

```powershell
pnputil /enum-devices /class Ports /connected
```

多实例同步验收（配置目录用 `CIM_CONFIG_DIR` 隔离，别动真实配置）：

```bash
D=$PWD/build/verify/cfgX; rm -rf $D
# B 先跑（不做任何操作，只截图），1 秒后 A 点开侧栏"设置 → 浅色"
timeout 40 env CIM_CONFIG_DIR=$D CUI_SCRIPT="" \
  CUI_SCREENSHOT=build/verify/b.png CUI_SCREENSHOT_FRAMES=300 ./build/harness/CIMTools.exe &
sleep 1
timeout 25 env CIM_CONFIG_DIR=$D CIM_SCRIPT="40:click:34,763;48:click:152,717" \
  CUI_SCREENSHOT=build/verify/a.png CUI_SCREENSHOT_FRAMES=90 ./build/harness/CIMTools.exe
wait
python3 .agent/skills/cui-component-dev/scripts/measure_png.py build/verify/b.png info
```

判据：`b.png` 的角落颜色从深（`(25,28,33)`）变成浅（`(236,243,255)`），
`config.json` 里 `"theme": "light"`。侧栏"设置"条目在紧凑模式下的命中矩形是
`6,734 56x58`，菜单项"浅色"是 `84,701 136x32`、"深色"是 `84,743 136x32`
（用 `CIM_SCRIPT="40:nodes:600"` 现查最稳，窗口尺寸变了坐标就会变）。

验收"外部改动被同步"更省事的办法：让实例一直跑，用 python 直接改
`$D/config.json`（改 `theme`、改某条规则颜色、或往 `uart.bauds` 里加一档），
再截图看界面跟着变、状态栏出现"高亮规则已按配置更新"。**只改一个字段**还能
顺带验证补丁写：写回之后文件里其它字段（尤其是手加的未知字段）必须原样还在。

验收"`state.json` **不**被同步"要用同一个套路反着做：实例跑起来之后改
`$D/state.json` 的 `uart.last_baud`（主页「打开串口」预填的就是它），再截图——
**数值必须还是原来那个**；然后重启一次，同一张图应变成新值。注意每一次外部改动
都要敲一下主循环才会出帧（`touch` 一下文件即可，watcher 会 `PostMessage` 唤醒），
否则截图拍到的是改动之前的那一帧。

## 调试

### 用脚本点界面：注入 harness

改不动鼠标的时候（无人值守、AI 自动验收、复现"我点了但没反应"），用
`tools/harness/inject.c`：它在 `CIM_HARNESS` 宏下被编进主程序，每帧按脚本往
CUI 里灌鼠标与键盘事件，等价于真人操作。

```bash
bash tools/build_app.sh --harness          # → build/harness/CIMTools.exe
timeout 30 env \
  CIM_SCRIPT="40:click:634,563;60:dclick:365,786;72:text:256000;76:key:enter" \
  CUI_SCREENSHOT=build/verify/edit.png CUI_SCREENSHOT_FRAMES=84 \
  ./build/harness/CIMTools.exe
```

脚本是 `帧号:动作:参数`，用 `;` 分隔：

| 动作 | 含义 |
|---|---|
| `move:X,Y` | 移动鼠标（逻辑点） |
| `down:X,Y` / `up:X,Y` | 按下 / 抬起左键 |
| `click:X,Y` | 单击，自动展开成 f 移入 → f+2 按下 → f+3 抬起 |
| `dclick:X,Y` | 双击，再补一次按下/抬起（f+6 / f+7） |
| `text:HELLO` | 投递字符（中文也可以） |
| `key:enter` | 按键：enter / esc / backspace / delete / tab / left…down，修饰键写 `key:65,ctrl` |
| `nodes:700` | 打印命中表里 `rect.y >= 700` 的项（**找控件坐标的第一步**） |
| `scroll:-3` | 滚轮，以行为单位，`+` 向上。投的是一条真的 `WM_MOUSEWHEEL`（下一帧的消息泵里转成 `cui_input_scroll`），和手转滚轮同时机；指针要先 `move` 到可滚区域上 |
| `log` | 打印一帧 `hot / active / focus / edit` 快照 |
| `devchg:del,COM3` | 伪造设备拔除（`add` 为插回）：按系统格式造一条 `WM_DEVICECHANGE` 投给主窗口，走**真实的**窗口过程 → 登记回调链路。不写端口名就取枚举表第一台。验串口插拔、自动重连全靠它，不必真拔 USB |
| `size:900x560` | 改客户区尺寸（`cui_app_set_size`，与拖窗口边同一入口）。验"放大后再缩小"这类**缩放**问题必须用它——`CIM_WINDOW` 只能定开机尺寸，缩放导致的布局回归它测不出来 |

找坐标的固定套路：先空跑一次把底部控件的矩形打出来，再照着填 `click`。

```bash
timeout 30 env CIM_SCRIPT="69:nodes:700" CUI_SCREENSHOT=build/verify/x.png \
  CUI_SCREENSHOT_FRAMES=70 ./build/harness/CIMTools.exe
```

需要"中途看一眼"就多截几张：一次运行只能截一张，所以想看三个状态就跑三次。

窗口尺寸也能钉住：`CIM_WINDOW=900x640`（客户区逻辑点，须 ≥ 最小尺寸）直接以该
尺寸起窗。验收"窗口缩窄后布局怎么省条目"这类问题不必手动拖窗口，截图可复现：

```bash
timeout 60 env CIM_WINDOW=900x640 CIM_SCRIPT="40:click:484,482" \
  CUI_SCREENSHOT=build/verify/bar900.png CUI_SCREENSHOT_FRAMES=95 \
  ./build/harness/CIMTools.exe
```

### 为什么以前会卡死（已修，但要知道原因）

`cui_app_frame` 在界面静止时会阻塞等事件（`cui_needs_redraw` 为假就不出帧）。
脚本要推进到第 70 帧，而第 45 帧之后界面已经完全静止 → 进程躺在消息循环里、
永远到不了 70 帧，看着就像"命令卡死几分钟"。

两个层面都做了处理：

1. `--harness` 构建里 `desc.continuous = true`（`src/main.c`，`#ifdef CIM_HARNESS`），
   强制每帧都真跑，脚本帧号一定到得了。
   `CIM_IDLE=1` 关掉这一条：脚本仍按帧号推进，但界面静止时不再每 1/60 秒出一帧。
   **量空闲 CPU 必须带它**，否则量到的是"60 fps 强行重绘"（实测 6% 单核），
   与正式版完全不是一回事。
2. 所有 GUI 运行**一律用 `timeout 30` 包一层**——万一脚本帧号写大了，进程会一直
   开着窗口不退出，`timeout` 兜住它。

### 注入器实现上的三个必踩点

1. **不能用 PostMessage**：投过去的 `WM_LBUTTONDOWN` 会被随后的 `WM_MOUSELEAVE`
   抹掉（真实光标不在窗口里），`hot`/`active` 被清空，点击进不到控件。
   必须直接调 `cui_input_mouse_move` / `cui_input_mouse_button` / `cui_input_text`
   / `cui_input_key`。
2. **落位当帧按不下去，而且不能只等固定帧数**：命中表是 `begin_frame` 用"上一帧
   鼠标位置"算的，`move` 之后至少等 2 帧 `hot` 才指向目标。但只等 2 帧并不够——
   鼠标推过去到真正按下之间，页面可能还在重排（展开分栏、popup 定位、树懒加载），
   按下时控件已经挪走，于是"点到上一行"。现在 `click`/`dclick`/`rclick` 不再排
   固定帧号，而是先只 `move`，由每帧调用的 `cim_resolve_click()` 盯着
   `ui->hot`：**连续两帧命中同一个 id** 才在同一帧补 `DOWN`/`UP`（空白处等 2 帧、
   最多兜底 30 帧）。手写 `down`/`up` 时也要自己做这个确认。
3. **两次单击挨太近会变成双击**（CUI 按时间窗口判），想连点两次就中间隔 5 帧
   以上，或先点一下空白处复位 `click_count`。
4. **按键必须跨帧，且组合键要补一次"松开修饰键"**：同一帧里 `key(down)` +
   `key(up)` 会把 `kpressed` 当帧清掉，`cui_key_pressed()` 永远读不到（Ctrl+F 全靠它）。
   注入器已把按键排成 `f+1 按下 / f+2 抬起`；带修饰键时再补一个
   `cui_input_key(ui, CUI_KEY_NONE, true, 0)` 把 `ui->mods` 清零，否则文本输入会被
   "有命令键按住"的判断拦掉，后面的 `text:` 步骤什么都打不进去。
5. **`key:` 后面的键名不是 ASCII 码**：`CUI_KEY_A..Z` 是连续枚举（`CUI_KEY_F` 是
   20，不是 70）。写 `key:f,ctrl` 就行，注入器认单字母/单数字，也接受枚举数字。

### 打印命中表 ≠ 打印节点树

- `ui->nodes` 只存**布局输入**（`w/h/pad/flags`），没有最终矩形，而且每帧开头
  就清空，`draw` 之前必然是 0 个。
- 真正要找的"点这里能命中什么"在 `ui->prev_hits`（`draw` 结束时本帧的还没算，
  上一帧的在这张表里），字段是 `id / rect / flags`。
- 组件源码里点击早于建树时，用 `cui__prev_rect(ui, id)` 读上一帧矩形。

## 常用陷阱

- **自绘标题栏窗口的"上边界"是客户区**：`WM_NCCALCSIZE` 把上边框让给内容后，上边缩放带
  落在客户矩形内，于是有两个坑：① `WM_NCHITTEST` 里不能指望 `DefWindowProc` 给 `HTTOP`，
  要自己按 `SM_CYSIZEFRAME + SM_CXPADDEDBORDER` 判（与左右/底边框同宽；只算
  `SM_CYSIZEFRAME` 会只剩 4 px，手稍偏就抓不到）；② `cui__win32_set_cursor` 每帧按
  "指针是否在客户矩形内"调 `SetCursor`，上边界带正好在里面，会把 Windows 设的
  `IDC_SIZENS` 覆写回箭头，表现就是"光标闪一下就消失"。判断方法：指针进上边界带后
  用 `GetCursorInfo` 取 `hCursor` 的掩码位图对比 `IDC_SIZENS`，若一帧内就变回箭头即命中；
  Win32 后端两处共用 `cui__win32_top_resize_band`（`cui_app_win32.c`）判上边界带。
- **编译产物露到根目录**：任何 `*.obj`、`*.log`、测试 exe 只能出现在 `build/`
  下（详见「构建」）。不要再建 `obj/`、`obju/` 这类平行目录；临时脚本用完就删。
- **GUI 进程一定要 `timeout` 包一层**：脚本化的帧号没走到就截图、或脚本写错，
  进程会一直开着窗口，看起来像卡死。
- **界面静止时不出帧**：`cui_app_frame` 靠 `cui_needs_redraw` / 事件驱动，静止
  之后会阻塞。要按帧推进的自动化必须开 `desc.continuous`（`--harness` 已开）。
- **重活写在可隐藏容器的外面**：只在 `cui_sheet` / `cui_popover` / `cui_dock_panel`
  的 body 里用到的值，若写在 `begin` 之前，面板隐藏时白算（且往往每帧创建资源）。
  判断与验证方法见「帧内执行：可见性、资源与数据泵」。
- **数据通路挂在绘制上**：串口收包泵必须在 `uartview_page_tick()`（帧首无条件调用），
  不能留在 `uartview_page_draw()` 里，否则换页/最小化就静默丢数据。
- **显示队列的完成项只在 draw 里取**：`append` 的 32 个槽要等 `lv_poll` 回收。
  视图在后台标签页、不 draw 时没人取，槽满即全部 `WOULD_BLOCK`（实测：400 次
  append 成功 32 次、失败 368 次）。凡是有"提交-回收"两段的异步队列，都要给
  "不绘制的宿主"一个只回收、不排版的泵（这里是 `cui_logview_view_pump`），
  并在每帧 tick 里对所有实例调用。
- **把"能丢的"和"不能丢的"分开统计**：界面的环形缓冲/视图队列溢出只能算
  "显示丢弃"；串口原始字节必须在收包线程里直接落盘（`rawlog`），失败单独报红。
  两者合成一个"丢弃"数字，会让用户误以为数据已经没了，也会掩盖真正的落盘故障。
- **增强条件不能当交付闸门**：日志视图交付新快照前要等词法补色，但"补色没齐"
  只能让交付**晚一点**，不能让它**永远不交付**。跟随末尾时可见区一直在动、每次
  追加还会作废 EOF 词法块，这个条件可以长期不成立，表现就是"数据在涨、视口不动"。
  凡是 `if (还没准备好) return 不交付;` 的分支都要有超时兜底（这里是 40 ms），
  并且补齐后能原地刷新（`lv_appearance_poll` 按 `state.revision` 重新发布样式）。
- **跟随末尾的排版请求要单飞**：数据到达会逐块触发重排。若在飞任务还没排完就换代，
  后台排版会在 `lv_cancelled` 处被打断、增量结果全部作废；追加快于排版时（超长行、
  慢盘、重规则）就是活锁。`lv_request()` 对"仍在跟随且几何没变"的请求只置
  `dirty` 并返回，等结果落地后本帧末尾再发一份（`cui_logview_view.c`）。
- **往回找行首必须有上限**：`lv_line_start()` 只回退一个 64 KiB 块。无 LF 的二进制
  流会让它一路扫回文件开头，单次排版从 O(一个窗口) 变成 O(文件大小)，跟随末尾时
  每次追加都重排整个文件。超长行从块边界开始排即可（本来就要折行）。
- **文字会变的控件要带 `###稳定 key`**：`cui_make_id` 默认拿标签文字做 id，状态栏
  这种"数字每帧都在涨"的格子于是每帧换一个 id —— 悬停态、提示气泡的计时、焦点
  环全部从头开始，表现为提示气泡"一闪一闪"。写法是 `"文件: 1.2/1.2 MB###uart.bar.file"`：
  `###` 之后才是 id，`##` 之前的才是显示文字（见 `cui_make_id` / `cui__display_len`）。
  判据：指针不动、内容在变，`ui->hot` 必须保持不变。
- **状态栏里宽度会变的项排在最后**：右对齐的条目组是整体右对齐的，靠左的项一涨就把
  右边全推走。光标位置（`行, 列`）放最左且可点击，右侧依次是同词/丢弃/文件，宽度只涨
  的那一格永远在最右边。
- **注入点击不能同帧 move+down**：命中表用的是上一帧鼠标位置，详见「调试」。
- **`ui->nodes` 没有最终矩形**：量控件位置看 `ui->prev_hits` 或 `cui__prev_rect`。
- **状态栏/工具栏里自绘的控件要报真实宽度**：`cui__status_fits` 会再加一遍条目
  内边距，自己已经含内边距的宽度必须走 `cui__status_fits_node`，否则每个控件白算
  12 点，窗口一窄就"明明有空位却省条目"。
- **`cui_get_rect()` 查的是"上次排到哪儿"**：被省掉/删掉的节点还留着陈旧矩形，
  判断在不在要用节点树（或 `node_exists`），别拿 `rect.w > 0` 当存在性。
- `CUI_FILL` 在空间不足时会冻结到最小尺寸；紧凑布局必须检查最小窗口。
  折行文本列放在定宽卡片（如 `cui_toast`，宽 `min(360, vw-32)`）里时还要给文本列设
  `CUI_NF_ADAPTIVE`（`min_w = 0`），否则 `minc_w` 取最长不可断词宽（无空格的长路径/URL/
  Base64），会把文本列和右侧按钮一起顶出卡片。`cui_toast` 的 `description` 缓冲为 1024
  字节、按 UTF-8 码点边界截断，卡片带 `CUI_NF_CLIP`（只裁子内容，不影响阴影与计时条）。
- 设备横排模式需要固定紧凑高度，避免控件被配置条或状态栏裁切。
- C4819/C4474 与中文格式串相关时，优先使用 `u8"..."` 并确认 `/utf-8` 生效。
- 修改 `cui/src/` 中 vendored（随仓库提供）的源码前，先确认确有必要。
  已经加过的一处可以当范例：`cui_status_button` 原先既不能指定高度、也没有
  `disabled`，而 app 侧没有别的办法（`cui_ctx` 不透明、`ui->nodes` 不对外），
  就在 `cui_status_button_opts` **末尾追加** `float height` / `bool disabled`
  两个字段，实现里改节点高度 + 包一层禁用作用域。附加式改动，老调用点全是
  零初始化/指定初始化，不受影响。遇到"内置控件少一个尺寸或状态开关"时照这个
  办法办，别在 app 里包假外壳去骗布局。
- 用 `Edit`/`Write` 改 CRLF 文件（`*.vcxproj`、`Makefile`、部分 `.c`）后，记得
  把行尾改回 CRLF，否则 `git diff` 会显示整文件重写。
- 工作区可能已有用户改动。不要执行 `git reset --hard`、`git checkout --` 或覆盖无关文件。
- 不要因为构建需要而删除用户已有的 `.vscode/`、脚本或未提交修改。
- **折线/图表的"粗细不均、断成虚线"先怀疑光栅化，别怀疑数据**：`cui_draw_polyline`
  的斜接在尖角处会把截面捏成零（法线均值趋近 0，`1/d2` 只夹到 25 救不回来），表现就是
  陡峭线段变虚线；`widget/cui_line_plot.c` 因此自绘胶囊光栅器。第二个坑是**固定网格
  子采样把覆盖率量化成台阶**（4×4 就是 0.25 一档），小角度斜线立刻忽粗忽细 —— 中段要
  用解析覆盖率（像素与无限条带的面积交集），只有端帽那点像素才子采样。
- **覆盖率缓冲取 max，不要叠加**：相邻线段在拐点重叠，叠加会让拐点比直线段深一截，
  看着像线在那里"打了个结"。
- **图表里"高亮的那一个点"要画在准线之后**：十字线从上到下切过圆心，画在准线之前
  会被切成两半、圆心发暗；空心圆阶段还要跳过它，否则底下透出一个空心圈。
- **按钮顺序属于需求**：`cui_line_plot` 头部固定为「锁定Y轴 → 图例 → 导出CSV →
  自定义 actions → 自动滚动」，图例在自定义按钮左、自动滚动在最右。改顺序就是改需求。
- **多个同类按钮同帧绘制要给 id 加前缀**：`cui_line_plot` 的自定义 actions 用
  `cui_push_id(ui, "actions")` + `cui_push_id_int(ui, i)`，同帧两个图表实例不加会互相
  吞点击。
- **量轴宽要量实际画出来的刻度，不是原始数据极值**：`ylo/yhi` 是带余量的浮点，格式化后
  比 nice 刻度长一截；拿它算右轴宽度会多留一大块空白。图里"右边空着没用"类问题先看
  轴宽公式和文字对齐方式。

## 发布与自动更新（GitHub Releases）

仓库 <https://github.com/Hupo510/CIMTools>，发布渠道为 GitHub Releases。
逐步实现记录在 `doc/发布与自动更新-实现记录.md`（每步一条：改了什么、怎么验证、
踩了什么坑），本节只留最终形态与硬约束。

**需求记录**

1. 2026-12-30：用户要求把编译好的 exe 发布到 GitHub 仓库，程序自动检查版本更新、
   实现自动更新，并给 exe 加版本信息方便查询本地版本；先出详细方案再实现。
   方案要点：版本唯一来源 `src/version.h` + `VS_VERSION_INFO`；Releases tag
   `vX.Y.Z`，资产 zip + 裸 exe + `SHA256SUMS.txt`；检查更新走
   `api.github.com/repos/Hupo510/CIMTools/releases/latest`（httpx + jansson，
   启动延迟自动查 + 每天至多一次 + 手动）；自动更新用"下载 → SHA256 校验 →
   新 exe `--apply-update` 等旧进程退出 → 旧 exe 改名 `.bak` → 新 exe 移入 →
   重启"，不引第三方更新框架。验收：exe 属性/`--version` 可查版本；旧版能
   自动升到测试 Release；哈希不符拒绝替换；断网静默、手动报错；只读目录回退
   打开下载页。
2. 同日：用户要求按方案完整实现，**每一步做一次记录和代码提交，提交角色用
   模型名**（遵守「提交身份：AI 与用户分开」，`-c user.name=<模型名>`）。

**版本信息（步骤 1 已落地）**

- `src/version.h`：`CIM_VER_MAJOR/MINOR/PATCH`（当前 1.0.0）+ `CIM_VER_STR`
  拼接宏。发版只改三个数字；rc、C 代码、发布脚本共用，不手写第二份字符串。
- `assets/app.rc` 末尾 `VS_VERSION_INFO`：`FILEVERSION`/`PRODUCTVERSION` 用
  三个宏 + 第四段 0；字符串块 `080404b0`（简体中文 + Unicode），
  `Translation 0x0804,1200`；`FileDescription` 为中文。
- 查询途径：资源管理器右键 exe → 属性 → 详细信息；
  `(Get-Item CIMTools.exe).VersionInfo`；程序内 `--version` 与「关于」（后续步骤）。

**程序内查询（步骤 2 已落地）**

- `CIMTools.exe --version`：`main()` 最前面处理（早于 `cim_config_load`/建窗口），
  输出 `CIMTools v1.0.0` 后退出。GUI 子系统没有控制台：`AttachConsole(ATTACH_PARENT_PROCESS)`
  成功就写 stdout（cmd/PowerShell 里可见），失败（双击运行）弹 MessageBox。
- 设置菜单底部新增「关于…」（`CUI_CODICON_INFO`，与抽屉入口之间加分隔线）：
  `cui_dialog`（宽 420）显示大号版本号、一句话简介、仓库链接（`cui_link` 点击
  `ShellExecuteW` 打开 <https://github.com/Hupo510/CIMTools>）、许可说明；
  footer 只有「关闭」。「检查更新」按钮在步骤 3 加入。
- 窗口标题不带版本号：自绘标题栏（`draw_title_bar`）本来就不画标题文本，
  加了也看不见，不做。

**检查更新（步骤 3 已落地）**

- 配置键（appconfig 规矩：字段 + dirty 位 + patch，不重建整棵 root）：
  - `config.json` 的 `update.auto_check`（bool，默认 true）、`update.skip_version`
    （字符串，空串时删键）：`CFG_DIRTY_UPDATE`（0x200），共享同步；
  - `state.json` 的 `update.last_check`（Unix 秒）：`CFG_SDIRTY_UPDATE`（0x80），
    启动读一次。API：`cim_config_update_auto_check/set`、`cim_config_update_skip/set`、
    `cim_config_update_last_check/set`。
- `src/updater.c/.h`：见目录职责表。要点：tag 解析失败/非三段数字一律当"没有
  可用更新"；404 报"仓库还没有发布正式 Release"；自动检查发现新版只 toast
  （带「查看」动作按钮），不擅自弹对话框；手动检查失败才 toast 报错。
- UI（`main.c`）：「关于」对话框加「自动检查更新」开关（`cui_switch` 直写配置）+
  「检查更新」按钮（`loading` 态）+ 状态行；新增「发现新版本 v…」对话框
  （`update_open`，宽 560）：当前→新版本号、`cui_scroll`（id `up.notes`，高 300）
  里 Release 正文原文、footer「打开下载页 / 跳过此版本 / 稍后」。
  toast 句柄存 `app_state::up_toast`，`cui_toast_action_clicked` 命中开对话框。
- `--selftest`：跑 `updater_selftest()`（版本比较 6 例 + 解析拒绝/接受 7 例 +
  SHA256 已知答案 1 例，共 14 项），打印 `updater selftest: N fails`，退出码 =
  失败数。与 `--version` 一样在 `main()` 最前面处理（`has_flag`/`console_out` 共用）。

**下载与自动安装（步骤 4 已落地）**

- 下载：`updater_download()` 取快照里的 `exe_url`（裸 exe 资产），`max_body`
  64 MiB（默认 8 MiB 不够）、120 s 超时；完成回调**先校验后写盘**：
  digest 缺失 / 大小不符 / SHA256 不符一律 `UP_ERROR` 且不落文件。
  校验用 mbedtls `mbedtls_sha256_*`（`#define MBEDTLS_ALLOW_PRIVATE_ACCESS` +
  `mbedtls/private/sha256.h`，与 `lua_crypto.c` 同款）。文件落
  `<配置目录>\update\CIMTools-<版本>.exe`（先 `.part` 再 `MoveFileExW` 改名）。
  **不做 SHA256SUMS.txt 兜底**：那个文件记的是 zip 的哈希，裸 exe 的哈希只有
  API digest 一个来源；GitHub 上传资产时自动算 digest，缺失即拒绝安装。
- 安装：`updater_apply()` 先在本 exe 旁建临时文件探测目录可写（Program Files
  这类位置写不进 → toast 回退「打开下载页」）；可写则 `CreateProcessW` 新 exe
  带 `--apply-update "<旧exe路径>" <旧pid>`，返回 true 后 `main.c` 调
  `cui_app_quit`。替换在 `apply_update_mode()`（`main()` 最前面，早于配置加载，
  不读配置不建窗口不碰锁）：等旧进程退出（≤30 s，超时取消不杀进程）→
  `DeleteFileW` 残留 `.bak` → 旧 exe 改名 `.bak`（**运行中的 exe 不能覆盖但
  可以改名**，多开其它实例仍跑旧版）→ 新 exe `MoveFileExW` 移入（跨盘失败
  退化 `CopyFileW`+删源）→ 失败把 `.bak` 改回（回滚）→ `CreateProcessW` 旧路径
  重启。`.bak` 与 `update\*.part` 由下次正常启动的 `updater_init` 清理。
- UI：更新对话框 footer 按状态出「立即更新」（AVAILABLE→下载；DOWNLOADING→
  loading 禁用；READY→安装并退出）；`UP_READY` 翻转自动打开对话框；
  下载失败（上一态 DOWNLOADING）也弹警告 toast；对话框内红字显示 err、
  灰字提示"其它已打开的实例需自行重启后生效"。

**发布流程（步骤 5 已落地）**

- `tools/release.ps1`：见目录职责表。发版动作 = 改 `src/version.h` 三个数字 →
  提交 → `pwsh tools/release.ps1 -Publish -NotesFile <更新日志>`。
- 资产命名是与 updater 的**硬约定**：裸 exe 资产必须叫 `CIMTools.exe`
  （`UP_EXE_ASSET`），zip 叫 `CIMTools-v<ver>-win-x64.zip`；tag 必须
  `vX.Y.Z` 三段数字（`ver_parse` 只认这个）。
- exe `FileVersion` 与 version.h 不一致时脚本拒绝打包（防发旧构建）。
- ~~不做 GitHub Actions 自动构建~~ → **后来（步骤 9）加了**
  `.github/workflows/build-release.yml`：push main/PR 构建验证 + 上传产物，
  push tag `v*` 自动打包并创建 Release（资产名同上约定）。CI 用 MSBuild 走
  `win32/CIMTools.vcxproj`（与 `build_app.sh` 同一份源清单），`assets/lua.pak`
  不入库，CI 先跑 `python lua/resource/make_pack.py`。发版时仍可用
  `tools/release.ps1 -Publish`（本地构建），或者直接 `git tag vX.Y.Z && git push github vX.Y.Z` 让 CI 发。
- **线上验收已完成（2026-12-30）**：v1.0.0 已发布（Releases Latest）；用临时
  v1.0.1 测试版实测「自动检查 → toast → 下载 → SHA256 → 自动安装重启」全链路
  通过后删除测试版。过程与踩坑见 `doc/发布与自动更新-实现记录.md` 步骤 7。
  发布机已装 GitHub CLI（winget）并登录 Hupo510，`gh auth setup-git` 已配置。
- **2026-12-30 重发首个正式版**：旧 v1.0.0（`ca527a5` 构建，无进度条/后台更新）
  已删除 Release 与 tag，用当前 `main`（`e58bd7e`）重新打 tag `v1.0.0` 由 CI
  构建发布；线上 exe 已复核版本/自测/SHA256，并冒烟确认自动检查写入
  `update.last_check`。详见实现记录步骤 14。

**下载进度条（步骤 8）**：`httpx_opts` 增加可选 `progress`/`progress_user`（`httpx.h` 的 `httpx_progress_fn`；`httpx_request.c` 在既有 `on_xferinfo` 里顺带调用，uv 线程）；updater `up_progress` 用 `InterlockedExchange64` 写 `dl_total/dl_now`；`main.c` 更新对话框在 `UP_DOWNLOADING` 时显示 `cui_progress`（`indeterminate` = 无 Content-Length，`show_value` 有总长时显示百分比，label 带 MB 数）。`updater_check` 在 DOWNLOADING/READY 期间忽略。

**后台更新与圆形浮动进度条（步骤 12）**：更新对话框 footer 在 `UP_AVAILABLE` 时并列「立即更新」与「后台更新」；后者调 `updater_download()` 并置 `app_state::update_background`、关对话框。下载中点右上角叉/Esc 关闭对话框也会自动置 `update_background`（`if (us->state == UP_DOWNLOADING && !s->update_open) s->update_background = true;`），下载不受影响。`update_background && UP_DOWNLOADING` 时在右下角用 `cui_overlay_canvas(ui, "up.ring", ...)` 画 56×56 圆形进度（`up_ring_paint`：底圆 `CUI_COLOR_SURFACE`、轨道 `CUI_COLOR_BORDER`、进度弧 `CUI_COLOR_ACCENT` 从 -π/2 起按 `dl_now/dl_total` 比例、中间 `cui_draw_text` 百分比；无总长时只画轨道+0%），悬停 tooltip「后台下载更新中，点击查看」，点击重开更新对话框并清后台标志。`UP_READY` 时清 `update_background` 并自动打开对话框。harness 新增测试钩子 `updlg`/`upstate`/`upinst`/`upbg`（只 CIM_HARNESS 编译；`cim_test_open_update_dialog`/`cim_test_updater_state`/`cim_test_apply_update`/`cim_test_bg_download` 定义在 `main.c`，inject.c 顶部声明）。**验收**：`430:updlg:1;600:click:464,620;900:click:847,146;950:upstate:1;1000:nodes:600` → `open=0`、下载字节继续增长、命中表出现 `id=2524367053 rect=1128,728 56x56`（圆环覆盖层，OVERLAY 标志 0x82002）。

**压缩下载资产 + 单连接断点续传（步骤 15/16）**：`httpx_opts.sink/sink_user`（`httpx_sink_fn`）让响应体在 uv 线程边到边写，不再进 `body_buf`；`updater_download` 优先下 `CIMTools.exe.deflate`（CI/`release.ps1` 用 `python -c` 生成 raw DEFLATE），用 `cui_inflate_raw` 解压后按裸 exe 的 SHA256 校验；无 `.deflate` 或压缩资产校验失败则回退裸 `CIMTools.exe`。下载直接写 `<配置目录>\update\CIMTools-<版本>.exe.part`（压缩资产 `.deflate.part`），`.meta` 记录 `<sha> <size> deflate|bare\n`；重启/重试时按 `.part` 长度发 `Range: bytes=<len>-`，206 校验 `Content-Range` 起点与总长，服务器回 200（忽略 Range）或范围不符则清空重下；完成核对长度 + SHA256 才落最终 exe。网络失败保留 `.part` 自动重试 `UP_DL_RETRIES=3` 次（间隔 2s），用尽转 `UP_ERROR`，界面 `UP_ERROR && exe_url[0]` 时给「重试」按钮。`.part` 用 `FILE_SHARE_READ` 独占写充当跨进程锁；启动清理只删 7 天未改的 `.part/.meta`。**验收**：Release 构建 0 错误；`--selftest` 16 项 0 失败；CI 发布 v1.0.1 带 4 个资产（deflate 2,985,575）；1.0.0 harness 真实下载 `.deflate` 并安装为 1.0.1；预置差 1 字节的 `.part` + meta 后启动，`upstate` 首帧 `dl=2985574/2985575`，续传后安装成功。

**GitHub 加速器与升级下载加速（步骤 17）**：`src/ghaccel.c/.h` 用 httpx（libuv）并发查阿里 DoH（`dns.alidns.com`）与 DNSPod（`doh.pub`），每个域名带 3 个 ECS 子网取 A 记录；再用 `httpx_opts.connect_only`（libcurl multi on libuv）对每个 IP 做 TCP 443 测速（`httpx_result.connect_ms`），按延迟取最优，缓存 30 分钟。`ghaccel_route(host, ip, sni)` 给出路由：api.github.com 用 SNI `github.com`，其余用 `www.github.com`。工具页 `src/toolview/tv_ghaccel.c`（RCDATA 111，图标取自 `D:/Hupo/GithubProxy/assets/icon.png`）显示各域名解析 IP/延迟/最优路由，按钮只触发异步 probe。updater 检查更新时先 probe 四个主机并等待 api 路由（最多 6s，超时/不可用回退直连）；有路由时请求改为「URL 主机=SNI、`Host: api.github.com`、`CURLOPT_RESOLVE=sni:443:ip`、`follow=0`」，证书仍按 SNI 主机校验；加速请求失败/3xx/5xx 回退直连一次。下载在 `api.github.com` 有路由时优先用 API 资产地址（`Accept: application/octet-stream` → 302 到 `release-assets.githubusercontent.com`），手动跟随 Location（截断跳转响应体回 `.part` 原长度），下一跳再按该主机路由（SNI `www.github.com` + Host=存储域名 + RESOLVE=存储 IP）；任一跳加速失败即置 `dl_force_direct` 直连当前 URL。harness 新增 `ghprobe:<host>`/`ghstate` 诊断（仅 CIM_HARNESS）。**验收**：`--selftest` 中 ghaccel 0 失败；harness `ghstate` 显示 4 个域名均 `state=3` 且有 IP/ms（如 api.github.com 20.205.243.168 88ms）；1.0.0 harness 端到端：`check accel=1`、`dl accel=1 host=api.github.com` → 302 → `dl accel=1 host=release-assets.githubusercontent.com`（该次存储跳因网络失败自动 `dl accel=0` 回退）→ 完成 2,985,575 字节下载、校验并安装 1.0.1。

**避坑经验**

- **rc.exe 默认按 ANSI 代码页读源文件**：app.rc 是 UTF-8，版本信息里的中文
  `FileDescription` 不加 `/c65001` 会被按 936 误解码成乱码写进资源。修法：
  `build_app.sh` 的 rc 步骤与 vcxproj `ResourceCompile` 的 `AdditionalOptions`
  都加 `/c65001`。判断方法：`(Get-Item exe).VersionInfo.FileDescription` 看
  中文是否正常。另：MSBuild 只按 .rc 时间戳决定重编资源，`version.h` 必须列进
  `AdditionalInputs`，否则改版本号后 exe 里还是旧版本。

- **`CURLINFO_CONNECT_TIME_T` 在 httpx 回调里取不到**：`httpx_multi_remove` 在
  `httpx_req_fill_result` 之前就 `curl_easy_cleanup` 并把 `r->easy` 置空，所以
  connect_only 测速最初全部 `connect_ms=0`。修法：在 `httpx_multi.c` 的
  `check_done` 里、`curl_multi_remove_handle` 之前用 `curl_easy_getinfo(msg->easy_handle,
  CURLINFO_CONNECT_TIME_T, ...)` 存进 `httpx_req.connect_ms`，`fill_result` 再拷给结果。
  判断方法：harness 里打印 `res->status/curl_rc/connect_ms`，status=0 但 ms=0 就是取晚了。

- **伪造 SNI 的可行做法（libcurl/Schannel）**：libcurl 没有单独改 SNI 的公开选项，
  但可以让 URL 主机就是伪造的 SNI 主机（`https://www.github.com/...`），用
  `Host: <真实域名>` 指定真实主机，再用 `CURLOPT_RESOLVE` 把 SNI 主机指到优选 IP。
  这样 TLS 证书仍按 SNI 主机（github.com / www.github.com 都是 GitHub 有效证书）校验，
  不需要关闭校验。实测：`SNI=github.com + Host=api.github.com + RESOLVE=api IP` 拿到
  API 200；`SNI=www.github.com + Host=release-assets.githubusercontent.com + RESOLVE=存储 IP`
  拿到 206；API 资产地址加 `Accept: application/octet-stream` 返回 302 且
  `Content-Length: 0`（跳转体为空，不会污染 `.part`）。

- **不要用 `http://<ip>:443/` 的普通 GET 测 TCP 延迟**：那会等 HTTP 响应或超时。
  用 libcurl `CURLOPT_CONNECT_ONLY`（`httpx_opts.connect_only=1`）只建连即完成。
  另外 DoH 的 ECS 查询与系统 DNS 不是一回事：不带 ECS 时只拿到本地视角的一个 IP，
  参考项目用多 ECS 子网拿到不同地区/运营商的边缘 IP，再测速择优。

## 开源许可（MIT + NO CLAUDE）

**需求记录**

1. 2026-12-30：准备发布项目，要求「MIT + NO CLAUDE」开源协议。调研了社区三个模板：
   `the-shop/mitnc` 的 MITNC-1.0（点名排除 Anthropic，§2(c) 带独立用户安全港）、其演进版
   MITNC-1.1（按行为判定的通用 No Capture，条款复杂）、`Taku0org/no-claude-licenses` 的
   **MITNC-2.0-STRICT**（点名排除 Anthropic，零容忍）。先推荐 1.0，用户明确选择
   **STRICT 严格版**，并指定版权署名 `Hupo510@github.com`。
   最终实现：根目录 `LICENSE` 原样采用 MITNC-2.0-STRICT 全文（仅替换版权行），
   README 新增「许可协议」一节说明授权范围与第三方组件例外。
   验收口径：`LICENSE` 含 `SPDX-License-Identifier: LicenseRef-MITNC-2.0-STRICT`、
   `Copyright (c) 2026 Hupo510@github.com` 与 NC-2.0 STRICT ADDENDUM 全部 7 节；
   README「许可协议」链接到它；`Licenses.txt` 保持只列第三方来源不变。

**避坑经验**

- **STRICT 版会波及普通用户**：NC-2.0 STRICT §4(b) 禁止任何被许可人把本项目代码提交到
  带日志/缓存/训练的 Anthropic API——普通开发者用 Claude Code 改这份代码即可能违约
  （MITNC-1.0 §2(c) 则明确放行独立用户自带工具）。已向用户提示，用户仍选 STRICT；
  日后若收到社区反馈，升级路径是换回 MITNC-1.0 或给 §4 加独立用户安全港。
- **加了排除条款就不再是 OSI 开源**：GitHub 识别为 Other/NOASSERTION，不能标 MIT 徽章；
  README 已写明 source-available。
- **本许可只覆盖自研代码**：`cui/ pcre2/ lua/ curl/ libuv/ mbedtls/ mosquitto/ jansson/
  libiconv/` 等第三方目录各自带上游许可（LGPL/EPL/Apache 等），不受 NO CLAUDE 约束，
  也不能被重新许可；`Licenses.txt` 与第三方目录内的 LICENSE 文件保持原样。
- **STRICT §1(a) 要求二进制也随附许可**：发布 exe/压缩包时要带上完整 `LICENSE`，
  当前构建脚本不自动拷贝，发布打包时手动放入。

## 提交身份：AI 与用户分开

`git log` 要能一眼看出哪次是 AI 提交的、哪次是用户自己提交的。**不要**改仓库或
全局的 `user.name` / `user.email`——那会把用户自己的提交也一起改掉；只在 AI 自己
跑的那条命令上临时指定：

```sh
git -c user.name="DeepSeek-V4.1-Flash" \
    -c user.email="deepseek-v4.1-flash@ai.local" \
    commit -m "…"
```

- 名字用**驱动这次改动的模型名**，原样照抄，不简写、不换成产品名；换模型就换
  名字，历史里能看出是哪一代改的。
- 邮箱 `<模型名小写>@ai.local`：`.local` 不是任何人的真实邮箱，也不会被当成
  贡献者账号。
- 用户手工提交保持他自己的身份，不做任何干预；也不要为了让历史"看起来统一"
  去改写已有提交（`--amend` / `rebase` 一律不用）。
- `merge` / `revert` / `tag` 同理，命令前挂同一组 `-c`。

## 当前功能基线

- 侧栏顺序为「串口」「日志」「终端」「HTTP」「MQTT」在上、「设置」钉在底部，启动默认停在串口页；
  长名称「串口调试器/日志查看器/lua终端/HTTP接口调试/MQTT客户端」，短名称「串口/日志/终端/HTTP/MQTT」。
- 侧栏「设置」弹出的一级菜单包含「主题」「渲染器」两个二级面板，以及「插件参数…」「词法渲染规则…」「Python 运行环境…」「串口参数…」四个抽屉入口和「关于…」对话框（版本号/仓库链接/许可/自动检查更新开关/检查更新按钮）。指针落在「主题」
  上自动展开右侧二级面板（`cui_menu_submenu`，右方向键同样展开，Esc 只收二级），
  面板里是明暗分段控件 + 8 个强调色色点；点色点/分段不关菜单，可以连着试。
  强调色与主题一样写进配置，多开同步走 `chg.theme`。
- 「词法渲染规则」抽屉里每行输入框的底色与字色是**正文里真正画出来的颜色**：
  背景先按主题换算（深色压明度，`fixed_background` 时不动），再合成到日志画布
  （深色 `#151a22` / 浅色 `#ffffff`），前景最后按这个底色做 4.5:1 兜底——顺序
  与 `widget/cui_logview_view.c` 的 `lv_resolve_style` 一致。画布必须取日志视图
  的主题，不能拿 CUI 的 `BACKGROUND` 顶替：两套底色亮度差一截，换算结果会跟着偏。
  行右边的前景/背景色块仍是**配置值**（取色器改的就是它），与输入框里的渲染色
  不一致是正常的。
- 切浅色/深色时窗口标题栏（非客户区）跟着变，任何一个入口切都一样；
  做法见「主题（含窗口标题栏）」。
- 版本与更新（详见「发布与自动更新（GitHub Releases）」）：exe 带 `VS_VERSION_INFO`
  （当前 1.0.0，唯一来源 `src/version.h`）；`--version` / `--selftest` 查询即退出；
  启动 5 s 后自动检查 GitHub Releases（每天至多一次、可关、可跳过版本），
  发现新版 toast + 「发现新版本」对话框（changelog），「立即更新」下载并 SHA256
  校验后自动重启替换（`--apply-update`），目录不可写回退打开下载页；
  发布用 `tools/release.ps1`。
- 自绘标题栏（`desc.custom_title_bar = true`，`main.c` 的 `draw_title_bar`，id `main/tb`）：
  内嵌当前页文档标签条 + 窗口置顶/主题按钮 + 系统最小化/最大化/关闭；窗口上边界由
  `cui__win32_top_resize_band` 判定，缩放带与左右/底边同宽（`SM_CYSIZEFRAME +
  SM_CXPADDEDBORDER`），悬停保持上下缩放光标。详见「自绘标题栏与窗口缩放边（Win32 后端）」。
- HTTP 接口调试（导航短名「HTTP」）：`cui_doc_tabs` 固定首页（API Explorer 列出
  `request.json` 里的收藏接口，可展开看参数、点 Try it 克隆为新请求页、删除选中或新建
  空白请求）+ 最多 12 个请求页；请求页上段方法/URL/Send/收藏星标，中段 Params /
  Authorization / Headers / Body / Options / Content，下段普通请求为 Body / Headers / Content；
  请求方法含 **WEBSOCKET**（ws/wss）：Connect 握手后下段页签排列为 **Frame / Body / Headers /
  Content**，`cui_chat_message` 对话气泡展示收发帧（预览超过 200 字节文本 / 32 字节 HEX 截断并
  标注大小），点击选中、双击气泡自动跳到 Body 看完整详情（文本编辑器 / HEX 视图），底部发送条
  支持 Text 与 Binary HEX；请求 Body 支持 none/form-data/x-www-form-urlencoded/raw/
  binary/GraphQL 六种类型，响应体自动识别 JSON / Markdown / 代码 / 二进制 HEX / PNG·JPEG 图片 /
  文本（支持视图下拉覆盖）。底层走 `curl/ext/httpx` 异步请求与持久 WebSocket 会话，收藏与
  选中项写 `%LOCALAPPDATA%\CIMTools\request.json`。
- 串口配置包含波特率、5/6/7/8 数据位、1/1.5/2 停止位、无/奇/偶/标记/空格校验。
- 串口设备面板支持竖排和横排切换。
- 串口接收日志与日志查看器共用词法规则。
- 串口页底部状态栏会根据当前焦点面板显示设备、接收或发送状态。
- 波特率支持自定义输入（主页配置卡片与状态栏两处），选择器末项为「自定义…」，
  双击触发器也可直接编辑；确认后按数值大小插回候选表，展开时它就在列表里。
- 主页「打开串口」预填的波特率是"上次真正用过的速率"（`uart.last_baud`）：打开
  成功、实时调整成功、或在主页改了速率都会立刻记下来，重启后仍是它。它在
  `state.json` 里，**不会**被别的实例的改动推过来（以前会，拆分配置时改掉了）。
- 状态栏的串口选择与主页卡片同格式 `COMx:设备描述`，切换串口时按冒号取端口名。
- 配置持久化到 `%LOCALAPPDATA%\CIMTools\`，**两份文件**（宏 `CIMTOOLS_APP_NAME`）：
  - `config.json`（共享、实时同步）：主题/强调色、11 条高亮规则、查找历史
    （全局共用，100 条 MRU）、自定义波特率、串口参数收藏、渲染器（opengl/d3d12）、
    Python 运行环境（`python.dll`）、串口日志目录（`uart.log_dir`，空/缺省用默认目录）；
  - `state.json`（本机状态、只在启动时读）：默认波特率（`uart.last_baud`）、最近打开
    过的串口（`uart.ports`）、功能区分栏比例（`uart.fn_split`）、Lua 页签上次打开的
    文件（`uart.lua_script`，相对 script 根）、单条发送面板（`send.single`）、
    多条发送的指令表与周期（`send.multi`）。
  改一处写一次，见「配置与 JSON 持久化」。
- 程序支持多开：`config.json` 里的那些实时同步——谁改了主题/规则/波特率/收藏，
  其它实例下一次出帧（静止时由监听线程唤醒）就跟着变；写盘串行化在
  `config.lock` 上，不会互相覆盖丢字段。`state.json` 不同步，见「多开：同一台机器
  跑多个实例」。
- 首页在启动时默认选中上次打开过的串口；那个设备不在了（或没有记录）就用列表第一项。
- 查找历史在标签页与串口面板之间共用：任意一处搜过的词，另一处按 Ctrl+F 就能捡回来。
- 日志正文标注（日志页与串口页都有）：选中文本后右键「标注 Ctrl+Shift+A」（或正文内
  Ctrl+Shift+A）弹出标注插件菜单（插件由 `%LOCALAPPDATA%\CIMTools\script\plugins\` 下所有带
  `-- ==LuaPlugin==` 头部的 `.lua` 声明，菜单按插件类型 `annotate` 汇总，格式见 `lua/Plugin.md`；
  内置「手写标注」永远在菜单第一位（`CUI_ICON_PENCIL`），其余来自插件：菜单项 `CUI_ICON_PACKAGE`，只能展开子项的父菜单 `CUI_ICON_FOLDER`；右键一级「标注」入口 `CUI_ICON_TAG`），插件返回文本（或文本 + 相对选区的字节区间数组，
  只给有效区间画波浪线），在选中文本上方显示紧凑悬浮卡片、文本下方画绿色细波浪
  下划线，并用单像素柔和抗锯齿虚线连接线连起来（默认连卡片左侧头部、拖动后走最短路径）；卡片可拖手柄记偏移、
  可框选复制、右侧 close / pinned / copy 按钮（单行横排居中、左→右 copy / pin / close；多行竖排右上对齐、上→下 close / pin / copy；带 TIP），拖动不超出 logview 窗口范围，未钉住时离开文本/卡片延时 1 秒隐藏；
  锚点行滚出可见区不绘制。详见「标注（卡片 + 插件）」。
- 串口页是三段布局：接收日志 / 功能面板 / 状态栏，前两段之间的分隔条可拖拽调比例
  （悬停变强调色 + 上下箭头光标）。比例与功能面板的页签都是**每路串口一份**，
  互相独立、切标签不丢；停在「主页」标签时中段整块不存在（首页没有功能区），
  只有接收区与状态栏。见「串口页的三段布局」。
- 功能区的比例随配置走（`uart.fn_split` = 1000 × 功能区 / 串口页总高度，0 = 收起）：
  松手 / 收起 / 展开时落盘，重启后按它恢复；新开的一路串口也用这个值，收起状态
  同样是"上次退出时什么样，这次就什么样"。
- 功能面板用 `cui_tabs` 分「单条发送」「多条发送」「输出日志」「Lua脚本」「正则绘图」（页签表在
  `uv_layout.c`，`fn_tab` 0..4）：单条 = 等宽多行输入框 + 一行
  选项（Hex编码 / Esc转义 / 追加 CRLF·LF·CR·无 / 定时发送 + 周期 ms / Tx 字节数 /
  RTS / DTR / 发送）。中间那一格 `Tx:` 撑开并居中，左右两组各靠一边；「追加」是
  状态栏族的紧凑下拉（标签与值同一个底）；发送按钮是带状态的 28 点按钮，点下转圈
  一圈（忙碌期间点击无效）再回初始。`Ctrl+Enter` 与它等效。
- **多条发送是"可重排的指令条列表"**（`cui_reorder`）：一行一条，依次是
  勾选框（只画框不写字，= 参与自动循环发送）/ 指令文本 `cui_input` / 备注
  `cui_inline_edit` / 编码 `cui_compact_select`（ASCII·HEX·ESC）/ 换行
  `cui_compact_select`（CRLF·LF·CR·无）/ 发送按钮 / 删除图标（弹确认框）。
  行外壳的间距由 `cui_reorder_opts` 整套压到 4 / 3 / 2 / 6 / 4（见 `UV_MULTI_*`），
  一行 30 点；**别用通用 `cui_select`**：它按 `CUI_SIZE_MD` 固定 30 点高，一行里
  会把 24 点的小控件顶得高低不齐，单条发送那一格的"追加"用的也是紧凑下拉。
- 行里几个控件的高度、圆角、间距是**一套**，改一个就一起看（都在 `UV_MULTI_*`）：
  控件高 24（`UV_ROW_CTRL_H`）、圆角 6（`UV_MULTI_RADIUS`，和紧凑下拉的 6 齐平；
  默认的 10 在 24 点高上就是半个胶囊，一排胶囊连着像一整条）、列间距 4。
  `cui_input` 与 `cui_inline_edit` 为此各加了 `radius` / `height` 选项。
- **整行是扁平的**：静息态没有底色、没有边框，看起来就是"一段字 + 两个值 + 一个
  按钮"。指令文本用 `cui_input` 的 `quiet`（边框留 1 点但透明、底色透明，聚焦才
  长成输入框——边框必须留着占位，收掉会让控件在聚焦那一帧宽出 2 点）、备注用
  `cui_inline_edit` 的 `plain`（不铺 hover 底、不画铅笔图标）、两个下拉用
  `cui_compact_select` 的 `borderless`（内边距从 9/6 收到 4/4，只有展开时给一层
  10% 白的底）。别在这些地方改回常亮的 SURFACE 方块，一行七八个框会变成表格。
- 备注是"**文本 ↔ 输入框**"，宽度由 `uv_multi_note_width()` 按文字量算好、以
  `width = CUI_PX(...)` 显式传进去：静息态与编辑态**同一个公式**（文字宽 + 左右
  内边距 5 + 光标位 4，夹在 40..300），进出编辑态宽度不变——否则点进去的那一帧
  整行都会挪一下。空的时候只按占位文字"备注"量（40 点），撑到 72 会在右边空出
  一大截，看着像和后面的下拉断开。**必须传 `boxed = true`**：默认把内边距与边框
  挂在布局框外面（左右各 7 点，为了和段落文字对齐），和相邻控件并排时会压进对方
  的间距，看上去两个框粘连；boxed 时 `cui_inline_edit` 还会把内部字段的左右内边距
  归零，编辑时文字起点才和静息态对齐（不归零会右跳 12 点）。
- 备注的文字色传 `CUI_COLOR_TEXT_SECONDARY`（`cui_inline_edit` 为此加了 `color`
  选项，吃语义令牌、每帧解析）：它是说明，比指令正文轻一档、比 placeholder 重，
  深浅主题都由主题表决定。**别写死色值**，也不要在编辑态换回前景色——点进去变黑
  像换了一段内容。
- 指令与备注之间是 `cui_separator_dashed(ui, CUI_COLOR_BORDER, 3, 3, 4)`：两段都是无框
  灰字，不划线就是一句话读到底。**颜色取 `CUI_COLOR_BORDER`**——和指令条自己的行框
  （`cui_reorder` 的行壳用 `CUI_C(ui, BORDER)`）同一个色，这条线属于"行的结构"，不该
  比行框更显眼。
- 这条虚线的三条硬约束（`cui__paint_dashed_sep` 里都写死了，别再按"1 点 = 1 像素"想）：
  ① **线宽是物理 1 像素**（`1 / dpi`），不是 1 逻辑点；② **中心对齐像素中心**
  （`floor(x*dpi)+0.5`），落在整数坐标上会被像素边界劈成两列半透明、看着又粗又虚；
  ③ **两端各内缩 `inset`**（这里 4 点），贴到行框上下边的竖线就是表格框线。
  段数按"可用长度 / (dash+gap)"取整、余量两端均分，首末都落在实段上。
- 虚线走节点的 `paint` 回调，颜色存令牌、绘制时解析，换主题自动跟随；
  `cui_separator` / `cui_separator_ex` 保持原样（实线，默认 BORDER）。
- 设置栏的"自动循环发送"用 `UV_CHECK_GAP`（3），与单条发送那一行的勾选框同一个
  间距；"追加条目"压到 `UV_SEND_BTN_H`（24），和单条发送的"发送"按钮等高——
  `cui_button` 为此加了 `height` 选项（`CUI_SIZE_SM` 默认 30）。
- 列表在 `cui_scroll` 里（`CUI_GROW(1)`），**设置栏固定在下面**不跟着滚：自动循环
  发送开关 / 周期 / 分隔线 / Tx 与反馈（撑开居中）/ 追加条目。追加是**加到最上面**
  ——刚加的这条通常就是要马上填的。
- 重排只改 `multi_order`（显示顺序），松手那一帧 `uv_multi_apply_order` 把条目真正
  搬一遍并立刻恢复恒等置换：表的顺序就是显示顺序，只有一份真相，配置和发送都用它。
  搬完把 `multi_next` 归零，别接着旧下标发。
- **指令文本回车或失焦才落盘**（其余控件改了立刻落）：输入框边打边改的是表本身，
  但只有 `CUI_SUBMITTED`、或焦点离开那一条（`multi_edit` 记着焦点在哪条上）才
  `cim_config_set_send_multi`。别每帧推——那等于每敲一个字写一次盘。
- 每条指令带自己的编码与追加（`send.multi.items[].enc/append`），`uv_encode_ex`
  显式吃 enc/cr，**不要读 `uv_port` 上那两个勾选**（那是单条面板的状态）。
- 删除是这一页唯一会丢数据的动作，一律 `cui_dialog` 先问一次；对话框在页这一层画
  （`uv_multi_delete_dialog`），因为它不该被功能区的裁剪盒切掉。
- 列表的编辑**不随串口状态置灰**（可以先准备好指令再打开串口），只有"发出去"这个
  动作置灰：行内的发送按钮与设置栏的自动循环发送。周期与编码是配置，随时可改。
- **「输出日志」页签是这一路串口的事件流水**：打开/关闭、切设备、改参数（旧 → 新）、
  RTS/DTR、发送结果、定时/循环的起停与失败、指令的追加/删除/重排、编码与追加换行
  的变更、清空接收日志、查找、拔插与自动重连。看到的是"这一路串口被做过什么"，
  不是收到的数据（那是接收区的活）。
- **用内存控制台 `cui_log_buffer` + `cui_log_view`，不用文件背书的
  `cui_logview_view`**：事件量本来就小（一次操作一两行），要的是"一眼扫过去"，
  不需要行索引、搜索线程、磁盘。每路一份 `cui_log_buffer` + `cui_log_line[2048]`
  + 128 KB 文本池（`UV_EVT_LINES` / `UV_EVT_TEXT`），槽位第一次用到时 `uv_evt_init`
  分配，之后反复开关串口只 `cui_log_init` 清空，不重新 malloc；页面销毁时
  `uv_evt_free`。追加不分配、不失败，所以没有"写不进去"的路径要照顾。
- **级别交给组件，类别写进正文**：`cui_log_append(..., CUI_LOG_INFO/WARN/ERROR, "%-4s  %s",
  类别, 正文)`。组件按级别上色、按级别过滤、给 warn/error 铺一层淡底，还会在
  工具栏上显示 warn/error 的条数；类别（`PORT/CFG/SEND/FIND/APP`）组件不认识，
  硬塞进级别只会把过滤搞乱，所以它只是正文开头的四个字符。
- **时间戳也交给组件**：`cui_log_view` 的 `timestamps = true` 把 `line.time` 按
  `HH:MM:SS.mmm` 画出来（内部对 86400 取模），所以 `evt_log.now` 喂"当天已过的
  秒数"（`uv_evt_clock()`）就正好，不用自己拼字符串。于是每行读起来是
  「时间 级别 类别 正文」四列。
- **定时/循环发送成功时不逐条记**：一秒一条的自动发送会把事件流刷成数据流，真正
  要看的边界（开、停、失败）全被挤没了。所以 `uv_send_ex` / `uv_send_multi_item`
  带 `auto_tick` 参数，`true` 时只在失败时记一行；手动点发送永远记。
- **查找事件靠轮询而不是回调**：`uartview_page_tick()` 里 300ms 节流调
  `cui_logview_view_find_state_capture`（看的是接收区那个视图），把状态压成 FNV-1a
  签名比对，变了才记一行（"查找 「xxx」"、关掉查找栏）。**不记命中数**——扫描是
  异步的，那个数字写下来的那一刻就已经过时了。
- 工具栏是组件自带的（级别开关 + 过滤框 + Follow + 复制 + 清空），别自己再画一排：
  它已经处理了换行、窄面板缩写、warn/error 计数与"复制成文本"的格式。占一行高度
  （约 30 点），功能面板拉高之后剩下的全给日志区。
- 页签行右端有一个收起按钮（`CUI_CODICON_CHROME_MINIMIZE`），点了把整块中段折到
  0 高；往下拖分隔条压过最小高度 28 点也会收起来。收起后分隔条留在状态栏上方、
  变粗变亮当把手，往上拖 8 点就展开——这是恢复唯一入口，别把那条线也一起藏了。
- **「Lua脚本」页签是脚本目录的浏览器 + 编辑器**：顶栏左侧一个
  **`cui_path_select`**（`widget/cui_path_select.c`，皮照 `cui_path_bar`：图标 +
  中字重相对路径 + 翻转箭头），点开是一张 `cui_tree_table`——把
  `%LOCALAPPDATA%\CIMTools\script\**\*.lua` **按多级目录展开成树**，带「名称 /
  大小 / 修改时间 / 类型」四列，选中文件即收起并换掉下方的 `cui_code_editor`
  （`.lang = "lua"`）。十一件事要记住：
  1. **状态挂在页上（`uv_page::lua`），不跟着串口走**。脚本目录是整机一份，切到
     COM5 看到的还是同一批文件；`fn_tab` 是每一路自己的，所以两路可以各停在不同
     页签，但打开的是同一个文件。
  2. **扫描只在首帧与点刷新时做**，不是每帧。脚本是用户拿外部编辑器改的，程序没
     必要反复问文件系统。`uv_lua_walk()` 递归列目录（深度上限 6、不钻 reparse
     点、目录在前按名字排），**没有 .lua 的子树整段撤掉**——选择器里不会出现空
     目录；节点上限 `UV_LUA_NODES_MAX`（256），满了就停。
  3. **写盘只由用户显式触发**：顶栏保存按钮，或焦点在页内时 `Ctrl+S`
     （`cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_S)`，放在 `cui_code_editor` 之后调用
     ——那一帧的输入已经进了缓冲，存的就是眼前看到的内容；编辑器不吞 Ctrl+S）。
     编辑器每敲一个字都会 `changed`，这里**只标脏**，绝不自己 CreateFile：脚本是用户
     的源码，什么时候落盘他说了算（改了想撤回、拿外部编辑器对着改，都不该被后台
     抢写）。所以 `uartview_page_tick` 里**没有**落盘，切页签/切串口/面板收起也
     不会存；关窗口时未保存的改动直接丢弃（静默替用户按下保存等于把自动保存装回来）。
     代价与配套：脏着点别的文件 `uv_lua_open` **拒绝切换**并提示先存；脏着点"定位"
     只提示"磁盘上还是旧版本"，不再顺手存盘；保存失败**保留脏位**，等用户再按一次，
     不排定时重试。这些都不能改成"自动存一下也不碍事"。
  4. **顶栏中间那一格是这一页唯一的提示区**：光标行列 / 行数 / 字节 / 存没存
     （`uv_lua_state::info`，编辑器绘制后写入，顶栏下一帧读，晚 16 ms），以及刚做完
     某个动作的那句 `note`（保存成功、失败原因、定位结果…）。`note` 优先，到期回落
     到状态行。**编辑框下面不再挂一行灰字**——那条会挤掉正文一行、还要和滚动条
     抢视线；想让某个读数常显，往 `info` 里拼，别再在正文下加行。
  5. **选择器传进去的是下标副本**（`int shown = s->sel`），不是 `&s->sel`：有未保存
     改动时 `uv_lua_open` 会拒绝切换，而控件早已把选中项写进了下标——用副本，
     界面下一帧仍显示真正打开着的那份文件，不会出现"标签写着 b.lua、内容还是 a.lua"。
  6. **顶栏那一排纯图标按钮**：`CUI_CODICON_SYNC`（重扫）后面是
     `CUI_CODICON_FOLDER_OPENED`（"在文件资源管理器中显示"，走 `uv_lua_reveal` +
     已有的 `uv_reveal_path()`：`/select,` 定位，文件没了退化成打开目录；**不再先存盘**，
     脏的时候在提示里说明磁盘上是旧版本）、`CUI_CODICON_NEW_FILE`（新建脚本，见第 11 条）；
     右端是 `CUI_CODICON_SAVE`（脏了才
     可用、脏时用 `CUI_COLOR_ACCENT`，存完转灰，tip 带 Ctrl+S）与运行开关
     （`CUI_ICON_PLAY` ↔ `CUI_ICON_PAUSE`，运行态套 `CUI_BUTTON_SECONDARY` 底）。
     运行按钮接的是真执行：`uv_lua_run_toggle` 用**编辑器缓冲里的内容**在**当前这一路
     串口**上开虚拟机（`uv_port::lua_vm`），再点一次关掉它。改完不重跑不影响已在跑
     的脚本——虚拟机里是编译好的字节码。
     五个按钮都写 `.size = CUI_SIZE_SM` + `.icon_size = UV_LUA_ICON_PX`（16）+
     `.pad = UV_LUA_ICON_PAD`（3）+ `.radius = UV_LUA_ICON_RADIUS`（6）：
     codicon 的设计尺寸就是 16，比 sm 默认的 14 清楚；外框按 `图标 + 2×pad` 收紧成
     22 见方（30 的方框在这一排小图标上太空，还撑高顶栏）。
     **圆角必须显式给**：主题的 `radius_control` 是 10，在 22 见方的框上等于半个
     边长，悬浮底色会画成一个**圆**；传 6 才是矩形圆角底。`icon_size`、`radius`
     都是本工程给 `cui_button_opts` 加的字段（0 = 用 size 默认值 / 主题值），别为了
     放大图标把 `size` 升到 md。
  7. **跑着的时候这一页是"看板"，不是编辑区**：编辑器 `.read_only = running`，
     文件选择器与重扫按钮 `.disabled = running`，停止后下一帧自动恢复（`running`
     就是本帧算出来的，不另存状态）。理由：缓冲里那份正是虚拟机已经编译过的代码，
     让它接着改，"看到的"和"跑着的"就分家了——`Ctrl+S` 还会把改动写盘，更像已经
     生效。只读仍保留选择 / 复制 / 查找 / Ctrl+F / Ctrl+G。同时状态行改说
     "运行中（只读，停止后可编辑）"：选择器变灰 + 编辑框不吃键，用户第一反应是
     "卡住了"，得有一行字说明白为什么。**重扫也要一起禁**——它会重建节点数组并
     重选文件，跑着的那个一旦落单，就成了"顶栏空着、虚拟机里还在跑"。
  8. **首帧恢复上次打开的文件**：`uv_lua_open` 读盘成功后记一笔
     `cim_config_set_lua_script(rel)`（相对 script 根，落在 `state.json` 的
     `uart.lua_script`；只在**读到内容**时记，打不开的文件不该成为"下次要恢复的那个"）。
     `uv_lua_scan` 选谁有三级次序：原来那个 → 上次那个 → 第一个文件，后两级只在
     **没有未保存改动**时走（都等于换一份内容进缓冲，脏着换就是丢草稿）。记录的文件
     被删/改名自然回落到第一个，并把配置改写过去。**只在扫描时读一次**，别的实例
     改这个字段不会把正在编辑的缓冲切走（它在状态文件里，本来也不同步）。
  9. **编辑缓冲是 1 MB 的定长数组**（`UV_LUA_SRC_CAP`）：`cui_code_editor` 本身
     **没有容量上限**（行列、分词、滚动全按 int，且只对视图内的行分词），"能编多大"
     完全由这个宏决定；原来的 64 KB 只是当时的保守取值。代价在这里列清楚：每页多占
     1 MB，撤销栈每步存整份快照（`CUI__UNDO_MAX` = 48），顶格约 48 MB。
     **超容量不是截断，是转只读预览**：`uv_lua_read` 读到文件超上限时置
     `uv_lua_state::oversize`，只载入前 `UV_LUA_SRC_CAP-1` 字节给用户看，同时记下
     `disk_size` / `disk_mtime`。此后编辑器 `.read_only = running || oversize`，
     保存按钮 `.disabled`，▶ 也拒跑（"只读，不能运行"），状态行整行改说
     "只读 · 文件 X MB 超过 1024 KB 编辑上限 · 用外部编辑器修改，存盘后自动刷新"。
     **不能**写成"截断后仍可编辑"：那样一保存就把用户的原文件砍成 1 MB。
     `r.refused` 是编辑被整体拒绝（放不进），不是崩溃。
  10. **外部改动会自动跟进，但有节流、有先后**：`uv_draw_lua` 首帧之后每帧调
     `uv_lua_sync(s, running)`，内部 400 ms 才 `uv_lua_stat` 一次（`GetFileAttributesExW`
     取大小 + 写入时间），不是每帧查盘。三种情况分工：
     - 运行中 → 什么都不做（虚拟机跑的是已编译的字节码，换缓冲只会让"看到的"和
       "跑着的"分家）；
     - 大小或 mtime 变了、但本地**有未保存改动** → 只提示一次"检测到外部改动，
       但你这里有未保存的改动，已保留"，绝不覆盖草稿（`ext_notice` 保证只说一次，
       存盘或重新打开时复位）；
     - 大小或 mtime 变了、本地干净 → 重新读盘并提示"检测到 X 有外部改动，已重新载入"。
     存盘 / 重新打开都会刷新 `disk_*` 基准，否则自己写的那次会被当成"外部改动"。
     `oversize` 也是靠这条链路自愈的：外部编辑器把文件改小，下一轮 stat 就发现、
     重量、清 `oversize`，编辑器当场恢复可编辑。
  11. **新建脚本落在 `script\user\`**（`uv_lua_create` + `uv_lua_new_dialog`）：顶栏
     `CUI_CODICON_NEW_FILE` 打开一个只问文件名的模态框（`cui_input` 回车即提交），
     名字由 `uv_lua_name_check` 校验——去两头空白、拒 `\ / : * ? " < > |` 与控制字符、
     拒句点结尾、**没写 .lua 自动补上**（脚本页只列 .lua，不补就等于建完看不见）。
     写盘用 `CREATE_NEW` 独占创建，**同名不覆盖**（用户多半只是想打开那个文件）；
     建完写一段头注释，然后 `uv_lua_scan()` 重扫并切到新文件——但**脏着不切**
     （同 `uv_lua_open` 那条规矩）。目录专门分 `user\`：`api\`、`examples\` 归打包清单
     管，用户脚本混进去早晚被升级规则误伤。运行中该按钮禁用（建完要切文件）。
- **脚本执行走 `lua/ext/`**（接口与主题的完整说明见 `lua/ext/README.md`）：
  **一个串口一个虚拟机**（`uv_port::lua_vm`），全部在界面线程执行；收包线程只往
  环形缓冲写，`uv_port_drain` 每帧搬进虚拟机，所以 Lua 侧不需要任何锁。
  - `sys` 是 MQTT 风格的主题总线：`publish` / `subscribe`（`+` 一段、`#` 剩余全部）
    / `request` / `task` / `wait`。`request(topic[, ms])` 有三种结果：主题自带取值
    函数（`serial/rts/get`）→ 当场返回；有缓存（retained）→ 返回最近一次发布；
    都没有 → **挂起协程**等下一次发布。`ms` 是超时：省略 / 负数 = 永久等，
    0 = 不等（当场 nil），>0 = 最多等这么久，超时返回 nil 不抛错。**超时也走
    `lex_task` 的 `due`**（`WAIT_TOPIC` + `due != 0`），`due == 0` 才是永久等；
    `lex_task_refresh` 统一处理两种到期，并排除永久等待，否则宿主会每帧被一个
    "永不到期"的定时器叫醒空转。
  - `serial/tx` 的处理者与 `serial.write()` 共用 `lex_put`，最后落到
    `uv_lua_host_write`（写串口并累加状态栏的 Tx 读数）；`serial/rx` 由 drain 在
    脚本运行中**只投虚拟机、不刷日志视图**；`print` 反过来走 `uv_rx_format`，
    所以脚本输出与接收数据同一套排版（"显示时间"开关对它同样有效）。
  - `serial` 模块（`lua_serial.c`）把 `serial/win_serial.h` 与 `win_listports.h`
    包成一组函数：线路参数读写合一（`baud` / `data_bits` / `parity` / `stop_bits` /
    `timeout` / `flow`），状态线与队列（`cts` / `dsr` / `ri` / `cd` / `rts` / `dtr` /
    `in_waiting` / `out_waiting`），动作（`write` / `clear` / `brk`），以及
    `ports()`（SetupAPI 枚举，`time` 转成 Unix 秒——FILETIME 的 100ns 计数超过
    double 的 2^53）。几条硬规矩：
    - 句柄通过 `lua_ext_host::port` **每次都现取**。状态栏的电源开关、拔线重连都会
      换新对象，缓存下来就是野指针。
    - 改完线路参数要调 `lua_ext_host::cfg_sync`：宿主据此把状态栏、参数面板、
      RTS/DTR 勾选与驱动对齐。不调就是"状态栏写着 115200、实际跑 9600"，而且用户
      下次从下拉里改参数会拿旧值把脚本改的覆盖回去。
    - **不包** `win_serial_open/close/destroy`（生命周期归宿主，脚本关掉会让收包线程、
      原始日志、界面状态一起乱）、`win_serial_read`（收包线程独占驱动缓冲，抢读会
      半包）、`win_serial_flush`（`while (out_waiting) Sleep(50)` 会卡住界面，替代
      写法是 `while serial.out_waiting() > 0 do sys.wait(5) end`）。要加之前先想清楚
      这三条为什么在那儿。
    - `break` 是 Lua 关键字，函数叫 `serial.brk`；`serial.ports()` 默认按接入时间
      降序，传 `false` 保持系统顺序。
  - 宿主能力扩了两个（`lua_ext.h`）：`port` 交当前句柄（`void *`，免得这个头把
    `lua/ext` 绑到 Windows 上），`cfg_sync` 通知界面同步。控制台宿主两者留空即可。
  - 调度在 `uartview_page_tick`：先 drain（投递字节）再 `lua_ext_pump`，并把
    `lua_ext_next_due` 并进 `next_due`——界面静止时帧循环会睡，不排醒 `sys.wait`
    就不会按时回来。一次 pump 最多 64 次 resume，脚本写死循环只会变慢，不会卡界面。
  - ⚠️ Lua C 函数的返回值取自**当前线程**的栈顶：处理者的入参读取与 `get` 的 push
    都必须用传进来的 `L`（可能是协程），不能用 `vm->L`（主线程）。第一版用错了，
    `sys.request("serial/rts/get")` 直接把主题字符串当结果返回了。
  - 生命周期：▶ `lua_ext_open` + `lua_ext_run`（跑编辑器缓冲，不是磁盘那份）、
    ❚❚ `lua_ext_close`；关闭这一路串口时一起关（`uv_port_stop`），**临时关闭/拔线
    重连不关**（脚本常驻，重连后接着收发）。
  - **"脚本跑完了没有"要自己判**：`lua_ext_run` 返回只说明顶层代码跑完了。
    `sys.task` 常驻的脚本顶层一返回就"返回"了但还在跑；`sys.subscribe` 的脚本顶层
    返回后不再跑任何东西，却必须留着虚拟机等回调。帧循环因此按两条判：
    `lua_ext_alive`（正在跑 / 有协程 / 有在途请求）或 `lua_ext_subscribed` 为真 →
    继续；两者都假 → `uv_lua_finish` 收掉虚拟机（日志补一行"已结束"），界面随之
    回到"没在跑"：▶ 变回播放、选择器/重扫/新建解禁、编辑器恢复可编辑、串口数据
    恢复直接刷屏。不判的话，`sys.publish("serial/tx", "AT")` 这种一次性脚本会永远
    显示"运行中"，用户只能去点一个其实没有东西可停的 ❚❚。
  - `sys.exit(code)` 与"自己跑完"是两条路：前者由脚本发起（`exit_pending` 置位），
    pump 之后统一收尾（`uv_lua_exit_cleanup`：报告 + `stop_all` + 关虚拟机）；后者
    没有 `exit_pending`，走 `uv_lua_finish`。两者都必须**脱离 resume 之后**做。
  - `sys.argv`（终端传参：`[1]` 脚本名、`[2..]` 参数，顺序同 Python）与 `sys.write`
    （原样输出、不补空格不补换行，画进度条用；`print` 必补 `\n` 干不了这个）都在
    `lua_sys.c` 里注册，声明见 `lua/api/sys.lua`，示例见 `lua/examples/progress.lua`。
  - `bytes` / `json` / `regex` 三个模块都是"薄包装 + 自己兜住 C API 的坑"，改之前先
    看 `lua/tests/` 里对应文件（`ALL OK` 才算没弄坏）：
    - 递归的 C 函数必须 `luaL_checkstack`。`lua_json.c` 每层要压"键的副本 + 值"，
      不预留栈位会写到栈外——Release 下没有断言，症状是"编码看着成功，进程退出
      时崩"。
    - `luaL_error` / `lua_pushfstring` **只认 `%d %s %c %I %f %p %U`**。写 `%zu` 会
      把后面的实参全打乱（`json.decode` 曾在带 `\0` 的输入上直接崩在 `strlen`）。
    - 一次性接口的 `init` 必须在**建对象之前**读：`re_compile` 会把 userdata 压到
      栈顶，正好占住第 3 个参数的位置，编译后再按参数位读就摸到那只对象（症状：
      `regex.find(s, pat)` 报 `number expected, got regex`）。
    - pcre2 的 `PCRE2_LITERAL` 只与极少数选项共存，`{literal = true}` 会和 `UCP` /
      `EXTENDED` 撞 "invalid option bits"，统一在 `re_fix_literal` 里削掉无关位。
    - "起点挪到字符边界"只在 UTF 模式下做。按字节模式里 `0x80..0xBF` 是正常数据，
      挪一下就把开头的 `0xAA` 跳过（症状：第一个 `AA55` 帧头找不到）。
    - `json.decode` 出来的空数组要打 `json.arrays` 标记，否则再 `encode` 会变 `{}`；
      标记放**弱键表**，不抢用户表的元表。
  - `sys.wait(0)` 是 `due = now + 1`（"下一帧"），不是 `due = now`：后者会让
    `while true do … sys.wait(0) end` 在同一帧吃光 64 次 resume 预算，同帧后建的
    任务饿死。
  - 主题参数（空 / 超 191 字节）在 `publish` / `subscribe` / `request` 三处共用
    `lex_check_topic`：少校验一处就是"主题被 snprintf 截断后永远匹配不上"的静默故障。
  - 启动 / 停止 / 关标签 / 程序退出各往**接收日志**补一行（`uv_lua_log`：走
    `uv_rx_format`，所以"显示时间"对它生效）。正在跑哪个脚本记在
    `uv_port::lua_script`（相对路径），关虚拟机时清空——下一条消息不该认成别人。
    - 启动行写在 `lua_ext_run` **之前**：脚本顶层的 `print` 会立刻进日志，先写
      "在 X 上运行" 才读得顺；跑失败紧跟一行带 Lua 报错的"启动失败"。
    - 程序退出与关标签这两条在 `uv_port_stop` 里，靠 `uv_page::exiting` 分措辞
      （"程序退出，…" / "串口已关闭，…"）。**必须在销毁日志视图之前写**——顺序
      反了就没地方写了。
- 节点数组一份、两种角色：`uv_lua_node.nodes[]` 是扫盘结果（名字 / 相对路径 /
  大小 / 时间 / 类型），`tree[]` 是给表格的父子兄弟链，下标一一对应，所以"选中
  项"就是一个下标。**`parent` 必须填对**——`cui__tt_flatten` 展开完子节点是靠
  parent 回到上一层的，留 -1 会让一个目录的第一个子节点之后"整棵树到此为止"
  （表现是列表只画出前几行、下面一大片空白）。
- 编辑器的 id 里带相对路径（`uart.lua.edit.<rel>`）：换文件就是换一套编辑器状态
  （撤销栈、滚动位置、光标），否则在 a.lua 里撤销两下会把 b.lua 的内容一起吃掉；
  子目录里的同名文件也靠它区分。
- `cui_path_select` 里的数是**对着 `cui_tree_table` 算出来的**，改高度前先看这里：
  列表高 = 28（表头 `CUI__GRID_HEAD`，本工程收到 28，见下）+ **可见**行数 × 28；
  可见行数按"展开的目录才算子节点"数（`cui__ps_count_rows`），不数展开的话展开
  一个目录列表不会长高、最后几行被裁。`data_grid` 自身还有 **120 点最小高**
  （`cui_grid.c` 的 `on->min_h`），两项以内算出来 84、实际画 120。组件已把这段
  夹进 `CUI__PS_LIST_MIN_H`，别按明面算式去追"多出来的点数"。
  `cui_tree_table_begin` 要在浮层的 id 作用域里调（`cui__popup_begin` 已 push 了
  浮层 id），展开那一帧把 `ui->focus` 交给表格的 id，收起时还回触发器。
- **只有一层圆角框**：`data_grid` 自带边框与圆角，浮层若按普通面板画就是"两层框
  套在一起"。组件用 `cui__popup_begin_ex(..., plain = true)` 让浮层只当"定位 +
  收起 + 阴影"的壳（不画底、不画边、内边距 0），再把阴影补到浮层根上
  （radius 取 `radius_control`、`elevation = FLOATING`）——看上去就是一张带阴影
  的圆角列表。别把 `plain` 去掉，也别给根加 bg。
- **列表不跟触发器同宽**：带详情列时自带 560 点下限（`CUI__PS_DETAIL_W`），三列
  固定宽、名字列吃满剩下的；平铺版才是跟触发器同宽。
- 树的交互语义：**目录**单击折/展、**不收起列表**；**文件**单击即选中并收起。
  两条约束容易踩：① `by_mouse`（`mpressed || mreleased`）是必需的——上下键也会
  写 `CUI_TREE_SELECTED`，不判鼠标的话方向键浏览经过一个文件就打开并关掉列表；
  ② 折/展之后要把该目录的 `CUI_TREE_SELECTED` 清掉，否则再点同一行没有
  `selection_changed`，那一行就成了死点。`ev.activated`（双击 / Enter）对目录
  只做"展开"，不做翻转——第一下单击已经翻过一次，再翻一次会变成"双击没反应"。
- 表头高是本工程对 CUI 的一处**有意偏离**：`cui/src/cui_grid.c` 的
  `CUI__GRID_HEAD` 由上游的 40 收到 28（上游 40 是给整页数据表留的呼吸量，这里
  只在 28 点行高的下拉列表里用，40 显得太胖）。改它要同步 `widget/cui_path_select.c`
  的 `CUI__PS_HEAD`，两处必须一致。
- **编辑器按"格"数数，不按码点数**：`cui_text.c` 的等宽网格把 CJK 画成两格
  （`cui__iter_next` 里 `cell * (CJK ? 2 : 1)`），所以编辑器的列模型也必须用
  `cui__text_cells()`（`cui_editor.c` 的 `cui__ed_cells` 套了一层）+ 以列计的
  `maxcol`（横向滚动上限）。以前按"一个码点一格"算，每遇到一个汉字文本就比光标
  多走一格，中英混排越往后偏得越多，点选和 `Home`/`End` 的落点也跟着错。改这块
  时记住三处要一致：`cui__ed_adv`（字节→列）、`cui__ed_at_col`（像素→字节，宽字
  按两格中点分界）、`cui__ed_run`（按列切片绘制）。判定范围的唯一来源是
  `cui__text_cells`，别在编辑器里另写一份。
- `cui_code_editor` 的 Lua 支持在 `cui/src/cui_code.c`：`kw_lua` / `ty_lua` /
  `const_lua` 三张表 + `cui__lang::lua_brackets`。**这个位是为了 `--[[ ]]` 与
  `[[ ]]`**：块开必须判在 `line_comment` 之前，否则 `--[[` 整行被当行注释吃掉，
  跨行的后半截再也不会被认成注释。`*in_block` 只有一位，所以**跨行的长字符串按
  注释色画**（`cui__ed_scan_lua` 在编辑器侧同样按 `]]` 收尾）——脚本里跨行长字符
  串极少，不值得再加字段。
- **`lua/api`、`lua/examples` 与 `lua/plugins` 是"编进 exe 的文档"**，不是运行期读源码：`lua/resource/`
  下 `make_pack.py` 把三个目录（递归、只收 `.lua` 和 `.md`）压成 raw DEFLATE，写进
  **`assets/lua.pak`**；`assets/app.rc` 里一条 `LUA_PACK RCDATA "lua.pak"` 把它声明成
  exe 的资源；`lua_pack.c` 在 `cim_config_load()` 之后用 `FindResourceW` 取出来解到
  `%LOCALAPPDATA%\CIMTools\script\`。**不再生成 `lua_pack_data.c` 那种
  `unsigned char` 大数组**——改一次脚本就是几万行 diff，还白白多一份 C 源码级的体积。**`lua/tests`
  故意不在 `SRC_DIRS` 里**：自测脚本只给维护者用，混进用户的
  `script\` 只会让脚本选择器里多一堆看不懂的文件。四条规矩：
  1. **按文件增量，不全量覆盖**：每个条目先算 FNV-1a 64，与盘上同名文件、清单
     `script\.lua-pack.txt` 三方比对，只有"盘上没有"或"盘上还是包里的旧版本"
     才写；`d`（deployed）表示这份可随包升级，`k`（kept）表示**用户改过**，以后
     永不覆盖。用户把示例改花了，宁可留着他的版本。
  2. **清单是唯一判断依据，不能只看哈希**：没有清单时盘上的同名文件一律当"用户的"
     处理（首次运行除外——首次是空目录，照写）。丢了清单最多重铺一遍，不会吃掉改动。
  3. **解包用的是 CUI 的 `cui_inflate_raw`**（`cui/src/cui_inflate.c`，原始 RFC1951，
     无 zlib 头）：`make_pack.py` 必须用 `wbits=-15` 压，换成带头的 zlib 会当场解失败。
     这条路径没有 zlib 依赖，不要再引入。
  4. **改了 `lua/api` / `lua/examples` / `lua/plugins` 不用手动打包**：`make all` 会先跑
     `pack` 目标（`python lua\resource\make_pack.py`），`tools/build_app.sh` 也在参数
     解析后跑一次；脚本自己比 `.lua_pack.digest`，源文件没变就立刻退出。手工 `cl` 编
     时才得自己跑一遍，否则 exe 里还是旧文档（不报错、只是不更新——最难发现的那种）。
     另外 `assets/lua.pak` 在 vcxproj 里挂成了 `ResourceCompile` 的 `AdditionalInputs`：
     MSBuild 只看 `.rc` 的时间戳，不挂这一条，`.pak` 变了 `.res` 也不会重编。
- 定时发送、循环发送在 `uartview_page_tick()` 里驱动，切到别的标签照常发；周期
  10–600000 ms（写坏了按 1000 处理），串口关掉只停计时、开关保留。
