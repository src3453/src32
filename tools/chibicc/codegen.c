// SRC32 code generator for chibicc (see README.md).
//
// A stack machine like the upstream x86-64 generator. emit.c writes it as the
// assembly language of tools/asm/asm.py or as an object.
//
// Values: a 32-bit value (int, long, pointer, float) is in R1; a 64-bit value
// (long long, double) has its low word in R1 and its high word in R2; a struct,
// union or array is represented by its address in R1. char and short values are
// kept sign- or zero-extended to 32 bits.
//
// Registers: R3/R4 second operand, R5..R9 scratch, R10 shift counts, R11 large
// offsets, R12 indirect call target. R14 belongs to the assembler (far-branch
// trampolines) and R30 is left for the module DATA base of WAX v4.
//
// Calls follow the stack ABI of doc/spec_WAX_v3.md §6: arguments are
// successive words at SP (64-bit values high word first), the area is a
// multiple of 8 bytes, variadic arguments are aligned to their type, and
// R1..R27 and R31 are caller-saved. Unlike the public ABI, structs may be passed
// by value (copied into the argument area), and a function returning a struct
// gets the address of the result as a hidden first argument.

#include "chibicc.h"

char *unit_name = "u";

static Obj *current_fn;
static int sp_extra;      // bytes pushed below the frame at this point
static char *return_label;

static void gen_expr(Node *node);
static void gen_stmt(Node *node);

static char *new_label(void) {
  static int id;
  return format("C%s_%d", unit_name, id++);
}

// Round up `n` to the nearest multiple of `align`.
int align_to(int n, int align) {
  return (n + align - 1) / align * align;
}

static bool is_aggregate(Type *ty) {
  return ty->kind == TY_STRUCT || ty->kind == TY_UNION;
}

static bool is_wide(Type *ty) {
  return ty->kind == TY_LLONG || ty->kind == TY_DOUBLE || ty->kind == TY_LDOUBLE;
}

static bool is_double(Type *ty) {
  return ty->kind == TY_DOUBLE || ty->kind == TY_LDOUBLE;
}

//
// Instruction helpers
//

static void move(int dst, int src) {
  as_r(OP_ADD, dst, src, 0);
}

static void imm(int reg, int64_t value) {
  uint32_t v = (uint32_t)value;
  int32_t s = (int32_t)v;
  if (-32768 <= s && s <= 32767) {
    as_addi(reg, 0, s);
    return;
  }
  as_ldi(OP_LDIH, reg, v >> 16);
  as_ldi(OP_LDIL, reg, v & 0xffff);
}

static void load_symbol(int reg, char *name) {
  as_symbol(OP_LDIH, reg, name);
  as_symbol(OP_LDIL, reg, name);
}

static void add_const(int dst, int src, int value) {
  if (-32768 <= value && value <= 32767) {
    as_addi(dst, src, value);
    return;
  }
  imm(11, value);
  as_r(OP_ADD, dst, src, 11);
}

static void mem(int op, int reg, int base, int offset) {
  if (offset < -32768 || offset > 32767) {
    add_const(11, base, offset);
    base = 11;
    offset = 0;
  }
  as_mem(op, reg, base, offset);
}

static void shift(int op, int dst, int src, int count) {
  if (count == 0) {
    if (dst != src)
      move(dst, src);
    return;
  }
  imm(10, count);
  as_r(op, dst, src, 10);
}

// Sign- or zero-extends the low `bits` of a register.
static void extend(int reg, int bits, bool is_unsigned) {
  if (bits >= 32)
    return;
  shift(OP_SLL, reg, reg, 32 - bits);
  shift(is_unsigned ? OP_SRL : OP_SRA, reg, reg, 32 - bits);
}

// Extends R1 to the register form of a char, short or _Bool type.
static void normalize(Type *ty) {
  if (is_integer(ty) && ty->size < 4)
    extend(1, ty->size * 8, ty->is_unsigned || ty->kind == TY_BOOL);
}

static void push(bool wide) {
  as_addi(28, 28, -8);
  mem(OP_ST, 1, 28, 0);
  if (wide)
    mem(OP_ST, 2, 28, 4);
  sp_extra += 8;
}

static void pop(int lo, int hi, bool wide) {
  mem(OP_LD, lo, 28, 0);
  if (wide)
    mem(OP_LD, hi, 28, 4);
  as_addi(28, 28, 8);
  sp_extra -= 8;
}

// Copies `size` bytes from the address in R`src` to the address in R`dst`.
// Clobbers R5..R8.
static void copy_mem(int dst, int src, int size) {
  move(6, src);
  move(7, dst);
  int rest = size;
  if (size > 64) {
    char *loop = new_label();
    add_const(8, 6, size & ~3);
    as_label(loop);
    mem(OP_LD, 5, 6, 0);
    mem(OP_ST, 5, 7, 0);
    as_addi(6, 6, 4);
    as_addi(7, 7, 4);
    as_branch(OP_BNE, 6, 8, loop);
    rest = size & 3;
  }
  int i = 0;
  for (; i + 4 <= rest; i += 4) {
    mem(OP_LD, 5, 6, i);
    mem(OP_ST, 5, 7, i);
  }
  for (; i < rest; i++) {
    mem(OP_LDB, 5, 6, i);
    mem(OP_STB, 5, 7, i);
  }
}

