/* WAX/WAL v4 (doc/spec_WAX_v4.md), included at the end of wax.c.
 *
 * Every module's TEXT is packed into one RX range and every DATA into one RW
 * range (§10), so a launch takes three regions however many libraries it has.
 * What parse_v4 can check from the file it checks before anything is placed;
 * the addends and descriptors, which sit in (perhaps compressed) segment
 * bytes, are checked while loading. */

#define HEADER_V4 32u
#define SECTION_SIZE 24u
#define PAGE_V4 4096u
#define DEFAULT_BASE_V4 0x00100000u
#define STARTUP_V4 20u

#define RELOC4_TEXT 1u
#define RELOC4_DATA 2u
#define RELOC4_IMPORT 3u

#include "wax_codec.inc"

/* --- signatures (§11.4) --- */

static uint32_t sig4_type(const char *s) {
    static const char *const types[] = {"i8",  "u8",  "i16", "u16", "i32",   "u32",
                                        "i64", "u64", "f32", "f64", "fnptr", "ptr"};
    for (uint32_t i = 0; i < sizeof types / sizeof types[0]; ++i) {
        uint32_t n = prefix(s, types[i]);
        if (n)
            return n;
    }
    return 0;
}

static int is_signature4(const char *s) {
    uint32_t n;
    if (!s || !(n = prefix(s, "fn(")))
        return 0;
    s += n;
    if (*s != ')') {
        for (;;) {
            if (!(n = sig4_type(s)))
                return 0;
            s += n;
            if (*s != ',')
                break;
            ++s;
            if (prefix(s, "...")) {
                s += 3;
                break;
            }
        }
    }
    if (!(n = prefix(s, ")->")))
        return 0;
    s += n;
    if (!(n = sig4_type(s)) && !(n = prefix(s, "void")))
        return 0;
    return s[n] == 0;
}

/* --- parsing --- */

/* Whether DATA offset holds a function descriptor as far as the relocation
 * table says (§11.2): a TEXT word followed by a DATA word. */
static int has_descriptor(const struct wax_image *im, uint32_t offset) {
    if ((offset & 3u) || im->seg[1].mem < 8u || offset > im->seg[1].mem - 8u)
        return 0;
    uint32_t low = 0, high = im->reloc_count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2u;
        if (word(im, im->reloc_table + 8u * mid) < offset)
            low = mid + 1u;
        else
            high = mid;
    }
    if (low + 1u >= im->reloc_count)
        return 0;
    uint32_t e = im->reloc_table + 8u * low;
    return word(im, e) == offset && word(im, e + 4) == RELOC4_TEXT && word(im, e + 8) == offset + 4u &&
           word(im, e + 12) == RELOC4_DATA;
}

/* The LZMA-Alone header of a codec 2 payload (§5.1). */
static int lzma_header_ok(const uint8_t *p, uint32_t stored, uint32_t raw) {
    if (stored < 13u || p[0] >= 225u)
        return 0;
    uint32_t dictionary = (uint32_t)p[1] | (uint32_t)p[2] << 8 | (uint32_t)p[3] << 16 | (uint32_t)p[4] << 24;
    uint32_t size = (uint32_t)p[5] | (uint32_t)p[6] << 8 | (uint32_t)p[7] << 16 | (uint32_t)p[8] << 24;
    return dictionary <= WAX_LZMA_DICTIONARY && size == raw && !(p[9] | p[10] | p[11] | p[12]) &&
           p[0] % 9u + p[0] / 9u % 5u <= 4u;
}

static enum wax_error parse_segment(struct wax_image *im, uint32_t entry, uint32_t index, struct spans *spans) {
    const uint8_t *e = im->data + entry;
    struct wax_segment *s = &im->seg[index];
    s->align = rd32(e + 4);
    s->offset = rd32(e + 8);
    s->stored = rd32(e + 12);
    s->raw = rd32(e + 16);
    s->mem = rd32(e + 20);
    s->codec = rd32(e + 24);
    if (rd32(e) != index + 1u || rd32(e + 28)) /* TEXT, then DATA */
        return WAX_E_FORMAT;
    if (s->codec > 2u)
        return WAX_E_UNSUPPORTED;
    if (s->align < 4u || s->align > PAGE_V4 || (s->align & (s->align - 1u)) || !s->mem || s->raw > s->mem)
        return WAX_E_FORMAT;
    if (s->mem > WAX_MAX_SEGMENT)
        return WAX_E_RESOURCE_LIMIT;
    if (!s->raw)
        return s->offset || s->stored || s->codec ? WAX_E_FORMAT : WAX_OK;
    if (s->codec ? !s->stored || s->stored >= s->raw : s->stored != s->raw)
        return WAX_E_FORMAT;
    if (!s->offset || (s->offset & 3u) || !add_span(spans, s->offset, s->stored, im->size))
        return WAX_E_FORMAT;
    if (s->codec == 2u && !lzma_header_ok(im->data + s->offset, s->stored, s->raw))
        return WAX_E_FORMAT;
    return WAX_OK;
}

