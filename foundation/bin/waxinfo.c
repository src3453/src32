/* waxinfo [-ahlSdsrmDx] path... : show the structure of WAX/WAL files, like
 * readelf (doc/spec_Foundation_shell.md section 10.3). Reads WAX v2
 * (doc/spec_WAX.md), v3 (doc/spec_WAX_v3.md) and v4 (doc/spec_WAX_v4.md).
 *
 * The file is not read whole: a first pass reads the header, a second the
 * block or section table, and a third every table the options need, each
 * pass stopping after the last byte it wants. Payloads are never read, so a
 * large library costs no more memory than its tables. Every offset, count
 * and string is checked against what was read; a malformed field is shown
 * as such instead of being trusted. This is a viewer, not a loader: it does
 * not reject what the kernel would reject.
 *
 * -D and -x are the exceptions to "payloads are never read": they read one
 * block or segment at a time to disassemble code (the listing of /bin/disasm)
 * or to dump bytes (the format of /bin/hexdump). */
#include "cmd.h"
#include "disasm_core.h"
#include "hexdump_core.h"

/* Keep the many output calls as calls: inlined, they make the image several
 * times larger (llvm-src32 expands each one). */
#define NOINLINE __attribute__((noinline))

#define OPT_HEADER 0x01u
#define OPT_SEGMENTS 0x02u
#define OPT_SECTIONS 0x04u
#define OPT_DEPENDS 0x08u
#define OPT_SYMBOLS 0x10u
#define OPT_RELOCS 0x20u
#define OPT_METADATA 0x40u
#define OPT_ALL 0x7Fu /* -a: the structure; -D and -x are asked for by name */
#define OPT_DISASM 0x80u
#define OPT_DUMP 0x100u
#define MAX_PAYLOAD 0x00200000u /* the largest block -D and -x show */
#define OPT_DEFAULT (OPT_HEADER | OPT_SEGMENTS | OPT_DEPENDS)

#define MAX_RANGES 16u
#define MAX_TABLE 0x00100000u /* refuse to allocate a table larger than 1 MiB */
#define V4_MAX_SECTIONS 64u
#define USAGE "waxinfo [-ahlSdsrmDx] path..."

/* ---- buffered STDOUT ---- */

static char output[FND_IPC_MAX_DATA];
static uint32_t output_len;

static NOINLINE void flush(void) {
    if (output_len) (void)fnd_write(fnd_std_out(), output, output_len, 0);
    output_len = 0;
}
static NOINLINE void out_char(char c) {
    if (output_len == sizeof output) flush();
    output[output_len++] = c;
}
static NOINLINE void out(const char *s) {
    while (*s) out_char(*s++);
}
/* The text sinks of the listing and dump writers. */
static void dis_puts(const char *s) { out(s); }
static void hd_puts(const char *s) { out(s); }
static NOINLINE void out_hex(uint32_t value, uint32_t digits) {
    out("0x");
    for (uint32_t i = 0; i < digits; ++i)
        out_char("0123456789ABCDEF"[(value >> ((digits - 1u - i) * 4u)) & 15u]);
}
static NOINLINE void out_hex8(uint32_t value) { out_hex(value, 8); }
static uint32_t dec_len(uint32_t value) {
    uint32_t n = 1;
    while (value >= 10u) value /= 10u, ++n;
    return n;
}
static NOINLINE void out_dec(uint32_t value) {
    char text[10];
    uint32_t n = 0;
    do { text[n++] = (char)('0' + value % 10u); value /= 10u; } while (value);
    while (n) out_char(text[--n]);
}
static NOINLINE void out_dec_w(uint32_t value, uint32_t width) { /* right-aligned */
    for (uint32_t n = dec_len(value); n < width; ++n) out_char(' ');
    out_dec(value);
}
static NOINLINE void out_pad(const char *s, uint32_t width) { /* left-aligned */
    uint32_t n = cmd_len(s);
    out(s);
    while (n++ < width) out_char(' ');
}
static void out_count(const char *title, uint32_t count) {
    out("\n"); out(title); out(" ("); out_dec(count); out("):\n");
}

/* ---- reading ---- */

struct range { uint32_t offset, size; uint8_t *dst; };

static uint8_t chunk[FND_IPC_MAX_DATA];

