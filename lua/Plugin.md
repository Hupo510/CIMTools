# Lua 插件格式说明（LuaPlugin）

CIMTools 的插件是一组放在固定目录下的 `.lua` 脚本。程序启动后在**后台线程**递归
扫描插件目录、解析脚本头部的注册信息，不阻塞界面；扫描完成后，对应页面（目前是
日志查看器与串口调试器的"标注"菜单）即可按类型列出插件声明的菜单并在选中时调用
对应函数。

- 插件根目录：`%LOCALAPPDATA%\CIMTools\script\plugins\`
  - 允许任意层级的子目录（最多 8 层；带重解析点/符号链接的目录会被跳过）。
  - 只扫描扩展名为 `.lua` 的文件（不区分大小写）。
  - 最多登记 128 个插件，按相对路径（`/` 分隔）排序，菜单顺序稳定。
- 内置的 `lua/plugins/translate.lua` 会由内嵌资源包部署到
  `%LOCALAPPDATA%\CIMTools\script\plugins\translate.lua`；用户自己新增或修改的
  文件不会被覆盖。
- 宿主内置一项"手写标注"，不依赖任何插件文件，**永远排在标注菜单第一位**；
  插件声明的菜单排在其后：插件菜单项图标用 `CUI_ICON_PACKAGE`，只能展开子项的父菜单（不可直接执行）用 `CUI_ICON_FOLDER`；
  右键菜单里的「标注」入口用 `CUI_ICON_TAG`，内置「手写标注」用 `CUI_ICON_PENCIL`。

---

## 一、脚本头格式

脚本**第一行**必须是 `-- ==LuaPlugin==`（允许 UTF-8 BOM 和行首空白），随后是若干
`-- @字段 ...` 行，最后以 `-- ==/LuaPlugin==` 结束。头部只读文件前 32 KiB。

```lua
-- ==LuaPlugin==
-- @name 插件显示名称
-- @version 插件版本
-- @author 插件作者
-- @description 插件描述
-- @namespace 命名空间
-- @type annotate
-- @menu:annotate "菜单/路径/项":"函数名"
-- @param:参数名 int:1..10 default=3 参数说明
-- ==/LuaPlugin==
```

### 字段一览

| 字段 | 是否必需 | 说明 |
| --- | --- | --- |
| `@name` | 必需 | 插件显示名称（菜单所属对话框标题、错误提示里显示） |
| `@version` | 建议 | 插件版本字符串，保留给后续的检查更新使用 |
| `@author` | 可选 | 插件作者 |
| `@description` | 可选 | 插件描述；有 `@param` 时会显示在参数对话框顶部 |
| `@namespace` | 可选 | 命名空间，辅助唯一性（例如 `translate.plugin`） |
| `@type` | 必需 | 插件类型，多个类型用英文逗号分隔（如 `annotate,export`）。当前支持的调用类型只有 `annotate`（日志标注） |
| `@menu` | 标注插件必需 | 菜单条目，可写多行；格式见下 |
| `@param` | 可选 | 调用时传给入口函数的参数声明，可写多行：普通参数在"设置 → 插件参数…"抽屉里配置并存进 `plugins.json`，带 `temp` 标记的是临时参数（首次调用时弹框询问、记在 Lua 虚拟机里）；格式见下 |

> 头部必须同时具备 `@name`、至少一个 `@type` 以及结束标记 `-- ==/LuaPlugin==`，
> 否则该文件会被当作普通脚本跳过。

### 语法细节

1. **子项目写法**：`@` 后面是字段名，字段名后可以用冒号追加子项目，例如
   `@type`、`@menu:annotate`、`@param:count`。字段名与子项目之间不能有空格；
   子项目一直取到空白字符为止。
2. **值**：子项目后的内容是该字段的值。带双引号的值会去掉引号（支持 `\"` 转义），
   不带引号时取到行尾；`@name` 等文本字段里可以包含空格和中文。
