// vim: set sw=8 ts=8 et:
/* evil shell 内存管理器 头文件 (ported from legacy sh-dev) */
#ifndef SH_MEMM_H
#define SH_MEMM_H

#include "common.h"

#define STALLOC_BLOCK_SIZE (size_t)4096

typedef struct stblock_str {
        uint8_t* nonnull capa;
        uint8_t* nonnull top;
        uint8_t* nonnull body;
        struct stblock_str* nullable next;
} STBLOCK_T;

typedef struct starea_str {
        STBLOCK_T* nullable blocks;    /* NULL after stclear() */
        STBLOCK_T* nullable lastblock; /* NULL after stclear() */
        size_t flush_size;
} STAREA_T;

typedef struct stcp_str {
        STBLOCK_T* nonnull blk;
        uint8_t* nonnull ptr;
} STCHECKPOINT_T;

/* embedded-arena lifecycle: init allocates the first block, clear frees it */
void stinit(STAREA_T* nonnull area);
void stinit_size(STAREA_T* nonnull area, size_t size);
void stclear(STAREA_T* nonnull area);
nodiscard void* nonnull stalloc(STAREA_T* nonnull area, size_t size);
void stflush(STAREA_T* nonnull area);
#if EVIL_ENABLE_DEBUG
/* debug: fill the memory a checkpoint would discard with POISON */
void stpoison(STAREA_T* nonnull area, STCHECKPOINT_T cp, unsigned char poison);
#endif
nodiscard void* nonnull stalignalloc(STAREA_T* nonnull area, size_t size, uint8_t align);
nodiscard STCHECKPOINT_T stcheckpoint(STAREA_T* nonnull area);
void strewind(STAREA_T* nonnull area, STCHECKPOINT_T cp);

nodiscard void* nonnull xmalloc(size_t size);
nodiscard void* nonnull xcalloc(size_t count, size_t size);
nodiscard void* nonnull xrealloc(void* nullable ptr, size_t size);
void xfree(void* nullable ptr);

#endif
