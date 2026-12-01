# 注入 harness：用脚本点界面

> 适用场景：需要无人值守复现"点哪里、输入什么、看到什么"——AI 自动验收、回归
> 复现用户报的"我点了没反应"、验证双击/键盘这类必须真打事件才触发的分支。
> 入口：`tools/harness/inject.c`，构建：`bash tools/build_app.sh --harness`。

## 1. 为什么不用 PostMessage

给窗口投 `WM_LBUTTONDOWN` 会被随后的 `WM_MOUSELEAVE` 立刻抹掉：真实光标不在
窗口里，CUI 每帧校验 hover 时把 `hot` / `active` 全清了，点击进不到任何控件。

所以注入器直接调 CUI 的输入 API，等价于"这一帧的输入事件就是这些"，与真实输入
走同一条路径：

```c
cui_input_mouse_move(ui, x, y);
cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);   /* / false */
cui_input_text(ui, "256000");
cui_input_key(ui, CUI_KEY_ENTER, true, 0);
```

## 2. 构建与运行

```bash
bash tools/build_app.sh --harness       # → build/harness/CIMTools.exe

timeout 30 env \
  CIM_SCRIPT="40:click:634,563;60:dclick:365,786;72:text:256000;76:key:enter" \
  CUI_SCREENSHOT=build/verify/edit.png CUI_SCREENSHOT_FRAMES=84 \
  ./build/harness/CIMTools.exe
```

`--harness` 做了两件事：

1. 定义 `CIM_HARNESS`，把 `tools/harness/inject.c` 编进链接；
2. 让 `src/main.c` 的帧循环多出两个钩子——`cim_inject()` 在 `draw()` 之前
   （投输入），`cim_after_draw()` 在之后（看命中表）。

```c
#ifdef CIM_HARNESS
    int hf = 0;
    while (cui_app_frame(s.app)) {
        cim_inject(s.app, ui, hf);
        draw(&s, ui);
        cim_after_draw(ui, hf);
        hf++;
    }
#else
    while (cui_app_frame(s.app)) draw(&s, ui);
#endif
```

## 3. 脚本语法

`CIM_SCRIPT` = `帧号:动作:参数`，用 `;` 分隔。

| 动作 | 含义 | 备注 |
|---|---|---|
| `move:X,Y` | 移动鼠标 | 逻辑点，与截图 1:1 |
| `down:X,Y` / `up:X,Y` | 按下 / 抬起左键 | 跨帧要自己排 |
| `click:X,Y` | 单击 | 自动展开 f 移入 → f+2 按下 → f+3 抬起 |
| `dclick:X,Y` | 双击 | 再补 f+6 / f+7 |
| `text:HELLO` | 投递字符 | 中文可以，走 `cui_input_text` |
| `key:enter` | 按键 | enter/esc/backspace/delete/tab/left/right/up/down，单个字母/数字（`key:f,ctrl`），或枚举值（`key:20,ctrl` = Ctrl+F） |
| `nodes:700` | 打印命中表 | `rect.y >= 700` 的项，含 `id / rect / flags` |
| `log` | 打印输入快照 | `hot / active / clicks / focus / edit` |

配套环境变量：`CUI_SCREENSHOT` / `CUI_SCREENSHOT_FRAMES`（框架自带）、`CIM_LOG=1`、
`CIM_CONFIG_DIR=<目录>`（隔离配置，多实例/脏数据测试用）、`CIM_WINDOW=900x640`
（客户区尺寸，须 ≥ 最小尺寸；验收"窗口变窄后布局怎么省条目"不必手动拖窗口）。

## 4. 找控件坐标：先 nodes，再 click

```bash
timeout 30 env CIM_SCRIPT="69:nodes:700" CUI_SCREENSHOT=build/verify/x.png \
  CUI_SCREENSHOT_FRAMES=70 ./build/harness/CIMTools.exe
```

输出形如：

```text
cim: 命中项 24 个（rect.y >= 700）
  hit[ 14] id=3401990714 rect=74,777 70x18 flags=0x202     ← 「已打开」开关
  hit[ 15] id=1526817778 rect=148,777 160x18 flags=0x202    ← 串口选择
  hit[ 16] id=3471207736 rect=312,777 107x18 flags=0x202    ← 波特率选择
```

中心点 = `rect` 的 `x + w/2, y + h/2`（例如 365,786），直接填进 `click`。

## 5. 三个必踩点

1. **落位当帧按不下去**：命中表是 `begin_frame` 用上一帧鼠标位置算的，`move` 之后
   要等 **2 帧** `hot` 才指向目标。`click`/`dclick` 已内置延迟；手写 `down`/`up`
   时自己留（`40:move` → `42:down` → `43:up`）。
2. **两次单击挨太近变双击**：CUI 按时间窗口判双击。想连点两次就隔 5 帧以上，
   或先点一下空白处复位 `click_count`。
3. **帧号别贴着 0**：前 30 帧布局还在稳，点击会落在旧位置。从 40 帧起最保险。

## 6. 卡死的根因（务必记住）

