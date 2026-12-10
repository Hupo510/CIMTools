-- 中文宽度测试：每行的汉字都应占两格
local 名称 = "传感器"
local 状态 = { 在线 = true, 温度 = 25.5 }
print("中文abc中文 abc 中文")
-- 注释：中文和 English 混排，光标应当落在字上
local 消息 = string.format("设备 %s 温度 %.1f", 名称, 状态.温度)
if 状态.在线 then print(消息) end
