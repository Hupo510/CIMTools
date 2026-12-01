/*
 * Site configuration for the vendored Jansson 2.15.1 in CIMTools.
 * Adapted from jansson-2.15.1/src/jansson_config.h.in for MSVC x64 / C17.
 * Upstream: https://github.com/akheron/jansson
 */
#ifndef JANSSON_CONFIG_H
#define JANSSON_CONFIG_H

/* MSVC supports the C99 inline keyword in C mode (project uses /std:c17). */
#define JSON_INLINE inline

/* Use long long for json_int_t, with "I64d" formatting on Windows. */
#define JSON_INTEGER_IS_LONG_LONG 1

/* MSVC has no __atomic / __sync builtins: refcounting is not atomic.
   Do not share mutable json_t objects across threads without a lock. */
#define JSON_HAVE_ATOMIC_BUILTINS 0
#define JSON_HAVE_SYNC_BUILTINS 0

/* Maximum recursion depth for parsing JSON input. */
#define JSON_PARSER_MAX_DEPTH 2048

#endif /* JANSSON_CONFIG_H */