`cui_app_frame` 在界面静止时会阻塞等事件：`cui_needs_redraw()` 为假、也没有新
消息时，它睡在消息循环里不出帧。脚本要推到第 70 帧，而第 45 帧之后界面已完全
静止 → 进程永远到不了 70 帧，看起来就是"命令卡死好几分钟"。

两层防护：

- `--harness` 构建里 `desc.continuous = true`（`src/main.c` 的 `#ifdef CIM_HARNESS`），
  每帧都真跑，脚本帧号一定到得了；
- **所有 GUI 运行一律 `timeout 30` 包一层**，兜住脚本写错的情况。

普通（非 harness）运行如果只是截图，`CUI_SCREENSHOT` 本身会强制
`continuous = true`（`cui_app.c:150`），所以不受这个坑影响。

## 7. 按键与组合键

`cui_key_pressed()` 读的是 `ui->kpressed`，同一帧里先 `down` 再 `up` 会被抬起事件当帧
清掉，所以"按一下键"在注入器里被排成 `f+1 按下 / f+2 抬起`；写脚本时按"这一帧按下"
理解即可，后面的步骤留 3~4 帧余量。

组合键还多一个坑：`cui_input_key(down, mods=CTRL)` 会把 `ui->mods` 置成 CTRL，而抬起
事件按设计**沿用**之前的 mods（防止松开 Ctrl 时把组合键读成普通键）。真实键盘靠平台补
一个 `CUI_KEY_NONE` 事件清零，注入器现在也在 `f+3` 补这一下。不补的话 `ui->mods`
一直挂着 CTRL，`cui_textedit.c` 里"有命令键按住就不输入文本"的判断会让后面的 `text:`
步骤全部失效——表现是"查找栏打开了，但字打不进去"。

另外 `key:` 的键名不是 ASCII 码：`CUI_KEY_A..Z` 是连续枚举，`CUI_KEY_F` 是 20 而不是
70。写 `key:f,ctrl` 即可。

## 8. 命中表 vs 节点树

| 想拿 | 用哪个 | 为什么 |
|---|---|---|
| "点这里会命中谁" | `ui->prev_hits[i].rect` | 绘制阶段才填；`draw` 结束时上一帧的在 `prev_hits` |
| 上一帧某 id 的矩形 | `cui__prev_rect(ui, id)` | 组件里做锚点/拖拽的标准做法 |
| 布局输入（宽高约束） | `ui->nodes[i].w/h/pad/flags` | **没有**最终矩形，且每帧开头清空 |

`draw` 之前读 `ui->nodes` 永远是 0 个——这也是"节点转储打不出东西"的原因。

## 9. 常用配方

```bash
# ① 双击波特率下拉，全选后直接输入新值并回车（自定义输入链路）
CIM_SCRIPT="60:dclick:365,786;72:text:256000;76:key:enter"

# ② 焦点在输入框里按右方向键，让选区塌成光标（查光标是否越出边框）
CIM_SCRIPT="60:dclick:365,786;74:key:right"

# ③ 点主页"打开串口"，再进状态栏操作（先保证有端口）
CIM_SCRIPT="40:click:634,563;60:dclick:365,786"

# ④ 展开下拉看列表末尾的「自定义…」
CIM_SCRIPT="40:click:668,323"
```

看细节用像素量测放大，别靠肉眼猜：

```bash
python3 .agent/skills/cui-component-dev/scripts/measure_png.py \
  build/verify/edit.png zoom --x0 300 --y0 770 --x1 430 --y1 800 \
  --scale 10 --out build/verify/edit-zoom.png
```

要看**标题栏/边框**（非客户区）时，`CUI_SCREENSHOT` 不够——它只截客户区。改用
整窗抓取（DWM 合成结果连非客户区一起画）：

```powershell
$env:CUI_SCREENSHOT="$PWD\build\verify\never.png"; $env:CUI_SCREENSHOT_FRAMES="1000000"
$p = Start-Process "$PWD\build\harness\CIMTools.exe" -PassThru   # 帧数给大，它就不会自己退出
Start-Sleep -Milliseconds 2000
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\cap_window.ps1 -ProcessId $p.Id -Out build\verify\whole.png
$p.Kill()
```

直接 `.\tools\cap_window.ps1` 会被执行策略拦住，用 `-File` 形式；抓取要跟启动放在
同一段命令里，否则子进程先被回收了。

PNG 尺寸 = 窗口尺寸，客户区从 y ≈ 32 起；标题栏中点像素深色约 `(29,34,32)`、
浅色约 `(236,247,242)`。主题联动、窗口边框这类改动必须这样验。

## 10. 收尾

- 验收截图留在 `build/verify/`，不要散落到根目录。
- `build/` 整个目录可以随时删（`.gitignore` 已覆盖），删完 `--full` 重建即可。
- 提交前确认 `src/main.c` 里只剩 `#ifdef CIM_HARNESS` 的两处钩子，没有别的
  调试代码；`inject.c` 只在 `--harness` 构建里参与编译，不会进发布包。