// Zero-fills `size` bytes at the address in R6. Clobbers R6 and R8.
static void zero_mem(int size) {
  int rest = size;
  if (size > 64) {
    char *loop = new_label();
    add_const(8, 6, size & ~3);
    as_label(loop);
    mem(OP_ST, 0, 6, 0);
    as_addi(6, 6, 4);
    as_branch(OP_BNE, 6, 8, loop);
    rest = size & 3;
  }
  int i = 0;
  for (; i + 4 <= rest; i += 4)
    mem(OP_ST, 0, 6, i);
  for (; i < rest; i++)
    mem(OP_STB, 0, 6, i);
}

//
// Runtime library calls (rt/*.c)
//

static void call_runtime(char *name, int words) {
  int area = align_to(words * 4, 8);
  as_jump(OP_JAL, format("_%s", name));
  as_addi(28, 28, area);
}

// f(x) where x is in R1 (and R2 if wide).
static void runtime_unary(char *name, bool wide) {
  as_addi(28, 28, -8);
  if (wide) {
    mem(OP_ST, 2, 28, 0);
    mem(OP_ST, 1, 28, 4);
  } else {
    mem(OP_ST, 1, 28, 0);
  }
  call_runtime(name, wide ? 2 : 1);
}

// f(a, b) with a in R1/R2 and b in R3/R4.
static void runtime_binary(char *name, bool wide_a, bool wide_b) {
  int words = (wide_a ? 2 : 1) + (wide_b ? 2 : 1);
  as_addi(28, 28, -align_to(words * 4, 8));
  int offset = 0;
  if (wide_a) {
    mem(OP_ST, 2, 28, 0);
    mem(OP_ST, 1, 28, 4);
    offset = 8;
  } else {
    mem(OP_ST, 1, 28, 0);
    offset = 4;
  }
  if (wide_b) {
    mem(OP_ST, 4, 28, offset);
    mem(OP_ST, 3, 28, offset + 4);
  } else {
    mem(OP_ST, 3, 28, offset);
  }
  call_runtime(name, words);
}

//
// Addresses, loads, stores and conversions
//

// Computes the address of a node into R1.
static void gen_addr(Node *node) {
  switch (node->kind) {
  case ND_VAR:
    // Variable-length array, which is always local.
    if (node->var->ty->kind == TY_VLA) {
      mem(OP_LD, 1, 29, node->var->offset);
      return;
    }
    if (node->var->is_local) {
      add_const(1, 29, node->var->offset);
      return;
    }
    load_symbol(1, node->var->name);
    return;
  case ND_DEREF:
    gen_expr(node->lhs);
    return;
  case ND_COMMA:
    gen_expr(node->lhs);
    gen_addr(node->rhs);
    return;
  case ND_MEMBER:
    gen_addr(node->lhs);
    if (node->member->offset)
      add_const(1, 1, node->member->offset);
    return;
  case ND_FUNCALL:
    if (node->ret_buffer) {
      gen_expr(node);
      return;
    }
    break;
  case ND_ASSIGN:
  case ND_COND:
    if (is_aggregate(node->ty)) {
      gen_expr(node);
      return;
    }
    break;
  case ND_VLA_PTR:
    add_const(1, 29, node->var->offset);
    return;
  default:
    break;
  }

  error_tok(node->tok, "not an lvalue");
}

// Loads a value from the address in R1.
static void load(Type *ty) {
  switch (ty->kind) {
  case TY_ARRAY:
  case TY_STRUCT:
  case TY_UNION:
  case TY_FUNC:
  case TY_VLA:
    // Represented by their address.
    return;
  default:
    break;
  }

  if (is_wide(ty)) {
    mem(OP_LD, 2, 1, 0);
    mem(OP_LD, 1, 1, 4);
    return;
  }
  if (ty->size == 1)
    mem(OP_LDB, 1, 1, 0);
  else if (ty->size == 2)
    mem(OP_LDH, 1, 1, 0);
  else
    mem(OP_LD, 1, 1, 0);
  // LDB and LDH zero-extend.
  if (ty->size < 4 && !ty->is_unsigned && ty->kind != TY_BOOL)
    extend(1, ty->size * 8, false);
}

// Stores R1 (R2) to the address on top of the stack, and pops it.
static void store(Type *ty) {
  pop(3, 0, false);

  if (is_aggregate(ty)) {
    copy_mem(3, 1, ty->size);
    return;
  }
  if (is_wide(ty)) {
    mem(OP_ST, 2, 3, 0);
    mem(OP_ST, 1, 3, 4);
    return;
  }
  if (ty->size == 1)
    mem(OP_STB, 1, 3, 0);
  else if (ty->size == 2)
    mem(OP_STH, 1, 3, 0);
  else
    mem(OP_ST, 1, 3, 0);
}

