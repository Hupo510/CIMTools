@echo off
rem ==========================================================================
rem cui_sidenav 测试程序的构建脚本（Release / x64 / 控制台子系统）
rem
rem 为什么不用 msbuild：VS 工程 win32\CIMTools.vcxproj 里已经有应用的 main，
rem 把测试的 main 加进去会撞符号；而且本机受限环境里 MSBuild 常被安全策略拦。
rem 这里直接调 cl / link，编译参数与 ..\..\cui\build.bat 的 Release 配置逐项
rem 一致（/MD + CUI_WIN_TEXT 三个宏 + dwrite.lib）。
rem
rem 用法：
rem   build.bat          编译 -> test_sidenav.exe
rem   build.bat run      编译后跑一遍逻辑自检（--selftest）
rem   build.bat shots    编译后无人值守跑两次，各存一张展开/折叠截图
rem   build.bat metrics  字体度量探针（--metrics）
rem   build.bat clean    清掉 obj 与 exe
rem
rem 注意：本文件必须是 GBK 编码。cmd.exe 按系统 OEM 代码页（中文 Windows 为
rem 936）解析批处理，存成 UTF-8 会让中文注释错位成命令。改完记得转回去。
rem ==========================================================================
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%"

if /I "%~1"=="clean" goto clean
if /I "%~1"=="run" goto build
if /I "%~1"=="shots" goto build
if /I "%~1"=="metrics" goto build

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
rem /utf-8：源码与执行字符集都是 UTF-8，中文注释才不会报 C4819
rem /W4 加上若干「框架代码本来就这样」的告警豁免，与 cui\build.bat 保持一致
set "WARN=/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"

rem 头文件搜索路径：
rem   ..\..\cui\include  公开 API（cui/cui.h、cui/cui_app.h ...）
rem   ..\..\cui\src      内部接口（cui_internal.h），组件实现要用
rem   ..\..\cui\third_party  stb 单头库
rem   ..                 被测组件自己（cui_sidenav.h）
set "INC=/I..\..\cui\include /I..\..\cui\src /I..\..\cui\third_party /I.."

if not exist obj mkdir obj

echo [1/3] 编译 C 代码（CUI 内核 + 组件 + 测试）
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj\ ^
   ..\..\cui\src\*.c ..\..\cui\src\render\*.c ..\..\cui\src\platform\*.c ^
   ..\cui_sidenav.c test_sidenav.c
if errorlevel 1 goto failed

echo [2/3] 编译 DirectWrite 桥接层（C++17）
cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj\ ^
   ..\..\cui\src\cui_dw_bridge.cpp
if errorlevel 1 goto failed

echo [3/3] 链接
rem 控制台子系统：--selftest 要能把检查结果打到 stdout
link /nologo /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /OUT:test_sidenav.exe obj\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (test_sidenav.exe) do echo 成功：%HERE%test_sidenav.exe  %%~zF 字节

if /I "%~1"=="run" (
    echo.
    echo ---- 逻辑自检 ----
    test_sidenav.exe --selftest
)

if /I "%~1"=="shots" (
    echo.
    echo ---- 截图：展开态 ----
    set "SIDENAV_MODE=expanded"
    set "CUI_SCREENSHOT=shot-expanded.png"
    set "CUI_SCREENSHOT_FRAMES=40"
    test_sidenav.exe
    echo ---- 截图：折叠态 ----
    set "SIDENAV_MODE=compact"
    set "CUI_SCREENSHOT=shot-compact.png"
    test_sidenav.exe
)

if /I "%~1"=="metrics" (
    echo.
    echo ---- 字体度量探针 ----
    test_sidenav.exe --metrics
)

popd
exit /b 0

:clean
if exist obj rmdir /s /q obj
if exist test_sidenav.exe del /q test_sidenav.exe
if exist test_sidenav.pdb del /q test_sidenav.pdb
if exist test_sidenav.ilk del /q test_sidenav.ilk
if exist vc140.pdb del /q vc140.pdb
if exist shot-expanded.png del /q shot-expanded.png
if exist shot-compact.png del /q shot-compact.png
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
