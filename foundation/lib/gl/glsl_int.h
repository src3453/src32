/* Internals shared by the parser and the code generator of the GLSL compiler. */
#ifndef FGL_GLSL_INT_H
#define FGL_GLSL_INT_H
#include "glsl.h"

typedef struct {
    uint8_t base, cols, rows; /* scalar 1x1, vecN 1xN, matN NxN */
    uint16_t array;
} gtype;

enum {
    /* expressions */
    N_NUM = 1, N_BOOL, N_IDENT, N_CALL, N_UNARY, N_BINARY, N_ASSIGN, N_COND, N_INDEX, N_FIELD,
    N_PREINC, N_POSTINC, N_COMMA,
    /* statements */
    N_DECL, N_BLOCK, N_IF, N_FOR, N_BREAK, N_CONTINUE, N_RETURN, N_DISCARD, N_EXPR, N_EMPTY,
    /* top level */
    N_FUNCTION, N_PARAM,
};

/* Operators of N_UNARY, N_BINARY, N_ASSIGN. */
enum {
    O_NONE, O_ADD, O_SUB, O_MUL, O_DIV, O_LT, O_GT, O_LE, O_GE, O_EQ, O_NE, O_AND, O_OR, O_XOR,
    O_NEG, O_NOT, O_PLUS,
};

/* Qualifiers of N_DECL and N_PARAM. */
enum { Q_NONE, Q_CONST, Q_ATTRIBUTE, Q_UNIFORM, Q_VARYING, Q_IN, Q_OUT, Q_INOUT };

typedef struct gnode gnode;
struct gnode {
    uint8_t kind, op, qual, is_int; /* is_int: an integer literal */
    uint16_t line;
    gtype type;                /* N_DECL, N_PARAM, N_FUNCTION (result), constructor calls */
    const char *name;          /* 0-terminated */
    float num;
    gnode *a, *b, *c, *d;      /* children */
    gnode *list;               /* arguments, statements, parameters */
    gnode *next;               /* sibling in a list */
};

struct glsl_shader {
    int stage;
    gnode *top; /* declarations and functions, linked by next */
};

/* ---- IR: straight-line VSI with virtual temporaries -------------------------- */

/* Register banks (the VSI encoding), plus the two kinds only values have. */
enum { B_V = 0, B_C = 1, B_R = 2, B_O = 3, B_LIT = 4, B_SAMPLER = 5 };

enum {
    I_MOV = 0x01, I_ADD, I_MUL, I_MAD, I_DP3, I_DP4, I_MIN, I_MAX, I_SLT, I_SGE, I_CMP, I_FRC, I_FLR, I_RCP,
    I_RSQ, I_EX2, I_LG2, I_LDC, I_TEX = 0x20, I_KIL = 0x21,
};

typedef struct {
    uint8_t bank, neg, abs, unused;
    uint16_t index; /* virtual register for B_R */
    uint8_t swz[4];
} isrc;

typedef struct {
    uint8_t op, sampler, nsrc, mask; /* mask bit i = lane i */
    uint8_t dbank;                   /* B_R or B_O */
    uint16_t dst;
    isrc s[3];
} iins;

#define MAX_IR 3000
#define MAX_VREGS 2800

typedef struct {
    iins *code;
    uint32_t count, vregs;
    float values[256][4]; /* literal constants */
    uint8_t used[256];    /* component mask of each literal register */
    uint32_t constants;   /* registers [0, constants) are taken */
    uint32_t first_literal;
    int uses_ldc, uses_fragcoord;
} iprogram;

/* What the two stages share: the interface of the program. */
typedef struct {
    glsl_program *prog; /* uniforms, attributes, registers */
    uint32_t varying_count;
    struct {
        char name[GLSL_NAME];
        gtype type;
        uint8_t slot;
    } varyings[16];
} iface;

/* Collects a shader's globals into the interface; 0 on error. */
int glsl_declare(const glsl_shader *s, iface *io, glsl_log *log);
/* Generates the IR of one stage; 0 on error. */
int glsl_generate(const glsl_shader *s, const iface *io, iprogram *out, glsl_arena *arena, glsl_log *log);
int glsl_components(gtype t);

void *glsl_alloc(glsl_arena *a, uint32_t bytes); /* zeroed; 0 when full */
void glsl_error(glsl_log *log, int line, const char *message, const char *detail);
int glsl_same(const char *a, const char *b);
#endif