// Sets R5 to a value that is zero exactly when R1 (R2) compares equal to zero.
static void test_zero(Type *ty) {
  if (ty->kind == TY_FLOAT) {
    as_r(OP_ADD, 5, 1, 1); // drops the sign: -0.0 is zero
  } else if (is_double(ty)) {
    as_r(OP_ADD, 5, 2, 2);
    as_r(OP_OR, 5, 5, 1);
  } else if (ty->kind == TY_LLONG) {
    as_r(OP_OR, 5, 1, 2);
  } else {
    move(5, 1);
  }
}

static void branch_if_zero(Type *ty, char *target) {
  test_zero(ty);
  as_branch(OP_BEQ, 5, 0, target);
}

static void branch_if_nonzero(Type *ty, char *target) {
  test_zero(ty);
  as_branch(OP_BNE, 5, 0, target);
}

// R1 = !R1 for a 0/1 value.
static void invert(void) {
  imm(6, 1);
  as_r(OP_XOR, 1, 1, 6);
}

static void cast(Type *from, Type *to) {
  if (to->kind == TY_VOID)
    return;

  if (to->kind == TY_BOOL) {
    test_zero(from);
    as_r(OP_SLTU, 1, 0, 5);
    return;
  }

  bool to_unsigned = to->is_unsigned;

  if (from->kind == TY_FLOAT) {
    if (to->kind == TY_FLOAT)
      return;
    if (is_double(to)) {
      runtime_unary("__extendsfdf2", false);
    } else if (opt_fpu && to->kind != TY_LLONG) {
      as_f(to_unsigned && to->size == 4 ? F_FTU : F_FTS, 1, 1, 0);
      normalize(to);
    } else if (to->kind == TY_LLONG) {
      runtime_unary(to_unsigned ? "__fixunssfdi" : "__fixsfdi", false);
    } else {
      runtime_unary(to_unsigned && to->size == 4 ? "__fixunssfsi" : "__fixsfsi", false);
      normalize(to);
    }
    return;
  }

  if (is_double(from)) {
    if (is_double(to))
      return;
    if (to->kind == TY_FLOAT) {
      runtime_unary("__truncdfsf2", true);
    } else if (to->kind == TY_LLONG) {
      runtime_unary(to_unsigned ? "__fixunsdfdi" : "__fixdfdi", true);
    } else {
      runtime_unary(to_unsigned && to->size == 4 ? "__fixunsdfsi" : "__fixdfsi", true);
      normalize(to);
    }
    return;
  }

  if (from->kind == TY_LLONG) {
    if (to->kind == TY_FLOAT)
      runtime_unary(from->is_unsigned ? "__floatundisf" : "__floatdisf", true);
    else if (is_double(to))
      runtime_unary(from->is_unsigned ? "__floatundidf" : "__floatdidf", true);
    else if (to->kind != TY_LLONG)
      normalize(to);
    return;
  }

  // From a 32-bit or narrower integer, a pointer or an aggregate address.
  if (to->kind == TY_FLOAT) {
    if (opt_fpu)
      as_f(from->is_unsigned ? F_UTF : F_STF, 1, 1, 0);
    else
      runtime_unary(from->is_unsigned ? "__floatunsisf" : "__floatsisf", false);
  } else if (is_double(to)) {
    runtime_unary(from->is_unsigned ? "__floatunsidf" : "__floatsidf", false);
  } else if (to->kind == TY_LLONG) {
    if (from->is_unsigned || from->kind == TY_BOOL)
      imm(2, 0);
    else
      shift(OP_SRA, 2, 1, 31);
  } else {
    normalize(to);
  }
}

//
// Bit-fields. The target is big-endian: the first field of a storage unit is in
// its most significant bits.
//

static int bitfield_shift(Member *m) {
  return m->ty->size * 8 - m->bit_offset - m->bit_width;
}

static bool bitfield_unsigned(Member *m) {
  return m->ty->is_unsigned || m->ty->kind == TY_BOOL;
}

static void load_bitfield(Member *m) {
  if (m->ty->size > 4)
    error_tok(m->name, "64-bit bit-fields are not supported");
  shift(OP_SLL, 1, 1, 32 - m->bit_width - bitfield_shift(m));
  shift(bitfield_unsigned(m) ? OP_SRL : OP_SRA, 1, 1, 32 - m->bit_width);
}

static void assign_bitfield(Node *node) {
  Member *m = node->lhs->member;
  uint32_t mask = m->bit_width >= 32 ? 0xffffffffu : (1u << m->bit_width) - 1;
  int sh = bitfield_shift(m);
  int load_op = m->ty->size == 1 ? OP_LDB : m->ty->size == 2 ? OP_LDH : OP_LD;
  int store_op = m->ty->size == 1 ? OP_STB : m->ty->size == 2 ? OP_STH : OP_ST;

  // The address of the storage unit is on the stack and the value in R1.
  imm(5, mask);
  as_r(OP_AND, 5, 1, 5);
  shift(OP_SLL, 5, 5, sh);
  pop(3, 0, false);
  mem(load_op, 6, 3, 0);
  imm(7, ~(mask << sh));
  as_r(OP_AND, 6, 6, 7);
  as_r(OP_OR, 6, 6, 5);
  mem(store_op, 6, 3, 0);
  // The value of the expression is the new value of the field.
  extend(1, m->bit_width, bitfield_unsigned(m));
}

