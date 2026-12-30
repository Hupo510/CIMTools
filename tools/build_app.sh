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

# lua/api + lua/examples + lua/plugins 打成 assets/lua.pak，再由 app.rc 编进 exe
# 的资源段。放在参数解析之后：--check 只编指定的几个文件，不必碰资源包；--help
# 更不该有副作用。Python 可用就交给 make_pack.py 自己判断要不要重打（源文件没变
# 时它直接退出，开销只是一次 sha256）；没有 Python 就沿用仓库里已提交的
# assets/lua.pak——构建本身不依赖 Python，只是资源会停在上一版。
if [ "$CHECK" = 0 ]; then
    PYBIN=""
    for c in python3 python py; do
        if command -v "$c" >/dev/null 2>&1; then PYBIN="$c"; break; fi
    done
    if [ -n "$PYBIN" ]; then
        "$PYBIN" lua/resource/make_pack.py || {
            echo "[err] lua 资源包生成失败（assets/lua.pak 可能缺失/过期）" >&2
            exit 1
        }
    else
        echo "[warn] 找不到 python，沿用现有 assets/lua.pak" >&2
    fi
fi

# ---- 定位 MSVC 与 Windows SDK ----------------------------------------------

# VS 安装位置因机器而异（Community/BuildTools/Professional…）：按候选探测，
# CIM_VSDIR 可显式指定（Git Bash 风格路径）。
VSDIR="${CIM_VSDIR:-}"
if [ -z "$VSDIR" ]; then
    for c in "/c/Program Files/Microsoft Visual Studio/2022/Community" \
             "/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools" \
             "/c/Program Files/Microsoft Visual Studio/2022/BuildTools" \
             "/c/Program Files/Microsoft Visual Studio/2022/Professional" \
             "/c/Program Files/Microsoft Visual Studio/2022/Enterprise"; do
        if [ -d "$c/VC/Tools/MSVC" ]; then VSDIR="$c"; break; fi
    done
fi
KIT="/c/Program Files (x86)/Windows Kits/10"
[ -n "$VSDIR" ] && [ -d "$VSDIR/VC/Tools/MSVC" ] || { echo "找不到 MSVC（可用 CIM_VSDIR 指定 VS 目录）" >&2; exit 1; }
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
DEFS="/DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /DLIBMOSQUITTO_STATIC /DCUI_D3D12 /DCUI_NO_BACKDROP /DCUI_WIN_TEXT /DCUI_WIN_TEXT_AUTO_CENTER=1 /DCUI_WIN_TEXT_GL_LCD=1 /DPCRE2_CODE_UNIT_WIDTH=8 /DPCRE2_STATIC /DHAVE_CONFIG_H /DCURL_STATICLIB"
LIBS="dwrite.lib user32.lib gdi32.lib opengl32.lib d3d12.lib dxgi.lib d3dcompiler.lib dxguid.lib shell32.lib imm32.lib dwmapi.lib comdlg32.lib ole32.lib advapi32.lib setupapi.lib ws2_32.lib iphlpapi.lib userenv.lib psapi.lib dbghelp.lib bcrypt.lib crypt32.lib secur32.lib synchronization.lib"

INCS="-I$(win mosquitto) -I$(win mosquitto/include) -I$(win mosquitto/lib) -I$(win mosquitto/libcommon) -I$(win mosquitto/ext) \
-I$(win cui/include) -I$(win cui/src) -I$(win cui/src/platform) \
-I$(win pcre2/include) -I$(win pcre2/src) -I$(win jansson/include) -I$(win jansson/src) \
-I$(win lua/src) -I$(win lua/ext) -I$(win lua/resource) \
-I$(win mbedtls/include) -I$(win mbedtls/src) \
-I$(win curl/include) -I$(win curl/lib) -I$(win curl/ext) \
-I$(win libuv/include) -I$(win libuv/src) \
-I$(win libiconv/include) -I$(win libiconv/lib) -I$(win libiconv/libcharset/include) \
-I$(win widget) -I$(win src) \
-I$(win serial) -I$(win tools/harness) -I$(win .)"

[ "$HARNESS" = "1" ] && DEFS="$DEFS /DCIM_HARNESS"

# ---- 源文件清单：以 vcxproj 为准 -------------------------------------------
# 工程文件有唯一权威性，新增源文件不会漏。工程里的相对路径以 win32/ 为基准。

SRCS=$(grep -o 'ClCompile Include="[^"]*"' win32/CIMTools.vcxproj \
       | sed 's/.*Include="//;s/"$//' | tr '\\' '/')

