// Output of the SRC32 code generator: assembly text (-S) or, without going
// through text, a relocatable object (-c).
// Copyright (c) 2026 src3453. SPDX-License-Identifier: MIT
//
// The object is byte for byte what tools/asm/asm.py writes for the text of the
// same calls (spec_Foundation_cc.md §2.1, tests/test_chibicc_object.py). So a
// change here that moves a byte has to be made in asm too, and vice versa.

#include "chibicc.h"

enum { RELOC_HI16 = 1, RELOC_LO16 = 2, RELOC_WORD32 = 3 };

// The register of the trampolines of far branches, as in asm.
#define TRAMPOLINE_REG 14

typedef struct {
  char *name;
  bool is_data;
  uint32_t offset; // code: index of the instruction; data: byte offset
  uint32_t value;  // byte offset from the start of the code, once laid out
} Label;

// A branch (BEQ, BNE, JMP, JAL) or an LDIH/LDIL of a symbol.
typedef struct {
  uint32_t index; // of the instruction
  char *target;
  Label *label; // NULL: a symbol of another unit
  bool is_branch;
  bool is_far; // the branch goes through a trampoline
} Fixup;

typedef struct {
  uint32_t offset; // in the data
  char *target;
  int addend;
} DataWord;

typedef struct {
  uint32_t offset, info, target, addend;
} Reloc;

// A growable array of items of `size` bytes.
typedef struct {
  void *data;
  int len;
  int capacity;
} Array;

static FILE *output_file;
static bool object_mode;

static Array code;       // uint32_t: instructions in the host's byte order
static Array fixups;     // Fixup, in instruction order
static Array labels;     // Label *
static Array data_words; // DataWord
static StrBuf data;
static HashMap label_map;

static void *add(Array *array, size_t size) {
  if (array->len == array->capacity) {
    array->capacity = array->capacity * 2 + 64;
    array->data = realloc(array->data, array->capacity * size);
    if (!array->data)
      error("out of memory");
  }
  return (char *)array->data + array->len++ * size;
}

static void word(uint32_t value) {
  *(uint32_t *)add(&code, sizeof(uint32_t)) = value;
}

// The `names` of the opcodes the code generator uses.
static const char *mnemonic(int op) {
  switch (op) {
  case OP_LD: return "LD";
  case OP_ST: return "ST";
  case OP_ADD: return "ADD";
  case OP_ADDI: return "ADDI";
  case OP_SUB: return "SUB";
  case OP_SLT: return "SLT";
  case OP_BEQ: return "BEQ";
  case OP_BNE: return "BNE";
  case OP_JMP: return "JMP";
  case OP_JAL: return "JAL";
  case OP_JR: return "JR";
  case OP_AND: return "AND";
  case OP_OR: return "OR";
  case OP_XOR: return "XOR";
  case OP_SLL: return "SLL";
  case OP_SRL: return "SRL";
  case OP_SRA: return "SRA";
  case OP_LDB: return "LDB";
  case OP_LDH: return "LDH";
  case OP_STB: return "STB";
  case OP_STH: return "STH";
  case OP_SLTU: return "SLTU";
  case OP_MUL: return "MUL";
  case OP_DIV: return "DIV";
  case OP_MOD: return "MOD";
  case OP_MULH: return "MULH";
  case OP_DIVU: return "DIVU";
  case OP_JALR: return "JALR";
  case OP_LDIL: return "LDIL";
  case OP_LDIH: return "LDIH";
  }
  unreachable();
}

static uint32_t encode(int op, int rd, int rs1, int imm16) {
  return (uint32_t)op << 26 | (uint32_t)rd << 21 | (uint32_t)rs1 << 16 | (imm16 & 0xffff);
}

void as_open(FILE *out, bool object) {
  output_file = out;
  object_mode = object;
}

//
// Instructions
//

void as_r(int op, int rd, int rs1, int rs2) {
  if (!object_mode) {
    fprintf(output_file, "    %s R%d, R%d, R%d\n", mnemonic(op), rd, rs1, rs2);
    return;
  }
  word(encode(op, rd, rs1, rs2 << 11));
}