/* (dependency, name) of import entry a sorts after that of entry b. */
static int import_after(const struct wax_image *im, uint32_t a, uint32_t b) {
    uint32_t x = word(im, a), y = word(im, b);
    if (x != y)
        return x > y;
    return str_cmp(str(im, word(im, a + 4)), str(im, word(im, b + 4))) > 0;
}

static enum wax_error parse_v4(struct wax_image *im) {
    static const uint8_t entry_size[12] = {0, 48, 1, 32, 16, 24, 24, 8, 4, 4, 1, 1};
    const uint8_t *d = im->data;
    uint32_t size = im->size;
    struct spans spans;
    if (size < HEADER_V4)
        return WAX_E_FORMAT;
    uint32_t type = rd16(d + 6);
    if (rd16(d + 8) != 1u || type < TYPE_WAX || type > TYPE_WAL || rd16(d + 10) || word(im, 20) != 2u)
        return WAX_E_UNSUPPORTED; /* arch, type, flags, call_abi */
    if (word(im, 12) != HEADER_V4 || word(im, 16) != size)
        return WAX_E_FORMAT;
    uint32_t count = word(im, 24), table = word(im, 28);
    if (!count || table < HEADER_V4)
        return WAX_E_FORMAT;
    if (count > WAX_MAX_SECTIONS)
        return WAX_E_RESOURCE_LIMIT;
    spans.count = 0;
    if (!add_span(&spans, 0, HEADER_V4, size) || !add_table(&spans, table, count, SECTION_SIZE, size))
        return WAX_E_FORMAT;

