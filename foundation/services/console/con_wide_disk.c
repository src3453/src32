/* Lazy loader of the whole BMP wide font (see con_wide.h). CON_WIDE_FILE is made by
 * boot/wide_font.py: "UFB1", the block count (64), per block a big-endian offset and size,
 * then one LZMA-Alone stream per block of CON_WIDE_BLOCK_UNITS glyphs (size 0: blank). A
 * block is decoded straight into its place in the wide font area. */
#include <foundation/api.h>
#include <foundation/fnd.h>
#include "con_wide.h"
#include "LzmaDec.h"

#define BLOCKS 64u
#define BLOCK_BYTES (CON_WIDE_BLOCK_UNITS * 32u)
#define TABLE_BYTES (8u + 8u * BLOCKS)
#define MAX_STREAM 0x9000u /* larger than any compressed block (the largest is about 20 KB) */

enum { UNKNOWN, LOADED, BAD };

static uint8_t state[BLOCKS];
static fnd_handle file;
static uint32_t table[2u * BLOCKS]; /* offset, size */
static uint8_t stream[MAX_STREAM];
static uint8_t arena[1u << 14]; /* probabilities: (1846 + (768 << 1)) * 2 bytes */
static uint32_t arena_used;

static void *arena_alloc(ISzAllocPtr api, size_t size) {
    (void)api;
    uint32_t aligned = ((uint32_t)size + 7u) & ~7u;
    if (size > sizeof arena || aligned > sizeof arena - arena_used)
        return 0;
    void *p = arena + arena_used;
    arena_used += aligned;
    return p;
}

static void arena_free(ISzAllocPtr api, void *address) { (void)api; (void)address; }

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Reads `len` bytes at `offset` of the file. */
static int read_at(uint32_t offset, void *buffer, uint32_t len) {
    uint32_t args[4] = {FND_SEEK_SET, 0, offset, 0};
    if (fnd_call(file, FND_ST_SEEK, args, 0, 0, 0, 0, 0) != FND_OK)
        return 0;
    for (uint32_t done = 0, got; done < len; done += got) {
        if (fnd_read(file, (uint8_t *)buffer + done, len - done, &got) != FND_OK || !got)
            return 0;
    }
    return 1;
}

/* Opens the file and reads its table; a failure leaves `file` 0 so that the next call retries. */
static int open_file(void) {
    static uint8_t head[TABLE_BYTES];
    if (file)
        return 1;
    if (!fnd_fs() || fnd_file_open(CON_WIDE_FILE, FND_OPEN_READ, 0, &file) != FND_OK) {
        file = 0;
        return 0;
    }
    if (!read_at(0, head, sizeof head) || be32(head) != 0x55464231u /* "UFB1" */ ||
        be32(head + 4) != BLOCKS) {
        fnd_close(file);
        file = 0;
        return 0;
    }
    for (uint32_t i = 0; i < 2u * BLOCKS; ++i)
        table[i] = be32(head + 8u + 4u * i);
    return 1;
}

int con_wide_load_block(uint32_t block) {
    if (block >= BLOCKS || state[block] == BAD)
        return 0;
    if (state[block] == LOADED)
        return 1;
    if (!open_file())
        return 0;
    uint32_t offset = table[2u * block], size = table[2u * block + 1u];
    if (!size) { /* blank: the area keeps whatever the built-in glyphs wrote */
        state[block] = LOADED;
        return 1;
    }
    state[block] = BAD;
    if (size <= 13u || size > MAX_STREAM || !read_at(offset, stream, size))
        return 0;
    uint32_t length = stream[5] | stream[6] << 8 | stream[7] << 16 | (uint32_t)stream[8] << 24;
    if (length != BLOCK_BYTES)
        return 0;
    ISzAlloc alloc = {arena_alloc, arena_free};
    SizeT out = BLOCK_BYTES, in = size - 13u;
    ELzmaStatus status;
    arena_used = 0;
    uint8_t *dest = (uint8_t *)(uintptr_t)(CON_WIDE_VRAM + CON_WIDE_FONT_BASE + block * BLOCK_BYTES);
    if (LzmaDecode(dest, &out, stream + 13, &in, stream, 5, LZMA_FINISH_ANY, &status, &alloc) != SZ_OK ||
        out != BLOCK_BYTES)
        return 0;
    state[block] = LOADED;
    return 1;
}