/* One sequential pass over the file that copies every range into its buffer.
 * Ranges may be in any order and may overlap. Returns FND_E_FORMAT if the file
 * ends before a range does. */
static fnd_status fetch(const char *path, const struct range *r, uint32_t n) {
    uint32_t end = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (r[i].size && r[i].offset + r[i].size > end) end = r[i].offset + r[i].size;
    if (!end) return FND_OK;
    fnd_handle h;
    fnd_status status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    if (status != FND_OK) return status;
    uint32_t pos = 0;
    while (pos < end) {
        uint32_t want = end - pos < sizeof chunk ? end - pos : sizeof chunk, got = 0;
        status = fnd_read(h, chunk, want, &got);
        if (status != FND_OK) break;
        if (got == 0) { status = FND_E_FORMAT; break; }
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t lo = r[i].offset > pos ? r[i].offset : pos;
            uint32_t hi = r[i].offset + r[i].size < pos + got ? r[i].offset + r[i].size : pos + got;
            for (uint32_t at = lo; at < hi; ++at) r[i].dst[at - r[i].offset] = chunk[at - pos];
        }
        pos += got;
    }
    fnd_close(h);
    return status;
}

static NOINLINE uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static NOINLINE uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* A table to read: at file `offset`, `count` entries of `entry` bytes. */
struct table {
    uint32_t offset, count, entry, size;
    uint8_t *data;   /* null when absent or unreadable */
    const char *bad; /* why it was not read, or 0 */
};

static uint32_t file_size;
static uint32_t range_count;
static struct range ranges[MAX_RANGES];

/* Checks the table against the file and queues it for the next fetch. */
static void want(struct table *t, uint32_t offset, uint32_t count, uint32_t entry) {
    t->offset = offset; t->count = count; t->entry = entry; t->data = 0; t->bad = 0; t->size = 0;
    if (!count) return;
    if (!entry || count > 0xFFFFFFFFu / entry) { t->bad = "size overflows"; return; }
    t->size = count * entry;
    if (offset > file_size || t->size > file_size - offset) { t->bad = "outside the file"; return; }
    if (t->size > MAX_TABLE) { t->bad = "too large to show"; return; }
    if (range_count == MAX_RANGES) { t->bad = "too many tables"; return; }
    t->data = fnd_mem_alloc(t->size);
    if (!t->data) { t->bad = "out of memory"; return; }
    ranges[range_count].offset = offset;
    ranges[range_count].size = t->size;
    ranges[range_count].dst = t->data;
    ++range_count;
}
static void release(struct table *t) {
    if (t->data) fnd_mem_free(t->data);
    t->data = 0;
}
static NOINLINE uint32_t word(const struct table *t, uint32_t index, uint32_t w) {
    return be32(t->data + index * t->entry + w * 4u);
}
/* Prints why a table could not be shown; returns 1 if it can be. */
static int usable(const struct table *t) {
    if (t->data) return 1;
    if (t->bad) { out("  (table at "); out_hex8(t->offset); out(": "); out(t->bad); out(")\n"); }
    return 0;
}

/* ---- payloads (-D, -x) ---- */

/* Shows one block or segment: the instructions of a code one for -D, the bytes
 * for -x. `address` is where the bytes are loaded (0 for v4, which is position
 * independent). Reads only this payload; a compressed one is not expanded. */
static void show_payload(const char *path, uint32_t opts, const char *what, uint32_t index,
                         uint32_t offset, uint32_t size, uint32_t address, int code, uint32_t codec) {
    int disassemble = (opts & OPT_DISASM) && code, dump = (opts & OPT_DUMP) != 0;
    if (!disassemble && !dump) return;
    out("\n"); out(what); out(" #"); out_dec(index); out(" at "); out_hex8(address);
    out(" ("); out_dec(size); out(" bytes):\n");
    if (codec) { out("  (compressed: not shown)\n"); return; }
    if (!size) return;
    if (offset > file_size || size > file_size - offset) { out("  (outside the file)\n"); return; }
    if (size > MAX_PAYLOAD) { out("  (too large to show)\n"); return; }
    uint8_t *bytes = fnd_mem_alloc(size);
    uint8_t *marks = disassemble ? fnd_mem_alloc(size) : 0;
    struct range r = {offset, size, bytes};
    fnd_status status = bytes && (!disassemble || marks) ? fetch(path, &r, 1) : FND_E_NO_MEMORY;
    if (status != FND_OK) {
        out("  ("); out(status == FND_E_NO_MEMORY ? "out of memory" : "unreadable"); out(")\n");
    } else {
        if (dump) { if (disassemble) out("Hex dump:\n"); hd_dump(bytes, size, address); }
        if (disassemble) { if (dump) out("Disassembly:\n"); dis_code(bytes, size, address, marks, 1); }
    }
    if (bytes) fnd_mem_free(bytes);
    if (marks) fnd_mem_free(marks);
}