    /* The section table (§3): ascending types, known ones as listed. */
    uint32_t offset[12], n[12], previous = 0;
    for (uint32_t i = 0; i < 12u; ++i)
        offset[i] = n[i] = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = d + table + SECTION_SIZE * i;
        uint32_t t = rd32(e), flags = rd32(e + 4), at = rd32(e + 8), len = rd32(e + 12);
        uint32_t each = rd32(e + 16), items = rd32(e + 20);
        if (t <= previous || (flags & ~1u) || (at & 3u) || !len || !each || len / each != items || len % each ||
            !add_span(&spans, at, len, size))
            return WAX_E_FORMAT;
        previous = t;
        if (t < 12u) {
            if (each != entry_size[t] || flags != (t < 10u))
                return WAX_E_FORMAT;
            offset[t] = at;
            n[t] = items;
        } else if (flags) {
            return WAX_E_UNSUPPORTED;
        }
    }
    if (n[1] != 1u || !n[2] || !n[3] || n[3] > 2u)
        return WAX_E_FORMAT; /* INFO, STRINGS, SEGMENTS */
    if (n[4] > WAX_MAX_DEPS || n[5] > WAX_MAX_EXPORTS || n[6] > WAX_MAX_IMPORTS || n[7] > WAX_MAX_RELOCS ||
        n[8] > WAX_MAX_INITS || n[9] > WAX_MAX_INITS)
        return WAX_E_RESOURCE_LIMIT;
    im->type = type;
    im->strings = offset[2];
    im->string_size = n[2];
    im->dep_table = offset[4], im->dep_count = n[4];
    im->export_table = offset[5], im->export_count = n[5];
    im->import_table = offset[6], im->import_count = n[6];
    im->reloc_table = offset[7], im->reloc_count = n[7];
    im->init_table = offset[8], im->init_count = n[8];
    im->fini_table = offset[9], im->fini_count = n[9];

    for (uint32_t i = 0; i < n[3]; ++i) {
        enum wax_error error = parse_segment(im, offset[3] + 32u * i, i, &spans);
        if (error != WAX_OK)
            return error;
    }
    if (!spans_ok(&spans, d, size, 1) || (im->seg[0].mem & 3u))
        return WAX_E_FORMAT;
    im->align = im->seg[0].align > im->seg[1].align ? im->seg[0].align : im->seg[1].align;

    /* Strings and INFO (§4). */
    const uint8_t *strings = d + im->strings;
    if (strings[0] || strings[im->string_size - 1u])
        return WAX_E_FORMAT;
    for (uint32_t i = 0; i < im->string_size; ++i) {
        if (strings[i] & 0x80u)
            return WAX_E_FORMAT;
    }
    uint32_t info = offset[1];
    im->image_id = word(im, info);
    im->abi_major = word(im, info + 4);
    im->abi_minor = word(im, info + 8);
    im->os_id = str(im, word(im, info + 12));
    im->os_major = word(im, info + 16);
    im->os_min_minor = word(im, info + 20);
    im->entry_offset = word(im, info + 24);
    im->stack_size = word(im, info + 28);
    im->heap_hint = word(im, info + 32);
    const char *own_id = str(im, im->image_id);
    if (!is_id(own_id) || !is_id(im->os_id) || !im->abi_major || !im->os_major || word(im, info + 36) ||
        word(im, info + 40) || word(im, info + 44))
        return WAX_E_FORMAT;
    if (type == TYPE_WAX) {
        if (!im->stack_size || (im->stack_size & 7u) || (im->heap_hint & 7u) || (im->entry_offset & 3u) ||
            im->seg[0].raw < 4u || im->entry_offset > im->seg[0].raw - 4u || im->export_count)
            return WAX_E_FORMAT;
        if (im->stack_size > WAX_MAX_SEGMENT || im->heap_hint > WAX_MAX_SEGMENT)
            return WAX_E_RESOURCE_LIMIT;
        im->relocatable = 1;
    } else if (im->entry_offset || im->stack_size || im->heap_hint || !im->export_count) {
        return WAX_E_FORMAT;
    }

    /* Dependencies (§6.1). */
    for (uint32_t i = 0; i < im->dep_count; ++i) {
        uint32_t e = im->dep_table + 16u * i;
        const char *id = str(im, word(im, e));
        if (!is_id(id) || !word(im, e + 4) || word(im, e + 12) || str_eq(id, own_id))
            return WAX_E_FORMAT;
        for (uint32_t j = 0; j < i; ++j) {
            if (str_eq(id, str(im, word(im, im->dep_table + 16u * j))))
                return WAX_E_FORMAT;
        }
    }

    /* Imports (§7): unique (dependency, name), every dependency used. Entries
     * written in order are compared once; others against all before them. */
    uint32_t used = 0, highest = 0;
    for (uint32_t i = 0; i < im->import_count; ++i) {
        uint32_t e = im->import_table + 24u * i;
        uint32_t dep = word(im, e), kind = word(im, e + 8), len = word(im, e + 12), signature = word(im, e + 16);
        if (dep >= im->dep_count || !is_symbol(str(im, word(im, e + 4))) || (word(im, e + 20) & ~1u))
            return WAX_E_FORMAT;
        if (kind == KIND_FUNCTION ? len || !is_signature4(str(im, signature))
                                  : kind != KIND_OBJECT || signature || !len)
            return WAX_E_FORMAT;
        used |= 1u << dep;
        if (!i || import_after(im, e, highest)) {
            highest = e;
            continue;
        }
        for (uint32_t j = 0; j < i; ++j) {
            uint32_t f = im->import_table + 24u * j;
            if (word(im, f) == dep && str_eq(str(im, word(im, e + 4)), str(im, word(im, f + 4))))
                return WAX_E_FORMAT;
        }
    }
    if (used != (1u << im->dep_count) - 1u)
        return WAX_E_FORMAT;

    /* Relocations (§8): ascending words of DATA; every import is used. */
    uint32_t seen[(WAX_MAX_IMPORTS + 31u) / 32u];
    for (uint32_t i = 0; i < (im->import_count + 31u) / 32u; ++i)
        seen[i] = 0;
    uint32_t last = 0, data_size = im->seg[1].mem;
    for (uint32_t i = 0; i < im->reloc_count; ++i) {
        uint32_t e = im->reloc_table + 8u * i, at = word(im, e), what = word(im, e + 4);
        uint32_t kind = what & 0xFFu, index = what >> 8;
        if ((at & 3u) || data_size < 4u || at > data_size - 4u || (i && at <= last))
            return WAX_E_FORMAT;
        last = at;
        if (kind == RELOC4_IMPORT) {
            if (index >= im->import_count)
                return WAX_E_FORMAT;
            seen[index / 32u] |= 1u << (index % 32u);
        } else if ((kind != RELOC4_TEXT && kind != RELOC4_DATA) || index) {
            return WAX_E_FORMAT;
        }
    }
    for (uint32_t i = 0; i < im->import_count; ++i) {
        if (!(seen[i / 32u] & 1u << (i % 32u)))
            return WAX_E_FORMAT;
    }

    /* Exports (§6.2): sorted by name; a function is a descriptor. */
    const char *name_before = 0;
    for (uint32_t i = 0; i < im->export_count; ++i) {
        uint32_t e = im->export_table + 24u * i;
        const char *name = str(im, word(im, e));
        uint32_t kind = word(im, e + 4), segment = word(im, e + 8), value = word(im, e + 12);
        uint32_t len = word(im, e + 16), signature = word(im, e + 20);
        if (!is_symbol(name) || (name_before && str_cmp(name_before, name) >= 0))
            return WAX_E_FORMAT;
        name_before = name;
        if (kind == KIND_FUNCTION) {
            if (segment != 2u || len != 8u || !is_signature4(str(im, signature)) || !has_descriptor(im, value))
                return WAX_E_FORMAT;
        } else if (kind != KIND_OBJECT || segment < 1u || segment > 2u || signature || !len ||
                   len > im->seg[segment - 1u].mem || value > im->seg[segment - 1u].mem - len) {
            return WAX_E_FORMAT;
        }
    }

    /* INIT and FINI (§9). */
    for (uint32_t i = 0; i < im->init_count; ++i) {
        if (!has_descriptor(im, word(im, im->init_table + 4u * i)))
            return WAX_E_FORMAT;
    }
    for (uint32_t i = 0; i < im->fini_count; ++i) {
        if (!has_descriptor(im, word(im, im->fini_table + 4u * i)))
            return WAX_E_FORMAT;
    }
    return WAX_OK;
}

