/* SRC32 instruction decoder and listing writer for /bin/disasm.
 *
 * The listing is input for the assembler (tools/asm, /bin/asm): assembling it
 * gives back the same bytes. So a word is written as an instruction only when
 * it is the encoding the assembler would produce (unused fields zero), and as
 * .DB otherwise.
 *
 * Plain C with no library, so that the host tests build it too. The includer
 * provides dis_puts(); lines are at most DIS_LINE bytes. */
#ifndef SRC32_DISASM_CORE_H
#define SRC32_DISASM_CORE_H
#include <stdint.h>

#define DIS_LINE 128

static void dis_puts(const char *text);

/* ---- text ---- */

struct dis_text {
    char s[DIS_LINE];
    uint32_t n;
};

static void dis_str(struct dis_text *t, const char *s) {
    while (*s && t->n + 1 < DIS_LINE)
        t->s[t->n++] = *s++;
    t->s[t->n] = 0;
}

static void dis_hex(struct dis_text *t, uint32_t value, int digits) {
    char s[9];
    for (int i = 0; i < digits; ++i)
        s[i] = "0123456789ABCDEF"[(value >> (4 * (digits - 1 - i))) & 15u];
    s[digits] = 0;
    dis_str(t, s);
}

static void dis_dec(struct dis_text *t, int32_t value) {
    char s[12];
    int n = sizeof s - 1;
    uint32_t u = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
    s[n] = 0;
    do {
        s[--n] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u);
    if (value < 0)
        s[--n] = '-';
    dis_str(t, s + n);
}

static void dis_reg(struct dis_text *t, uint32_t r) {
    dis_str(t, "R");
    dis_dec(t, (int32_t)r);
}

/* The 4-bit register 15 of the short instructions is the link register. */
static void dis_sreg(struct dis_text *t, uint32_t r) { dis_reg(t, r == 15 ? 31 : r); }

static void dis_mem(struct dis_text *t, uint32_t base, int32_t off) {
    dis_str(t, "[");
    dis_reg(t, base);
    if (off) {
        dis_str(t, off < 0 ? " - " : " + ");
        dis_dec(t, off < 0 ? -off : off);
    }
    dis_str(t, "]");
}

/* ---- decoding ---- */

struct dis_insn {
    struct dis_text text; /* without the branch target */
    uint32_t target;
    uint8_t size;        /* 2 or 4 */
    uint8_t has_target;  /* the target is the last operand */
    uint8_t short_next;  /* mode of the following instruction */
    uint8_t valid;
};

static const char *const dis_names[64] = {
    "NOP", "LD", "ST", "ADD", "ADDI", "SUB", "SLT", "BEQ", "BNE", "JMP", "JAL", "JR", "AND", "OR", "XOR", "SLL",
    "SRL", "SLA", "SRA", "LDB", "LDH", "STB", "STH", "SLTU", "MUL", "DIV", "MOD", "MULH", "DIVU", "JMPS", "JALS", "JRS",
    "IRET", "JALR", "JALRS", "SYSCALL", "MFSR", "MTSR", "DIS", 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, "LDIL", "LDIH", "CPUID", "HALT",
};

/* Extension P and V system registers (as tools/asm). */
static int dis_system_register(struct dis_text *t, uint32_t number) {
    static const struct { uint8_t n; const char *name; } named[] = {
        {0x00, "STATUS"}, {0x01, "EPC"}, {0x02, "CAUSE"}, {0x08, "USP"}, {0x09, "UFP"}, {0x0A, "UGP"},
        {0x40, "VCTL"}, {0x41, "PTBR"}, {0x42, "VFAULT"}, {0x43, "TLBFLUSH"}, {0x44, "TLBINV"}};
    for (uint32_t i = 0; i < sizeof named / sizeof *named; ++i)
        if (named[i].n == number) {
            dis_str(t, named[i].name);
            return 1;
        }
    if (number >= 0x10 && number < 0x30 && (number & 3u) != 3u) {
        static const char *const field[3] = {"START", "END", "FLAGS"};
        dis_str(t, "RGN");
        dis_dec(t, (int32_t)((number - 0x10) / 4));
        dis_str(t, "_");
        dis_str(t, field[number & 3u]);
        return 1;
    }
    return 0;
}

