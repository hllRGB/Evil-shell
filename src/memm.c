// vim: set sw=8 ts=8 et:
/* evil shell 内存管理 (ported from legacy sh-dev) */

#include "memm.h"

static void memory_abort(const char* nonnull name)
{
        /* one OOM policy for the whole shell (see xstrdup in util.c) */
        die("%s: out of memory", name);
}

/* discard ok */ static size_t stfreeblocks(STBLOCK_T* nonnull block)
{
        auto this = block;
        auto next = block->next;
        size_t total_size = 0;
        while (next) {
                total_size += this->capa - this->body;
                xfree(this);
                this = next;
                next = this->next;
        }
        total_size += this->capa - this->body;
        xfree(this);
        return total_size;
}

/* body is 8-byte aligned (libc malloc guarantee, STBLOCK_T is 4*8 bytes) */
nodiscard static STBLOCK_T* nonnull stnewblk(size_t size)
{
        STBLOCK_T* nonnull block = xmalloc(sizeof(STBLOCK_T) + size);
        block->capa = (block->body = (uint8_t* nonnull)(block + 1)) + size;
        block->next = nullptr;
        block->top = block->body;
        return block;
}

// ----------------------------------------------------------------------------------------------------

nodiscard STAREA_T* nonnull stnew(void)
{
        auto area = (STAREA_T * nonnull) xmalloc(sizeof(STAREA_T));
        area->lastblock = area->blocks = stnewblk(STALLOC_BLOCK_SIZE);
        area->flush_size = STALLOC_BLOCK_SIZE;
        return area;
}

/* initialize an embedded arena (the caller owns the STAREA_T storage) */
void stinit(STAREA_T* nonnull area)
{
        area->lastblock = area->blocks = stnewblk(STALLOC_BLOCK_SIZE);
        area->flush_size = STALLOC_BLOCK_SIZE;
}

/* release every block an embedded arena owns and leave it empty.
 * Unlike stflush() the arena is unusable afterwards until stinit():
 * blocks/lastblock are NULL, so stalloc() would dereference NULL.
 * This is the destructor for embedded arenas (arena_destroy), where
 * the STAREA_T itself must not be freed. */
void stclear(STAREA_T* nonnull area)
{
        if (area->blocks)
                stfreeblocks(area->blocks);
        area->blocks = nullptr;
        area->lastblock = nullptr;
        area->flush_size = 0;
}

/* does [FROM, FROM+size) fit inside B? Written as a subtraction so the
 * comparison itself cannot overflow. */
static int block_fits(const STBLOCK_T* nonnull b, const uint8_t* nonnull from, size_t size)
{
        return from >= b->body && from <= b->capa && size <= (size_t)(b->capa - from);
}

/* no size overflow handling needed: block_fits() makes the arithmetic safe */
nodiscard void* nonnull stalloc(STAREA_T* nonnull area, size_t size)
{
        if (UNLIKELY(!block_fits(area->lastblock, area->lastblock->top, size))) {
                if (UNLIKELY(area->lastblock->next) &&
                    LIKELY(block_fits(area->lastblock->next, area->lastblock->next->body, size))) {
                        // for checkpoint: every block passed by strewind has
                        // top == body (strewind guarantees this), so a rewound
                        // block can be reused from its start
                        area->lastblock = area->lastblock->next;
                } else {
                        auto subsequent = area->lastblock->next;
                        area->lastblock = area->lastblock->next = stnewblk(size > area->flush_size ? size : area->flush_size);
                        area->lastblock->next = subsequent;
                }
        }
        auto ptr = area->lastblock->top;
        area->lastblock->top += size;
        return ptr;
}

nodiscard STCHECKPOINT_T stcheckpoint(STAREA_T* nonnull area)
{
        return (STCHECKPOINT_T){area->lastblock, area->lastblock->top};
}

