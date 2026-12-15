---@meta

---
---标注插件接口：只在标注插件自己的 Lua 状态里可用（不是串口脚本 VM 的一部分）。
---
---串口页 / 日志页的日志正文里选中一段文本，右键"标注 Ctrl+Shift+A"（或在正文
---里直接按 Ctrl+Shift+A）会弹出标注插件菜单；菜单项来自
---`%LOCALAPPDATA%\CIMTools\script\plugins\annotate\*.lua` 里用
---`annot.register` 登记的插件。点中一个后宿主弹出文本输入框，确认后把内容写到
---选中文本上方的悬浮卡片里，同时在原文下方画波浪下划线。
---
---插件脚本在独立的 Lua 状态里运行（只有标准库与 `annot`），不依赖串口主题；
---`run` 有指令预算（约 5,000,000 条指令），写死循环会被中止并在对话框里报错。
---
---```lua
----- plugins/annotate/timestamp.lua：给标注内容补上当前时间
---annot.register{
---    id = "timestamp",
---    title = "带时间戳的标注",
---    kind = "text",
---    label = "标注内容",
---    placeholder = "输入备注…",
---    run = function(ctx)
---        return os.date("[%H:%M:%S] ") .. ctx.content
---    end,
---}
---```
---
---@class annot_ctx
---@field content string  用户在对话框里输入的文本（已 trim 校验非空）
---@field start integer   选中文本的起始字节偏移（含）
---@field end integer     选中文本的结束字节偏移（不含）
---@field length integer  选区字节长度（= end - start）

---@class annot_register_opts
---@field id string           插件唯一标识（必填；重复 id 后加载的覆盖先加载的）
---@field title string        菜单里显示的名字（必填）
---@field kind? "text"        交互形态，目前只支持 "text"（文本输入对话框），缺省即 "text"
---@field label? string       输入框上方标签，缺省 "标注内容"
---@field placeholder? string 输入框占位文字
---@field run? fun(ctx: annot_ctx): string? 可选的内容加工函数；返回非空字符串则替换用户输入

---@class annot
annot = {}

---登记一个标注插件（顶层调用，每个插件调一次）。
---@param opts annot_register_opts
function annot.register(opts) end

---宿主已注入标注模块时为 true（脚本里可用来做能力检测）。
---@type boolean
annot.available = true

return annot