//
// Function calls
//

static int arg_size(Type *ty) {
  if (is_aggregate(ty))
    return align_to(ty->size, 4);
  return is_wide(ty) ? 8 : 4;
}

// Moves the pushed temporaries down so that they stay at the top of the stack.
static void gen_alloca(Node *node) {
  gen_expr(node->args);
  as_addi(1, 1, 7);
  imm(5, -8);
  as_r(OP_AND, 1, 1, 5);
  as_r(OP_SUB, 28, 28, 1);
  if (sp_extra) {
    as_r(OP_ADD, 6, 28, 1); // the old stack pointer
    for (int i = 0; i < sp_extra; i += 4) {
      mem(OP_LD, 5, 6, i);
      mem(OP_ST, 5, 28, i);
    }
  }
  add_const(1, 28, sp_extra);
}

static void gen_funcall(Node *node) {
  // The callee of a VLA's alloca has no type of its own; use the variable's.
  bool direct = node->lhs->kind == ND_VAR && node->lhs->var->ty->kind == TY_FUNC &&
                !node->lhs->var->is_local;
  // The builtin keeps its C name; a declaration by the program is mangled.
  if (direct && (!strcmp(node->lhs->var->name, "alloca") ||
                 !strcmp(node->lhs->var->name, "_alloca"))) {
    gen_alloca(node);
    return;
  }

  int params = 0;
  for (Type *p = node->func_ty->params; p; p = p->next)
    params++;

  // Offsets of the arguments in the argument area.
  int count = 0;
  for (Node *arg = node->args; arg; arg = arg->next)
    count++;
  int *offsets = calloc(count + 1, sizeof(int));
  int size = node->ret_buffer ? 4 : 0;
  int i = 0;
  for (Node *arg = node->args; arg; arg = arg->next, i++) {
    if (node->func_ty->is_variadic && params && i >= params && !is_aggregate(arg->ty))
      size = align_to(size, arg->ty->align > 4 ? 8 : 4);
    offsets[i] = size;
    size += arg_size(arg->ty);
  }
  int area = align_to(size, 8);

  if (area) {
    add_const(28, 28, -area);
    sp_extra += area;
  }

  i = 0;
  for (Node *arg = node->args; arg; arg = arg->next, i++) {
    gen_expr(arg);
    if (is_aggregate(arg->ty)) {
      add_const(9, 28, offsets[i]);
      copy_mem(9, 1, arg->ty->size);
    } else if (is_wide(arg->ty)) {
      mem(OP_ST, 2, 28, offsets[i]);
      mem(OP_ST, 1, 28, offsets[i] + 4);
    } else {
      mem(OP_ST, 1, 28, offsets[i]);
    }
  }
  free(offsets);

  if (!direct) {
    gen_expr(node->lhs);
    move(12, 1);
  }
  if (node->ret_buffer) {
    add_const(5, 29, node->ret_buffer->offset);
    mem(OP_ST, 5, 28, 0);
  }

  if (direct)
    as_jump(OP_JAL, node->lhs->var->name);
  else
    as_jr(OP_JALR, 12);

  if (area) {
    add_const(28, 28, area);
    sp_extra -= area;
  }

  if (node->ret_buffer)
    add_const(1, 29, node->ret_buffer->offset);
  else
    normalize(node->ty);
}

//
// Operators
//

// a is in R1 and b in R3, as for the runtime routines.
static void gen_fpu_binary(Node *node) {
  switch (node->kind) {
  case ND_ADD: as_f(F_ADD, 1, 1, 3); return;
  case ND_SUB: as_f(F_SUB, 1, 1, 3); return;
  case ND_MUL: as_f(F_MUL, 1, 1, 3); return;
  case ND_DIV: as_f(F_DIV, 1, 1, 3); return;
  case ND_EQ: as_f(F_EQ, 1, 1, 3); return;
  case ND_NE: as_f(F_EQ, 1, 1, 3); invert(); return;
  case ND_LT: as_f(F_LT, 1, 1, 3); return;
  case ND_LE: as_f(F_LE, 1, 1, 3); return;
  default: error_tok(node->tok, "invalid expression");
  }
}