/* may_provide for a v4 WAL: its INFO section names id at this major. */
static int may_provide4(const struct wax_library *lib, const char *id, uint32_t major) {
    const uint8_t *d = lib->data;
    if (!d || lib->size < HEADER_V4 || rd16(d + 4) != 4u || rd16(d + 6) != TYPE_WAL)
        return 0;
    uint32_t count = rd32(d + 24), table = rd32(d + 28);
    if (count > WAX_MAX_SECTIONS || table > lib->size || count * SECTION_SIZE > lib->size - table)
        return 0;
    uint32_t info = 0, strings = 0, size = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = d + table + SECTION_SIZE * i;
        uint32_t t = rd32(e), at = rd32(e + 8), len = rd32(e + 12);
        if (at > lib->size || len > lib->size - at)
            return 0;
        if (t == 1u && len >= 48u)
            info = at;
        if (t == 2u)
            strings = at, size = len;
    }
    if (!info || !strings || rd32(d + info + 4) != major)
        return 0;
    for (uint32_t i = rd32(d + info); i < size; ++i) {
        if (d[strings + i] != (uint8_t)*id)
            return 0;
        if (!*id++)
            return 1;
    }
    return 0;
}

/* --- placement (§10) --- */

/* Aligns *at, records it in *start and takes len bytes below end. */
static int take(uint32_t *at, uint32_t align, uint32_t len, uint32_t end, uint32_t *start) {
    uint32_t aligned = (*at + align - 1u) & ~(align - 1u);
    if (aligned < *at || aligned > end || len > end - aligned)
        return 0;
    *start = aligned;
    *at = aligned + len;
    return 1;
}

