/* config.h - hand-maintained build configuration for PCRE2 10.49
 *
 * This is the "no autotools / no CMake" configuration used by CIMTools.
 * It enables the 8-bit library with Unicode (UTF-8/UCP) support and a
 * static, JIT-less build that compiles cleanly with MSVC (v143 / C17).
 *
 * If you need a different setup, edit the macros below. Every macro is
 * guarded by #ifndef so it can also be overridden from the command line.
 */

#ifndef CIMTOOLS_PCRE2_CONFIG_H
#define CIMTOOLS_PCRE2_CONFIG_H

/* Tell pcre2_internal.h that this header carries its own include guard, so
   it must not be re-read on every nested include. */
#ifndef PCRE2_CONFIG_H_IDEMPOTENT_GUARD
#define PCRE2_CONFIG_H_IDEMPOTENT_GUARD
#endif

/* ---- which code unit widths are built into the library ---------------- */

/* Define to any value to enable the 8 bit PCRE2 library. */
#define SUPPORT_PCRE2_8 1

/* 16 bit and 32 bit libraries are not built. */
/* #undef SUPPORT_PCRE2_16 */
/* #undef SUPPORT_PCRE2_32 */

/* ---- feature switches ------------------------------------------------- */

/* Unicode property support and UTF-8/16/32 encoding. This is what makes
   \p{...}, \X and case folding beyond ASCII work. */
#ifndef SUPPORT_UNICODE
#define SUPPORT_UNICODE 1
#endif

/* Just-In-Time compiling is disabled: it needs the bundled SLJIT backend
   and an executable-memory allocator, which a plain static build of
   CIMTools does not need. pcre2_jit_compile() then returns
   PCRE2_ERROR_JIT_BADOPTION and the interpreter is used instead. */
/* #undef SUPPORT_JIT */

/* Lock out the use of \C in patterns (define to any value to enable). */
/* #undef NEVER_BACKSLASH_C */

/* \R matches only CR, LF or CRLF if this is defined. */
/* #undef BSR_ANYCRLF */

/* Debugging support (very verbose, do not enable in release builds). */
/* #undef PCRE2_DEBUG */

/* ---- resource limits (defaults from the upstream generic config) ------ */

/* Maximum amount of heap memory, in kibibytes, used while matching. */
#ifndef HEAP_LIMIT
#define HEAP_LIMIT 20000000
#endif

/* Bytes used to store offsets inside a compiled pattern. 2 covers patterns
   up to 65535 code units. */
#ifndef LINK_SIZE
#define LINK_SIZE 2
#endif

/* Number of backtracking positions recorded during a single match attempt. */
#ifndef MATCH_LIMIT
#define MATCH_LIMIT 10000000
#endif

#ifndef MATCH_LIMIT_DEPTH
#define MATCH_LIMIT_DEPTH MATCH_LIMIT
#endif

/* Maximum depth of nested parentheses while compiling. */
#ifndef PARENS_NEST_LIMIT
#define PARENS_NEST_LIMIT 250
#endif

/* Limits on named capture group counts and name lengths. */
#ifndef MAX_NAME_COUNT
#define MAX_NAME_COUNT 10000
#endif

#ifndef MAX_NAME_SIZE
#define MAX_NAME_SIZE 128
#endif

/* Default maximum length of a variable-length lookbehind assertion. */
#ifndef MAX_VARLOOKBEHIND
#define MAX_VARLOOKBEHIND 255
#endif

/* Default newline convention: 1 = CR, 2 = LF, 3 = CRLF, 4 = ANY,
   5 = ANYCRLF, 6 = NUL. */
#ifndef NEWLINE_DEFAULT
#define NEWLINE_DEFAULT 2
#endif

/* ---- symbol decoration ------------------------------------------------- */

/* Static build: no __declspec(dllexport/dllimport) is required and the
   visibility annotation expands to nothing on MSVC. */
#define PCRE2_EXPORT
/* #undef PCRE2POSIX_SHARED */

/* Compiler capabilities. MSVC has neither of these. */
/* #undef HAVE_ATTRIBUTE_UNINITIALIZED */
/* #undef HAVE_BUILTIN_MUL_OVERFLOW */

/* Package identification, used by pcre2_config(PCRE2_CONFIG_VERSION). */
#define PACKAGE_NAME "PCRE2"
#define PACKAGE_VERSION "10.49"
#define PACKAGE_STRING "PCRE2 10.49"
#define VERSION "10.49"

#endif /* CIMTOOLS_PCRE2_CONFIG_H */

/* End of config.h */