/* ---- strings (v3 section 2.1) ---- */

static struct table strings;

/* Prints the string at `offset`, or a marker if it is absent or malformed. */
static NOINLINE void out_str(uint32_t offset) {
    if (!offset) { out("-"); return; }
    const uint8_t *s = strings.data;
    if (!s || offset >= strings.size || s[offset - 1u] != 0) { out("<bad string "); out_hex8(offset); out(">"); return; }
    uint32_t end = offset;
    while (end < strings.size && s[end]) ++end;
    if (end == strings.size || end == offset) { out("<bad string "); out_hex8(offset); out(">"); return; }
    for (uint32_t i = offset; i < end; ++i) out_char(s[i] >= 32u && s[i] <= 126u ? (char)s[i] : '?');
}
static void out_version(uint32_t major, uint32_t minor) { out_dec(major); out("."); out_dec(minor); }

/* ---- common pieces ---- */

static const char *type_name(uint32_t type) {
    return type == 1u ? "executable" : type == 2u ? "library" : "(unknown type)";
}
static NOINLINE void out_perm(uint32_t perm) {
    out_char(perm & 1u ? 'R' : '-'); out_char(perm & 2u ? 'W' : '-'); out_char(perm & 4u ? 'X' : '-');
    if (perm & ~7u) { out("+"); out_hex8(perm & ~7u); }
}
static const char *kind_name(uint32_t kind) { return kind == 1u ? "FUNC" : kind == 2u ? "OBJ " : "??? "; }
static NOINLINE void label(const char *name) { out("  "); out_pad(name, 14); }
static NOINLINE void field_hex(const char *name, uint32_t value) { label(name); out_hex8(value); out("\n"); }
static NOINLINE void field_dec(const char *name, uint32_t value) { label(name); out_dec(value); out("\n"); }

static void out_dependency_row(const struct table *deps, uint32_t i) {
    out("  ["); out_dec(i); out("] "); out_str(word(deps, i, 0)); out(" ");
    out_dec(word(deps, i, 1)); out(".");
    out_dec(word(deps, i, 2)); out("+\n");
}
static void show_dependencies(const struct table *deps) {
    out_count("Dependencies", deps->count);
    if (!usable(deps)) return;
    for (uint32_t i = 0; i < deps->count; ++i) out_dependency_row(deps, i);
}
static void out_dependency_name(const struct table *deps, uint32_t index) {
    if (deps->data && index < deps->count) out_str(word(deps, index, 0));
    else { out("dep#"); out_dec(index); }
}

/* ---- v2 (doc/spec_WAX.md) ---- */

