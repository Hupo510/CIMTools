# 构建、测试与像素验收

## 1. 三条构建路径

| 场景 | 入口 | 产物 |
|---|---|---|
| CUI 自带示例 | `cui\build.bat`（`fonts` / `debug` / `clean`） | `hello.exe` |
| 组件测试 | `widget\tests\build.bat`（`run` / `shots` / `metrics` / `clean`） | `test_sidenav.exe` |
| 集成进应用 | `win32\CIMTools.vcxproj`（VS2022） | `CIMTools.exe` |

三者参数必须保持一致，否则会出现"测试正常、应用里字体不对"这类幽灵问题。

## 2. 测试程序的参数（逐项）

```bat
cl /nologo /c /std:c17 /utf-8 /MP ^
   /W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996 ^
   /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS ^
   /O2 /Ob2 /Gy /Gw /DNDEBUG /MD ^
   /DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1 ^
   /I..\..\cui\include /I..\..\cui\src /I..\..\cui\third_party /I.. ^
   /Foobj\ ..\..\cui\src\*.c ..\..\cui\src\render\*.c ..\..\cui\src\platform\*.c ^
   ..\cui_sidenav.c test_sidenav.c

cl /nologo /c /std:c++17 /EHsc /utf-8 /MP <同样的 WARN/DEFINE/INC> /Foobj\ ..\..\cui\src\cui_dw_bridge.cpp

link /nologo /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /OUT:test_sidenav.exe obj\*.obj ^
   user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib ^
   comdlg32.lib ole32.lib advapi32.lib dwrite.lib
```

逐项理由：

| 参数 | 理由 |
|---|---|
| `/utf-8` | 源码与执行字符集都是 UTF-8；缺它会报一片 C4819 / C2001"常量中有换行符" |
| `/std:c17` / `/std:c++17` | 源码用了复合字面量与 C++ 桥接层 |
| `/MD` | 与 Release 一致；混用 `/MT` 会在 dwrite/COM 上有麻烦 |
| `/W4` + 豁免 | 豁免的是 CUI 自身的既有告警；**不要新增豁免**，新告警要当真 |
| `CUI_WIN_TEXT` | 走 DirectWrite（系统字体，无需嵌入字体数据） |
| `CUI_WIN_TEXT_AUTO_CENTER=1` | 光学居中；默认就是 1，显式写出防止被外部环境改掉 |
| `CUI_WIN_TEXT_GL_LCD=1` | 子像素抗锯齿，与 `cui\build.bat` 保持一致 |
| `dwrite.lib` | DW 桥接层的链接依赖 |
| `/SUBSYSTEM:CONSOLE` | 测试要打印；应用用 `WINDOWS` + `/ENTRY:mainCRTStartup` |

默认构建**不含** `CUI_TEXT_PROBE`。只有在编 `tests/probe_metrics.c`、
`tests/probe_icon_ink.c` 这类度量探针时才加 `/DCUI_TEXT_PROBE=1`——它负责把
`cui__font_metrics_dump` / `cui__font_glyph_dump` 编进来，其余情况这两个函数
连声明都没有（用法见 `text-rendering.md` 第 8.1 节）。

组件源文件清单：`cui/src/*.c` + `cui/src/render/*.c` + `cui/src/platform/*.c`
+ `cui/src/cui_dw_bridge.cpp`（`CUI_WIN_TEXT` 时必须）。`third_party` 的头是以
`../third_party/xxx.h` 相对引用的，加 `-I` 只是保险。

## 3. 从 Git Bash 调 MSVC（本机唯一可行方式）

本机 `cmd.exe` / `.bat` 被沙箱策略拦截，`MSBuild` 同样；直接调 `cl.exe` 可以。
三个必须处理的坑：

1. **MSYS 路径转换**会把 `/utf-8` 改写成 `C:/Program Files/Git/utf-8`，
   `/DWIN32` 变成盘符路径。开头必须：
   ```bash
   export MSYS2_ARG_CONV_EXCL="*"
   export MSYS_NO_PATHCONV=1
   ```
2. **`INCLUDE` / `LIB` 必须是 Windows 路径**，用 `cygpath -w` 转，且变量要加引号
   （`Program Files` 有空格，未加引号会被拆成多行）。
3. **`cl` 的输出是 GBK**，在 Bash 里看是乱码；用
   `iconv -f GBK -t UTF-8 build.log` 转，或只看 `: error` 行。

`scripts/build_msvc.sh` 已把这三件事封装好：

```bash
bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
     -o widget/tests/test_xxx.exe \
     -s "widget/cui_xxx.c widget/tests/test_xxx.c"
# 可选：--full 清 obj、--debug、--windows（GUI 子系统）、--objdir DIR
```