3. **`@type`**：`-- @type annotate` 或 `-- @type annotate,other`。
4. **`@menu`**：`-- @menu:<类型> "菜单路径":"函数名"`
   - `<类型>` 可以省略（写成 `@menu "菜单路径":"函数名"`），省略时表示对插件的
     所有类型都适用。
   - 菜单路径用 `/` 分隔层级，支持多级子菜单，例如
     `"文件/导入/CSV"` 会显示成"文件 → 导入 → CSV"。
   - 冒号后面是入口函数名（引号内）；函数名可带 `.` 层级（如
     `"translate.annotate_text"`），宿主先在插件模块表里找，找不到再找全局函数。
   - 同一插件可以写多条 `@menu`，分别对应不同菜单项或不同函数；多个插件的相同
     菜单路径会自动合并成同一棵菜单树。

   多类型插件示例（`type1` 的菜单归 `type1`，`type2` 的菜单归 `type2`）：

   ```lua
   -- @type type1,type2
   -- @menu:type1 "文件/导入/CSV":"import_csv"
   -- @menu:type2 "工具/清理缓存":"clear_cache"
   ```

5. **`@param:<参数名>`**：声明一个调用时传入的参数，语法为

   ```text
   -- @param:<参数名> <类型>[:约束] [default=<默认值>] [参数说明...]
   ```

   - 类型支持：
     | 写法 | Lua 里的类型 | 说明 |
     | --- | --- | --- |
     | `str` / `string` | string | 文本输入框 |
     | `int` / `integer` | integer | 整数输入框（`decimals = 0`） |
     | `float` / `number` | number | 小数输入框 |
     | `bool` / `boolean` | boolean | 开关 |
     | `enum` | string | 下拉选择器，候选值必须写在类型后面 |
   - **`enum` 候选值**：类型后紧跟 `:` 再列候选值，用 `,` 或 `|` 分隔，例如
     `enum:bing,iciba,alibaba,caiyun,iflyrec`。
   - **`int` / `float` 范围**：类型后紧跟 `:` 再写 `最小值..最大值` 或
     `最小值~最大值`，例如 `int:1..10`、`float:0~1.5`。输入控件会限制在范围内。
   - **默认值**：写 `default=<值>`。字符串带空格时用双引号：
     `default="hello world"`；`bool` 写 `true`/`false`；`enum` 默认值必须是候选
     值之一；`int`/`float` 写数字。
   - 类型 token 之后、`default=` 之后剩下的所有文本都是参数说明（显示在控件上方
     的标签上）。
   - **临时参数**：在参数行里加一个独立单词 `temp`（也可写 `temporary` / `临时`），
     这个参数就是临时参数。例如：

     ```lua
     -- @param:api str temp 接口域名（例：api.gizwits.com）
     -- @param:region enum:cn,us default=us temp 区域
     ```

     - 临时参数**不在设置抽屉里编辑**（"设置 → 插件参数…"里只列出一行提示
       "临时参数，首次调用时询问"）。
     - 在选中文本的右键菜单（或 `Ctrl+Shift+A`）里点中带临时参数的插件时，如果
       当前插件 Lua 虚拟机里还没有该参数的记录，宿主会先弹出"临时参数"对话框，
       只问缺失的那几个（`default` 已预填）；确认后值记进这个 Lua 虚拟机内部，
       同一虚拟机内后续调用直接复用、不再询问；虚拟机销毁/重建后重新询问。
     - 临时参数**不会**写入 `plugins.json`。
     - 字符串类临时参数提交时不能为空（会提示"请填写参数「…」"）；int/float/enum
       仍按声明的范围/候选值校验。
     - **填错可重置**：如果因为临时参数输入有误导致标注失败，「标注失败」窗口在
       「确定」旁会多出一个**「重置临时参数」**按钮（仅当该插件声明了临时参数时才显示）。
       点击它会清空当前虚拟机里该插件已记录的临时参数，并立即重新弹出临时参数填写框
       （初值回到 `@param` 的 `default`）；重新填好点「确定」后会用原选区自动重新调用插件。
   - **普通参数（没有 `temp` 标记）**：在导航栏"设置 → 插件参数…"抽屉里编辑
     （左侧 `cui_nav_item` 选插件、右侧改该插件的参数），修改后自动保存到
     `%LOCALAPPDATA%\CIMTools\plugins.json`（去抖 250 ms，
     关闭抽屉时补写）。调用插件时直接使用保存的值；没保存过就用 `default`，再没有
     就用类型零值（str 空串、int/float 0、bool false、enum 首项）。**调用时不再弹
     参数对话框**，超出范围/非法的存储值按"没设置"回退默认值。
   - `plugins.json` 结构（值按 `@param` 类型存成 JSON 的 string / integer / real /
     bool）：

     ```json
     {
       "version": 1,
       "plugins": {
         "translate.plugin": { "translator": "bing", "from": "en", "to": "zh" }
       }
     }
     ```

     插件键优先用 `@namespace`，没有 `@namespace` 时用相对 `plugins` 根目录的路径
     （`/` 分隔）。修改 `plugins.json` 后重启程序生效。

   示例：

   ```lua
   -- @param:limit int:1..100 default=10 最多返回的条目数
   -- @param:lang enum:auto,zh,en default=auto 目标语言
   -- @param:verbose bool default=false 输出详细日志
   -- @param:prefix str default="note: " 标注前缀
   -- @param:api str temp 接口域名（临时参数：首次调用时询问，不进取设置页）
   ```