static int32_t show_v2(const char *path, const uint8_t *h, uint32_t opts) {
    uint32_t flags = be16(h + 10), base = be32(h + 16), entry = be32(h + 20);
    uint32_t entry_size = be32(h + 32), protected_image = flags & 2u;
    struct table blocks;
    range_count = 0;
    want(&blocks, be32(h + 24), be32(h + 28), entry_size);
    fnd_status status = fetch(path, ranges, range_count);
    if (status != FND_OK) { release(&blocks); return cmd_report("waxinfo", path, status); }
    if (opts & OPT_HEADER) {
        field_hex("Flags:", flags);
        if (flags & 1u) out("                  DEBUG_PRESENT\n");
        if (flags & 2u) out("                  PROTECTED\n");
        field_hex("Base:", base);
        label("Entry:"); out_hex8(base + entry); out(" (+"); out_hex8(entry); out(")\n");
        if (protected_image) {
            label("Stack:"); out_hex8(be32(h + 48) - be32(h + 52)); out(".."); out_hex8(be32(h + 48)); out("\n");
        }
        if (be32(h + 40)) { label("Debug:"); out_dec(be32(h + 40)); out(" bytes at "); out_hex8(be32(h + 36)); out("\n"); }
    }
    if (opts & (OPT_SEGMENTS | OPT_SECTIONS)) {
        out_count("Blocks", blocks.count);
        if (usable(&blocks)) {
            out(protected_image ? "  Address     Size        Offset      Perm\n" : "  Address     Size        Offset\n");
            for (uint32_t i = 0; i < blocks.count; ++i) {
                out("  "); out_hex8(word(&blocks, i, 0));
                out("  "); out_hex8(word(&blocks, i, 2));
                out("  "); out_hex8(word(&blocks, i, 1));
                if (protected_image && entry_size >= 16u) { out("  "); out_perm(word(&blocks, i, 3)); }
                out("\n");
            }
        }
    }
    if ((opts & (OPT_DISASM | OPT_DUMP)) && blocks.data) {
        for (uint32_t i = 0; i < blocks.count; ++i) {
            uint32_t perm = protected_image && entry_size >= 16u ? word(&blocks, i, 3) : 7u;
            show_payload(path, opts, "Block", i, word(&blocks, i, 1), word(&blocks, i, 2),
                         word(&blocks, i, 0), (perm & 4u) != 0, 0);
        }
    }
    release(&blocks);
    return FND_OK;
}

/* ---- v3 (doc/spec_WAX_v3.md) ---- */

static void show_v3_relocs(const struct table *relocs) {
    out_count("Relocations", relocs->count);
    if (!usable(relocs)) return;
    out("  Address     Kind\n");
    for (uint32_t i = 0; i < relocs->count; ++i) {
        uint32_t v = word(relocs, i, 0);
        out("  "); out_hex8(v & ~3u); out("  ");
        out((v & 3u) == 0 ? "WORD" : (v & 3u) == 1u ? "LDIH/LDIL" : "?"); out("\n");
    }
}