脚本会自动定位最高版本 MSVC 与 Windows SDK，失败时打印可读的错误行。

## 4. 集成到 vcxproj

1. 两个配置（Debug/Release）的 `AdditionalIncludeDirectories` 都加上
   `..\cui\src` 与 `..\widget`（前者是 `cui_internal.h`，后者是组件头）；
2. `ItemGroup` 加 `<ClCompile Include="..\widget\cui_xxx.c" />` 与
   `<ClInclude Include="..\widget\cui_xxx.h" />`；
3. `.filters` 里归到 `源文件\widget` / `头文件\widget`；
4. **保持文件 CRLF + 无 BOM**：VS 工程文件用 UTF-8 BOM 或 LF 会让 diff 炸成几百行。

## 5. 无人值守截图

`cui_app` 内置支持（`cui_app.c:148`）：

```bash
timeout 30 env CUI_SCREENSHOT=shot.png CUI_SCREENSHOT_FRAMES=40 ./test_sidenav.exe
```

> 一定要 `timeout` 包一层：帧号设大了、或程序卡在某个断言里，进程会一直开着
> 窗口，看起来像"命令卡死"。

- `CUI_SCREENSHOT_FRAMES` 是**渲染帧数**，到数后存 PNG 并退出；不设默认 **90**
  （`cui_app.c:150`），并会强制 `continuous = true`。
- 弹簧动画约 0.4 秒收敛，60fps 下 25 帧；**取 40 帧**能保证静止。
- 要截过渡中的中间帧，就把帧数调小：`SIDENAV_SWITCH=2` + `FRAMES=6`
  → 切形态后第 4 帧（`t ≈ 0.55`）。
- 测试程序还可以用环境变量控制初始状态（`SIDENAV_MODE/SEL/DARK/BADGE/
  WINW/WINH/SCROLL/WHEEL/HOVER`），这些是测试自己读的，不是 CUI 的。

写新组件时建议照抄这套环境变量模式：**让每一种视觉状态都能用一条命令复现**，
否则回归检查会退化成手动点窗口。

## 6. 像素级验收

`scripts/measure_png.py`（纯标准库，无 PIL）：

```bash
py measure_png.py shot.png info
# size 1040x820  color=6bit(?) bpp=4  ...

py measure_png.py shot.png px --x 66 --y 400
# (159, 172, 188)  ← 取单点颜色

py measure_png.py shot.png runs --y 300 --x0 0 --x1 90
# 扫一行，输出与背景不同的横向色段：[(6,62), (65,67), (68,68)]

py measure_png.py shot.png bbox --x0 180 --y0 0 --x1 216 --y1 60 --color red
# 墨迹/色块包围盒：x 186..202 y 17..33 中心 (194.0, 25.0) 尺寸 17x17

py measure_png.py shot.png zoom --x0 0 --y0 0 --x1 70 --y1 140 --scale 8 --out _z.png
# 最近邻放大，用来目视核对细节
```

典型判定：

| 检查 | 命令 | 通过标准 |
|---|---|---|
| 文本垂直居中 | `runs --x0 6 --x1 62 --y0 70 --y1 135` | 墨迹带中心与设计中线差 ≤ 0.5 |
| 徽标数字居中 | `bbox --color white`（在红圆范围内） | 白字中心 ≡ 圆心（≤ 0.5） |
| 滚动条不压内容 | `runs --y 400 --x0 0 --x1 80` | 内容右缘 < 滚动条左缘，滚动条右缘 = 面板右缘 |
| 分隔线居中 | `runs --y 290 --x0 0 --x1 70` | 线段宽度 = 设计值，中心 = 条目区中心 |
| 深色对比度 | 两次 `px` 取样 | 通道差 ≥ 8/255 |
| 中间态无重叠 | `zoom` 后目视 | 无重影、无残留文字 |

`--color` 支持 `red / green / blue / white / black / accent`，也接受
`r,g,b` 与 `r,g,b,tol`。

## 7. 自动测试的三种模式

以 `widget/tests/test_sidenav.c` 为模板：

| 模式 | 命令 | 覆盖什么 |
|---|---|---|
| 纯逻辑 | `--selftest` | 不建窗口：几何插值、阈值、滞回、文本格式化。退出码 = 失败数 |
| 合成输入 | `--dragtest` | `cui_app_create(.hidden=true)` + 注入鼠标，跑完整拖拽链路，断言宽度/形态 |
| 交互式 | 无参数 | 人工验证悬停、点击、键盘、主题切换 |

拖拽测试的两个硬要求：

