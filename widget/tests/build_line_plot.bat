@echo off
rem ==========================================================================
rem cui_line_plot 测试程序的构建脚本（Release / x64 / 控制台子系统）
rem
rem 只依赖 CUI 内核 + widget\cui_line_plot.c + 测试程序，不拉 pcre2/日志等重库，
rem 因此编译很快，obj 目录单列 obj_line_plot，不和其它 widget 测试混用。
rem
rem 本文件以 GBK 保存（与同目录另外几个 .bat 一致）。
rem
rem 用法：
rem   build_line_plot.bat         编译 -> test_line_plot.exe
rem   build_line_plot.bat run     编译并跑自检（--selftest）
rem   build_line_plot.bat clean   清理 obj_line_plot 与 exe
rem ==========================================================================
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%"

if /I "%~1"=="clean" goto clean

rem ---------------------------------------------------------------- 环境 --
set "VSDIR=C://Program Files\Microsoft Visual Studio\2022\Community"
set "KIT=C://Program Files (x86)\Windows Kits\10"

if not exist "%VSDIR%\VC\Tools\MSVC" goto no_vs
if not exist "%KIT%\Include" goto no_vs

set "VC="
for /d %%V in ("%VSDIR%\VC\Tools\MSVC\14.*") do set "VC=%%~fV"
set "SDKVER="
for /d %%S in ("%KIT%\Include\10.*") do set "SDKVER=%%~nxS"
if not defined VC goto no_vs
if not defined SDKVER goto no_vs

set "PATH=%VC%\bin\Hostx64\x64;%KIT%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%VC%\include;%KIT%\Include\%SDKVER%\ucrt;%KIT%\Include\%SDKVER%\shared;%KIT%\Include\%SDKVER%\um;%KIT%\Include\%SDKVER%\winrt"
set "LIB=%VC%\lib\x64;%KIT%\Lib\%SDKVER%\ucrt\x64;%KIT%\Lib\%SDKVER%\um\x64"

rem ---------------------------------------------------------------- 参数 --
set "WARN=/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"

set "INC=/I..\..\cui\include /I..\..\cui\src /I..\..\cui\src\platform /I..\..\cui\third_party /I.."

if not exist obj_line_plot mkdir obj_line_plot

:build
echo [1/3] 编译 C 代码（CUI 内核 + cui_line_plot + 测试）
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_line_plot\ ^
   ..\..\cui\src\*.c ..\..\cui\src\render\*.c ..\..\cui\src\platform\*.c ^
   ..\cui_line_plot.c test_line_plot.c
if errorlevel 1 goto failed

echo [2/3] 编译 DirectWrite 桥接层（C++17）
cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_line_plot\ ^
   ..\..\cui\src\cui_dw_bridge.cpp
if errorlevel 1 goto failed

echo [3/3] 链接
link /nologo /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /OUT:test_line_plot.exe obj_line_plot\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (test_line_plot.exe) do echo 成功：%HERE%test_line_plot.exe  %%~zF 字节

if /I "%~1"=="run" (
    echo.
    echo ---- 折线图组件自检 ----
    test_line_plot.exe --selftest
    echo 退出码=%errorlevel%
)

popd
exit /b 0

:clean
if exist obj_line_plot rmdir /s /q obj_line_plot
if exist test_line_plot.exe del /q test_line_plot.exe
if exist test_line_plot.pdb del /q test_line_plot.pdb
if exist test_line_plot.ilk del /q test_line_plot.ilk
echo 已清理
popd
exit /b 0

:no_vs
echo 找不到 MSVC 或 Windows SDK，请修改本脚本的 VSDIR / KIT
popd
exit /b 1

:failed
echo.
echo 编译失败，请查看上面的错误信息
popd
exit /b 1