static int32_t show_v3(const char *path, const uint8_t *h, uint32_t opts) {
    struct table blocks, deps, exports, imports, relocs;
    uint32_t flags = be16(h + 10);
    range_count = 0;
    want(&blocks, be32(h + 40), be32(h + 44), 24);
    want(&deps, be32(h + 52), be32(h + 56), 16);
    want(&exports, be32(h + 64), be32(h + 68), 24);
    want(&imports, be32(h + 76), be32(h + 80), 24);
    want(&strings, be32(h + 88), be32(h + 92), 1);
    want(&relocs, be32(h + 128), (opts & OPT_RELOCS) ? be32(h + 132) : 0, 4);
    fnd_status status = fetch(path, ranges, range_count);
    int32_t result = FND_OK;
    if (status != FND_OK) { result = cmd_report("waxinfo", path, status); goto done; }
    if (opts & OPT_HEADER) {
        field_hex("Flags:", flags);
        if (flags & 1u) out("                  DEBUG_PRESENT\n");
        if (flags & 2u) out("                  PROTECTED\n");
        if (flags & 4u) out("                  RELOCATABLE\n");
        field_dec("Call ABI:", be32(h + 20));
        label("Image:"); out_str(be32(h + 96)); out(" "); out_version(be32(h + 100), be32(h + 104)); out("\n");
        label("OS ABI:"); out_str(be32(h + 108)); out(" "); out_version(be32(h + 112), be32(h + 116)); out("+\n");
        if (be16(h + 6) == 1u) {
            field_hex("Base:", be32(h + 24));
            label("Entry:"); out_hex8(be32(h + 24) + be32(h + 28)); out(" (+"); out_hex8(be32(h + 28)); out(")\n");
            label("Stack:"); out_hex8(be32(h + 32) - be32(h + 36)); out(".."); out_hex8(be32(h + 32)); out("\n");
            if (be32(h + 136)) field_hex("Heap hint:", be32(h + 136));
        }
        if (be32(h + 124)) { label("Debug:"); out_dec(be32(h + 124)); out(" bytes at "); out_hex8(be32(h + 120)); out("\n"); }
    }
    if (opts & (OPT_SEGMENTS | OPT_SECTIONS)) {
        out_count("Blocks", blocks.count);
        if (usable(&blocks)) {
            out("  Address     FileSize    MemSize     Offset      Perm Align\n");
            for (uint32_t i = 0; i < blocks.count; ++i) {
                out("  "); out_hex8(word(&blocks, i, 0));
                out("  "); out_hex8(word(&blocks, i, 2));
                out("  "); out_hex8(word(&blocks, i, 3));
                out("  "); out_hex8(word(&blocks, i, 1));
                out("  "); out_perm(word(&blocks, i, 4));
                out("  "); out_dec(word(&blocks, i, 5)); out("\n");
            }
        }
    }
    if (opts & OPT_DEPENDS) show_dependencies(&deps);
    if (opts & OPT_SYMBOLS) {
        out_count("Exports", exports.count);
        if (usable(&exports)) {
            out("  Kind Offset      Size        Name / signature\n");
            for (uint32_t i = 0; i < exports.count; ++i) {
                out("  "); out(kind_name(word(&exports, i, 1)));
                out(" "); out_hex8(word(&exports, i, 2));
                out("  "); out_hex8(word(&exports, i, 3));
                out("  "); out_str(word(&exports, i, 0));
                if (word(&exports, i, 4)) { out(" "); out_str(word(&exports, i, 4)); }
                out("\n");
            }
        }
        out_count("Imports", imports.count);
        if (usable(&imports)) {
            out("  Kind Slot        Size        Library: name / signature\n");
            for (uint32_t i = 0; i < imports.count; ++i) {
                out("  "); out(kind_name(word(&imports, i, 2)));
                out(" "); out_hex8(word(&imports, i, 3));
                out("  "); out_hex8(word(&imports, i, 4));
                out("  "); out_dependency_name(&deps, word(&imports, i, 0));
                out(": "); out_str(word(&imports, i, 1));
                if (word(&imports, i, 5)) { out(" "); out_str(word(&imports, i, 5)); }
                out("\n");
            }
        }
    }
    if (opts & OPT_RELOCS) {
        if (flags & 4u) show_v3_relocs(&relocs);
        else out("\nRelocations (0):\n");
    }
    if ((opts & (OPT_DISASM | OPT_DUMP)) && blocks.data) {
        for (uint32_t i = 0; i < blocks.count; ++i)
            show_payload(path, opts, "Block", i, word(&blocks, i, 1), word(&blocks, i, 2),
                         word(&blocks, i, 0), (word(&blocks, i, 4) & 4u) != 0, 0);
    }
done:
    release(&blocks); release(&deps); release(&exports); release(&imports);
    release(&strings); release(&relocs);
    return result;
}

/* ---- v4 (doc/spec_WAX_v4.md) ---- */

enum { S_INFO = 1, S_STRINGS, S_SEGMENTS, S_DEPENDS, S_EXPORTS, S_IMPORTS, S_RELOCS, S_INIT, S_FINI,
       S_METADATA, S_DEBUG, S_KNOWN };

static const char *const section_names[S_KNOWN] = {
    "?", "INFO", "STRINGS", "SEGMENTS", "DEPENDS", "EXPORTS", "IMPORTS", "RELOCS", "INIT", "FINI",
    "METADATA", "DEBUG"};

static const char *segment_name(uint32_t kind) { return kind == 1u ? "TEXT" : kind == 2u ? "DATA" : "?"; }
static const char *codec_name(uint32_t codec) {
    return codec == 0 ? "none" : codec == 1u ? "rle" : codec == 2u ? "lzma" : "?";
}

/* Prints the record contents of METADATA (v4 section 12), checking every length. */
static void show_metadata(const struct table *meta) {
    out("\nMetadata:\n");
    if (!meta->count) { out("  (none)\n"); return; }
    if (!usable(meta)) return;
    const uint8_t *p = meta->data;
    uint32_t at = 0, size = meta->size;
    while (at < size) {
        if (size - at < 8u) { out("  (truncated record)\n"); return; }
        uint32_t klen = be32(p + at), vlen = be32(p + at + 4);
        uint32_t kpad = (klen + 3u) & ~3u, vpad = (vlen + 3u) & ~3u;
        at += 8u;
        if (klen > size - at || kpad > size - at || vlen > size - at - kpad || vpad > size - at - kpad) {
            out("  (truncated record)\n"); return;
        }
        out("  ");
        for (uint32_t i = 0; i < klen; ++i) out_char(p[at + i] >= 32u && p[at + i] <= 126u ? (char)p[at + i] : '?');
        out(" = ");
        /* Values are UTF-8: pass bytes >= 0x80 through, replace control bytes. */
        for (uint32_t i = 0; i < vlen; ++i) {
            uint8_t c = p[at + kpad + i];
            out_char(c >= 32u && c != 127u ? (char)c : '?');
        }
        out("\n");
        at += kpad + vpad;
    }
}

