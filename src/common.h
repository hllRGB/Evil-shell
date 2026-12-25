// vim: set sw=8 ts=8 et:
#ifndef SH_COMMON_H
#define SH_COMMON_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* internal debug helpers (AST dump, arena poisoning, parse counters) */
#ifndef EVIL_ENABLE_DEBUG
#define EVIL_ENABLE_DEBUG 1
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <grp.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <pwd.h>
#include <regex.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define NORETURN __attribute__((noreturn))
#define PRINTF_FMT(a, b) __attribute__((format(printf, a, b)))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

/* nullability + misc attrs (clang syntax, empty elsewhere) */
#if defined(__clang__)
#define nonnull _Nonnull
#define nullable _Nullable
#else
#define nonnull
#define nullable
#endif
#define nodiscard [[nodiscard]]
#if defined(_MSC_VER)
#define always_inline __forceinline
#elif defined(__GNUC__)
#define always_inline inline __attribute__((always_inline))
#else
#define always_inline
#endif

void* nonnull xmalloc(size_t n);
void* nonnull xcalloc(size_t n, size_t sz);
void* nonnull xrealloc(void* nullable p, size_t n);
char* nonnull xstrdup(const char* nonnull s);
char* nonnull xstrndup(const char* nonnull s, size_t n);
void die(const char* nonnull fmt, ...) PRINTF_FMT(1, 2) NORETURN;
void warnx_(const char* nonnull fmt, ...) PRINTF_FMT(1, 2);
/* diagnostic at an explicit line (parser errors carry their own line) */
void warnx_at_(int line, const char* nonnull fmt, ...) PRINTF_FMT(2, 3);
/* bash-style diagnostic prefix: "file: line N: " (or "evil: ") */
void sh_error_prefix(void);

#endif
