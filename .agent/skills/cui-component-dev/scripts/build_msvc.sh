#!/usr/bin/env bash
# build_msvc.sh —— 从 Git Bash 直接调 MSVC 编译「CUI + 组件 + 测试」。
#
# 为什么不用 build.bat：
#   本机 cmd.exe / .bat / MSBuild 被沙箱策略拦截，只有 cl.exe / link.exe 可以直接调。
#   另外 Git Bash 的 MSYS 路径转换会把 /utf-8、/DWIN32 改写成盘符路径，
#   并把带空格的 Program Files 拆成多段——脚本里已统一关掉并做 cygpath 转换。
#
# 用法：
#   build_msvc.sh -o <输出.exe> [-s "源1.c 源2.c"] [选项]
#
# 选项：
#   -o, --out PATH       产物路径（相对当前目录），默认 build/app.exe
#   -s, --srcs "A B"     额外源文件（.c / .cpp），可重复；相对当前目录，
#                        找不到时再相对仓库根目录找
#   -I, --include DIR    额外包含目录（可重复，相对当前目录）
#       --objdir DIR     中间目录，默认 ./obj
#       --full           先删中间目录再全量编译
#       --debug          /Od /MDd /Zi
#       --windows        GUI 子系统（默认控制台，便于打印测试结果）
#       --no-dw          不启用 CUI_WIN_TEXT（走内嵌字体，不需要 dwrite）
#       --subsystem S    直接指定子系统名（CONSOLE / WINDOWS）
#
# 示例（在仓库根目录执行）：
#   bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
#        -o widget/tests/test_xxx.exe \
#        -s "widget/cui_xxx.c widget/tests/test_xxx.c"
#
# 成功后打印警告/错误计数；失败时打印前 40 条可读错误（自动把 GBK 转 UTF-8）。

set -u

# ---- 路径与基础环境 ---------------------------------------------------------

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"     # scripts → skill → skills → .agent → 仓库根
CUI="$ROOT/cui"

export MSYS2_ARG_CONV_EXCL="*"
export MSYS_NO_PATHCONV=1

OUT="build/app.exe"
SRCS=""
OBJDIR="obj"
FULL=0
DEBUG=0
SUBSYSTEM="CONSOLE"
DW=1
EXTRA_INC=()

need_arg() { [ $# -ge 2 ] || { echo "参数 $1 缺少值" >&2; exit 2; }; }

while [ $# -gt 0 ]; do
    case "$1" in
        -o|--out)      need_arg "$@"; OUT="$2"; shift 2 ;;
        -s|--srcs)     need_arg "$@"; SRCS="$SRCS $2"; shift 2 ;;
        -I|--include)  need_arg "$@"; EXTRA_INC+=("$2"); shift 2 ;;
        --objdir)      need_arg "$@"; OBJDIR="$2"; shift 2 ;;
        --full)        FULL=1; shift ;;
        --debug)       DEBUG=1; shift ;;
        --windows)     SUBSYSTEM="WINDOWS"; shift ;;
        --subsystem)   need_arg "$@"; SUBSYSTEM="$2"; shift 2 ;;
        --no-dw)       DW=0; shift ;;
        -h|--help)     sed -n '1,40p' "$0"; exit 0 ;;
        *) echo "未知参数：$1（--help 看用法）" >&2; exit 2 ;;
    esac
done

# ---- 定位 MSVC 与 Windows SDK ----------------------------------------------

VSDIR="/c/Program Files/Microsoft Visual Studio/2022/Community"
KIT="/c/Program Files (x86)/Windows Kits/10"

[ -d "$VSDIR/VC/Tools/MSVC" ] || { echo "找不到 MSVC：$VSDIR" >&2; exit 1; }
[ -d "$KIT/Include" ] || { echo "找不到 Windows SDK：$KIT" >&2; exit 1; }

VC="$(ls -d "$VSDIR"/VC/Tools/MSVC/14.* 2>/dev/null | sort -V | tail -1)"
SDKVER="$(ls "$KIT/Include" | grep '^10\.' | sort -V | tail -1)"
[ -n "$VC" ] && [ -n "$SDKVER" ] || { echo "MSVC 或 SDK 版本识别失败" >&2; exit 1; }

VCW="$(cygpath -w "$VC")"
KITW="$(cygpath -w "$KIT")"

export PATH="$VC/bin/Hostx64/x64:$KIT/bin/$SDKVER/x64:$PATH"
export INCLUDE="$VCW\\include;$KITW\\Include\\$SDKVER\\ucrt;$KITW\\Include\\$SDKVER\\shared;$KITW\\Include\\$SDKVER\\um;$KITW\\Include\\$SDKVER\\winrt"
export LIB="$VCW\\lib\\x64;$KITW\\Lib\\$SDKVER\\ucrt\\x64;$KITW\\Lib\\$SDKVER\\um\\x64"

echo "[env] MSVC $(basename "$VC")   SDK $SDKVER"

# ---- 参数拼装 ---------------------------------------------------------------