---

## 二、运行环境与入口函数

- 插件运行在**独立的 Lua 虚拟机**里（不与串口脚本共用状态），包含标准库以及
  `sys`、`bytes`、`json`、`regex`、`crypto`、`http`、`mqtt` 模块；没有绑定串口（`serial`
  调用不可用）。指令数有守卫上限，死循环会被中止并报错，不会卡住界面。
- 插件 VM 的 `package.path` 已包含部署目录的 `script\plugins\?.lua` 与
  `script\plugins\?\init.lua`（终端脚本 VM 还包含 `script\?.lua`），同目录或
  子目录模块可直接 `require("hexbase")` 加载，不需要手写 `dofile` 搜路径；例如
  `gagent/datapoint.lua` 就是 `local ok, hx = pcall(require, "hexbase")`；子目录模块
  写成 `require("gagent.gatbase")`（`.` 换成相对 `script\plugins\` 的目录层级）。`require` 的模块
  缓存在当前虚拟机的 `package.loaded` 里，虚拟机关闭即释放。
- 宿主加载插件脚本时执行一次顶层代码，**脚本应 `return` 一个模块表**（推荐把入口
  函数挂在表上）；也可以把入口函数定义为全局函数。入口函数名由 `@menu` 指定。
- **首次加载有 loading 提示**：需要创建插件 Lua 虚拟机或加载插件脚本模块时，宿主
  会先弹出带转圈动画的 loading 提示框，并让提示框先在屏幕上呈现数帧，然后分帧执行
  VM 初始化（`正在准备插件运行环境…`）与脚本模块加载（`正在加载标注插件…`），不会在
  右键菜单点击或临时参数确认回调里同步卡界面；之后才进入读取选区与调用插件阶段
  （`正在读取选中文本…` / `正在调用标注插件…`）。加载期间显示「取消」按钮可中止。
- 调用入口函数时，宿主会把它放进 `sys.task` 协程里执行，因此入口函数里可以像
  普通串口脚本一样直接写同步风格的 `http.request(...)` / `sys.wait(...)`，界面不会
  阻塞；等待期间界面显示"正在处理选中的文本…"对话框，可点取消放弃本次调用。
  HTTP 模块同时提供 `http.websocket(url, opts)` 与 `ws:send/send_binary/recv/close`
  持久 WebSocket 会话（见 `lua/api/http.lua`、示例 `lua/examples/http-websocket.lua`），
  适合插件连接云端 / 设备的 WebSocket 接口；MQTT 客户端用 `mqtt.connect`（见
  `lua/api/mqtt.lua`、示例 `lua/examples/mqtt-basic.lua` / `mqtt-tls.lua`）。
- 入口函数签名：

  ```lua
  function(input, params)
      -- input  : string，长度按字节计（可能含 NUL，不能依赖 # 以外的方式截断）
      --          对 annotate 类型就是用户选中的日志原文
      -- params : table，按 @param 声明构造：字段名 = 参数名，值为对应类型
      --          （str/enum 为 string，int 为 integer，float 为 number，bool 为 boolean）
      --         没有 @param 时是空表 {}
  end
  ```

- 临时参数（`temp`）保存在插件 Lua 虚拟机的 registry 表里，键是
  `@namespace`（缺省相对路径）+ 参数名；值不会落盘，虚拟机关闭时随之销毁，因此
  不同虚拟机（或重建后的虚拟机）各自需要重新询问一次。
- 返回值：见下一节的 `annotate` 类型约定；宿主会释放返回值，不需要自己清理。
- 调用以 `pcall` 包裹：脚本抛错会被捕获并作为失败原因显示，不会崩溃。

---

## 三、`annotate` 类型（日志标注）约定

用户在日志查看器 / 串口日志里选中一段文本，右键"标注"（或按 `Ctrl+Shift+A`）
打开标注菜单；点击带 `annotate` 菜单的插件项后，宿主把**选中的日志原文**作为
`input` 传给入口函数，并按返回值的三种情况处理：

### 1. 返回 `nil` —— 标注失败

```lua
return nil
-- 或附带失败原因（宿主显示在"标注失败"对话框里）：
return nil, "翻译服务暂时不可用"
```

宿主不创建卡片，弹出失败提示；不会产出波浪线。

### 2. 只返回一个字符串 —— 结果文本 + 整段波浪线

```lua
return "这是标注卡片里显示的文本"
```

宿主创建一个标注卡片，卡片文本为返回值，波浪下划线覆盖**完整选中文本**。

### 3. 返回字符串 + 二维区间数组 —— 只给有效文字画波浪线

```lua
return "标注卡片文本", { { 1, 4 }, { 17, 9 }, { 32, 5 } }
```

- 第二个返回值必须是 `[[起始索引, 文本长度], ...]` 形式的二维数组；每个内层表
  是整数对 `[offset, length]`。
- `offset` 和 `length` 都是**相对输入字符串（选中原文）开头的字节偏移/字节长度**，
  不是字符数（UTF-8 汉字通常占 3 字节，计算时请用 `string.find` / `#s` 得到的
  字节下标，或使用 `utf8.offset` 转换）。
