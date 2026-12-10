#!/usr/bin/env bash
# ============================================================================
#  tools/build_http.sh —— 把 curl/tests 与 curl/examples 下的程序编成控制台 exe
# ----------------------------------------------------------------------------
#  只编 libuv + libcurl + curl/ext，**不碰 GUI**：这些是能独立跑的验证程序，
#  要 main()、要 stdout、要能挂在调试器下看，塞进 CIMTools.exe 没意义。
#
#  为什么单独一支脚本（而不是给 build_app.sh 加参数）：
#    第三方库那 230 多个 .obj 编一次要十几秒，改一行测试就重编一遍谁都受不了。
#    这里按目录分组缓存，只有源文件比 .obj 新才重编；改测试只重编那一个文件。
#
#  用法：
#    bash tools/build_http.sh curl/tests/http_test.c            # 编译
#    bash tools/build_http.sh curl/tests/http_test.c --run       # 编译并运行
#    bash tools/build_http.sh curl/examples/get.c --run
#    bash tools/build_http.sh --clean                            # 清掉 build/obj/http
#
#  产物：build/http/<文件名>.exe（中间文件在 build/obj/http/ 下）
# ============================================================================

set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

export MSYS2_ARG_CONV_EXCL="*"
export MSYS_NO_PATHCONV=1

MAIN=""
RUN=0
for a in "$@"; do
    case "$a" in
        --run)   RUN=1 ;;
        --clean) rm -rf build/obj/http build/http; echo "[ok] 已清空 build/obj/http 与 build/http"; exit 0 ;;
        -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
        -*)      echo "未知参数：$a" >&2; exit 2 ;;
        *)       MAIN="$a" ;;
    esac
done

[ -n "$MAIN" ] || { echo "用法：bash tools/build_http.sh <main.c> [--run]" >&2; exit 2; }
[ -f "$MAIN" ] || { echo "找不到文件：$MAIN" >&2; exit 2; }

# ---- 定位 MSVC 与 Windows SDK（与 build_app.sh 一致） ----------------------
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
export INCLUDE="$VCW\\include;$KITW\\Include\\$SDKVER\\ucrt;$KITW\\Include\\$SDKVER\\shared;$KITW\\Include\\$SDKVER\\um"
export LIB="$VCW\\lib\\x64;$KITW\\Lib\\$SDKVER\\ucrt\\x64;$KITW\\Lib\\$SDKVER\\um\\x64"

win() { cygpath -m "$1"; }

# ---- 编译参数 --------------------------------------------------------------
# /W4 只加在 curl/ext 与调用方的 main 上；两个第三方库 /W0。
WARN="/W4 /wd4100 /wd4201 /wd4204 /wd4221 /wd4244 /wd4267 /wd4305 /wd4996"
OPT="/O2 /Ob2 /Gy /DNDEBUG"
RT="/MD"
BASE="/DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /DCURL_STATICLIB"
VDEF="$BASE /DHAVE_CONFIG_H /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /D_CRT_NONSTDC_NO_DEPRECATE"
INCS="-I$(win curl/include) -I$(win curl/lib) -I$(win curl/ext) -I$(win libuv/include) -I$(win libuv/src)"
LIBS="ws2_32.lib iphlpapi.lib userenv.lib psapi.lib dbghelp.lib bcrypt.lib crypt32.lib secur32.lib synchronization.lib advapi32.lib ole32.lib shell32.lib user32.lib"

OBJROOT="build/obj/http"
EXEDIR="build/http"
mkdir -p "$OBJROOT" "$EXEDIR" build/log

log_show() {
    iconv -f GBK -t UTF-8 "$1" 2>/dev/null | grep -E ": (error|fatal error)" | head -20 \
        || grep -E ": (error|fatal error)" "$1" | head -20
}

# 编一组源文件。$1 = 组名（也是 obj 子目录），$2 = /W0 还是 $WARN，$3.. = 源文件
build_group() {
    local name="$1" flags="$2"; shift 2
    local od="$OBJROOT/$name" stamp="$OBJROOT/$name/.stamp"
    local srcs="$*" need=0 f

    [ -d "$od" ] || need=1
    if [ "$need" = 0 ]; then
        for f in $srcs; do
            [ "$f" -nt "$stamp" ] && { need=1; break; }
        done
    fi
    if [ "$need" = 0 ]; then
        echo "[cached] $name"
        return 0
    fi

    mkdir -p "$od"
    local log="build/log/http_$name.log"
    echo "[compile] $name（$(echo $srcs | wc -w) 个文件）"
    cl /nologo /c /std:c17 /utf-8 /MP $flags $VDEF $OPT $RT $INCS \
        "/Fo$(win "$od")\\" "/Fd$(win "$od")\\vc.pdb" $srcs >"$log" 2>&1
    if [ $? -ne 0 ]; then
        echo "  x $name 编译失败：" >&2
        log_show "$log"
        echo "  完整日志：$log" >&2
        return 1
    fi
    touch "$stamp"
    return 0
}