# 工程里允许用通配符列第三方库（..\curl\lib\*.c 这种），MSBuild 认，cl 不认。
# 这里就地展开成实际文件；匹配不到只警告，不中断构建。
# 注意：**不要在通配符上过 cygpath**——`cygpath -m win32/../curl/lib/*.c` 会把
# `*` 吃掉（实测返回 `curl/lib.c`），必须先在 POSIX 相对路径上展开，再逐个转。
expand_src() {
    local p="$1" kind="$2" f
    case "$p" in
        *'*'*|*'?'*)
            while IFS= read -r f; do
                [ -f "$f" ] || continue
                case "$kind" in
                    cpp) CPP_SRCS="$CPP_SRCS $(win "$f")" ;;
                    *)   C_SRCS="$C_SRCS $(win "$f")" ;;
                esac
            done < <(compgen -G "$p" | sort)
            if [ -z "$(compgen -G "$p")" ]; then
                echo "[warn] 通配符没匹配到文件：$p" >&2
            fi
            ;;
        *)
            case "$kind" in
                cpp) CPP_SRCS="$CPP_SRCS $(win "$p")" ;;
                *)   C_SRCS="$C_SRCS $(win "$p")" ;;
            esac
            ;;
    esac
}

C_SRCS=""; CPP_SRCS=""
# 关掉通配符展开：vcxproj 里 `..\foo\*.c` 要以 win32/ 为基准再展开；直接
# `for s in $SRCS` 时 bash 会把它按仓库根目录展开——当仓库旁边恰好有一个同名
# 目录（例如本工程与 ../mosquitto 上游源码并排存放）就会误把上游文件当成清单。
set -f
for s in $SRCS; do
    case "$s" in
        *.cpp) expand_src "win32/$s" cpp ;;
        *)     expand_src "win32/$s" c ;;
    esac
done
set +f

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
# 第三方库（libuv / libcurl）单独一批、关掉警告：这两个库在 /W4 下自带几百条
# 噪声，会把自有代码的告警淹掉；它们还各有一套"必须这么编"的宏：
#   _WIN32_WINNT=0x0A00    curl 要求 >= 0x0600，且 Schannel/SSPI 路径按 Win10 编
#   WIN32_LEAN_AND_MEAN    curl_setup.h / uv/win.h 都假定它已定义
#   _CRT_NONSTDC_NO_DEPRECATE   两边都用了一些 POSIX 名字（stricmp 之类）
# 只作用在这一批，不污染自有代码。见 curl/README.md「编译条件」。
#
# 每个库编进**自己的 obj 子目录**，不是全扔一个目录：cl 批量编译时 .obj 名字
# 只取源文件的 basename，而 libuv/src/version.c、curl/lib/version.c、
# jansson/src/version.c 都叫 version.obj，扔在一起后编的会把先编的覆盖掉 ——
# 症状是"源文件明明编过了，链接时却一片符号找不到"（error.c / winapi.c /
# snprintf.c 同理）。分子目录是最省事又不会再犯的做法。
GRP_LUA=""; GRP_UV=""; GRP_CURL=""; GRP_JSN=""; GRP_MB=""; GRP_MQ=""; GRP_MQC=""; GRP_ICONV=""; REST_C=""
for s in $C_SRCS; do
    case "$s" in
        *lua/src/*)      GRP_LUA="$GRP_LUA $s" ;;
        *libuv/src/*)    GRP_UV="$GRP_UV $s" ;;
        *curl/lib/*)     GRP_CURL="$GRP_CURL $s" ;;
        *jansson/src/*)  GRP_JSN="$GRP_JSN $s" ;;
        *mbedtls/src/*)  GRP_MB="$GRP_MB $s" ;;
        *mosquitto/lib/*)      GRP_MQ="$GRP_MQ $s" ;;
        *mosquitto/libcommon/*) GRP_MQC="$GRP_MQC $s" ;;
        *libiconv/lib/*)       GRP_ICONV="$GRP_ICONV $s" ;;
        *libiconv/libcharset/*) GRP_ICONV="$GRP_ICONV $s" ;;
        *)               REST_C="$REST_C $s" ;;
    esac
done
C_SRCS="$REST_C"

VDEFS="$DEFS /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /D_CRT_NONSTDC_NO_DEPRECATE"

# 一批：$1 标题，$2 obj 子目录（空 = 根），$3 警告级别，$4 宏，其余是源文件
build_batch() {
    local title="$1" sub="$2" wl="$3" defs="$4"; shift 4
    if [ -z "${*// /}" ]; then
        echo "[$title] 跳过（没有源文件）"
        return 0
    fi
    local od="$OBJW"; [ -n "$sub" ] && { od="$OBJW\\$sub"; mkdir -p "$OBJDIR/$sub"; }
    run_step "$title" cl /nologo /c /std:c17 /utf-8 $MP $wl $defs $OPT $RT $INCS \
        "/Fo$od\\" "/Fd$od\\vc.pdb" "$@"
}