- `offset >= 0`、`length > 0`，且 `offset + length` 不能超过输入文本长度；最多
  256 个区间。区间为空表 `{}` 等价于不传第二项（整段画波浪线）。
- 宿主会把每个区间加上"选中文本在日志文件中的起始字节位置"，换算成日志里的绝对
  字节坐标再画波浪线；卡片仍锚在选区开头，只有这些区间参与波浪线绘制、悬停命中
  与概览标记。
- 返回格式不合法（第二项不是表、元素不是整数对、越界、超过 256 个）或返回内容
  不是合法 UTF-8 / 含 NUL 字节时，宿主按失败处理并提示原因。
- **标记区间相交时自动取消旧标注**：新卡片建立前/建立时，宿主按「实际画波浪线的
  标记文本区间」（传了非空 `ranges` 就按各段区间，没传就按整段选区）与已有标注卡片
  比较；只要存在非空交集，相交的旧标注卡片就会被自动关闭移除（钉住的也一样），
  只保留新标注。只是首尾端点相接（如 `[0,10)` 与 `[10,20)`）不算相交；完全不相交的
  旧标注卡片，以及普通直线备注（`annotation_set`）不会被移除。内置「手写标注」
  产生的卡片同样遵循这一规则。

### 示例：给匹配的关键词打波浪线

```lua
-- ==LuaPlugin==
-- @name 错误关键词高亮
-- @version 1.0
-- @author 示例
-- @description 标注选中文本并以波浪线标出其中的 error 单词
-- @type annotate
-- @menu:annotate "示例/标出 error":"annotate_errors"
-- ==/LuaPlugin==

return {
    annotate_errors = function(input)
        local ranges = {}
        local init = 1
        while true do
            local s, e = input:find("error", init, true)
            if not s then break end
            ranges[#ranges + 1] = { s - 1, e - s + 1 }   -- 偏移从 0 开始，长度按字节
            init = e + 1
        end
        if #ranges == 0 then
            return nil, "选中文本里没有 error"
        end
        return "选中的文本里有 " .. #ranges .. " 处 error", ranges
    end,
}
```

---

## 四、参数设置与临时参数