static int32_t show_v4(const char *path, const uint8_t *h, uint32_t opts) {
    struct table sections, t[S_KNOWN];
    int32_t result = FND_OK;
    uint32_t type = be16(h + 6);
    for (uint32_t i = 0; i < S_KNOWN; ++i) t[i].data = 0, t[i].count = 0, t[i].bad = 0, t[i].size = 0;
    range_count = 0;
    want(&sections, be32(h + 28), be32(h + 24) < V4_MAX_SECTIONS ? be32(h + 24) : V4_MAX_SECTIONS, 24);
    fnd_status status = fetch(path, ranges, range_count);
    if (status != FND_OK) { result = cmd_report("waxinfo", path, status); goto done; }
    if (!sections.data) {
        cmd_err("waxinfo: "); cmd_err(path); cmd_err(": no readable section table\n");
        result = FND_E_FORMAT;
        goto done;
    }
    /* Queue the known sections the options need. Entry sizes come from the
     * file, but each is read with its spec size so word() stays in range. */
    static const uint32_t spec_entry[S_KNOWN] = {0, 48, 1, 32, 16, 24, 24, 8, 4, 4, 1, 1};
    uint32_t need = (1u << S_INFO) | (1u << S_STRINGS);
    if (opts & (OPT_SEGMENTS | OPT_DISASM | OPT_DUMP)) need |= 1u << S_SEGMENTS;
    if (opts & OPT_DEPENDS) need |= 1u << S_DEPENDS | 1u << S_INIT | 1u << S_FINI;
    if (opts & OPT_SYMBOLS) need |= 1u << S_DEPENDS | 1u << S_EXPORTS | 1u << S_IMPORTS;
    if (opts & OPT_RELOCS) need |= 1u << S_RELOCS | 1u << S_IMPORTS;
    if (opts & OPT_METADATA) need |= 1u << S_METADATA;
    range_count = 0;
    for (uint32_t i = 0; i < sections.count; ++i) {
        uint32_t st = word(&sections, i, 0);
        if (st == 0 || st >= S_KNOWN || t[st].count || t[st].bad) continue; /* first of each type */
        uint32_t size = word(&sections, i, 3), offset = word(&sections, i, 2);
        if (!(need & (1u << st))) { t[st].count = size / spec_entry[st]; continue; }
        if (word(&sections, i, 4) != spec_entry[st]) {
            t[st].bad = "wrong entry size"; t[st].offset = offset; continue;
        }
        want(&t[st], offset, size / spec_entry[st], spec_entry[st]);
    }
    strings = t[S_STRINGS];
    status = fetch(path, ranges, range_count);
    if (status != FND_OK) { result = cmd_report("waxinfo", path, status); goto done; }

    const struct table *info = &t[S_INFO];
    if (opts & OPT_HEADER) {
        field_dec("Call ABI:", be32(h + 20));
        if (be16(h + 10)) field_hex("Flags:", be16(h + 10));
        if (info->data) {
            label("Image:"); out_str(word(info, 0, 0)); out(" "); out_version(word(info, 0, 1), word(info, 0, 2)); out("\n");
            label("OS ABI:"); out_str(word(info, 0, 3)); out(" "); out_version(word(info, 0, 4), word(info, 0, 5)); out("+\n");
            if (type == 1u) {
                label("Entry:"); out("TEXT+"); out_hex8(word(info, 0, 6)); out("\n");
                field_hex("Stack:", word(info, 0, 7));
                label("Heap hint:");
                if (word(info, 0, 8)) out_hex8(word(info, 0, 8)); else out("-");
                out("\n");
            }
        } else {
            label("INFO:"); out(info->bad ? info->bad : "missing"); out("\n");
        }
    }
    if (opts & OPT_SECTIONS) {
        out_count("Sections", be32(h + 24));
        out("  Type      Req Offset      Size        Entry Count\n");
        for (uint32_t i = 0; i < sections.count; ++i) {
            uint32_t st = word(&sections, i, 0);
            out("  ");
            if (st && st < S_KNOWN) out_pad(section_names[st], 9);
            else { out_hex8(st); out(" "); }
            out(" "); out(word(&sections, i, 1) & 1u ? " R " : " - ");
            out(" "); out_hex8(word(&sections, i, 2));
            out("  "); out_hex8(word(&sections, i, 3));
            out("  "); out_dec_w(word(&sections, i, 4), 5);
            out(" "); out_dec(word(&sections, i, 5)); out("\n");
        }
        if (be32(h + 24) > sections.count) out("  ...\n");
    }
    if (opts & OPT_SEGMENTS) {
        const struct table *seg = &t[S_SEGMENTS];
        out_count("Segments", seg->count);
        if (usable(seg)) {
            out("  Kind Perm MemSize     RawSize     Stored      Offset      Align Codec\n");
            for (uint32_t i = 0; i < seg->count; ++i) {
                uint32_t kind = word(seg, i, 0);
                out("  "); out_pad(segment_name(kind), 4);
                out(" "); out(kind == 1u ? "R-X " : kind == 2u ? "RW- " : "?   ");
                out(" "); out_hex8(word(seg, i, 5));
                out("  "); out_hex8(word(seg, i, 4));
                out("  "); out_hex8(word(seg, i, 3));
                out("  "); out_hex8(word(seg, i, 2));
                out("  "); out_dec_w(word(seg, i, 1), 5);
                out(" "); out(codec_name(word(seg, i, 6))); out("\n");
            }
        }
    }
    if (opts & OPT_DEPENDS) {
        show_dependencies(&t[S_DEPENDS]);
        for (uint32_t k = S_INIT; k <= S_FINI; ++k) {
            if (!t[k].count && !t[k].bad) continue;
            out_count(k == S_INIT ? "INIT" : "FINI", t[k].count);
            if (!usable(&t[k])) continue;
            for (uint32_t i = 0; i < t[k].count; ++i) { out("  DATA+"); out_hex8(word(&t[k], i, 0)); out("\n"); }
        }
    }
    if (opts & OPT_SYMBOLS) {
        const struct table *ex = &t[S_EXPORTS], *im = &t[S_IMPORTS];
        out_count("Exports", ex->count);
        if (usable(ex)) {
            out("  Kind Seg  Value       Size        Name / signature\n");
            for (uint32_t i = 0; i < ex->count; ++i) {
                out("  "); out(kind_name(word(ex, i, 1)));
                out(" "); out_pad(segment_name(word(ex, i, 2)), 4);
                out(" "); out_hex8(word(ex, i, 3));
                out("  "); out_hex8(word(ex, i, 4));
                out("  "); out_str(word(ex, i, 0));
                if (word(ex, i, 5)) { out(" "); out_str(word(ex, i, 5)); }
                out("\n");
            }
        }
        out_count("Imports", im->count);
        if (usable(im)) {
            out("  #    Kind Size        Library: name / signature\n");
            for (uint32_t i = 0; i < im->count; ++i) {
                out("  "); out_dec_w(i, 4);
                out(" "); out(kind_name(word(im, i, 2)));
                out(" "); out_hex8(word(im, i, 3));
                out("  "); out_dependency_name(&t[S_DEPENDS], word(im, i, 0));
                out(": "); out_str(word(im, i, 1));
                if (word(im, i, 4)) { out(" "); out_str(word(im, i, 4)); }
                if (word(im, i, 5) & 1u) out(" [weak]");
                out("\n");
            }
        }
    }
    if (opts & OPT_RELOCS) {
        const struct table *re = &t[S_RELOCS], *im = &t[S_IMPORTS];
        out_count("Relocations", re->count);
        if (usable(re)) {
            out("  Offset           Kind\n");
            for (uint32_t i = 0; i < re->count; ++i) {
                uint32_t v = word(re, i, 1), kind = v & 0xFFu, index = v >> 8;
                out("  DATA+"); out_hex8(word(re, i, 0)); out("  ");
                if (kind == 1u) out("TEXT");
                else if (kind == 2u) out("DATA");
                else if (kind == 3u) {
                    out("IMPORT #"); out_dec(index);
                    if (im->data && index < im->count) { out(" "); out_str(word(im, index, 1)); }
                } else { out("? "); out_hex8(v); }
                out("\n");
            }
        }
    }
    if (opts & OPT_METADATA) show_metadata(&t[S_METADATA]);
    if (opts & (OPT_DISASM | OPT_DUMP)) {
        const struct table *seg = &t[S_SEGMENTS];
        if (usable(seg)) {
            for (uint32_t i = 0; i < seg->count; ++i)
                show_payload(path, opts, segment_name(word(seg, i, 0)), i, word(seg, i, 2), word(seg, i, 3),
                             0, word(seg, i, 0) == 1u, word(seg, i, 6));
        }
    }
done:
    release(&sections);
    for (uint32_t i = 0; i < S_KNOWN; ++i) release(&t[i]);
    strings.data = 0;
    return result;
}