static void gen_float_binary(Node *node, bool wide) {
  if (opt_fpu && !wide) {
    gen_fpu_binary(node);
    return;
  }
  char *op = NULL;
  switch (node->kind) {
  case ND_ADD: op = "add"; break;
  case ND_SUB: op = "sub"; break;
  case ND_MUL: op = "mul"; break;
  case ND_DIV: op = "div"; break;
  case ND_EQ: op = "eq"; break;
  case ND_NE: op = "ne"; break;
  case ND_LT: op = "lt"; break;
  case ND_LE: op = "le"; break;
  default: error_tok(node->tok, "invalid expression");
  }

  bool compare = node->kind == ND_EQ || node->kind == ND_NE ||
                 node->kind == ND_LT || node->kind == ND_LE;
  runtime_binary(format("__%s%s%s", op, wide ? "df" : "sf", compare ? "2" : "3"), wide, wide);

  // The comparison routines return a value that compares with 0 like a ? b.
  switch (node->kind) {
  case ND_EQ:
    as_r(OP_SLTU, 1, 0, 1);
    invert();
    return;
  case ND_NE:
    as_r(OP_SLTU, 1, 0, 1);
    return;
  case ND_LT:
    as_r(OP_SLT, 1, 1, 0);
    return;
  case ND_LE:
    as_r(OP_SLT, 1, 0, 1);
    invert();
    return;
  default:
    return;
  }
}

// a < b for 64-bit values a = R2:R1 and b = R4:R3 (or swapped), into R1.
static void less_than_64(bool is_unsigned, bool swap) {
  int alo = swap ? 3 : 1, ahi = swap ? 4 : 2;
  int blo = swap ? 1 : 3, bhi = swap ? 2 : 4;
  int op = is_unsigned ? OP_SLTU : OP_SLT;
  as_r(op, 5, ahi, bhi);
  as_r(op, 6, bhi, ahi);
  as_r(OP_SLTU, 7, alo, blo);
  as_r(OP_OR, 6, 6, 5); // high words differ
  imm(8, 1);
  as_r(OP_SLTU, 6, 6, 8); // high words equal
  as_r(OP_AND, 7, 7, 6);
  as_r(OP_OR, 1, 5, 7);
}

// a = R2:R1, b = R4:R3 (the shift count of a shift is in R3).
static void gen_long_binary(Node *node) {
  bool u = node->lhs->ty->is_unsigned;
  switch (node->kind) {
  case ND_ADD:
    as_r(OP_ADD, 5, 1, 3);
    as_r(OP_SLTU, 6, 5, 1);
    as_r(OP_ADD, 2, 2, 4);
    as_r(OP_ADD, 2, 2, 6);
    move(1, 5);
    return;
  case ND_SUB:
    as_r(OP_SLTU, 6, 1, 3);
    as_r(OP_SUB, 1, 1, 3);
    as_r(OP_SUB, 2, 2, 4);
    as_r(OP_SUB, 2, 2, 6);
    return;
  case ND_MUL:
    // MULH is signed: correct it to the unsigned high word.
    as_r(OP_MULH, 5, 1, 3);
    shift(OP_SRA, 6, 1, 31);
    as_r(OP_AND, 6, 6, 3);
    as_r(OP_ADD, 5, 5, 6);
    shift(OP_SRA, 6, 3, 31);
    as_r(OP_AND, 6, 6, 1);
    as_r(OP_ADD, 5, 5, 6);
    as_r(OP_MUL, 2, 2, 3);
    as_r(OP_MUL, 4, 4, 1);
    as_r(OP_ADD, 2, 2, 4);
    as_r(OP_ADD, 2, 2, 5);
    as_r(OP_MUL, 1, 1, 3);
    return;
  case ND_DIV:
    runtime_binary(u ? "__udivdi3" : "__divdi3", true, true);
    return;
  case ND_MOD:
    runtime_binary(u ? "__umoddi3" : "__moddi3", true, true);
    return;
  case ND_BITAND:
    as_r(OP_AND, 1, 1, 3);
    as_r(OP_AND, 2, 2, 4);
    return;
  case ND_BITOR:
    as_r(OP_OR, 1, 1, 3);
    as_r(OP_OR, 2, 2, 4);
    return;
  case ND_BITXOR:
    as_r(OP_XOR, 1, 1, 3);
    as_r(OP_XOR, 2, 2, 4);
    return;
  case ND_SHL:
    runtime_binary("__ashldi3", true, false);
    return;
  case ND_SHR:
    runtime_binary(u ? "__lshrdi3" : "__ashrdi3", true, false);
    return;
  case ND_EQ:
  case ND_NE:
    as_r(OP_XOR, 5, 1, 3);
    as_r(OP_XOR, 6, 2, 4);
    as_r(OP_OR, 5, 5, 6);
    as_r(OP_SLTU, 1, 0, 5);
    if (node->kind == ND_EQ)
      invert();
    return;
  case ND_LT:
    less_than_64(u, false);
    return;
  case ND_LE:
    less_than_64(u, true);
    invert();
    return;
  default:
    error_tok(node->tok, "invalid expression");
  }
}

