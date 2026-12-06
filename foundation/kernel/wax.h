#ifndef FOUNDATION_KERNEL_WAX_H
#define FOUNDATION_KERNEL_WAX_H
#include <stdint.h>

/* WAX loader core (doc/spec_WAX_v4.md, doc/spec_WAX_v3.md, doc/spec_WAX.md
 * "Protected executables", doc/spec_Foundation.md §5, §9.2). It validates a
 * user executable and, for v3 and v4, resolves its WAL graph, places the
 * images, plans the protection regions and binds the imports. It touches no
 * kernel state and no device, so it also builds and runs on the host
 * (foundation/tests/wax). */

/* Resource limits applied before any allocation (v3 §7 step 1). */
#define WAX_MAX_IMAGES 8u  /* executable + libraries per launch */
#define WAX_MAX_BLOCKS 32u /* per image */
#define WAX_MAX_DEPS 8u    /* dependencies per image */
#define WAX_REGIONS 8u     /* Extension P regions per context */
/* v4 only. */
#define WAX_MAX_SECTIONS 24u
#define WAX_MAX_EXPORTS 4096u
#define WAX_MAX_IMPORTS 2048u
#define WAX_MAX_RELOCS 0x10000u
#define WAX_MAX_INITS 256u          /* INIT or FINI entries of one image */
#define WAX_MAX_SEGMENT 0x10000000u /* memory_size of one segment */
#define WAX_LZMA_DICTIONARY 0x10000u
#define WAX_LZMA_WORK 0x20000u /* work area for LZMA segments (v4 §5.1) */

/* Logical error categories (v3 §7). The kernel maps them to FND_E_*. */
enum wax_error {
    WAX_OK,
    WAX_E_FORMAT,
    WAX_E_UNSUPPORTED,
    WAX_E_DEPENDENCY_MISSING,
    WAX_E_ABI_MISMATCH,
    WAX_E_DEPENDENCY_CONFLICT,
    WAX_E_DEPENDENCY_CYCLE,
    WAX_E_SYMBOL_MISSING,
    WAX_E_SYMBOL_MISMATCH,
    WAX_E_REGION_LIMIT,
    WAX_E_RESOURCE_LIMIT,
};

/* A v4 segment; mem is 0 for an absent DATA. */
struct wax_segment {
    uint32_t align, offset, stored, raw, mem, codec;
};

/* One parsed image. Offsets are file offsets unless noted. */
struct wax_image {
    const uint8_t *data;
    uint32_t size;
    uint32_t version; /* 2, 3 or 4 */
    uint32_t type;    /* 1 WAX, 2 WAL */
    uint32_t base;    /* WAX base_addr; 0 for a WAL */
    uint32_t origin;  /* runtime origin: base_addr, or the WAL's base B */
    uint32_t span;    /* reservation: highest block end - lowest address */
    uint32_t align;   /* largest block alignment */
    uint32_t entry_offset, stack_top, stack_size;
    uint32_t relocatable;                    /* WAX flag RELOCATABLE (§3.1) */
    uint32_t reloc_table, reloc_count;       /* 4-byte entries, link-time address | kind */
    uint32_t heap_hint;                      /* bytes of heap the program asks for, 0 = OS default */
    uint32_t block_count, block_table, block_entry_size;
    uint32_t dep_count, dep_table;
    uint32_t export_count, export_table;
    uint32_t import_count, import_table;
    uint32_t strings, string_size;
    uint32_t image_id, abi_major, abi_minor; /* string offsets are table-relative */
    const char *os_id;                       /* OS ABI (v3, v4) */
    uint32_t os_major, os_min_minor;
    /* v4: segments (TEXT, DATA), where they are placed, INIT/FINI tables. */
    struct wax_segment seg[2];
    uint32_t text_at, data_at;
    uint32_t init_table, init_count, fini_table, fini_count;
    uint8_t dep_image[WAX_MAX_DEPS];         /* launch index chosen for each dependency */
};

struct wax_region {
    uint32_t start, end, flags;
};