/* Extension F (EXTR op2 order): mnemonic and operand count including rd. */
static const struct { const char *name; uint8_t count; } dis_fpu[] = {
    {"FADD", 3}, {"FSUB", 3}, {"FMUL", 3}, {"FDIV", 3}, {"FABS", 2}, {"FNEG", 2}, {"FSQRT", 2}, {"FFTS", 2},
    {"FSTF", 2}, {"FFTU", 2}, {"FUTF", 2}, {"FEQ", 3}, {"FLT", 3}, {"FLE", 3}, {"FMAD", 4}, {"FMAX", 3},
    {"FMIN", 3},
};

/* Extension a: "rd, [rs1], rs2[, rs3]"; FENCE has no operands. */
static void dis_atomic(uint32_t raw, uint32_t op2, struct dis_insn *in) {
    const char *name;
    uint32_t count;
    if (op2 == 0x20u)
        name = "CAS", count = 4;
    else if (op2 == 0x21u)
        name = "ASWAP", count = 3;
    else if (op2 == 0x22u)
        name = "AADD", count = 3;
    else if (op2 == 0x2Fu)
        name = "FENCE", count = 0;
    else
        return;
    if (raw & ((1u << (5u * (4u - count))) - 1u)) /* unused register fields */
        return;
    struct dis_text *t = &in->text;
    dis_str(t, name);
    for (uint32_t i = 0; i < count; ++i) {
        dis_str(t, i ? ", " : " ");
        if (i == 1)
            dis_str(t, "[");
        dis_reg(t, (raw >> (15u - 5u * i)) & 31u);
        if (i == 1)
            dis_str(t, "]");
    }
    in->valid = 1;
}

static void dis_extr(uint32_t raw, struct dis_insn *in) {
    uint32_t op2 = (raw >> 20) & 63u;
    if (op2 >= 0x20u) {
        dis_atomic(raw, op2, in);
        return;
    }
    if (op2 >= sizeof dis_fpu / sizeof *dis_fpu)
        return;
    uint32_t count = dis_fpu[op2].count;
    if (raw & ((1u << (5u * (4u - count))) - 1u)) /* unused register fields */
        return;
    struct dis_text *t = &in->text;
    dis_str(t, dis_fpu[op2].name);
    for (uint32_t i = 0; i < count; ++i) {
        dis_str(t, i ? ", " : " ");
        dis_reg(t, (raw >> (15u - 5u * i)) & 31u);
    }
    in->valid = 1;
}