# ---- 源文件清单：与 build_app.sh 一样，以 vcxproj 为准 ---------------------
# 工程里用的是通配符（..\curl\lib\*.c），这里展开成实际文件清单。
RAW=$(grep -o 'ClCompile Include="[^"]*"' win32/CIMTools.vcxproj \
      | sed 's/.*Include="//;s/"$//' | tr '\\' '/' \
      | grep -E '^\.\./(curl/lib|curl/ext|libuv/src)/')
[ -n "$RAW" ] || { echo "vcxproj 里没有 curl / libuv 条目" >&2; exit 1; }

SRCS=""
for p in $RAW; do
    p="${p#../}"
    case "$p" in
        *'*'*)
            while IFS= read -r f; do
                [ -n "$f" ] && [ -f "$f" ] && SRCS="$SRCS ${f#$ROOT/}"
            done < <(compgen -G "$ROOT/$p" | sort)
            ;;
        *) SRCS="$SRCS $p" ;;
    esac
done
[ -n "${SRCS// /}" ] || { echo "通配符展开后一个源文件都没有" >&2; exit 1; }

list_dir() {   # $1 = 目录（仓库相对），列出该目录**直属**的 .c
    local out="" s
    for s in $SRCS; do
        s="${s#../}"
        case "$s" in
            "$1"/*.c)  case "${s#"$1"/}" in */*) ;; *) out="$out $ROOT/$s" ;; esac ;;
        esac
    done
    printf '%s' "$out"
}

FAIL=0
for d in libuv/src libuv/src/win curl/lib curl/lib/vtls curl/lib/vauth curl/lib/vdns \
         curl/lib/vquic curl/lib/vssh curl/lib/curlx; do
    grp="$(echo "$d" | tr '/' '_')"
    files="$(list_dir "$d")"
    [ -n "${files// /}" ] || continue
    build_group "$grp" "/W0" $(for x in $files; do win "$x"; done) || FAIL=1
done
[ "$FAIL" = 0 ] || exit 1

# curl/ext 与调用方用 /W4，不缓存（改得最勤，而且就几个文件）
EXTSRC="$(list_dir curl/ext)"
[ -n "${EXTSRC// /}" ] || { echo "curl/ext 下没有 .c" >&2; exit 1; }
mkdir -p "$OBJROOT/curl_ext" "$OBJROOT/main"
rm -f "$OBJROOT/curl_ext"/*.obj "$OBJROOT/main"/*.obj   # 清掉上次残留，同名 .obj 会撞
echo "[compile] curl_ext（$(echo $EXTSRC | wc -w) 个文件）"
cl /nologo /c /std:c17 /utf-8 /MP $WARN $BASE $OPT $RT $INCS \
    "/Fo$(win "$OBJROOT/curl_ext")\\" "/Fd$(win "$OBJROOT/curl_ext")\\vc.pdb" \
    $(for x in $EXTSRC; do win "$x"; done) >build/log/http_ext.log 2>&1
if [ $? -ne 0 ]; then
    echo "  x curl/ext 编译失败：" >&2
    log_show build/log/http_ext.log
    echo "  完整日志：build/log/http_ext.log" >&2
    exit 1
fi

echo "[compile] $(basename "$MAIN")"
cl /nologo /c /std:c17 /utf-8 $WARN $BASE $OPT $RT $INCS \
    "/Fo$(win "$OBJROOT/main")\\" "/Fd$(win "$OBJROOT/main")\\vc.pdb" \
    "$(win "$MAIN")" >build/log/http_main.log 2>&1
if [ $? -ne 0 ]; then
    echo "  x 编译失败：" >&2
    log_show build/log/http_main.log
    echo "  完整日志：build/log/http_main.log" >&2
    exit 1
fi

# ---- 链接 ------------------------------------------------------------------
NAME="$(basename "$MAIN")"; NAME="${NAME%.c}"
OUT="$EXEDIR/$NAME.exe"
rm -f "$OUT"
echo "[link] $OUT"
link /nologo /SUBSYSTEM:CONSOLE /ENTRY:mainCRTStartup /OPT:REF /OPT:ICF \
    "/OUT:$(win "$OUT")" "$(win "$OBJROOT/main")/$NAME.obj" \
    $(find "$OBJROOT" -name '*.obj' ! -path "$OBJROOT/main/*" | sort | while read -r o; do win "$o"; done) \
    $LIBS >build/log/http_link.log 2>&1
if [ $? -ne 0 ]; then
    echo "  x 链接失败：" >&2
    iconv -f GBK -t UTF-8 build/log/http_link.log 2>/dev/null | tail -20 >&2
    exit 1
fi
echo "[ok] $OUT  ($(stat -c %s "$OUT") 字节)"

if [ "$RUN" = 1 ]; then
    echo "---------------------------------------------------------------"
    "$OUT"
    echo "---------------------------------------------------------------"
    echo "[exit] $?"
fi
