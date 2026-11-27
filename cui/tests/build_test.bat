@echo off
rem Builds tests\test_icons.exe (Release + DirectWrite text), mirroring ..\build.bat.
rem Keep this file ASCII-only: cmd.exe uses the OEM code page (936 on zh-CN).
rem
rem   build_test.bat          -> tests\test_icons.exe
rem   build_test.bat clean    -> remove objt\ and test_icons.exe
setlocal EnableExtensions

set "HERE=%~dp0"
pushd "%HERE%.."

if /I "%~1"=="clean" goto clean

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

set "OBJDIR=objt"
if not exist "%OBJDIR%" mkdir "%OBJDIR%"

set "OPT=/O2 /Ob2 /Gy /Gw /DNDEBUG"
set "RUNTIME=/MD"
set "DW=/DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
set "WARN=/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
set "INC=/Iinclude /Isrc /Ithird_party /Itests"
set "LIBS=user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib dwrite.lib"

echo [1/3] compile C (Release)
cl /nologo /c /std:c17 /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Fo%OBJDIR%\ src\*.c src\render\*.c src\platform\*.c tests\test_icons.c
if errorlevel 1 goto failed

echo [2/3] compile C++ bridge (DirectWrite)
cl /nologo /c /std:c++17 /EHsc /utf-8 /MP %WARN% /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS %OPT% %RUNTIME% %DW% %INC% /Fo%OBJDIR%\ src\cui_dw_bridge.cpp
if errorlevel 1 goto failed

echo [3/3] link
link /nologo /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /OPT:REF /OPT:ICF /OUT:tests\test_icons.exe %OBJDIR%\*.obj %LIBS%
if errorlevel 1 goto failed

echo.
for %%F in (tests\test_icons.exe) do echo built: %%~fF  %%~zF bytes
popd
exit /b 0

:clean
if exist objt rmdir /s /q objt
if exist tests\test_icons.exe del /q tests\test_icons.exe
if exist tests\test_icons.log del /q tests\test_icons.log
echo cleaned
popd
exit /b 0

:no_vs
echo MSVC toolset or Windows SDK not found; edit VSDIR / KIT in this script.
popd
exit /b 1

:failed
echo.
echo BUILD FAILED
popd
exit /b 1