static void dis_decode32(uint32_t pc, uint32_t raw, struct dis_insn *in) {
    uint32_t op = raw >> 26, rd = (raw >> 21) & 31u, rs1 = (raw >> 16) & 31u, rs2 = (raw >> 11) & 31u;
    uint32_t low = raw & 0xFFFFu;
    int32_t imm = (int32_t)(int16_t)low;
    struct dis_text *t = &in->text;
    t->n = 0;
    t->s[0] = 0;
    in->size = 4;
    in->has_target = 0;
    in->short_next = 0;
    in->valid = 0;
    if (op == 0x39) {
        dis_extr(raw, in);
        return;
    }
    if (raw == 0xFC000001u) { /* HALT with bit 0 set */
        dis_str(t, "WAIT");
        in->valid = 1;
        return;
    }
    if (!dis_names[op])
        return;
    dis_str(t, dis_names[op]);
    switch (op) {
    case 0x00: case 0x20: case 0x3E: case 0x3F: /* NOP, IRET, CPUID, HALT */
        if (raw & 0x03FFFFFFu)
            return;
        break;
    case 0x03: case 0x05: case 0x06: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x12:
    case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: /* rd, rs1, rs2 */
        if (raw & 0x7FFu)
            return;
        dis_str(t, " "); dis_reg(t, rd);
        dis_str(t, ", "); dis_reg(t, rs1);
        dis_str(t, ", "); dis_reg(t, rs2);
        break;
    case 0x01: case 0x13: case 0x14: /* loads */
        dis_str(t, " "); dis_reg(t, rd);
        dis_str(t, ", "); dis_mem(t, rs1, imm);
        break;
    case 0x02: case 0x15: case 0x16: /* stores */
        dis_str(t, " "); dis_mem(t, rs1, imm);
        dis_str(t, ", "); dis_reg(t, rd);
        break;
    case 0x26: /* DIS imm16 */
        if (raw & 0x03FF0000u)
            return;
        dis_str(t, " "); dis_dec(t, imm);
        break;
    case 0x04:
        dis_str(t, " "); dis_reg(t, rd);
        dis_str(t, ", "); dis_reg(t, rs1);
        dis_str(t, ", "); dis_dec(t, imm);
        break;
    case 0x07: case 0x08: /* the second register of a branch is in the rd field */
        dis_str(t, " "); dis_reg(t, rs1);
        dis_str(t, ", "); dis_reg(t, rd);
        dis_str(t, ", ");
        in->has_target = 1;
        break;
    case 0x09: case 0x0A: case 0x1D: case 0x1E: /* JMP, JAL, JMPS, JALS */
        if (rd || rs1)
            return;
        dis_str(t, " ");
        in->has_target = 1;
        in->short_next = op >= 0x1D;
        break;
    case 0x0B: case 0x1F: case 0x21: case 0x22: /* JR, JRS, JALR, JALRS */
        if (raw & 0x001FFFFFu)
            return;
        dis_str(t, " "); dis_reg(t, rd);
        in->short_next = op == 0x1F || op == 0x22;
        break;
    case 0x23: /* SYSCALL number[, context] */
        if (rd || rs1)
            return;
        dis_str(t, " "); dis_dec(t, (int32_t)(low & 0xFFu));
        if (low >> 8) {
            dis_str(t, ", "); dis_dec(t, (int32_t)(low >> 8));
        }
        break;
    case 0x24: /* MFSR */
        if (rs1)
            return;
        dis_str(t, " "); dis_reg(t, rd); dis_str(t, ", ");
        if (!dis_system_register(t, low))
            return;
        break;
    case 0x25: /* MTSR */
        if (rd)
            return;
        dis_str(t, " ");
        if (!dis_system_register(t, low))
            return;
        dis_str(t, ", "); dis_reg(t, rs1);
        break;
    case 0x3C: case 0x3D:
        if (rs1)
            return;
        dis_str(t, " "); dis_reg(t, rd);
        dis_str(t, ", 0x"); dis_hex(t, low, 4);
        break;
    default:
        return;
    }
    if (in->has_target)
        in->target = pc + 4u + (uint32_t)imm;
    in->valid = 1;
}

static void dis_decode16(uint32_t pc, uint32_t raw, struct dis_insn *in) {
    static const char *const names[16] = {"S.MOV", "S.ADD", "S.ADDI", "S.LD", "S.ST", "S.BZ", "S.BNZ", "S.JR",
                                          "S.JAL", "S.LDI", 0, 0, 0, 0, 0, "S.RET"};
    uint32_t op = raw >> 12, rd = (raw >> 8) & 15u, rs1 = (raw >> 4) & 15u, rs2 = raw & 15u, imm8 = raw & 0xFFu;
    int32_t off8 = (int32_t)(int8_t)imm8;
    int32_t off12 = (int32_t)(raw & 0xFFFu) - ((raw & 0x800u) ? 0x1000 : 0);
    struct dis_text *t = &in->text;
    t->n = 0;
    t->s[0] = 0;
    in->size = 2;
    in->has_target = 0;
    in->short_next = 1;
    in->valid = 0;
    if (!names[op])
        return;
    dis_str(t, names[op]);
    switch (op) {
    case 0x0: case 0x3: case 0x4:
        if (rs2)
            return;
        dis_str(t, " "); dis_sreg(t, rd);
        dis_str(t, ", "); dis_sreg(t, rs1);
        break;
    case 0x1:
        dis_str(t, " "); dis_sreg(t, rd);
        dis_str(t, ", "); dis_sreg(t, rs1);
        dis_str(t, ", "); dis_sreg(t, rs2);
        break;
    case 0x2:
        dis_str(t, " "); dis_sreg(t, rd);
        dis_str(t, ", "); dis_dec(t, off8);
        break;
    case 0x5: case 0x6:
        dis_str(t, " "); dis_sreg(t, rd);
        dis_str(t, ", ");
        in->has_target = 1;
        in->target = pc + 2u + (uint32_t)off8;
        break;
    case 0x7:
        if (imm8)
            return;
        dis_str(t, " "); dis_sreg(t, rd);
        break;
    case 0x8:
        dis_str(t, " ");
        in->has_target = 1;
        in->target = pc + 2u + (uint32_t)off12;
        break;
    case 0x9:
        dis_str(t, " "); dis_sreg(t, rd);
        dis_str(t, ", 0x"); dis_hex(t, imm8, 2);
        break;
    case 0xF:
        if (raw & 0xFFFu)
            return;
        in->short_next = 0;
        break;
    default:
        return;
    }
    in->valid = 1;
}