// a = R1, b = R3.
static void gen_int_binary(Node *node) {
  bool u = node->lhs->ty->is_unsigned;
  switch (node->kind) {
  case ND_ADD:
    as_r(OP_ADD, 1, 1, 3);
    return;
  case ND_SUB:
    as_r(OP_SUB, 1, 1, 3);
    return;
  case ND_MUL:
    as_r(OP_MUL, 1, 1, 3);
    return;
  case ND_DIV:
    as_r(node->ty->is_unsigned ? OP_DIVU : OP_DIV, 1, 1, 3);
    return;
  case ND_MOD:
    if (node->ty->is_unsigned) {
      as_r(OP_DIVU, 5, 1, 3);
      as_r(OP_MUL, 5, 5, 3);
      as_r(OP_SUB, 1, 1, 5);
    } else {
      as_r(OP_MOD, 1, 1, 3);
    }
    return;
  case ND_BITAND:
    as_r(OP_AND, 1, 1, 3);
    return;
  case ND_BITOR:
    as_r(OP_OR, 1, 1, 3);
    return;
  case ND_BITXOR:
    as_r(OP_XOR, 1, 1, 3);
    return;
  case ND_SHL:
    as_r(OP_SLL, 1, 1, 3);
    return;
  case ND_SHR:
    as_r(u ? OP_SRL : OP_SRA, 1, 1, 3);
    return;
  case ND_EQ:
  case ND_NE:
    as_r(OP_SUB, 5, 1, 3);
    as_r(OP_SLTU, 1, 0, 5);
    if (node->kind == ND_EQ)
      invert();
    return;
  case ND_LT:
    as_r(u ? OP_SLTU : OP_SLT, 1, 1, 3);
    return;
  case ND_LE:
    as_r(u ? OP_SLTU : OP_SLT, 1, 3, 1);
    invert();
    return;
  default:
    error_tok(node->tok, "invalid expression");
  }
}

static void gen_binary(Node *node) {
  Type *ty = node->lhs->ty;
  bool wide_lhs = is_wide(ty);
  bool wide_rhs = is_wide(node->rhs->ty);
  bool is_shift = node->kind == ND_SHL || node->kind == ND_SHR;

  if (node->rhs->kind == ND_NUM && is_integer(node->rhs->ty) && !wide_rhs) {
    gen_expr(node->lhs);
    imm(3, node->rhs->val);
  } else {
    gen_expr(node->rhs);
    push(wide_rhs);
    gen_expr(node->lhs);
    pop(3, 4, wide_rhs);
  }

  if (ty->kind == TY_FLOAT) {
    gen_float_binary(node, false);
  } else if (is_double(ty)) {
    gen_float_binary(node, true);
  } else if (wide_lhs) {
    gen_long_binary(node);
  } else {
    // A 64-bit shift count only contributes its low word.
    if (wide_rhs && !is_shift)
      error_tok(node->tok, "invalid expression");
    gen_int_binary(node);
  }
}

static void gen_expr(Node *node) {
  switch (node->kind) {
  case ND_NULL_EXPR:
    return;
  case ND_NUM: {
    if (node->ty->kind == TY_FLOAT) {
      float f = node->fval;
      uint32_t bits;
      memcpy(&bits, &f, 4);
      imm(1, bits);
      return;
    }
    if (is_double(node->ty)) {
      double d = node->fval;
      uint64_t bits;
      memcpy(&bits, &d, 8);
      imm(1, (uint32_t)bits);
      imm(2, (uint32_t)(bits >> 32));
      return;
    }
    imm(1, node->val);
    if (node->ty->kind == TY_LLONG)
      imm(2, (uint64_t)node->val >> 32);
    return;
  }
  case ND_NEG:
    gen_expr(node->lhs);
    if (node->ty->kind == TY_FLOAT || is_double(node->ty)) {
      imm(5, 0x80000000u);
      int reg = node->ty->kind == TY_FLOAT ? 1 : 2;
      as_r(OP_XOR, reg, reg, 5);
    } else if (node->ty->kind == TY_LLONG) {
      as_r(OP_SLTU, 5, 0, 1); // borrow
      as_r(OP_SUB, 1, 0, 1);
      as_r(OP_SUB, 2, 0, 2);
      as_r(OP_SUB, 2, 2, 5);
    } else {
      as_r(OP_SUB, 1, 0, 1);
    }
    return;
  case ND_VAR:
    gen_addr(node);
    load(node->ty);
    return;
  case ND_MEMBER:
    gen_addr(node);
    load(node->ty);
    if (node->member->is_bitfield)
      load_bitfield(node->member);
    return;
  case ND_DEREF:
    gen_expr(node->lhs);
    load(node->ty);
    return;
  case ND_ADDR:
    gen_addr(node->lhs);
    return;
  case ND_ASSIGN:
    gen_addr(node->lhs);
    push(false);
    gen_expr(node->rhs);
    if (node->lhs->kind == ND_MEMBER && node->lhs->member->is_bitfield) {
      assign_bitfield(node);
      return;
    }
    store(node->ty);
    return;
  case ND_STMT_EXPR:
    for (Node *n = node->body; n; n = n->next)
      gen_stmt(n);
    return;
  case ND_COMMA:
    gen_expr(node->lhs);
    gen_expr(node->rhs);
    return;
  case ND_CAST:
    gen_expr(node->lhs);
    cast(node->lhs->ty, node->ty);
    return;
  case ND_MEMZERO:
    add_const(6, 29, node->var->offset);
    zero_mem(node->var->ty->size);
    return;
  case ND_COND: {
    char *els = new_label();
    char *end = new_label();
    gen_expr(node->cond);
    branch_if_zero(node->cond->ty, els);
    gen_expr(node->then);
    as_jump(OP_JMP, end);
    as_label(els);
    gen_expr(node->els);
    as_label(end);
    return;
  }
  case ND_NOT:
    gen_expr(node->lhs);
    test_zero(node->lhs->ty);
    as_r(OP_SLTU, 1, 0, 5);
    invert();
    return;
  case ND_BITNOT:
    gen_expr(node->lhs);
    imm(5, -1);
    as_r(OP_XOR, 1, 1, 5);
    if (node->ty->kind == TY_LLONG)
      as_r(OP_XOR, 2, 2, 5);
    return;
  case ND_LOGAND: {
    char *no = new_label();
    char *end = new_label();
    gen_expr(node->lhs);
    branch_if_zero(node->lhs->ty, no);
    gen_expr(node->rhs);
    branch_if_zero(node->rhs->ty, no);
    imm(1, 1);
    as_jump(OP_JMP, end);
    as_label(no);
    imm(1, 0);
    as_label(end);
    return;
  }
  case ND_LOGOR: {
    char *yes = new_label();
    char *end = new_label();
    gen_expr(node->lhs);
    branch_if_nonzero(node->lhs->ty, yes);
    gen_expr(node->rhs);
    branch_if_nonzero(node->rhs->ty, yes);
    imm(1, 0);
    as_jump(OP_JMP, end);
    as_label(yes);
    imm(1, 1);
    as_label(end);
    return;
  }
  case ND_FUNCALL:
    gen_funcall(node);
    return;
  case ND_LABEL_VAL:
    load_symbol(1, node->unique_label);
    return;
  case ND_CAS:
  case ND_EXCH:
    error_tok(node->tok, "atomic operations are not supported on SRC32");
  default:
    gen_binary(node);
    return;
  }
}