void as_f(int op2, int rd, int rs1, int rs2) {
  static const char *const names[] = {"FADD", "FSUB", "FMUL", "FDIV", "FABS", "FNEG", "FSQRT",
                                      "FFTS", "FSTF", "FFTU", "FUTF", "FEQ", "FLT", "FLE"};
  if (!object_mode) {
    if (op2 >= F_FTS && op2 <= F_UTF)
      fprintf(output_file, "    %s R%d, R%d\n", names[op2], rd, rs1);
    else
      fprintf(output_file, "    %s R%d, R%d, R%d\n", names[op2], rd, rs1, rs2);
    return;
  }
  word((uint32_t)0x39 << 26 | (uint32_t)op2 << 20 | (uint32_t)rd << 15 | (uint32_t)rs1 << 10 |
       (uint32_t)rs2 << 5);
}

void as_addi(int rd, int rs1, int imm) {
  if (!object_mode) {
    fprintf(output_file, "    ADDI R%d, R%d, %d\n", rd, rs1, imm);
    return;
  }
  if (imm < -32768 || imm > 32767)
    error("immediate out of range: %d", imm);
  word(encode(OP_ADDI, rd, rs1, imm));
}

void as_mem(int op, int reg, int base, int offset) {
  if (!object_mode) {
    if (op == OP_ST || op == OP_STB || op == OP_STH)
      fprintf(output_file, "    %s [R%d%+d], R%d\n", mnemonic(op), base, offset, reg);
    else
      fprintf(output_file, "    %s R%d, [R%d%+d]\n", mnemonic(op), reg, base, offset);
    return;
  }
  if (offset < -32768 || offset > 32767)
    error("offset out of range: %d", offset);
  word(encode(op, reg, base, offset));
}

void as_ldi(int op, int reg, unsigned value) {
  if (!object_mode) {
    fprintf(output_file, "    %s R%d, 0x%04X\n", mnemonic(op), reg, value);
    return;
  }
  word(encode(op, reg, 0, value));
}

void as_jr(int op, int reg) {
  if (!object_mode) {
    fprintf(output_file, "    %s R%d\n", mnemonic(op), reg);
    return;
  }
  word(encode(op, reg, 0, 0));
}

static void fixup(char *target, bool is_branch) {
  Fixup *f = add(&fixups, sizeof(Fixup));
  *f = (Fixup){.index = code.len, .target = target, .is_branch = is_branch};
}

// `name` must stay valid until as_close (also for the calls below).
void as_symbol(int op, int reg, char *name) {
  if (!object_mode) {
    fprintf(output_file, "    %s R%d, %s\n", mnemonic(op), reg, name);
    return;
  }
  fixup(name, false);
  word(encode(op, reg, 0, 0));
}

void as_branch(int op, int rs1, int rs2, char *target) {
  if (!object_mode) {
    fprintf(output_file, "    %s R%d, R%d, %s\n", mnemonic(op), rs1, rs2, target);
    return;
  }
  fixup(target, true);
  word(encode(op, rs2, rs1, 0)); // the rd field is rs2
}

void as_jump(int op, char *target) {
  if (!object_mode) {
    fprintf(output_file, "    %s %s\n", mnemonic(op), target);
    return;
  }
  fixup(target, true);
  word(encode(op, 0, 0, 0));
}

void as_inline(Token *tok, char *text) {
  if (object_mode)
    error_tok(tok, "inline assembly is not supported (only cc -S passes it through)");
  fprintf(output_file, "    %s\n", text);
}

//
// Labels and data
//

static bool in_data;

void as_label(char *name) {
  if (!object_mode) {
    fprintf(output_file, "%s:\n", name);
    return;
  }
  if (hashmap_get(&label_map, name))
    error("duplicate label: %s", name);
  Label *label = calloc(1, sizeof(Label));
  label->name = name;
  label->is_data = in_data;
  label->offset = in_data ? data.len : (uint32_t)code.len;
  *(Label **)add(&labels, sizeof(Label *)) = label;
  hashmap_put(&label_map, name, label);
}

// The code ends here.
void as_data(void) {
  // The linker (link.c) puts the code and the data of all units apart.
  if (!object_mode)
    fputs("; @data\n", output_file);
  in_data = true;
}