/* ---- listing ---- */

#define DIS_START 1u  /* an instruction starts at this offset */
#define DIS_TARGET 2u /* a branch or jump goes here */

/* The decoding at offset i; returns 0 when the bytes left are too few. The
 * mode follows the mode-switching instructions in address order. */
static int dis_at(const uint8_t *data, uint32_t size, uint32_t base, uint32_t i, int short_mode,
                  struct dis_insn *in) {
    uint32_t width = short_mode ? 2u : 4u;
    if (size - i < width)
        return 0;
    if (short_mode)
        dis_decode16(base + i, (uint32_t)data[i] << 8 | data[i + 1], in);
    else
        dis_decode32(base + i,
                     (uint32_t)data[i] << 24 | (uint32_t)data[i + 1] << 16 | (uint32_t)data[i + 2] << 8 | data[i + 3],
                     in);
    return 1;
}

static void dis_label(struct dis_text *t, uint32_t address) {
    dis_str(t, "L_");
    dis_hex(t, address, 8);
}

static void dis_data_line(const uint8_t *data, uint32_t n) {
    struct dis_text t = {{0}, 0};
    dis_str(&t, "    .DB ");
    for (uint32_t i = 0; i < n; ++i) {
        dis_str(&t, i ? ", 0x" : "0x");
        dis_hex(&t, data[i], 2);
    }
    dis_str(&t, "\n");
    dis_puts(t.s);
}

/* Writes data as .DB lines, long runs of zeros as .ZERO. */
static void dis_data(const uint8_t *data, uint32_t size) {
    uint32_t i = 0;
    while (i < size) {
        uint32_t zeros = 0;
        while (i + zeros < size && !data[i + zeros] && zeros < 0x1000000u)
            ++zeros;
        if (zeros >= 16u) {
            struct dis_text t = {{0}, 0};
            dis_str(&t, "    .ZERO ");
            dis_dec(&t, (int32_t)zeros);
            dis_str(&t, "\n");
            dis_puts(t.s);
            i += zeros;
            continue;
        }
        uint32_t n = size - i < 8u ? size - i : 8u;
        dis_data_line(data + i, n);
        i += n;
    }
}

/* Writes the instructions of one block at address base. marks is scratch of
 * size bytes. show_address appends "; address bytes" to every line. */
static void dis_code(const uint8_t *data, uint32_t size, uint32_t base, uint8_t *marks, int show_address) {
    struct dis_insn in;
    uint32_t i;
    int short_mode = 0;
    for (i = 0; i < size; ++i)
        marks[i] = 0;
    for (i = 0; i < size && dis_at(data, size, base, i, short_mode, &in); i += in.size) {
        marks[i] |= DIS_START;
        if (in.valid && in.has_target && in.target - base < size)
            marks[in.target - base] |= DIS_TARGET;
        short_mode = in.short_next;
    }

    short_mode = 0;
    for (i = 0; i < size && dis_at(data, size, base, i, short_mode, &in); i += in.size) {
        struct dis_text line = {{0}, 0};
        if (marks[i] == (DIS_START | DIS_TARGET)) {
            dis_label(&line, base + i);
            dis_str(&line, ":\n");
            dis_puts(line.s);
            line.n = 0;
        }
        dis_str(&line, "    ");
        if (in.valid) {
            dis_str(&line, in.text.s);
            if (in.has_target) {
                uint32_t at = in.target - base;
                if (at < size && (marks[at] & DIS_START)) {
                    dis_label(&line, in.target);
                } else {
                    /* Relative: an absolute address that wraps around 0 would
                     * make the assembler take the branch for a far one. */
                    dis_str(&line, "R!");
                    dis_dec(&line, (int32_t)(in.target - (base + i + in.size)));
                }
            }
        } else {
            dis_str(&line, ".DB ");
            for (uint32_t k = 0; k < in.size; ++k) {
                dis_str(&line, k ? ", 0x" : "0x");
                dis_hex(&line, data[i + k], 2);
            }
        }
        if (show_address) {
            while (line.n < 40u)
                dis_str(&line, " ");
            dis_str(&line, "; ");
            dis_hex(&line, base + i, 8);
            dis_str(&line, " ");
            for (uint32_t k = 0; k < in.size; ++k)
                dis_hex(&line, data[i + k], 2);
        }
        dis_str(&line, "\n");
        dis_puts(line.s);
        short_mode = in.short_next;
    }
    if (i < size)
        dis_data(data + i, size - i);
}