/* ---- per file ---- */

static int32_t show(const char *path, uint32_t opts) {
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status != FND_OK) return cmd_report("waxinfo", path, status);
    if (st.type == FND_TYPE_DIR) return cmd_report("waxinfo", path, FND_E_IS_DIR);
    file_size = st.size_hi ? 0xFFFFFFFFu : st.size_lo;
    uint8_t h[160];
    for (uint32_t i = 0; i < sizeof h; ++i) h[i] = 0;
    struct range head = {0, file_size < sizeof h ? file_size : sizeof h, h};
    status = fetch(path, &head, 1);
    if (status != FND_OK) return cmd_report("waxinfo", path, status);
    uint32_t version = be16(h + 4);
    uint32_t header_size = version == 2u ? 64u : version == 3u ? 160u : 32u;
    if (file_size < 8u || be32(h) != 0x57415800u) {
        cmd_err("waxinfo: "); cmd_err(path); cmd_err(": not a WAX file\n");
        return FND_E_FORMAT;
    }
    if (version < 2u || version > 4u || file_size < header_size) {
        cmd_err("waxinfo: "); cmd_err(path);
        cmd_err(version < 2u || version > 4u ? ": unsupported WAX version\n" : ": truncated header\n");
        return FND_E_UNSUPPORTED;
    }
    out("File: "); out(path); out("\n");
    out(be16(h + 6) == 2u ? "  WAL v" : "  WAX v"); out_dec(version); out(" "); out(type_name(be16(h + 6)));
    out(", arch "); out_dec(be16(h + 8)); out(", "); out_dec(file_size); out(" bytes");
    uint32_t declared = version == 2u ? be32(h + 44) : be32(h + 16);
    if (declared != file_size) { out(" (header says "); out_dec(declared); out(")"); }
    out("\n");
    int32_t result = version == 2u ? show_v2(path, h, opts) : version == 3u ? show_v3(path, h, opts)
                                                                            : show_v4(path, h, opts);
    flush();
    return result;
}