- **设置页面**：导航栏左下角"设置"→「插件参数…」打开右侧抽屉（720 宽）。插件目录
  后台扫描完成后，抽屉左右分栏：左侧 `cui_nav_item` 列表（`cui_scroll` id `ps.nav`）
  列出每个"声明过 `@param` 的插件"，点击切换；右侧独立滚动区（`ps.detail`）显示选中
  插件的名称、相对路径·版本、描述和参数——普通参数按类型显示输入框 / 数字框 / 开关 /
  下拉框（与 `@param` 的类型一一对应），临时参数只显示一行"（临时参数，首次调用时
  询问）"提示；插件只有临时参数时也会出现在左侧列表里。切换插件时右侧自动回到顶部。
- **落盘位置**：`%LOCALAPPDATA%\CIMTools\plugins.json`；`CIM_CONFIG_DIR` 环境变量
  同样会改变配置目录（调试/验收用）。文件不存在或字段非法都按默认值处理。
- **临时参数**：由 `@param` 行里的 `temp` 关键字声明；首次调用（按 Lua 虚拟机计）
  时在标注流程里弹框询问，确认后记录在该虚拟机内部，随虚拟机销毁。

### 示例：数据点解析插件（`lua/plugins/gagent/datapoint.lua` + `lua/plugins/hexbase.lua`）

`lua/plugins/gagent/datapoint.lua` 头部把接口域名与产品 Key 声明为临时参数：

```lua
-- @name 数据点解析
-- @namespace datapoint.plugin
-- @type annotate
-- @menu:annotate "GAgent解析/解析数据点":"annotate_datapoint"
-- @param:api enum:api.gizwits.com,euapi.gizwits.com,usapi.gizwits.com,api2.iotsdk.com temp 接口域名
-- @param:pk str temp 产品 Key
```

在日志里选中一段十六进制数据 → 右键"标注"→「GAgent解析 → 解析数据点」：首次调用时
弹出"数据点解析 · 临时参数"对话框填写 api 和 pk，确认后把选中文本交给
`datapoint.annotate_datapoint`，它先经 `require("hexbase")` 加载 plugins 根目录的
`hexbase.lua`，从"带日志前缀的 Hex 流"里提取合法 Hex 字节并算出区间，再在线拉取
数据点定义解析，返回 `JSON 文本, 区间数组`；卡片显示 JSON，波浪线只画在原选区里真正是 Hex 的部分（时间戳/行前缀
不覆盖）。同一运行期间再次解析不再询问 api/pk。两个参数都不会出现在设置抽屉的
可编辑项里，也不会写进 `plugins.json`。