/* An installed library the loader may select as a dependency provider. */
struct wax_library {
    const void *data;
    uint32_t size;
};

/* What the OS supports and where the process may live. */
struct wax_target {
    const char *os_id;
    uint32_t os_major, os_minor;
    uint32_t window_start, window_end; /* all blocks, libraries and the stack */
    /* Where a relocatable executable (v3 §3.1) is to run: its lowest block
     * goes to load_base and its stack, which lies just below, moves with it.
     * 0 keeps the link address. Other executables always keep theirs. */
    uint32_t load_base; /* v4: where TEXT starts (page aligned), 0 for the default */
    /* WAX_LZMA_WORK bytes of 8-byte aligned memory the loader may use while
     * loading, or 0: LZMA segments are then unsupported. */
    void *work;
    uint32_t work_size;
};

struct wax_launch {
    uint32_t count;                         /* image[0] is the executable */
    struct wax_image image[WAX_MAX_IMAGES]; /* libraries in placement order */
    uint32_t entry, stack_top, stack_size;
    uint32_t top; /* end of the highest block: where the heap starts (§5.3) */
    uint32_t delta; /* load address minus link address of the executable (relocation) */
    uint32_t ugp;     /* R30 at entry: the executable's origin (v3) or DATA (v4) */
    uint32_t startup; /* R1 at entry: the v4 startup information, else 0 */
    void *work;       /* from the target */
    uint8_t order[WAX_MAX_IMAGES]; /* dependency post-order: dependencies first */
    uint32_t heap_hint; /* of the executable, 0 if it has none */
    uint32_t region_count;
    struct wax_region region[WAX_REGIONS]; /* [0] is the stack */
    /* Diagnostics for a failed plan: the requesting image (launch index or,
     * for a rejected library candidate, WAX_MAX_IMAGES), its dependency or
     * import index, and the symbol or library ID involved (NUL-terminated
     * inside its image, or 0). */
    uint32_t diag_image, diag_index;
    const char *diag_name;
};

/* Reads base_addr (0 for v4) of an executable after checking the magic and
 * version, so the caller can pick the window before wax_plan. */
enum wax_error wax_base_addr(const void *data, uint32_t size, uint32_t *base);

/* What the caller needs to choose where an executable goes before wax_plan:
 * the link-time range its blocks and stack reserve ([low, high), holes
 * included), whether it is relocatable (v3 §3.1), the stack it needs and the
 * heap it asks for. Validates the executable alone. */
struct wax_info {
    uint32_t base, low, high;
    uint32_t relocatable, stack_size, heap_hint;
};
enum wax_error wax_inspect(const void *data, uint32_t size, struct wax_info *info);

/* Validates the executable and every library it needs, selects providers,
 * places the libraries inside the window, plans the regions and checks every
 * import. Writes nothing outside *launch. */
enum wax_error wax_plan(struct wax_launch *launch, const void *data, uint32_t size,
                        const struct wax_library *libs, uint32_t lib_count,
                        const struct wax_target *target);

/* Moves a successful plan of a relocatable executable by shift bytes (a
 * multiple of every image's alignment): the plan is made once at a trial
 * address and then rebased onto the memory it is given. */
enum wax_error wax_rebase(struct wax_launch *launch, uint32_t shift);

/* Copies (v4: or expands) the blocks of a successful plan, zeroes their tails
 * and the stack, applies the relocations and binds the imports. Address a is
 * written at bias + a. A v4 image can still be refused here (FORMAT: a bad
 * compressed stream, addend or descriptor); the caller then releases the
 * memory, which may be partly written. */
enum wax_error wax_load(const struct wax_launch *launch, uintptr_t bias);

/* The same through a mapping, for an address space the loader cannot write
 * directly: map(context, a, &run) returns where process address a lives and
 * how many bytes from there are contiguous (at least 1). */
typedef uint8_t *(*wax_map_fn)(void *context, uint32_t address, uint32_t *run);
enum wax_error wax_load_mapped(const struct wax_launch *launch, wax_map_fn map, void *context);

#endif