static int32_t waxinfo(uint32_t argc) {
    uint32_t opts = 0, first = 1;
    for (; first < argc; ++first) {
        const char *a = fnd_argv(first);
        if (a[0] != '-' || !a[1]) break;
        if (a[1] == '-' && !a[2]) { ++first; break; }
        for (const char *p = a + 1; *p; ++p) {
            switch (*p) {
            case 'a': opts |= OPT_ALL; break;
            case 'h': opts |= OPT_HEADER; break;
            case 'l': opts |= OPT_SEGMENTS; break;
            case 'S': opts |= OPT_SECTIONS; break;
            case 'd': opts |= OPT_DEPENDS; break;
            case 's': opts |= OPT_SYMBOLS; break;
            case 'r': opts |= OPT_RELOCS; break;
            case 'm': opts |= OPT_METADATA; break;
            case 'D': opts |= OPT_DISASM; break;
            case 'x': opts |= OPT_DUMP; break;
            default: return cmd_usage(USAGE);
            }
        }
    }
    if (first >= argc) return cmd_usage(USAGE);
    if (!opts) opts = OPT_DEFAULT; /* -D or -x alone shows only the payloads */
    int32_t result = FND_OK;
    for (uint32_t i = first; i < argc; ++i) {
        if (i > first) { out("\n"); flush(); }
        int32_t code = show(fnd_argv(i), opts);
        if (code != FND_OK && result == FND_OK) result = code;
    }
    flush();
    return result;
}

CMD_MAIN(waxinfo)
