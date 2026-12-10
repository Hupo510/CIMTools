#!/usr/bin/env bash
# ============================================================================
#  tools/build_app.sh —— 从 Git Bash 直接调 MSVC 全量构建 CIMTools（Release x64）
# ----------------------------------------------------------------------------
#  为什么不用 MSBuild / Makefile：
#    本机 cmd.exe / .bat 与 MSBuild 被沙箱策略拦截，只有 cl.exe / link.exe 能直接
#    调。Git Bash 的 MSYS 路径转换还会把 /utf-8、/DWIN32 改写成盘符路径，脚本里
#    已统一关掉并对所有路径做 cygpath 转换。
#
#  中间产物去哪儿（重要）：
#    对象文件、日志、临时 exe 一律写进 build/，**不要**落到仓库根目录。
#      build/obj/app/        正式构建的 .obj
#      build/obj/harness/    --harness 构建的 .obj（与 app 分开，避免 main.obj 撞车）
#      build/log/*.log       cl / link 的完整日志
#      build/harness/        --harness 产出的调试 exe
#    唯一的例外是正式产物：默认仍链接到 win32/x64/Release/CIMTools.exe，与
#    VS 工程（IntDir/OutDir 已统一到 build/）保持一致。
#
#  用法：
#    bash tools/build_app.sh                     # 正式构建
#    bash tools/build_app.sh --harness           # 带注入钩子的调试构建
#    bash tools/build_app.sh --full              # 先清 build/obj/app 再编
#    bash tools/build_app.sh --check src/uartview.c   # 只编译这几个文件，不链接
#
#  选项：
#    -o, --out PATH      产物路径（默认 win32/x64/Release/CIMTools.exe）
#    -h, --harness       定义 CIM_HARNESS 并编进 tools/harness/inject.c
#    -m, --main FILE     用 FILE 顶替 src/main.c（极少用；钩子已经内置在 main.c）
#    -s, --srcs "A B"    额外源文件（追加到工程清单之后）
#        --check         只编译不链接；配合 -s 做语法检查
#        --full          先删对象目录
#        --debug         /Od /Zi /MDd
#        --symbols       Release 也带 /Zi + /DEBUG，产出匹配的 PDB（UMDH/cdb 用）
#        --jobs N        并行度（默认交给 cl 的 /MP，不加额外限制）
# ============================================================================

set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

export MSYS2_ARG_CONV_EXCL="*"
export MSYS_NO_PATHCONV=1

OUT=""
HARNESS=0
MAIN_OVERRIDE=""
EXTRA_SRCS=""
CHECK=0
FULL=0
DEBUG=0
SYMBOLS=0
JOBS=""

need_arg() { [ $# -ge 2 ] || { echo "参数 $1 缺少值（--help 看用法）" >&2; exit 2; }; }

while [ $# -gt 0 ]; do
    case "$1" in
        -o|--out)     need_arg "$@"; OUT="$2"; shift 2 ;;
        -h|--harness) HARNESS=1; shift ;;
        -m|--main)    need_arg "$@"; MAIN_OVERRIDE="$2"; shift 2 ;;
        -s|--srcs)    need_arg "$@"; EXTRA_SRCS="$EXTRA_SRCS $2"; shift 2 ;;
        --check)      CHECK=1; shift ;;
        --full)       FULL=1; shift ;;
        --debug)      DEBUG=1; shift ;;
        --symbols)    SYMBOLS=1; shift ;;
        --jobs)       need_arg "$@"; JOBS="/MP$2"; shift 2 ;;
        --help)       sed -n '2,40p' "$0"; exit 0 ;;
        -*)           echo "未知参数：$1（--help 看用法）" >&2; exit 2 ;;
        *)            EXTRA_SRCS="$EXTRA_SRCS $1"; shift ;;   # 裸参数当额外源文件
    esac
done

# lua/api 与 lua/examples 是编进 exe 的文档资源，改了就要重打一次包。放在参数
# 解析之后：--check 只编指定的几个文件，不必碰资源包；--help 更不该有副作用。
# 有 Python 就自动生成，没有（或生成失败）就沿用仓库里已提交的
# lua_pack_data.c——构建本身不依赖 Python，只是资源会停在上一版。
if [ "$CHECK" = 0 ] && command -v python3 >/dev/null 2>&1; then
    python3 lua/resource/make_pack.py >/dev/null || \
        echo "[warn] lua 资源包生成失败，沿用现有 lua_pack_data.c" >&2