`hexbase.lua` 既是普通 Lua 模块（随 `lua.pak` 部署到 `script\plugins\`，供
`datapoint.lua` 等直接 `require("hexbase")` 或终端脚本 `require` 使用），也是一个
标准 `annotate` 插件：头部声明菜单「字符串格式转换/HEX转ASCII」→
`annotate_ascii`。它按"空白 / 逗号 / 分号"切字段，只认整段都是合法 Hex 的字段
（两位十六进制、任意偶数位连续十六进制、可带 `0x` 前缀），因此不依赖固定的
时间戳/日志前缀格式——时间戳里的数字、英文说明、奇数位串都会被忽略；同一行相邻
的合法字段合并成一段区间，换行或遇到非 Hex 文字就断开：

```lua
local hexbase = require("hexbase")         -- 插件 VM / 终端脚本都可直接 require
local bytes, ranges, err = hexbase.decode(text)
-- 例：decode("[15:26:48.177] 49 53 44 55")
--   → bytes = "\x49\x53\x44\x55"
--   → ranges = { { 15, 11 } }   -- [起始偏移, 长度]，0 基、按字节；与上面 annotate 区间规则一致
local bytes2, err2 = hexbase.to_bytes(text)   -- 只要字节串
local ascii = hexbase.format_ascii(bytes)     -- 字节 → ASCII（不可见字节 \xHH）
```

Hex 转 ASCII（菜单「字符串格式转换/HEX转ASCII」）：选中任意带前缀/换行的 Hex
文本，插件用 `decode` 提取全部合法 Hex 字节并保留区间，再交给 `format_ascii`
逐字节格式化为 ASCII 文本——`0x20~0x7E` 的可见字符原样输出，其余字节（控制字符、
`0x7F`、`0x80~0xFF`）以及 Hex 里的 NUL 结束符 `0x00` 都格式化成 `\xHH`（两位大写
十六进制，如 `\x0D`、`\x00`）；遇到 `0x00` **不结束转换**，后面的字节继续格式化。
返回 `ASCII 文本, 区间数组`，波浪线仍只画在选区里 Hex 部分。

```lua
-- 菜单「字符串格式转换/HEX转ASCII」；也等价于：
local ascii, ranges = hexbase.annotate_ascii("[15:26:48.177] 48 69 00 0D 0A 41 FF")
-- → ascii  = "Hi\x00\x0D\x0AA\xFF"
-- → ranges = { { 15, 20 } }   -- 整段 Hex 字段（前缀不覆盖）
```

超过标注上限 256 段时，`hexbase` 会把间隔最小的相邻区间自动合并，保证结果始终能
被标注宿主接受。

### 示例：时间戳转日期插件（`lua/plugins/timestamp.lua`）

头部声明普通参数 `timezone` 与标注菜单：

```lua
-- @name 时间戳转日期
-- @namespace timestamp.plugin
-- @type annotate
-- @menu:annotate "字符串格式转换/时间戳转日期":"annotate_timestamp"
-- @param:timezone enum:Asia/Shanghai,Asia/Tokyo,Asia/Singapore,Europe/London,America/New_York,America/Los_Angeles,UTC default=Asia/Shanghai 时区
```

选中日志里的整数时间戳（单独一个或混在其他文字里）→ 右键"标注"→「字符串格式转换 →
时间戳转日期」：

- 单位自动判断：9~10 位按秒、11~13 位按毫秒；其它数字原样保留，不会误转。
- 秒单位格式化为 `%Y-%m-%d %H:%M:%S`，毫秒单位追加三位小数 `.%03d`。
- `timezone` 是普通参数（存 `plugins.json`），默认 `Asia/Shanghai`（北京时间 UTC+8，
  不改设置即可直接用）；设置抽屉里还能选 `Asia/Tokyo`、`Asia/Singapore`、
  `Europe/London`、`America/New_York`、`America/Los_Angeles`、`UTC`。伦敦/纽约/
  洛杉矶按 IANA 夏令时规则换算（欧洲 3 月最后一个周日到 10 月最后一个周日；美国
  3 月第二个周日到 11 月第一个周日）。
- 转换后保留选中文本里的其他文字，返回 `文本, 区间数组`，波浪线只标在原时间戳数字下。

```lua
local ts = require("timestamp")
ts.format(1797390023, "Asia/Shanghai")       --> "2026-12-16 11:00:23"
ts.format(1797390023123, "Asia/Shanghai")    --> "2026-12-16 11:00:23.123"
ts.format(1797390023, "America/New_York")    --> "2026-12-15 22:00:23"
local out, ranges = ts.convert_text("t=1797390023 ok")
-- → out = "t=2026-12-16 11:00:23 ok", ranges = { { 2, 10 } }
```

---

### 示例：GAgent 协议解析插件（`lua/plugins/gagent/`）

`lua/plugins/gagent/` 下的协议解析插件从 NoteSerial 的 Python 插件
`script/gagent/`（`gatbase.py` / `gatp0.py` / `gatmcu.py`）一对一翻译成 Lua，
目录内的 `datapoint.lua` 也归在这里：

| 文件 | 作用 |
| --- | --- |
| `gagent/gatbase.lua` | 公共模块（无插件头）：`GType`（STR/HEX/INT）、`GDir`（命令方向）、`GData`（字段解析：`dlen=0` STR 读到 `\0`、`extend` 用前 `dlen` 字节大端长度、`dlen=0` HEX/INT 吃剩余字节、枚举输出 `[值]说明`）、`GCmd`（输出 `名称(0xXXXX) 方向` 后依次解析字段）、`from_hex` / `to_hex` / `utf8_clean` |
| `gagent/gatp0.lua` | P0 协议：帧头 `00 00 00 03` + 1~4 字节变长剩余长度 + flag + 2 字节 cmd + 字段；`GatP0.parse` / `GatP0.parse_p0` 与标注插件「GAgent解析/P0协议解析」入口 `annotate_p0`（`@namespace gagent.p0.plugin`） |
| `gagent/gatmcu.lua` | MCU 串口协议：帧头 `FF FF` + 载荷（去掉 `FF 55` 里的 `55`、末字节校验和）+ `rlen/cmd/sn/flag/字段`；`GatMCU.parse` / `GatMCU.parse_mcu` 与标注插件「GAgent解析/MCU协议解析」入口 `annotate_mcu`（`@namespace gagent.mcu.plugin`） |
| `gagent/datapoint.lua` | 数据点解析（见上一节），菜单仍为「GAgent解析/解析数据点」 |

两个标注插件都用 `hexbase.decode` 从选中文本里剔除日志/时间戳前缀和非 Hex 文字，
只把合法 Hex 字节交给各自的 `parse`，解析成多行文本后返回 `文本, 区间数组`
（波浪线只标选区里的 Hex 部分）。选中一段带前缀的 P0/MCU 报文 → 右键"标注"→
「GAgent解析 → P0协议解析 / MCU协议解析」即可：

```lua
local p0  = require("gagent.gatp0")
local mcu = require("gagent.gatmcu")