if [ "$DEBUG" = "1" ]; then
    OPT="/Od /Zi /FS /D_DEBUG"
    RUNTIME="/MDd"
    CFG="Debug"
else
    OPT="/O2 /Ob2 /Gy /Gw /DNDEBUG"
    RUNTIME="/MD"
    CFG="Release"
fi

WARN="/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
DEFS="/DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS"
if [ "$DW" = "1" ]; then
    DEFS="$DEFS /DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1"
    LIBS="dwrite.lib"
else
    LIBS=""
fi
LIBS="$LIBS user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib"

# 关掉 MSYS 路径转换后，所有路径必须自己转成 Windows 形式（D:/a/b），
# 否则 cl 会把 /d/... 当成未知选项（warning D9002 / error D8003）。
win() { cygpath -m "$1"; }

INCS="-I$(win "$CUI/include") -I$(win "$CUI/src") -I$(win "$CUI/src/platform") -I$(win "$CUI/third_party") -I$(win "$ROOT")"
for d in "${EXTRA_INC[@]:-}"; do
    [ -n "$d" ] || continue
    if [ -d "$(pwd)/$d" ]; then INCS="$INCS -I$(win "$(pwd)/$d")"; else INCS="$INCS -I$(win "$d")"; fi
done

# CUI 全部源文件（逐个转 Windows 路径，避免受 cwd 与路径转换影响）
C_SRCS=()
for f in "$CUI"/src/*.c "$CUI"/src/render/*.c "$CUI"/src/platform/*.c; do
    C_SRCS+=("$(win "$f")")
done
CPP_SRCS=()
[ "$DW" = "1" ] && CPP_SRCS+=("$(win "$CUI/src/cui_dw_bridge.cpp")")

# 额外源文件：先按当前目录找，再按仓库根找
for s in $SRCS; do
    if [ -f "$(pwd)/$s" ]; then p="$(pwd)/$s"
    elif [ -f "$ROOT/$s" ]; then p="$ROOT/$s"
    else echo "找不到源文件：$s" >&2; exit 1
    fi
    case "$p" in
        *.cpp|*.cc|*.cxx) CPP_SRCS+=("$(win "$p")") ;;
        *)                C_SRCS+=("$(win "$p")") ;;
    esac
done

[ -n "$SRCS" ] || echo "[warn] 没有用 -s 指定额外源文件，只编 CUI"

# ---- 输出目录 ---------------------------------------------------------------

mkdir -p "$(dirname "$OUT")"
if [ "$FULL" = "1" ]; then rm -rf "$OBJDIR"; fi
mkdir -p "$OBJDIR"
OBJW="$(cygpath -m "$(cd "$OBJDIR" && pwd)")"
LOG="$OBJDIR/build.log"
: > "$LOG"

echo "[cfg] $CFG  subsystem=$SUBSYSTEM  dw=$DW  obj=$OBJDIR"

# ---- 编译 -------------------------------------------------------------------

run_step() {
    local title="$1"; shift
    echo "[$title]"
    "$@" >>"$LOG" 2>&1
    local rc=$?
    if [ $rc -ne 0 ]; then
        echo "  ✗ 失败（rc=$rc），以下是错误摘录：" >&2
        iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep -E ": (error|fatal error)" | head -40 >&2 \
            || grep -E ": (error|fatal error)" "$LOG" | head -40 >&2
        echo "  完整日志：$LOG" >&2
        exit $rc
    fi
}

run_step "1/3 C"  cl /nologo /c /std:c17 /utf-8 /MP $WARN $DEFS $OPT $RUNTIME $INCS \
    "/Fo${OBJW}\\" "${C_SRCS[@]}"

if [ ${#CPP_SRCS[@]} -gt 0 ]; then
    run_step "2/3 C++" cl /nologo /c /std:c++17 /EHsc /utf-8 /MP $WARN $DEFS $OPT $RUNTIME $INCS \
        "/Fo${OBJW}\\" "${CPP_SRCS[@]}"
else
    echo "[2/3 C++] 跳过（无 C++ 源）"
fi

OBJ_GLOB="$OBJW/*.obj"
# GUI 程序通常写的是 main()，必须显式指定入口点，否则 link 去找 WinMain
ENTRY=""
[ "$SUBSYSTEM" = "WINDOWS" ] && ENTRY="/ENTRY:mainCRTStartup"

run_step "3/3 link" link /nologo "/SUBSYSTEM:$SUBSYSTEM" $ENTRY /OPT:REF /OPT:ICF \
    "/OUT:$(win "$OUT")" $OBJ_GLOB $LIBS

WARN_N=$(grep -c "warning C" "$LOG" 2>/dev/null || true)
ERR_N=$(grep -c ": error" "$LOG" 2>/dev/null || true)
SIZE=$(stat -c %s "$OUT" 2>/dev/null || echo "?")

echo "[ok] $OUT  ($SIZE 字节)  警告 $WARN_N  错误 $ERR_N"
if [ "$WARN_N" != "0" ]; then
    iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep "warning C" | head -10
fi
