@echo off
rem 用 MSVC 从普通命令行编译 hello.exe（不需要 CMake，不需要 IDE）。
rem 环境变量在这里手工拼装，因此在 vcvars 无法运行的环境里也能用
rem （vcvars 会调用 reg.exe，某些沙箱会拦截它）。
rem
rem 用法：build.bat          Release + DirectWrite 文本  -> hello.exe      （约 419 KB，组件实验室）
rem       build.bat fonts    Release + 内嵌字体         -> hello_fonts.exe（约 493 KB）
rem       build.bat debug    Debug                       -> hello_d.exe
rem       build.bat clean    删除 obj* 目录与各 exe
rem
rem 本文件以 GBK 保存：cmd.exe 按系统 OEM 代码页（中文 Windows 为 936）解析
rem 批处理，UTF-8 中文会让命令解析错位，因此千万不要把它另存为 UTF-8。
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%"

if /I "%~1"=="clean" goto clean
if /I "%~1"=="debug" goto cfg_debug
if /I "%~1"=="fonts" goto cfg_fonts

:cfg_release
rem 与上游 Release 一致：/MD（动态 CRT）+ CUI_WIN_TEXT（DirectWrite，使用系统字体）。
set "CFGNAME=Release"
set "OUTNAME=hello"
set "OBJDIR=obj"
set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DBGOPT="
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"
goto build

:cfg_fonts
rem 与 Release 相同，但不启用 DirectWrite：Inter/Geist/Lucide 压缩后内嵌在 exe 里。
set "CFGNAME=Release（内嵌字体）"
set "OUTNAME=hello_fonts"
set "OBJDIR=objf"
set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DBGOPT="
set "DW="
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib"
goto build

:cfg_debug
set "CFGNAME=Debug"
set "OUTNAME=hello_d"
set "OBJDIR=objd"
set "OPT=/Od"
set "RUNTIME=/MDd"
set "DBGOPT=/Zi /FS /D_DEBUG"
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"
goto build

:build
set "VSDIR=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "KIT=C:\Program Files (x86)\Windows Kits\10"

if not exist "%VSDIR%\VC\Tools\MSVC" goto no_vs
if not exist "%KIT%\Include" goto no_vs

rem 取已安装的最高版本 MSVC 工具集
set "VC="
for /d %%V in ("%VSDIR%\VC\Tools\MSVC\14.*") do set "VC=%%~fV"
rem 取已安装的最高版本 Windows SDK
set "SDKVER="
for /d %%S in ("%KIT%\Include\10.*") do set "SDKVER=%%~nxS"
if not defined VC goto no_vs
if not defined SDKVER goto no_vs

set "PATH=%VC%\bin\Hostx64\x64;%KIT%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%VC%\include;%KIT%\Include\%SDKVER%\ucrt;%KIT%\Include\%SDKVER%\shared;%KIT%\Include\%SDKVER%\um;%KIT%\Include\%SDKVER%\winrt"
set "LIB=%VC%\lib\x64;%KIT%\Lib\%SDKVER%\ucrt\x64;%KIT%\Lib\%SDKVER%\um\x64"

if not exist "%OBJDIR%" mkdir "%OBJDIR%"

rem /utf-8：源码与本文件里的中文注释都按 UTF-8 处理，执行字符集也是 UTF-8。
set "WARN=/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
set "INC=/Iinclude /Isrc /Ithird_party"

echo [1/3] 编译 C：%CFGNAME%，%RUNTIME%
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DBGOPT% %DW% %INC% /Fo%OBJDIR%\ src\*.c src\render\*.c src\platform\*.c hello.c
if errorlevel 1 goto failed

if defined DW (
    echo [2/3] 编译 C++ 桥接层：DirectWrite
    cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DBGOPT% %DW% %INC% /Fo%OBJDIR%\ src\cui_dw_bridge.cpp
    if errorlevel 1 goto failed
) else (
    echo [2/3] 跳过 C++ 桥接层：内嵌字体
)

echo [3/3] 链接
link /nologo /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /OPT:REF /OPT:ICF /OUT:%OUTNAME%.exe %OBJDIR%\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (%OUTNAME%.exe) do echo 成功：%HERE%%OUTNAME%.exe  %%~zF 字节
popd
exit /b 0

:clean
if exist obj rmdir /s /q obj
if exist objf rmdir /s /q objf
if exist objd rmdir /s /q objd
if exist hello.exe del /q hello.exe
if exist hello_fonts.exe del /q hello_fonts.exe
if exist hello_d.exe del /q hello_d.exe
if exist hello_d.pdb del /q hello_d.pdb
if exist vc140.pdb del /q vc140.pdb
if exist hello-shot.png del /q hello-shot.png
if exist fonts-shot.png del /q fonts-shot.png
echo 已清理。
popd
exit /b 0

:no_vs
echo 错误：找不到 MSVC 工具集或 Windows SDK，请修改本脚本里的 VSDIR / KIT。
popd
exit /b 1

:failed
echo.
echo 编译失败，请查看上面的错误信息。
popd
exit /b 1