-- 例：P0 心跳帧（帧头 00000003，剩余长度 0，flag 0，cmd 0x0015）
print(p0.parse_p0("0000000300000015"))
-- P0协议数据: len=0 flag=0x00 cmd=0x0015 data=
-- 心跳(0x0015) APP2DEV

-- 例：MCU 获取设备信息帧（FFFF + rlen=0006 cmd=01 sn=00 flag=0000 + 校验和 07）
print(mcu.parse_mcu("FFFF00060100000007"))
-- MCU协议数据: len=6, cmd=0x01, sn=0x00, flag=0x0000, payload=
-- 获取设备信息(0x0001) MOD2MCU

-- 标注入口（input 为选中文本，可以带 `[16:01:17.595] ` 这类前缀）
local text, ranges = p0.annotate_p0("[16:01:17.595] 00 00 00 03 00 00 00 15")
local text2, ranges2 = mcu.annotate_mcu("[16:01:17.595] FF FF 00 06 01 00 00 00 07")
```

`parse_p0(hex)` / `parse_mcu(hex)` 与 Python 版一致：参数是十六进制文本，出错时
返回中文错误说明字符串（帧头错误、长度不足、校验和错误等）；直接调用
`GatP0.parse(bytes)` / `GatMCU.parse(bytes)` 则抛 Lua 错误，适合 `pcall` 捕获。

---

### 示例：Modbus 解析插件（`lua/plugins/modbus.lua`）

头部声明标注菜单「通用协议解析/Modbus解析」：

```lua
-- @name Modbus解析
-- @namespace modbus.plugin
-- @type annotate
-- @menu:annotate "通用协议解析/Modbus解析":"annotate_modbus"
```

选中日志里的 Modbus 十六进制帧（可带时间戳前缀、空格、换行、`0x` 前缀）→ 右键
"标注"→「通用协议解析 → Modbus解析」：

- 自动识别 **Modbus RTU**（从站地址 + PDU + CRC16 低字节在前，按 CRC16 定位帧边界
  并校验）和 **Modbus TCP**（MBAP：事务标识 / 协议标识=0 / 长度 / 单元标识 + PDU，
  按 MBAP 长度切帧）；选中连续多帧时逐帧解析。
- 支持功能码 `0x01`~`0x18` 与 `0x2B`（含 MEI `0x0E` 读设备标识）：读/写线圈与
  离散输入、读/写保持/输入寄存器、写单个/多个寄存器与线圈、屏蔽写寄存器、读/写
  多个寄存器、读 FIFO 队列、读异常状态、诊断、通信事件计数器/日志、报告服务器
  标识、读/写文件记录，以及功能码最高位置 1 的异常响应（异常码带中英文说明）。
- 请求/响应按 PDU 长度与字段自动判断；输出操作命令（功能码 + 中英文名 + 请求/
  响应）、地址、数量、字节数、各寄存器偏移/绝对地址与十六进制、十进制、有符号值、
  线圈位值与置位地址、写入值等详细结构。响应帧不含起始地址时按 `#0` 偏移列出。