fi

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

win() { cygpath -m "$1"; }

# ---- 参数拼装 ---------------------------------------------------------------

if [ "$DEBUG" = "1" ]; then
    OPT="/Od /Zi /FS /D_DEBUG"; RT="/MDd"; CFG="Debug"
else
    OPT="/O2 /Ob2 /Gy /Gw /DNDEBUG"; RT="/MD"; CFG="Release"
fi

# --symbols：Release 也带 /Zi 并让链接器产出匹配的 PDB。
# 供 UMDH / cdb 取调用栈与行号用；默认不开，避免日常构建多出一个 3MB PDB。
LINKDBG=""
if [ "$SYMBOLS" = "1" ]; then
    case "$OPT" in *Zi*) ;; *) OPT="$OPT /Zi" ;; esac
    LINKDBG="/DEBUG /PDB:$(win "$(dirname "${OUT:-win32/x64/Release/CIMTools.exe}")/CIMTools.pdb")"
fi

WARN="/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
DEFS="/DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1 /DPCRE2_CODE_UNIT_WIDTH=8 /DPCRE2_STATIC /DHAVE_CONFIG_H"
LIBS="dwrite.lib user32.lib gdi32.lib opengl32.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib setupapi.lib"

INCS="-I$(win cui/include) -I$(win cui/src) -I$(win cui/src/platform) \
-I$(win pcre2/include) -I$(win pcre2/src) -I$(win jansson/include) -I$(win jansson/src) \
-I$(win lua/src) -I$(win lua/ext) -I$(win lua/resource) \
-I$(win widget) -I$(win src) \
-I$(win serial) -I$(win tools/harness) -I$(win .)"

[ "$HARNESS" = "1" ] && DEFS="$DEFS /DCIM_HARNESS"

# ---- 源文件清单：以 vcxproj 为准 -------------------------------------------
# 工程文件有唯一权威性，新增源文件不会漏。工程里的相对路径以 win32/ 为基准。

SRCS=$(grep -o 'ClCompile Include="[^"]*"' win32/CIMTools.vcxproj \
       | sed 's/.*Include="//;s/"$//' | tr '\\' '/')
C_SRCS=""; CPP_SRCS=""
for s in $SRCS; do
    case "$s" in
        *.cpp) CPP_SRCS="$CPP_SRCS $(win "win32/$s")" ;;
        *)     C_SRCS="$C_SRCS $(win "win32/$s")" ;;
    esac
done

if [ -n "$MAIN_OVERRIDE" ]; then
    C_SRCS=$(echo "$C_SRCS" | sed "s#$(win src/main.c)#$(win "$MAIN_OVERRIDE")#")
fi

if [ "$HARNESS" = "1" ]; then
    C_SRCS="$C_SRCS $(win tools/harness/inject.c)"
fi

for s in $EXTRA_SRCS; do
    if [ -f "$ROOT/$s" ]; then p="$ROOT/$s"
    elif [ -f "$(pwd)/$s" ]; then p="$(pwd)/$s"
    else echo "找不到源文件：$s" >&2; exit 1
    fi
    case "$p" in
        *.cpp|*.cc|*.cxx) CPP_SRCS="$CPP_SRCS $(win "$p")" ;;
        *)                C_SRCS="$C_SRCS $(win "$p")" ;;
    esac
done

# --check：只编 -s 给的这几个文件
if [ "$CHECK" = "1" ]; then
    [ -n "$EXTRA_SRCS" ] || { echo "--check 需要配合 -s 指定要检查的文件" >&2; exit 2; }
    C_SRCS="$EXTRA_SRCS"
    CPP_SRCS=""
    C_SRCS=$(for s in $C_SRCS; do win "$ROOT/$s"; echo -n " "; done)
fi

# ---- 输出目录：一切中间产物都在 build/ 下 ----------------------------------

if [ "$HARNESS" = "1" ]; then
    OBJDIR="build/obj/harness"; TAG="harness"
    : "${OUT:=build/harness/CIMTools.exe}"