static enum wax_error place4(struct wax_launch *launch, const struct resolver *r) {
    const struct wax_target *t = r->target;
    struct wax_image *exe = &launch->image[0];
    uint32_t end = t->window_end < CPU_RESERVED ? t->window_end : CPU_RESERVED;
    uint32_t inits = 0, finis = 0;
    for (uint32_t i = 0; i < launch->count; ++i) {
        const struct wax_image *im = &launch->image[i];
        inits += im->init_count;
        finis += im->fini_count;
        if ((im->seg[0].codec == 2u || im->seg[1].codec == 2u) && !launch->work)
            return fail(launch, WAX_E_UNSUPPORTED, i, 0, 0);
    }
    /* TEXT starts at the load base; the stack lies just below it. */
    uint32_t base = t->load_base;
    if (!base) {
        if (t->window_start > end || exe->stack_size > end - t->window_start)
            return fail(launch, WAX_E_FORMAT, 0, 0, 0);
        base = (t->window_start + exe->stack_size + PAGE_V4 - 1u) & ~(PAGE_V4 - 1u);
        if (base < DEFAULT_BASE_V4)
            base = DEFAULT_BASE_V4;
    }
    if ((base & (PAGE_V4 - 1u)) || base < exe->stack_size || base - exe->stack_size < t->window_start ||
        base > end)
        return fail(launch, WAX_E_FORMAT, 0, 0, 0);
    uint32_t at = base;
    for (uint32_t o = 0; o < launch->count; ++o) {
        struct wax_image *im = &launch->image[launch->order[o]];
        if (!take(&at, im->seg[0].align, im->seg[0].mem, end, &im->text_at))
            return fail(launch, WAX_E_FORMAT, launch->order[o], 0, 0);
    }
    uint32_t text_end = at, data_start;
    if (!take(&at, PAGE_V4, 0, end, &data_start))
        return fail(launch, WAX_E_FORMAT, 0, 0, 0);
    for (uint32_t o = 0; o < launch->count; ++o) {
        struct wax_image *im = &launch->image[launch->order[o]];
        im->data_at = data_start;
        if (im->seg[1].mem && !take(&at, im->seg[1].align, im->seg[1].mem, end, &im->data_at))
            return fail(launch, WAX_E_FORMAT, launch->order[o], 0, 0);
    }
    uint32_t startup, top;
    if (!take(&at, 4u, STARTUP_V4 + 4u * (inits + finis), end, &startup) || !take(&at, 8u, 0, end, &top))
        return fail(launch, WAX_E_FORMAT, 0, 0, 0);
    exe->align = PAGE_V4; /* wax_rebase moves by pages */
    launch->region[0] = (struct wax_region){base - exe->stack_size, base, PERM_RW};
    launch->region[1] = (struct wax_region){base, text_end, PERM_RX};
    launch->region[2] = (struct wax_region){data_start, top, PERM_RW};
    launch->region_count = 3;
    launch->entry = exe->text_at + exe->entry_offset;
    launch->stack_top = base;
    launch->stack_size = exe->stack_size;
    launch->top = top;
    launch->ugp = exe->data_at;
    launch->startup = startup;
    launch->delta = 0;
    return WAX_OK;
}

/* --- loading (§13 step 5) --- */

static void put_word_at(wax_map_fn map, void *context, uint32_t address, uint32_t value) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    uint32_t run;
    *(volatile uint32_t *)map(context, address, &run) = value;
#else
    put32(map, context, address, value);
#endif
}

static enum wax_error load_segment(const struct wax_launch *launch, const struct wax_image *im,
                                   const struct wax_segment *s, uint32_t at, wax_map_fn map, void *context) {
    const uint8_t *src = im->data + s->offset;
    enum wax_error error = WAX_OK;
    if (s->codec == 0)
        put_bytes(map, context, at, src, s->raw);
    else if (s->codec == 1u)
        error = load_rle(map, context, at, src, s->stored, s->raw);
    else
        error = load_lzma(map, context, at, src, s->stored, s->raw, launch->work);
    put_zeros(map, context, at + s->raw, s->mem - s->raw);
    return error;
}

/* The value the relocations of import k of image i add their addend to. */
static uint32_t import_value(const struct wax_launch *launch, const struct wax_image *im, uint32_t k) {
    uint32_t e = im->import_table + 24u * k;
    const struct wax_image *provider = &launch->image[im->dep_image[word(im, e)]];
    uint32_t x = find_export(provider, str(im, word(im, e + 4)));
    if (!x)
        return 0; /* a weak import nobody provides (check_imports) */
    return (word(provider, x + 8) == 1u ? provider->text_at : provider->data_at) + word(provider, x + 12);
}

static enum wax_error relocate4(const struct wax_launch *launch, const struct wax_image *im,
                                wax_map_fn map, void *context) {
    for (uint32_t i = 0; i < im->reloc_count; ++i) {
        uint32_t e = im->reloc_table + 8u * i, at = im->data_at + word(im, e), what = word(im, e + 4);
        uint32_t kind = what & 0xFFu, addend = get32(map, context, at), value;
        if (kind == RELOC4_TEXT) {
            if (addend > im->seg[0].mem)
                return WAX_E_FORMAT;
            value = im->text_at + addend;
        } else if (kind == RELOC4_DATA) {
            if (addend > im->seg[1].mem)
                return WAX_E_FORMAT;
            value = im->data_at + addend;
        } else {
            uint32_t k = what >> 8;
            value = import_value(launch, im, k);
            if (word(im, im->import_table + 24u * k + 8u) == KIND_FUNCTION && addend)
                return WAX_E_FORMAT;
            if (value) /* a missing weak import stays 0, whatever the addend */
                value += addend;
        }
        put_word_at(map, context, at, value);
    }
    return WAX_OK;
}