- 返回 `解析文本, 区间数组`，波浪线只覆盖选区里的 Hex 部分。

```lua
local modbus = require("modbus")
print(modbus.parse_hex("01 03 00 00 00 02 C4 0B"))
-- Modbus RTU | 从站地址: 1 (0x01) | CRC16: 0x0BC4 (校验正确)
-- 操作: 0x03 读保持寄存器 (Read Holding Registers) [请求]
--   起始地址: 0x0000 (0)
--   保持寄存器数量: 2

print(modbus.parse_hex("00 01 00 00 00 06 01 03 00 00 00 02"))
-- Modbus TCP | 事务 ID: 0x0001 (1) | 协议 ID: 0x0000 (Modbus) | 长度: 6 | 单元 ID: 1 (0x01)
-- 操作: 0x03 读保持寄存器 (Read Holding Registers) [请求]
--   起始地址: 0x0000 (0)
--   保持寄存器数量: 2
```

`modbus.parse(raw)` 返回 `"rtu"/"tcp", 帧数组`，`modbus.format(raw)` 返回文本或
`nil, 错误原因`，`modbus.crc16(bytes)` 计算 Modbus CRC16；标注入口失败时返回
`nil, 原因`（CRC 错误、长度不符、字段非法等）。

---

## 五、完整示例：翻译插件（`lua/plugins/translate.lua`）

`lua/plugins/translate.lua` 既是可被终端/脚本 `dofile` 的翻译模块，也是一个标准
的 `annotate` 插件：

```lua
-- ==LuaPlugin==
-- @name 文本翻译
-- @version 1.0
-- @author CUI-Serial
-- @description 调用在线翻译服务翻译选中的日志文本，默认必应英译中；可在参数里更换服务商与语言
-- @namespace translate.plugin
-- @type annotate
-- @menu:annotate "翻译/翻译选中文本":"annotate_text"
-- @param:translator enum:bing,iciba,alibaba,caiyun,iflyrec default=bing 翻译服务商
-- @param:from enum:auto,en,zh,ja,ko,fr,de,es,ru default=en 源语言
-- @param:to enum:auto,en,zh,ja,ko,fr,de,es,ru default=zh 目标语言
-- ==/LuaPlugin==
```

`translator` / `from` / `to` 都是普通参数：在"设置 → 插件参数…"里按需修改并保存到
`plugins.json`（不修改就使用声明的默认值 `bing / en / zh`）。选中文本点"翻译 → 翻译
选中文本"后不再弹参数框，宿主直接读取选中原文并调用：

```lua
local text, err = translate.translate_text(input, {
    translator = params.translator,     -- 默认 "bing"
    from_language = params.from,        -- 默认 "en"
    to_language = params.to,            -- 默认 "zh"
    timeout = 20000,
})
if text == nil then return nil, tostring(err) end
return text
```

只要设置保持默认（`bing / en / zh`），就是"必应英译中"；在设置抽屉里把源语言/目标
语言改成其他选项即可翻译成对应语言，把服务商换成 `iciba` / `alibaba` 等即可切换
翻译服务（修改后下次调用生效，无需重启）。

---

## 六、编写与调试提示

- 修改插件文件后重新启动程序（或重新加载页面）即可生效；插件目录的扫描只在启动
  时做一次。
- 插件头部字段写错（缺结束标记、缺 `@name`、没有 `@type` 等）会导致整个文件被
  忽略，且不会出现在菜单里。可以在标注菜单底部看到扫描错误信息（如有）。
- 入口函数里不要写死循环或长时间同步计算：指令守卫会在超出预算时抛错中止；耗时
  操作请用 `http.request` / `sys.wait` 异步等待。
- 用 `print(...)` 输出的内容在插件 VM 里不会显示到日志窗口（宿主屏蔽插件输出），
  调试请用返回值或临时写入文件。
- 需要检查返回值格式时，可以先用最小插件：`return "测试"` 验证整段波浪线，再
  返回 `{ {0, 2} }` 验证区间坐标。
