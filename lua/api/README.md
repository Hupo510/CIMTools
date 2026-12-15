# lua/api —— 脚本接口说明（给编辑器的类型存根）

这里的 `.lua` 文件**不是可运行脚本**，而是 [LuaLS](https://luals.github.io/) 的
`---@meta` 注解存根：把程序用 C 实现、注入到 Lua 虚拟机里的接口写成 Lua 声明，
让 VS Code / LuaLS 这类编辑器在写脚本时能补全、看参数、看返回值、跳定义。

约定：

* 一个 C 模块一个文件，文件名就是模块名（`sys.lua`、`serial.lua`、`bytes.lua`、
  `json.lua`、`regex.lua`、`http.lua`、`crypto.lua`、`annot.lua`）；`annot.lua`
  是日志标注插件专用（宿主 `src/annotate.c` 注入到插件独立的 Lua 状态，不在串口
  脚本 VM 里），其余模块由 `lua/ext/` 提供；
* 全局函数放 `globals.lua`（目前是 `print`）；
* 只写"脚本看得见"的东西，内部结构、C 函数名、线程模型写在注释里给维护者看；
* **新增一个 C 语言实现的 Lua 接口，就同步加/改这里的声明**——不然编辑器里
  一片红，用户只能靠猜。

这些文件由程序启动时从内嵌资源部署到
`%LOCALAPPDATA%\CIMTools\script\api\`；脚本目录本身在多级子目录里，所以它们也会
出现在串口页的脚本选择器里，选中只是看看声明，不要直接运行。

示例脚本在 `script\examples\`（源码在仓库的 `lua/examples/`），每个示例开头都
写清了它演示的接口与运行效果。

自测脚本在仓库的 `lua/tests/`，不进资源包：改完 C 侧的实现，跑一遍那里对应模块的
测试（每个文件最后一行打 `ALL OK` 就算过）。