static void zeros(size_t n) {
  static const char block[64];
  for (; n > sizeof block; n -= sizeof block)
    sb_write(&data, block, sizeof block);
  sb_write(&data, block, n);
}

void as_zero(int count) {
  if (!object_mode) {
    fprintf(output_file, "    .ZERO %d\n", count);
    return;
  }
  if (count < 0 || count > 0x1000000)
    error("data too large: %d bytes", count);
  zeros(count);
}

void as_bytes(const unsigned char *p, int n) {
  if (!object_mode) {
    fputs("    .DB ", output_file);
    for (int i = 0; i < n; i++)
      fprintf(output_file, "%s%d", i ? ", " : "", p[i]);
    fputc('\n', output_file);
    return;
  }
  sb_write(&data, (const char *)p, n);
}

void as_word(char *name, int addend) {
  if (!object_mode) {
    if (addend)
      fprintf(output_file, "    .DWORD %s%+d\n", name, addend);
    else
      fprintf(output_file, "    .DWORD %s\n", name);
    return;
  }
  DataWord *w = add(&data_words, sizeof(DataWord));
  *w = (DataWord){data.len, name, addend};
  zeros(4);
}

//
// The object
//

// The label `name`, or NULL if it is a symbol of another unit.
static Label *resolve(char *name) {
  Label *label = hashmap_get(&label_map, name);
  if (!label && name[0] != '_')
    error("undefined symbol: %s", name);
  return label;
}

// Instructions a trampoline adds after its branch.
static int growth(Fixup *f) {
  int op = ((uint32_t *)code.data)[f->index] >> 26;
  return op == OP_JMP || op == OP_JAL ? 3 : 4;
}

// before[i] is the number of instructions the trampolines of the first i
// fixups add. Returns those added before the instruction `index`.
static uint32_t added_before(const uint32_t *before, uint32_t index) {
  Fixup *f = fixups.data;
  int low = 0, high = fixups.len;
  while (low < high) {
    int mid = (low + high) / 2;
    if (f[mid].index < index)
      low = mid + 1;
    else
      high = mid;
  }
  return before[low];
}

// Sends the branches whose target may be out of range through a trampoline, and
// returns the table of added_before. A trampoline moves what follows it, so
// this repeats until no other branch goes out of range.
static uint32_t *lay_out(void) {
  Fixup *f = fixups.data;
  uint32_t *before = calloc(fixups.len + 1, sizeof(uint32_t));
  for (int i = 0; i < fixups.len; i++) {
    f[i].label = resolve(f[i].target);
    if (f[i].is_branch && f[i].label && f[i].label->is_data)
      error("branch into data: %s", f[i].target);
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (int i = 0; i < fixups.len; i++)
      before[i + 1] = before[i] + (f[i].is_far ? growth(&f[i]) : 0);
    for (int i = 0; i < fixups.len; i++) {
      if (!f[i].is_branch || f[i].is_far)
        continue;
      bool far = !f[i].label;
      if (!far) {
        int64_t from = f[i].index + before[i];
        int64_t to = f[i].label->offset + added_before(before, f[i].label->offset);
        int64_t offset = (to - from - 1) * 4;
        far = offset < -32768 || offset > 32767;
      }
      if (far)
        f[i].is_far = changed = true;
    }
  }
  return before;
}

static void relocate(Array *relocs, Array *externs, HashMap *extern_map, uint32_t offset, int type,
                     char *name, Label *label, int addend) {
  uint32_t index = 0;
  if (!label) {
    // Numbered from 1 in the order of the first reference.
    index = (uintptr_t)hashmap_get(extern_map, name);
    if (!index) {
      *(char **)add(externs, sizeof(char *)) = name;
      index = externs->len;
      hashmap_put(extern_map, name, (void *)(uintptr_t)index);
    }
  }
  Reloc *r = add(relocs, sizeof(Reloc));
  *r = (Reloc){offset, type | index << 8, label ? label->value : 0, addend};
}

static int by_name(const void *a, const void *b) {
  return strcmp((*(Label *const *)a)->name, (*(Label *const *)b)->name);
}

static void put32(StrBuf *sb, uint32_t v) {
  char bytes[4] = {v >> 24, v >> 16, v >> 8, v};
  sb_write(sb, bytes, 4);
}