elif [ "$CHECK" = "1" ]; then
    OBJDIR="build/obj/check"; TAG="check"
else
    OBJDIR="build/obj/app"; TAG="app"
    : "${OUT:=win32/x64/Release/CIMTools.exe}"
fi

mkdir -p build/log
[ "$FULL" = "1" ] && rm -rf "$OBJDIR"
mkdir -p "$OBJDIR"
OBJW="$(cygpath -m "$(cd "$OBJDIR" && pwd)")"
LOG="build/log/$TAG.log"
: > "$LOG"

echo "[cfg] $CFG  harness=$HARNESS  obj=$OBJDIR  out=${OUT:-(不链接)}"
echo "[env] MSVC $(basename "$VC")  SDK $SDKVER"

# ---- 编译 -------------------------------------------------------------------

MP="/MP"; [ -n "$JOBS" ] && MP="$JOBS"

run_step() {
    local title="$1"; shift
    echo "[$title]"
    "$@" >>"$LOG" 2>&1
    local rc=$?
    if [ $rc -ne 0 ]; then
        echo "  x $title 失败（rc=$rc），错误摘录：" >&2
        iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep -E ": (error|fatal error)" | head -30 >&2 \
            || grep -E ": (error|fatal error)" "$LOG" | head -30 >&2
        echo "  完整日志：$LOG" >&2
        exit $rc
    fi
}

# vendored Lua 单独一批、关掉警告（/W0）：它在 /W4 下自带 60 多条噪声
# （C4701 三十条全在 lvm.c，C4310 在 lcode.c），会把自有代码的告警淹掉。
# 与 vcxproj 里给这 32 个文件设的 WarningLevel=TurnOff 保持同一策略。
LUA_SRCS=""; REST_C=""
for s in $C_SRCS; do
    case "$s" in
        *lua/src/*) LUA_SRCS="$LUA_SRCS $s" ;;
        *)           REST_C="$REST_C $s" ;;
    esac
done
C_SRCS="$REST_C"

run_step "1/3 C" cl /nologo /c /std:c17 /utf-8 $MP $WARN $DEFS $OPT $RT $INCS "/Fo${OBJW}\\" "/Fd${OBJW}\\vc.pdb" $C_SRCS

if [ -n "${LUA_SRCS// /}" ]; then
    run_step "1b/3 C(lua)" cl /nologo /c /std:c17 /utf-8 $MP /W0 $DEFS $OPT $RT $INCS "/Fo${OBJW}\\" "/Fd${OBJW}\\vc.pdb" $LUA_SRCS
else
    echo "[1b/3 C(lua)] 跳过（清单里没有 lua/src）"
fi

if [ -n "${CPP_SRCS// /}" ]; then
    run_step "2/3 C++" cl /nologo /c /std:c++17 /EHsc /utf-8 $MP $WARN $DEFS $OPT $RT $INCS "/Fo${OBJW}\\" "/Fd${OBJW}\\vc.pdb" $CPP_SRCS
else
    echo "[2/3 C++] 跳过（无 C++ 源）"
fi

WARN_N=$(grep -c "warning C" "$LOG" 2>/dev/null || true)
ERR_N=$(grep -c ": error" "$LOG" 2>/dev/null || true)

if [ "$CHECK" = "1" ]; then
    echo "[ok] 仅编译  警告 $WARN_N  错误 $ERR_N"
    [ "$WARN_N" != "0" ] && iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep "warning C" | grep -vE "pcre2|/lua/src/|\\\\lua\\\\src\\\\" | head -10
    exit 0
fi

mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
run_step "3/3 link" link /nologo /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /OPT:REF /OPT:ICF $LINKDBG \
    "/OUT:$(win "$OUT")" "$OBJW"/*.obj $LIBS

SIZE=$(stat -c %s "$OUT" 2>/dev/null || echo "?")
echo "[ok] $OUT  ($SIZE 字节)  警告 $WARN_N  错误 $ERR_N"
if [ "$WARN_N" != "0" ]; then
    # 既有噪声：vendored pcre2 的 C4267/C4244、lua 的 C4701/C4310。只看项目自身的告警。
    iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep "warning C" | grep -vE "pcre2|/lua/src/|\\\\lua\\\\src\\\\" | head -10
fi