build_batch "1/4 C"        ""      "$WARN" "$DEFS"  $C_SRCS
build_batch "1b/4 C(uv)"   "_uv"   "/W0"  "$VDEFS" $GRP_UV
build_batch "1c/4 C(curl)" "_curl" "/W0"  "$VDEFS" $GRP_CURL
build_batch "1d/4 C(jsn)"  "_jsn"  "/W0"  "$DEFS"  $GRP_JSN
build_batch "1f/4 C(mbedtls)" "_mbedtls" "/W0" "$DEFS" $GRP_MB
build_batch "1g/4 C(mosq)" "_mosq" "/W0" "$DEFS" $GRP_MQ
build_batch "1h/4 C(mosqcommon)" "_mosqcommon" "/W0" "$DEFS" $GRP_MQC
build_batch "1e/4 C(lua)"  "_lua"  "/W0"  "$DEFS"  $GRP_LUA
build_batch "1i/4 C(iconv)" "_iconv" "/W0 /wd4311" "$VDEFS" $GRP_ICONV

if [ -n "${CPP_SRCS// /}" ]; then
    run_step "2/4 C++" cl /nologo /c /std:c++17 /EHsc /utf-8 $MP $WARN $DEFS $OPT $RT $INCS "/Fo${OBJW}\\" "/Fd${OBJW}\\vc.pdb" $CPP_SRCS
else
    echo "[2/4 C++] 跳过（无 C++ 源）"
fi

# 资源：assets/app.rc 里有 ICON（ID 1）与 RCDATA（LUA_PACK = assets/lua.pak）。
# 脚本这边每次都重跑 rc.exe，所以不需要 MSBuild 那套 AdditionalInputs。
# ICON 同时是 exe 的程序图标
# （链接器把资源表里编号最小的图标写进 PE）和窗口图标
# （cui_app_win32.c 注册窗口类时 LoadIconW(inst, MAKEINTRESOURCEW(1))）。
# /I 指到 assets/ 是给 .rc 里的 "icons\\icon.ico" 兜底：rc.exe 会先找 .rc
# 所在目录，但脚本这边的工作目录是仓库根，显式给一条搜索路径更稳。
# /c65001：app.rc 是 UTF-8，版本信息里有中文 FileDescription；rc 默认按 ANSI
# 代码页读，不加这个开关字符串会乱码。
RES=""
if [ -f assets/app.rc ]; then
    mkdir -p "$OBJDIR/res"
    RES="$(win "$OBJDIR/res/app.res")"
    run_step "2b/4 rc" rc /nologo /c65001 "/I$(win assets)" "/fo$RES" "$(win assets/app.rc)"
fi

WARN_N=$(grep -c "warning C" "$LOG" 2>/dev/null || true)
ERR_N=$(grep -c ": error" "$LOG" 2>/dev/null || true)

if [ "$CHECK" = "1" ]; then
    echo "[ok] 仅编译  警告 $WARN_N  错误 $ERR_N"
    [ "$WARN_N" != "0" ] && iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep "warning C" | grep -vE "pcre2|/lua/src/|/curl/lib/|/libuv/src/|\\\\curl\\\\lib\\\\" | head -10
    exit 0
fi

mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
# obj 分散在根与 _uv / _curl / _jsn / _lua 几个子目录里，递归收一遍
OBJS=$(find "$OBJW" -name '*.obj' | while read -r o; do printf '%s ' "$o"; done)
# 源文件多（完整 mbedtls + mosquitto 后 300+ obj）时命令行会超 Windows 32K 限制，
# 用响应文件把 obj / 资源 / 库清单交给 link；每个路径都过 cygpath（rsp 里不做 MSYS 转换）。
LINK_RSP="$OBJDIR/link.rsp"
: > "$LINK_RSP"
for o in $OBJS; do printf '"%s"\n' "$(win "$o")" >> "$LINK_RSP"; done
[ -n "$RES" ] && printf '"%s"\n' "$RES" >> "$LINK_RSP"
for l in $LIBS; do printf '"%s"\n' "$l" >> "$LINK_RSP"; done
run_step "3/4 link" link /nologo /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /OPT:REF /OPT:ICF $LINKDBG \
    "/OUT:$(win "$OUT")" "@$(win "$LINK_RSP")"

SIZE=$(stat -c %s "$OUT" 2>/dev/null || echo "?")
echo "[ok] $OUT  ($SIZE 字节)  警告 $WARN_N  错误 $ERR_N"
if [ "$WARN_N" != "0" ]; then
    # 既有噪声：vendored pcre2 的 C4267/C4244、lua 的 C4701/C4310。只看项目自身的告警。
    iconv -f GBK -t UTF-8 "$LOG" 2>/dev/null | grep "warning C" | grep -vE "pcre2|/lua/src/|/curl/lib/|/libuv/src/|\\\\curl\\\\lib\\\\" | head -10
fi