static void write_object(void) {
  uint32_t *before = lay_out();
  uint32_t code_size = (code.len + before[fixups.len]) * 4;

  Label **label = labels.data;
  for (int i = 0; i < labels.len; i++)
    label[i]->value = label[i]->is_data
                          ? code_size + label[i]->offset
                          : (label[i]->offset + added_before(before, label[i]->offset)) * 4;

  StrBuf image = {0};
  Array relocs = {0}, externs = {0};
  HashMap extern_map = {0};
  const uint32_t *insn = code.data;
  Fixup *f = fixups.data, *end = f + fixups.len;
  for (int i = 0; i < code.len; i++) {
    uint32_t value = insn[i];
    if (f == end || f->index != (uint32_t)i) {
      put32(&image, value);
      continue;
    }
    int op = value >> 26;
    if (!f->is_branch) {
      relocate(&relocs, &externs, &extern_map, image.len, op == OP_LDIH ? RELOC_HI16 : RELOC_LO16,
               f->target, f->label, 0);
      put32(&image, value);
    } else if (!f->is_far) {
      uint32_t offset = f->label->value - (image.len + 4);
      put32(&image, value | (offset & 0xffff));
    } else {
      // A conditional branch: taken to the trampoline, else around it.
      if (op == OP_BEQ || op == OP_BNE) {
        put32(&image, value | 4);
        put32(&image, encode(OP_JMP, 0, 0, 12));
      } else {
        put32(&image, value);
      }
      relocate(&relocs, &externs, &extern_map, image.len, RELOC_HI16, f->target, f->label, 0);
      put32(&image, encode(OP_LDIH, TRAMPOLINE_REG, 0, 0));
      relocate(&relocs, &externs, &extern_map, image.len, RELOC_LO16, f->target, f->label, 0);
      put32(&image, encode(OP_LDIL, TRAMPOLINE_REG, 0, 0));
      put32(&image, encode(op == OP_JAL ? OP_JALR : OP_JR, TRAMPOLINE_REG, 0, 0));
    }
    f++;
  }
  assert(image.len == code_size);

  zeros(-data.len & 3);
  if (data.len)
    sb_write(&image, data.data, data.len);
  DataWord *w = data_words.data;
  for (int i = 0; i < data_words.len; i++)
    relocate(&relocs, &externs, &extern_map, code_size + w[i].offset, RELOC_WORD32, w[i].target,
             resolve(w[i].target), w[i].addend);

  // The tables: definitions (the names starting with "_", in order), externs,
  // relocations and the names.
  Array definitions = {0};
  for (int i = 0; i < labels.len; i++)
    if (label[i]->name[0] == '_')
      *(Label **)add(&definitions, sizeof(Label *)) = label[i];
  if (definitions.len)
    qsort(definitions.data, definitions.len, sizeof(Label *), by_name);

  StrBuf tables = {0}, names = {0};
  Label **definition = definitions.data;
  for (int i = 0; i < definitions.len; i++) {
    put32(&tables, names.len);
    put32(&tables, definition[i]->value);
    sb_write(&names, definition[i]->name, strlen(definition[i]->name) + 1);
  }
  char **external = externs.data;
  for (int i = 0; i < externs.len; i++) {
    put32(&tables, names.len);
    sb_write(&names, external[i], strlen(external[i]) + 1);
  }
  Reloc *r = relocs.data;
  for (int i = 0; i < relocs.len; i++) {
    put32(&tables, r[i].offset);
    put32(&tables, r[i].info);
    put32(&tables, r[i].target);
    put32(&tables, r[i].addend);
  }

  StrBuf header = {0};
  sb_write(&header, "S32O", 4);
  put32(&header, code_size);
  put32(&header, image.len - code_size);
  put32(&header, definitions.len);
  put32(&header, externs.len);
  put32(&header, relocs.len);
  put32(&header, names.len);

  StrBuf *parts[] = {&header, &image, &tables, &names};
  for (int i = 0; i < 4; i++)
    if (parts[i]->len && fwrite(parts[i]->data, 1, parts[i]->len, output_file) != parts[i]->len)
      error("cannot write output: %s", strerror(errno));
}

// Writes the object; the text has been written as it came.
void as_close(void) {
  if (object_mode)
    write_object();
}
