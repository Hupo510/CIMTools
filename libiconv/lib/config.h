/* ============================================================================
 *  libiconv/config.h —— libiconv 1.19 的 MSVC x64 静态构建设置
 * ----------------------------------------------------------------------------
 *  上游通过 autoconf 生成 config.h；本工程不跑 configure，按 curl/README.md
 *  的做法在这里手工维护一份最小配置（与 vcxproj / tools/build_app.sh 的宏一致）。
 *  主要取值：Windows 小端、启用 DOS/CP 别名（USE_DOS 由 _MSC_VER 自动开启）、
 *  关闭 NLS/EXTRA 编码集；UCRT 提供 mbrtowc/wcrtomb/mbsinit，mbstate_t 走 wchar。
 * ==========================================================================*/
#ifndef CIMTOOLS_LIBICONV_CONFIG_H
#define CIMTOOLS_LIBICONV_CONFIG_H

#define WORDS_LITTLEENDIAN 1

/* iconv() 的输入指针限定符：Windows 下与 iconv.h 中的原型一致（无 const） */
#define ICONV_CONST
#define ENABLE_EXTRA 0

#define HAVE_LANGINFO_CODESET 0
#define HAVE_MBRTOWC 1
#define HAVE_WCRTOMB 1
#define HAVE_MBSINIT 1
#define HAVE_SETLOCALE 1

#define HAVE_VISIBILITY 0
#define USE_MBSTATE_T 1
#define BROKEN_WCHAR_H 0

#ifndef EILSEQ
# define EILSEQ 42
#endif

#endif /* CIMTOOLS_LIBICONV_CONFIG_H */
