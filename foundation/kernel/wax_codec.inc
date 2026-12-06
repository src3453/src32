/* Compressed WAX v4 segments (doc/spec_WAX_v4.md §5.1), included by wax.c.
 * Output goes to the process through map, one contiguous run at a time. */

/* The decoder only needs 7-Zip's types. Its header includes <errno.h> unless
 * _WIN32 is defined, and a freestanding kernel has none (nothing here uses
 * it), so the types are read as for _WIN32. */
#pragma push_macro("_WIN32")
#ifndef _WIN32
#define _WIN32 1
#endif
#include "../lib/lzma/vendor/7zTypes.h"
#pragma pop_macro("_WIN32")
#include "../lib/lzma/vendor/LzmaDec.c"

/* PackBits, as cpt_rle_decompress: 0..127 copies, 129..255 repeats. */
static enum wax_error load_rle(wax_map_fn map, void *context, uint32_t address, const uint8_t *src,
                               uint32_t stored, uint32_t raw) {
    uint32_t i = 0, o = 0;
    while (i < stored) {
        uint32_t c = src[i++];
        if (c < 128u) {
            uint32_t n = c + 1u;
            if (n > stored - i || n > raw - o)
                return WAX_E_FORMAT;
            put_bytes(map, context, address + o, src + i, n);
            i += n;
            o += n;
        } else {
            uint32_t n = 257u - c;
            if (c == 128u || i == stored || n > raw - o)
                return WAX_E_FORMAT;
            put_fill(map, context, address + o, src[i++], n);
            o += n;
        }
    }
    return o == raw ? WAX_OK : WAX_E_FORMAT;
}

/* The work area: the dictionary, then the decoder's probability tables. */
struct lzma_arena {
    ISzAlloc api;
    uint8_t *base;
    uint32_t size, used;
};

static void *lzma_alloc(ISzAllocPtr api, size_t size) {
    struct lzma_arena *a = (struct lzma_arena *)api;
    uint32_t aligned = ((uint32_t)size + 7u) & ~7u;
    if (aligned < size || aligned > a->size - a->used)
        return 0;
    void *p = a->base + a->used;
    a->used += aligned;
    return p;
}

static void lzma_free(ISzAllocPtr api, void *address) {
    (void)api;
    (void)address;
}

/* An LZMA-Alone stream whose header was checked by parse_v4. */
static enum wax_error load_lzma(wax_map_fn map, void *context, uint32_t address, const uint8_t *src,
                                uint32_t stored, uint32_t raw, uint8_t *work) {
    struct lzma_arena arena = {{lzma_alloc, lzma_free}, work + WAX_LZMA_DICTIONARY,
                               WAX_LZMA_WORK - WAX_LZMA_DICTIONARY, 0};
    CLzmaDec decoder;
    LzmaDec_CONSTRUCT(&decoder)
    if (LzmaDec_AllocateProbs(&decoder, src, 5, &arena.api) != SZ_OK)
        return WAX_E_RESOURCE_LIMIT;
    decoder.dic = work;
    decoder.dicBufSize = WAX_LZMA_DICTIONARY;
    LzmaDec_Init(&decoder);
    uint32_t in = 13u, out = 0;
    ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
    while (out < raw) {
        uint32_t run;
        uint8_t *dst = map(context, address + out, &run);
        if (run > raw - out)
            run = raw - out;
        SizeT written = run, read = stored - in;
        if (LzmaDec_DecodeToBuf(&decoder, dst, &written, src + in, &read,
                                run == raw - out ? LZMA_FINISH_END : LZMA_FINISH_ANY, &status) != SZ_OK)
            return WAX_E_FORMAT;
        in += (uint32_t)read;
        out += (uint32_t)written;
        if (!written && !read)
            return WAX_E_FORMAT; /* truncated */
    }
    /* Exactly raw bytes out, the whole input in. */
    if (in != stored || (status != LZMA_STATUS_FINISHED_WITH_MARK &&
                         status != LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK))
        return WAX_E_FORMAT;
    return WAX_OK;
}