//
// Statements
//

static void gen_switch(Node *node) {
  gen_expr(node->cond);
  bool wide = node->cond->ty->size == 8;

  for (Node *n = node->case_next; n; n = n->case_next) {
    if (n->begin == n->end) {
      char *next = wide ? new_label() : NULL;
      if (wide) {
        imm(4, (uint64_t)n->begin >> 32);
        as_branch(OP_BNE, 2, 4, next);
      }
      imm(3, n->begin);
      as_branch(OP_BEQ, 1, 3, n->label);
      if (wide)
        as_label(next);
      continue;
    }

    // [GNU] Case ranges
    if (wide)
      error_tok(n->tok, "64-bit case ranges are not supported");
    imm(3, n->begin);
    as_r(OP_SUB, 5, 1, 3);
    imm(6, n->end - n->begin);
    as_r(OP_SLTU, 7, 6, 5);
    as_branch(OP_BEQ, 7, 0, n->label);
  }

  if (node->default_case)
    as_jump(OP_JMP, node->default_case->label);
  as_jump(OP_JMP, node->brk_label);
  gen_stmt(node->then);
  as_label(node->brk_label);
}

static void gen_return(Node *node) {
  if (node->lhs) {
    gen_expr(node->lhs);
    Type *ty = node->lhs->ty;
    if (is_aggregate(ty)) {
      // The hidden first parameter holds the address of the result.
      mem(OP_LD, 3, 29, current_fn->params->offset);
      copy_mem(3, 1, ty->size);
      move(1, 3);
    }
  }
  as_jump(OP_JMP, return_label);
}

static void gen_stmt(Node *node) {
  switch (node->kind) {
  case ND_IF: {
    char *els = new_label();
    char *end = new_label();
    gen_expr(node->cond);
    branch_if_zero(node->cond->ty, els);
    gen_stmt(node->then);
    as_jump(OP_JMP, end);
    as_label(els);
    if (node->els)
      gen_stmt(node->els);
    as_label(end);
    return;
  }
  case ND_FOR: {
    char *begin = new_label();
    if (node->init)
      gen_stmt(node->init);
    as_label(begin);
    if (node->cond) {
      gen_expr(node->cond);
      branch_if_zero(node->cond->ty, node->brk_label);
    }
    gen_stmt(node->then);
    as_label(node->cont_label);
    if (node->inc)
      gen_expr(node->inc);
    as_jump(OP_JMP, begin);
    as_label(node->brk_label);
    return;
  }
  case ND_DO: {
    char *begin = new_label();
    as_label(begin);
    gen_stmt(node->then);
    as_label(node->cont_label);
    gen_expr(node->cond);
    branch_if_nonzero(node->cond->ty, begin);
    as_label(node->brk_label);
    return;
  }
  case ND_SWITCH:
    gen_switch(node);
    return;
  case ND_CASE:
    as_label(node->label);
    gen_stmt(node->lhs);
    return;
  case ND_BLOCK:
    for (Node *n = node->body; n; n = n->next)
      gen_stmt(n);
    return;
  case ND_GOTO:
    as_jump(OP_JMP, node->unique_label);
    return;
  case ND_GOTO_EXPR:
    gen_expr(node->lhs);
    as_jr(OP_JR, 1);
    return;
  case ND_LABEL:
    as_label(node->unique_label);
    gen_stmt(node->lhs);
    return;
  case ND_RETURN:
    gen_return(node);
    return;
  case ND_EXPR_STMT:
    gen_expr(node->lhs);
    return;
  case ND_ASM:
    as_inline(node->tok, node->asm_str);
    return;
  default:
    error_tok(node->tok, "invalid statement");
  }
}