/* The addends of a descriptor before relocation: an instruction of TEXT's
 * initialized bytes, and DATA itself. */
static int descriptor_ok(const struct wax_image *im, uint32_t offset, wax_map_fn map, void *context) {
    uint32_t code = get32(map, context, im->data_at + offset);
    return !(code & 3u) && im->seg[0].raw >= 4u && code <= im->seg[0].raw - 4u &&
           !get32(map, context, im->data_at + offset + 4u);
}

static int descriptors_ok(const struct wax_image *im, wax_map_fn map, void *context) {
    for (uint32_t i = 0; i < im->export_count; ++i) {
        uint32_t e = im->export_table + 24u * i;
        if (word(im, e + 4) == KIND_FUNCTION && !descriptor_ok(im, word(im, e + 12), map, context))
            return 0;
    }
    for (uint32_t i = 0; i < im->init_count; ++i) {
        if (!descriptor_ok(im, word(im, im->init_table + 4u * i), map, context))
            return 0;
    }
    for (uint32_t i = 0; i < im->fini_count; ++i) {
        if (!descriptor_ok(im, word(im, im->fini_table + 4u * i), map, context))
            return 0;
    }
    return 1;
}

/* Loads one kind of segment of every image in placement order and zeroes all
 * else of the region: alignment gaps and, for DATA, the startup information. */
static enum wax_error load_region(const struct wax_launch *launch, uint32_t kind, wax_map_fn map,
                                  void *context) {
    const struct wax_region *region = &launch->region[kind + 1u];
    uint32_t at = region->start;
    for (uint32_t o = 0; o < launch->count; ++o) {
        const struct wax_image *im = &launch->image[launch->order[o]];
        const struct wax_segment *s = &im->seg[kind];
        uint32_t start = kind ? im->data_at : im->text_at;
        if (!s->mem)
            continue;
        put_zeros(map, context, at, start - at);
        enum wax_error error = load_segment(launch, im, s, start, map, context);
        if (error != WAX_OK)
            return error;
        at = start + s->mem;
    }
    put_zeros(map, context, at, region->end - at);
    return WAX_OK;
}

static enum wax_error load4(const struct wax_launch *launch, wax_map_fn map, void *context) {
    enum wax_error error;
    put_zeros(map, context, launch->stack_top - launch->stack_size, launch->stack_size);
    if ((error = load_region(launch, 0, map, context)) != WAX_OK ||
        (error = load_region(launch, 1, map, context)) != WAX_OK)
        return error;
    uint32_t inits = 0, finis = 0;
    for (uint32_t i = 0; i < launch->count; ++i) {
        const struct wax_image *im = &launch->image[i];
        inits += im->init_count;
        finis += im->fini_count;
        if (!descriptors_ok(im, map, context))
            return WAX_E_FORMAT;
        if ((error = relocate4(launch, im, map, context)) != WAX_OK)
            return error;
    }
    /* §9: {size, init_count, init, fini_count, fini}, then the two arrays:
     * initialization in dependency order, finalization with modules reversed. */
    uint32_t info = launch->startup, init = info + STARTUP_V4, fini = init + 4u * inits;
    put32(map, context, info, STARTUP_V4);
    put32(map, context, info + 4u, inits);
    put32(map, context, info + 8u, init);
    put32(map, context, info + 12u, finis);
    put32(map, context, info + 16u, fini);
    for (uint32_t o = 0; o < launch->count; ++o) {
        const struct wax_image *im = &launch->image[launch->order[o]];
        for (uint32_t i = 0; i < im->init_count; ++i, init += 4u)
            put32(map, context, init, im->data_at + word(im, im->init_table + 4u * i));
    }
    for (uint32_t o = launch->count; o--;) {
        const struct wax_image *im = &launch->image[launch->order[o]];
        for (uint32_t i = 0; i < im->fini_count; ++i, fini += 4u)
            put32(map, context, fini, im->data_at + word(im, im->fini_table + 4u * i));
    }
    return WAX_OK;
}
