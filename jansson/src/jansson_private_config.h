/*
 * Private site configuration for the vendored Jansson 2.15.1 in CIMTools.
 * Adapted from jansson-2.15.1/jansson_private_config.h.in for MSVC x64.
 * Included by jansson_private.h when HAVE_CONFIG_H is defined (the project
 * defines it globally for the vendored pcre2 as well).
 */
#ifndef JANSSON_PRIVATE_CONFIG_H
#define JANSSON_PRIVATE_CONFIG_H

/* MSVC 2022 / Windows SDK provide these standard headers. */
#define HAVE_STDINT_H 1
#define HAVE_SYS_TYPES_H 1

/* Seed object hashtables with CryptGenRandom from advapi32.dll
   (already linked by CIMTools). */
#define USE_WINDOWS_CRYPTOAPI 1

/* Use the CRT snprintf path in dump.c; dtoa.c is not compiled. */
#define DTOA_ENABLED 0

#define INITIAL_HASHTABLE_ORDER 3

#endif /* JANSSON_PRIVATE_CONFIG_H */
