@echo off
rem ==========================================================================
rem cui_logview 数据层自检的构建脚本（Release / x64 / 控制台子系统）
rem
rem 为什么另起一个脚本而不是塞进 build.bat：
rem   logview 需要 pcre2（31 个源文件）和 6 个组件模块，而 sidenav 只需要 1 个。
rem   混在一起会让 sidenav 的构建也背上 pcre2 的编译时间，而且两者的 obj
rem   目录不能共用（obj\*.obj 会把另一个测试的主函数也链进来）。
rem   所以这里独立用 obj_logview 目录、独立的 exe。
rem
rem 直接调 cl / link 而不用 msbuild：与 cui\build.bat 保持同一套参数
rem （/MD + CUI_WIN_TEXT 系列宏 + dwrite.lib），避免出现"命令行能过、
rem IDE 能过、但两边产物不同"的麻烦。
rem
rem 用法：
rem   build_logview.bat          编译 -> test_logview.exe
rem   build_logview.bat run      编译并立刻跑一遍自检
rem   build_logview.bat clean    清掉 obj_logview 与 exe
rem
rem 注意：本文件必须是 GBK 编码。cmd.exe 按系统 OEM 代码页（简体 Windows 为
rem 936）读批处理，UTF-8 的中文注释会变成乱码甚至把后续命令吃掉。
rem ==========================================================================
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%"

if /I "%~1"=="clean" goto clean
if /I "%~1"=="run" goto build

rem ---------------------------------------------------------------- 工具链 --
set "VSDIR=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "KIT=C:\Program Files (x86)\Windows Kits\10"

if not exist "%VSDIR%\VC\Tools\MSVC" goto no_vs
if not exist "%KIT%\Include" goto no_vs

rem 取已安装的最高版本 MSVC 与 Windows SDK
set "VC="
for /d %%V in ("%VSDIR%\VC\Tools\MSVC\14.*") do set "VC=%%~fV"
set "SDKVER="
for /d %%S in ("%KIT%\Include\10.*") do set "SDKVER=%%~nxS"
if not defined VC goto no_vs
if not defined SDKVER goto no_vs

set "PATH=%VC%\bin\Hostx64\x64;%KIT%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%VC%\include;%KIT%\Include\%SDKVER%\ucrt;%KIT%\Include\%SDKVER%\shared;%KIT%\Include\%SDKVER%\um;%KIT%\Include\%SDKVER%\winrt"
set "LIB=%VC%\lib\x64;%KIT%\Lib\%SDKVER%\ucrt\x64;%KIT%\Lib\%SDKVER%\um\x64"

rem ---------------------------------------------------------------- 参数 ----
rem /utf-8：源文件与执行字符集都按 UTF-8，中文注释才不会报 C4819
rem /W4 开满：组件代码要"零警告"，否则真正的告警会被淹掉
set "WARN=/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1 /DPCRE2_CODE_UNIT_WIDTH=8 /DPCRE2_STATIC /DHAVE_CONFIG_H"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"

rem 头文件搜索路径：
rem   ..\..\cui\include        公开 API
rem   ..\..\cui\src            内部接口（cui_internal.h）
rem   ..\..\cui\third_party    stb 单头库
rem   ..\..\pcre2\include      PCRE2 公开头
rem   ..\..\pcre2\src          生成的 config.h 与内部头
rem   ..                       被测组件自己的头（cui_logview.h 在上一级）
set "INC=/I..\..\cui\include /I..\..\cui\src /I..\..\cui\src\platform /I..\..\cui\third_party /I..\..\pcre2\include /I..\..\pcre2\src /I.."

if not exist obj_logview mkdir obj_logview

:build
echo [1/3] 编译 C 代码（CUI 内核 + PCRE2 + 组件 + 测试）
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_logview\ ^
   ..\..\cui\src\*.c ..\..\cui\src\render\*.c ..\..\cui\src\platform\*.c ^
   ..\..\pcre2\src\*.c ^
   ..\cui_logview_store.c ..\cui_logview_scan.c ..\cui_logview_layout.c ^
   ..\cui_logview_view.c ..\cui_logview_find.c ..\cui_logview_note.c ^
   test_logview.c
if errorlevel 1 goto failed

echo [2/3] 编译 DirectWrite 桥接层（C++17）
cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_logview\ ^
   ..\..\cui\src\cui_dw_bridge.cpp
if errorlevel 1 goto failed

echo [3/3] 链接
rem 控制台子系统：自检结果要能打到 stdout，退出码就是失败项数
link /nologo /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /OUT:test_logview.exe obj_logview\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (test_logview.exe) do echo 成功：%HERE%test_logview.exe  %%~zF 字节

if /I "%~1"=="run" (
    echo.
    echo ---- 数据层自检 ----
    test_logview.exe
    echo 退出码=%errorlevel%
)

popd
exit /b 0

:clean
if exist obj_logview rmdir /s /q obj_logview
if exist test_logview.exe del /q test_logview.exe
if exist test_logview.pdb del /q test_logview.pdb
if exist test_logview.ilk del /q test_logview.ilk
if exist test_logview.tmp del /q test_logview.tmp
echo 已清理
popd
exit /b 0

:no_vs
echo 找不到 MSVC 工具链或 Windows SDK，请修改本脚本的 VSDIR / KIT
popd
exit /b 1

:failed
echo.
echo 构建失败，请查看上面的错误信息
popd
exit /b 1