/* ---- WAX containers ---- */

static uint32_t dis_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int dis_is_wax(const uint8_t *file, uint32_t size) {
    return size >= 32u && file[0] == 'W' && file[1] == 'A' && file[2] == 'X' && file[3] == 0;
}

static void dis_directive(const char *name, uint32_t a, int has_b, uint32_t b) {
    struct dis_text t = {{0}, 0};
    dis_str(&t, name);
    dis_str(&t, " 0x");
    dis_hex(&t, a, 8);
    if (has_b) {
        dis_str(&t, ", 0x");
        dis_hex(&t, b, 8);
    }
    dis_str(&t, "\n");
    dis_puts(t.s);
}

/* A WAX v2 file (doc/spec_WAX.md): every block, with the directives that make
 * the assembler produce the same file. Returns 0, or -1 for a bad table.
 * marks is scratch of size bytes. */
static int dis_wax2(const uint8_t *file, uint32_t size, uint8_t *marks, int show_address) {
    if (size < 64u)
        return -1;
    int protect = (file[11] & 2u) != 0;
    uint32_t base = dis_be32(file + 16), entry = dis_be32(file + 20), table = dis_be32(file + 24);
    uint32_t count = dis_be32(file + 28), width = protect ? 16u : 12u;
    if (table > size || count > (size - table) / width || dis_be32(file + 32) != width)
        return -1;
    if (entry) {
        dis_puts("; the entry is not the first byte: assemble with\n");
        dis_directive(";   --entry", base + entry, 0, 0);
    }
    if (protect)
        dis_directive(".PROTECTED", dis_be32(file + 48), 1, dis_be32(file + 52));
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *row = file + table + i * width;
        uint32_t address = dis_be32(row), offset = dis_be32(row + 4), length = dis_be32(row + 8);
        uint32_t perm = protect ? dis_be32(row + 12) : 7u;
        if (offset > size || length > size - offset)
            return -1;
        if (protect) {
            struct dis_text t = {{0}, 0};
            dis_str(&t, ".PERM ");
            if (perm & 1u) dis_str(&t, "r");
            if (perm & 2u) dis_str(&t, "w");
            if (perm & 4u) dis_str(&t, "x");
            dis_str(&t, "\n");
            dis_puts(t.s);
        }
        dis_directive(".ORG", address, 0, 0);
        if (perm & 4u)
            dis_code(file + offset, length, address, marks, show_address);
        else
            dis_data(file + offset, length);
    }
    return 0;
}

/* A WAX v4 file (doc/spec_WAX_v4.md): TEXT as instructions and DATA as bytes,
 * both at offset 0 of their segment. For reading only: the assembler does not
 * write v4. Returns 0, -1 for a bad table, -2 for a compressed segment.
 * marks is scratch of size bytes. */
static int dis_wax4(const uint8_t *file, uint32_t size, uint8_t *marks, int show_address) {
    uint32_t count = dis_be32(file + 24), table = dis_be32(file + 28);
    if (count > 64u || table > size || count > (size - table) / 24u)
        return -1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *section = file + table + i * 24u;
        uint32_t offset = dis_be32(section + 8), length = dis_be32(section + 12);
        if (dis_be32(section) != 3u) /* SEGMENTS */
            continue;
        if (offset > size || length > size - offset)
            return -1;
        for (uint32_t at = 0; at + 32u <= length; at += 32u) {
            const uint8_t *row = file + offset + at;
            uint32_t kind = dis_be32(row), payload = dis_be32(row + 8), stored = dis_be32(row + 12);
            if (payload > size || stored > size - payload)
                return -1;
            dis_puts(kind == 1u ? "; segment TEXT\n" : "; segment DATA\n");
            if (dis_be32(row + 24)) /* codec */
                return -2;
            if (kind == 1u)
                dis_code(file + payload, stored, 0, marks, show_address);
            else
                dis_data(file + payload, stored);
        }
        return 0;
    }
    return -1;
}

#endif