//
// Functions and data
//

// Bytes of the argument area taken by the named parameters.
static int named_bytes(Obj *fn) {
  int size = 0;
  for (Obj *var = fn->params; var; var = var->next)
    size += arg_size(var->ty);
  return size;
}

static void assign_lvar_offsets(Obj *prog) {
  for (Obj *fn = prog; fn; fn = fn->next) {
    if (!fn->is_function || !fn->is_definition)
      continue;

    // Parameters stay where the caller put them: FP + 8 is the first word.
    int top = 8;
    for (Obj *var = fn->params; var; var = var->next) {
      var->offset = top;
      // A narrow scalar is in the low (last) bytes of its big-endian word.
      if (!is_aggregate(var->ty) && var->ty->size < 4)
        var->offset += 4 - var->ty->size;
      top += arg_size(var->ty);
    }

    int bottom = 0;
    for (Obj *var = fn->locals; var; var = var->next) {
      if (var->offset)
        continue;
      int align = var->align > 8 ? 8 : var->align < 1 ? 1 : var->align;
      bottom += var->ty->size;
      bottom = align_to(bottom, align);
      var->offset = -bottom;
    }
    fn->stack_size = align_to(bottom, 8);
  }
}

// Symbol names: `_name` for external symbols, `S<unit>_name` for local ones, so
// that they never collide with each other, with labels or with the runtime.
static char *mangle(Obj *var) {
  StrBuf sb = {0};
  if (var->is_static)
    sb_printf(&sb, "S%s_", unit_name);
  else
    sb_putc(&sb, '_');
  for (unsigned char *p = (unsigned char *)var->name; *p; p++) {
    if (isalnum(*p) || *p == '_')
      sb_putc(&sb, *p);
    else
      sb_printf(&sb, "_x%02X", *p);
  }
  return sb_take(&sb);
}

static void emit_data(Obj *prog) {
  for (Obj *var = prog; var; var = var->next) {
    if (var->is_function || !var->is_definition)
      continue;
    if (var->is_tls)
      error("thread-local variables are not supported: %s", var->name);

    // Every object starts on a word boundary: its size is padded to 4 bytes.
    int size = var->ty->size;
    int padded = align_to(size ? size : 1, 4);
    as_label(var->name);

    if (!var->init_data) {
      as_zero(padded);
      continue;
    }

    Relocation *rel = var->rel;
    int pos = 0;
    while (pos < padded) {
      if (rel && rel->offset == pos) {
        as_word(*rel->label, rel->addend);
        rel = rel->next;
        pos += 4;
        continue;
      }
      int end = rel && rel->offset < padded ? rel->offset : padded;
      int n = MIN(16, end - pos);
      unsigned char bytes[16];
      for (int i = 0; i < n; i++, pos++)
        bytes[i] = pos < size ? var->init_data[pos] : 0;
      as_bytes(bytes, n);
    }
  }
}

static void emit_text(Obj *prog) {
  for (Obj *fn = prog; fn; fn = fn->next) {
    if (!fn->is_function || !fn->is_definition)
      continue;
    // No code is emitted for unreferenced "static inline" functions.
    if (!fn->is_live)
      continue;

    current_fn = fn;
    return_label = new_label();
    sp_extra = 0;
    as_label(fn->name);

    as_addi(28, 28, -8);
    mem(OP_ST, 31, 28, 4);
    mem(OP_ST, 29, 28, 0);
    move(29, 28);
    if (fn->stack_size)
      add_const(28, 28, -fn->stack_size);

    if (fn->va_area) {
      add_const(5, 29, 8 + named_bytes(fn));
      mem(OP_ST, 5, 29, fn->va_area->offset);
    }

    gen_stmt(fn->body);
    assert(sp_extra == 0);

    // Reaching the end of main is equivalent to returning 0.
    if (!strcmp(fn->name, "_main"))
      imm(1, 0);

    as_label(return_label);
    move(28, 29);
    mem(OP_LD, 29, 28, 0);
    mem(OP_LD, 31, 28, 4);
    as_addi(28, 28, 8);
    as_jr(OP_JR, 31);
  }
}

void codegen(Obj *prog, FILE *out, bool object) {
  as_open(out, object);

  // Relocations and expressions refer to `Obj.name`, so renaming it is enough.
  for (Obj *var = prog; var; var = var->next)
    var->name = mangle(var);

  assign_lvar_offsets(prog);
  emit_text(prog);
  as_data();
  emit_data(prog);
  as_close();
}
