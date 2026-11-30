@echo off
rem ==========================================================================
rem cui_status_ext 测试程序的构建脚本（Release / x64 / 控制台子系统）
rem
rem 为什么单独一个脚本：
rem   本组件不依赖 pcre2，只需 CUI 内核 + cui_status_ext.c + 测试程序，比
rem   logview 的 31 个 pcre2 文件快得多。obj 目录也单列（obj_status），不和
rem   build.bat（sidenav）、build_logview.bat 的产物混用。
rem
rem 直接调 cl / link，不经过 msbuild，与 cui\build.bat 同一套参数
rem （/MD + CUI_WIN_TEXT 系列宏 + dwrite.lib），避免“脚本能编、IDE 编不过”。
rem
rem 本文件以 GBK 保存（与同目录另外两个脚本一致），改中文注释时别存成 UTF-8。
rem
rem 用法：
rem   build_status_ext.bat         编译 -> test_status_ext.exe
rem   build_status_ext.bat run     编译并跑自检（--selftest）
rem   build_status_ext.bat clean   清理 obj_status 与 exe
rem ==========================================================================
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%"

if /I "%~1"=="clean" goto clean

rem ---------------------------------------------------------------- 环境 --
set "VSDIR=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "KIT=C:\Program Files (x86)\Windows Kits\10"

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

rem 头文件搜索路径（与 vcxproj 一致）
set "INC=/I..\..\cui\include /I..\..\cui\src /I..\..\cui\src\platform /I..\..\cui\third_party /I.."

if not exist obj_status mkdir obj_status

:build
echo [1/3] 编译 C 代码（CUI 内核 + cui_status_ext + 测试）
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_status\ ^
   ..\..\cui\src\*.c ..\..\cui\src\render\*.c ..\..\cui\src\platform\*.c ^
   ..\cui_status_ext.c test_status_ext.c
if errorlevel 1 goto failed

echo [2/3] 编译 DirectWrite 桥接层（C++17）
cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Foobj_status\ ^
   ..\..\cui\src\cui_dw_bridge.cpp
if errorlevel 1 goto failed

echo [3/3] 链接
rem 控制台子系统：自检要往 stdout 打 [PASS]/[FAIL]
link /nologo /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /OUT:test_status_ext.exe obj_status\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (test_status_ext.exe) do echo 成功：%HERE%test_status_ext.exe  %%~zF 字节

if /I "%~1"=="run" (
    echo.
    echo ---- 状态栏扩展自检 ----
    test_status_ext.exe --selftest
    echo 退出码=%errorlevel%
)

popd
exit /b 0

:clean
if exist obj_status rmdir /s /q obj_status
if exist test_status_ext.exe del /q test_status_ext.exe
if exist test_status_ext.pdb del /q test_status_ext.pdb
if exist test_status_ext.ilk del /q test_status_ext.ilk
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