void strewind(STAREA_T* nonnull area, STCHECKPOINT_T cp)
{
        area->lastblock = cp.blk;
        area->lastblock->top = cp.ptr;
        /* blocks after the checkpoint are empty again (top == body), which
         * is what stalloc's reuse check relies on */
        auto theblock = area->lastblock->next;
        while (theblock) {
                theblock->top = theblock->body;
                theblock = theblock->next;
        }
}

/* like stalloc but returns nullptr instead of chaining a new block.
 * Well suited to growing strings/arrays: the region is unaligned and
 * contiguous with the previous allocation.
 * Only valid for the most recent stalloc/stgrow region; any allocation
 * in between changes the target.
 *
 * Standard realloc fallback: if stgrow fails and you really need the
 * space, stalloc(size + newrequired), memcpy the old data and use the
 * result - never just access past the failed region (out of bounds).
 * That region is already size + newrequired, so do not stgrow again. */
nodiscard void* nullable stgrow(STAREA_T* nonnull area, size_t size)
{
        if (UNLIKELY(!block_fits(area->lastblock, area->lastblock->top, size))) {
                return nullptr;
        }
        auto ptr = area->lastblock->top;
        area->lastblock->top += size;
        return ptr;
}

/* Note: 1 <= align <= 8 (new blocks are 8-byte aligned) */
nodiscard always_inline void* nonnull stalignalloc(STAREA_T* nonnull area, size_t size, uint8_t align)
{
        area->lastblock->top = (uint8_t* nonnull)(((uint64_t)area->lastblock->top + align - 1) & ~(align - 1));
        // align first, then try to allocate
        // if it does not fit, a fresh block is 8-byte aligned anyway, hence 1 <= align <= 8
        return stalloc(area, size);
}

void stflush(STAREA_T* nonnull area)
{
        if (UNLIKELY(area->blocks->next)) {
                area->flush_size = stfreeblocks(area->blocks);
                area->flush_size = area->flush_size > (8UL << 20) ? (8UL << 20) : area->flush_size;
                area->lastblock = area->blocks = stnewblk(area->flush_size);
        } else {
                area->blocks->top = area->blocks->body;
        }
}

/* Overwrite every byte a restore to CP would hand back, so a stale pointer
 * into the discarded region reads poison instead of plausible data. */
void stpoison(STAREA_T* nonnull area, STCHECKPOINT_T cp, unsigned char poison)
{
        (void)area;
        for (STBLOCK_T* nonnull b = cp.blk; b; b = b->next) {
                uint8_t* from = b == cp.blk ? cp.ptr : b->body;
                if (from < b->top)
                        memset(from, poison, (size_t)(b->top - from));
        }
}

always_inline void stdestroy(STAREA_T* nonnull area)
{
        stfreeblocks(area->blocks);
        xfree(area);
}

nodiscard always_inline void* nonnull xmalloc(size_t size)
{
        void* nullable ptr = malloc(size);
        if (UNLIKELY(ptr == nullptr)) {
                memory_abort("xmalloc");
        }
        return ptr;
}

nodiscard always_inline void* nonnull xaligned_alloc(size_t alignment, size_t size)
{
        void* nullable ptr = aligned_alloc(alignment, size);
        if (UNLIKELY(ptr == nullptr)) {
                memory_abort("xaligned_alloc");
        }
        return ptr;
}

nodiscard always_inline void* nonnull xcalloc(size_t count, size_t size)
{
        void* nullable ptr = calloc(count, size);
        if (ptr == nullptr) {
                memory_abort("xcalloc");
        }
        return ptr;
}

nodiscard always_inline void* nonnull xrealloc(void* nullable ptr, size_t size)
{
        /* callers never want a zero-size block; keep the non-null contract
         * instead of aborting (C23 makes realloc(p, 0) undefined) */
        if (UNLIKELY(size == 0))
                size = 1;
        void* nullable new_ptr = realloc(ptr, size);
        if (UNLIKELY(new_ptr == nullptr)) {
                memory_abort("xrealloc");
        }
        return new_ptr;
}

always_inline void xfree(void* nullable ptr)
{
        free(ptr);
}