1. **输入必须在建树之前注入**（`mpressed` 在本帧末清空，晚注入本帧看不到）；
2. **指针先停 2~3 帧再按下**（`ui->hot` 来自上一帧命中表）。

帧表写法参考：

```
0..2   移动指针到 handle
3      按下
4..24  每帧移动 6 点
25     松手
60     断言 width≈216 && mode==EXPANDED
```

## 8. 构建/运行故障对照

| 现象 | 原因 | 修法 |
|---|---|---|
| `'lease' 不是内部或外部命令` 之类 | `.bat` 是 LF 行尾 | 转 CRLF（GBK 或 UTF-8 均可，cmd 认代码页） |
| 一片 `stdbool.h 找不到` + C4819 | MSYS 改写 `/utf-8` 或 `INCLUDE` 未被拆对 | 关路径转换 + `cygpath -w` + 引号 |
| `LNK2019: cui_dw_*` | 没编 `cui_dw_bridge.cpp` 或没链 `dwrite.lib` | 补 C++ 桥接与库 |
| `LNK2019: cui__xxx` | 组件 `.c` 没和 CUI 一起编 | 加入源文件列表 |
| 运行即崩、绘制随机色块 | `paint_data` 指向栈 | `cui__frame_alloc` |
| 中文字符串乱码 | 源文件编码与 `/utf-8` 不一致 | 统一 UTF-8；GBK 文件不能配 `/utf-8` |
| 截图全黑 | 帧数设为 0 / 窗口隐藏但渲染器未就绪 | `FRAMES >= 2`，用 `AUTO` 渲染器 |
| 测试里点击无效 | 输入注入晚于建树，或没等 hover | 见第 7 节 |
| vcxproj diff 爆炸 | BOM / 行尾被改 | 恢复 CRLF + 无 BOM |

## 9. 交付前清单

- [ ] 全量清理重建：0 警告 0 错误
- [ ] `--selftest` 全 PASS，`--dragtest` 全 PASS
- [ ] 浅色/深色、展开/折叠、过渡帧、短窗口各一张截图，逐一量过关键像素
- [ ] 组件头文件有中文 Doxygen：用途、与相近组件的差异、id/状态约定、已知限制
- [ ] `.c` 文件头说明"为什么走内部接口"以及升级时的核对点
- [ ] 测试程序头注释列出所有环境变量与三种用法
- [ ] `build.bat` 保持 GBK + CRLF；`vcxproj` 保持 CRLF 无 BOM
- [ ] 临时脚本、`_*.png`、`obj/` 已清理（`.gitignore` 覆盖 `*.exe/*.png/obj/`）

## 10. 应用级构建：`tools/build_app.sh` 与 `build/`

组件层用 `scripts/build_msvc.sh`；**整个应用**（`src/` + `widget/` + `serial/` +
`cui/` + `pcre2/`）用仓库根目录的 `tools/build_app.sh`。它和 vcxproj 用同一份
源文件清单与同一套编译开关，所以不会出现"脚本编过、工程编不过"。

```bash
bash tools/build_app.sh                    # 正式 → win32/x64/Release/CIMTools.exe
bash tools/build_app.sh --harness          # 注入版 → build/harness/CIMTools.exe
bash tools/build_app.sh --full             # 先清 build/obj/app
bash tools/build_app.sh --check src/uartview.c   # 只编译，不链接
bash tools/build_app.sh -m some_main.c     # 顶替 src/main.c（极少用）
```

中间产物落点（**硬规则：不许落到仓库根目录**）：

```text
build/obj/app/        正式构建的 .obj
build/obj/harness/    --harness 的 .obj（与 app 分开，避免 main.obj 撞车）
build/obj/check/      --check 的 .obj
build/log/*.log       cl/link 全量日志（GBK，看之前先转码）
build/harness/        注入版 exe
build/verify/         验收截图
```

三处配置共同保证这条规则：

1. `win32/CIMTools.vcxproj` 的 `IntDir` = `build\$(Platform)\$(Configuration)\`
   （Debug / Release 都设了），MSBuild 的中间物不掉进工程目录；
2. `Makefile` 的 `all` 只打印 exe 路径，不再往根目录拷 exe；
3. `tools/build_app.sh` 的 `OBJDIR` / `LOG` / 调试 exe 全在 `build/` 下。

`build/` 在 `.gitignore` 里，整个目录可以随时删掉重建。

失败时脚本只打印 `: error` 摘录（自动 GBK→UTF-8），完整日志在
`build/log/<tag>.log`。成功时最后一行是 `[ok] <exe> (<字节>) 警告 N 错误 0`；
11 条警告来自 vendored `pcre2`，脚本会过滤掉它们，剩下的都要当真。

注入 harness（用脚本点界面）见 `debug-harness.md`。
