/* The fixed-function pipeline of GL 1.1 as VSI programs (spec_VPU.md §11.3):
 * one vertex program per vs key, one fragment program per fs key.
 *
 * Vertex inputs: v0 position, v1 colour, v2 normal, v3 texture coordinate
 * (the attribute layout of fgl_vertex). Varyings: o1/v1 colour, o2/v2
 * texture coordinate, o3.x/v3.x fog factor. Constants: gl_internal.h. */
#include "gl_internal.h"

enum { BV = 0, BC = 1, BR = 2, BO = 3 };
enum { MX = 8, MY = 4, MZ = 2, MW = 1, MXYZ = 14, MXY = 12, MALL = 15 };
enum {
    OP_MOV = 0x01, OP_ADD, OP_MUL, OP_MAD, OP_DP3, OP_DP4, OP_MIN, OP_MAX, OP_SLT, OP_SGE, OP_CMP,
    OP_RCP = 0x0E, OP_RSQ, OP_EX2, OP_LG2, OP_TEX = 0x20, OP_KIL = 0x21,
};

#define SWZ(a, b, c, d) ((uint32_t)((a) << 6 | (b) << 4 | (c) << 2 | (d)))
#define XYZW SWZ(0, 1, 2, 3)
#define XXXX SWZ(0, 0, 0, 0)
#define YYYY SWZ(1, 1, 1, 1)
#define ZZZZ SWZ(2, 2, 2, 2)
#define WWWW SWZ(3, 3, 3, 3)
#define NEG (1u << 13)
#define ABS (1u << 12)

static uint32_t src(uint32_t bank, uint32_t index, uint32_t swizzle) {
    return bank << 30 | index << 22 | swizzle << 14;
}
#define V(i) src(BV, (i), XYZW)
#define C(i) src(BC, (i), XYZW)
#define R(i) src(BR, (i), XYZW)
#define CS(i, s) src(BC, (i), (s))
#define RS(i, s) src(BR, (i), (s))
#define VS_(i, s) src(BV, (i), (s))

static uint32_t dst(uint32_t bank, uint32_t index, uint32_t mask) { return bank << 22 | index << 14 | mask << 10; }
#define DR(i, m) dst(BR, (i), (m))
#define DO(i, m) dst(BO, (i), (m))

/* Saturate flag on a dst. */
#define SAT (1u << 9)

static void emit(fgl_program *p, uint32_t op, uint32_t d, uint32_t s0, uint32_t s1, uint32_t s2) {
    if (p->count >= 256u) {
        p->count = 257u; /* too long: the caller fails */
        return;
    }
    uint32_t *w = p->words + p->count * 4u;
    w[0] = op << 24 | d;
    w[1] = s0;
    w[2] = s1;
    w[3] = s2;
    p->count++;
}
#define E1(p, op, d, a) emit(p, op, d, a, 0, 0)
#define E2(p, op, d, a, b) emit(p, op, d, a, b, 0)
#define E3(p, op, d, a, b, c) emit(p, op, d, a, b, c)

/* VS registers. */
enum { R_P = 0, R_N, R_ACC, R_L, R_S, R_A, R_H, R_C, R_T, R_M, R_V, R_F };

/* (light colour) x (material or vertex colour): a source for MAD. */
static uint32_t light_term(fgl_program *p, uint32_t constant, int tracked) {
    if (!tracked) return C(constant);
    E2(p, OP_MUL, DR(R_M, MXYZ), C(constant), V(1));
    return R(R_M);
}

/* R_S.z = (N.L > 0) ? max(N.H, 0)^shininess : 0. R_S.xy hold the clamped N.L, N.H. */
static void specular(fgl_program *p, const fgl_vs_key *k) {
    if (k->flags & VK_SHIN_ZERO) {
        E1(p, OP_MOV, DR(R_S, MZ), CS(C_K, YYYY));
    } else {
        E1(p, OP_LG2, DR(R_S, MZ), RS(R_S, YYYY));
        E2(p, OP_MUL, DR(R_S, MZ), RS(R_S, ZZZZ), CS(C_SHIN, XXXX));
        E1(p, OP_EX2, DR(R_S, MZ), RS(R_S, ZZZZ));
    }
    E3(p, OP_CMP, DR(R_S, MZ), RS(R_S, XXXX) | NEG, RS(R_S, ZZZZ), CS(C_K, XXXX));
}

/* reg.xyz = normalize(reg.xyz), using reg.w. */
static void normalize3(fgl_program *p, uint32_t reg) {
    E2(p, OP_DP3, DR(reg, MW), R(reg), R(reg));
    E1(p, OP_RSQ, DR(reg, MW), RS(reg, WWWW));
    E2(p, OP_MUL, DR(reg, MXYZ), R(reg), RS(reg, WWWW));
}

static void light(fgl_program *p, const fgl_vs_key *k, uint32_t i) {
    uint32_t lk = k->light[i], c = C_LIGHT + i * 8u;
    int local = (k->flags & VK_LOCAL_VIEWER) != 0;
    int amb = (k->flags & VK_TRACK_AMB) != 0, dif = (k->flags & VK_TRACK_DIF) != 0;
    int spe = (k->flags & VK_TRACK_SPE) != 0;
    if ((lk & LK_TYPE) == 1) { /* directional: the ambient term is in C_BASE / C_AMBSUM */
        E2(p, OP_DP3, DR(R_S, MX), R(R_N), C(c + L_POS));
        if (local) {
            E2(p, OP_ADD, DR(R_H, MXYZ), C(c + L_POS), R(R_V));
            normalize3(p, R_H);
            E2(p, OP_DP3, DR(R_S, MY), R(R_N), R(R_H));
        } else {
            E2(p, OP_DP3, DR(R_S, MY), R(R_N), C(c + L_HALF));
        }
        E2(p, OP_MAX, DR(R_S, MXY), R(R_S), CS(C_K, XXXX));
        specular(p, k);
        E3(p, OP_MAD, DR(R_ACC, MXYZ), light_term(p, c + L_DIF, dif), RS(R_S, XXXX), R(R_ACC));
        E3(p, OP_MAD, DR(R_ACC, MXYZ), light_term(p, c + L_SPE, spe), RS(R_S, ZZZZ), R(R_ACC));
        return;
    }
    /* Positional: L = normalize(light - P), d^2 in R_A.z, 1/d in R_A.w. */
    E2(p, OP_ADD, DR(R_L, MXYZ), C(c + L_POS), R(R_P) | NEG);
    E2(p, OP_DP3, DR(R_A, MZ), R(R_L), R(R_L));
    E1(p, OP_RSQ, DR(R_A, MW), RS(R_A, ZZZZ));
    E2(p, OP_MUL, DR(R_L, MXYZ), R(R_L), RS(R_A, WWWW));
    int scaled = 0;
    if (lk & LK_ATT) { /* 1 / (k0 + k1 d + k2 d^2) */
        E2(p, OP_MUL, DR(R_A, MY), RS(R_A, ZZZZ), RS(R_A, WWWW));
        E1(p, OP_MOV, DR(R_A, MX), CS(C_K, YYYY));
        E2(p, OP_DP3, DR(R_A, MX), R(R_A), C(c + L_ATT));
        E1(p, OP_RCP, DR(R_A, MX), RS(R_A, XXXX));
        scaled = 1;
    }
    if (lk & LK_SPOT) { /* (cos >= cos cutoff) * max(cos, 0)^exponent */
        E2(p, OP_DP3, DR(R_T, MX), R(R_L) | NEG, C(c + L_SPOT));
        E2(p, OP_SGE, DR(R_T, MY), RS(R_T, XXXX), CS(c + L_SPOT, WWWW));
        if (lk & LK_SPOT_EXP) {
            E2(p, OP_MAX, DR(R_T, MX), RS(R_T, XXXX), CS(C_K, XXXX));
            E1(p, OP_LG2, DR(R_T, MX), RS(R_T, XXXX));
            E2(p, OP_MUL, DR(R_T, MX), RS(R_T, XXXX), CS(c + L_ATT, WWWW));
            E1(p, OP_EX2, DR(R_T, MX), RS(R_T, XXXX));
            E2(p, OP_MUL, DR(R_T, MY), RS(R_T, YYYY), RS(R_T, XXXX));
        }
        if (scaled) E2(p, OP_MUL, DR(R_A, MX), RS(R_A, XXXX), RS(R_T, YYYY));
        else E1(p, OP_MOV, DR(R_A, MX), RS(R_T, YYYY));
        scaled = 1;
    }
    E2(p, OP_ADD, DR(R_H, MXYZ), R(R_L), local ? R(R_V) : C(C_Z));
    normalize3(p, R_H);
    E2(p, OP_DP3, DR(R_S, MX), R(R_N), R(R_L));
    E2(p, OP_DP3, DR(R_S, MY), R(R_N), R(R_H));
    E2(p, OP_MAX, DR(R_S, MXY), R(R_S), CS(C_K, XXXX));
    specular(p, k);
    if (amb) E2(p, OP_MUL, DR(R_C, MXYZ), C(c + L_AMB), V(1));
    else E1(p, OP_MOV, DR(R_C, MXYZ), C(c + L_AMB));
    E3(p, OP_MAD, DR(R_C, MXYZ), light_term(p, c + L_DIF, dif), RS(R_S, XXXX), R(R_C));
    E3(p, OP_MAD, DR(R_C, MXYZ), light_term(p, c + L_SPE, spe), RS(R_S, ZZZZ), R(R_C));
    if (scaled) E3(p, OP_MAD, DR(R_ACC, MXYZ), R(R_C), RS(R_A, XXXX), R(R_ACC));
    else E2(p, OP_ADD, DR(R_ACC, MXYZ), R(R_ACC), R(R_C));
}

int fgl_build_vs(const fgl_vs_key *k, fgl_program *p) {
    uint32_t f = k->flags, fog = f >> VK_FOG_SHIFT & 3u;
    int pre = (f & VK_PRE) != 0, lit = !pre && (f & VK_LIGHTING);
    p->count = 0;
    p->textures = 0;
    if (pre) {
        E1(p, OP_MOV, DO(0, MALL), V(0));
    } else {
        for (uint32_t r = 0; r < 4u; ++r) E2(p, OP_DP4, DO(0, MX >> r), V(0), C(C_MVP + r));
    }
    int positional = 0;
    for (uint32_t i = 0; i < 8u; ++i)
        if ((k->light[i] & LK_TYPE) == 2) positional = 1;
    int eye = !pre && (fog || (lit && (positional || (f & VK_LOCAL_VIEWER))));
    if (eye)
        for (uint32_t r = 0; r < 3u; ++r) E2(p, OP_DP4, DR(R_P, MX >> r), V(0), C(C_MV + r));
    if (lit) {
        for (uint32_t r = 0; r < 3u; ++r) E2(p, OP_DP3, DR(R_N, MX >> r), V(2), C(C_NRM + r));
        if (f & VK_NORMALIZE) normalize3(p, R_N);
        if (f & VK_LOCAL_VIEWER) {
            E2(p, OP_DP3, DR(R_V, MW), R(R_P), R(R_P));
            E1(p, OP_RSQ, DR(R_V, MW), RS(R_V, WWWW));
            E2(p, OP_MUL, DR(R_V, MXYZ), R(R_P) | NEG, RS(R_V, WWWW));
        }
        if (f & VK_TRACK_AMB) E3(p, OP_MAD, DR(R_ACC, MXYZ), C(C_AMBSUM), V(1), C(C_BASE));
        else E1(p, OP_MOV, DR(R_ACC, MXYZ), C(C_BASE));
        if (f & VK_TRACK_EMI) E2(p, OP_ADD, DR(R_ACC, MXYZ), R(R_ACC), V(1));
        for (uint32_t i = 0; i < 8u; ++i)
            if (k->light[i] & LK_TYPE) light(p, k, i);
        E1(p, OP_MOV, DO(1, MXYZ) | SAT, R(R_ACC));
        E1(p, OP_MOV, DO(1, MW) | SAT, (f & VK_TRACK_DIF) ? VS_(1, WWWW) : CS(C_MAT_D, WWWW));
    } else {
        E1(p, OP_MOV, DO(1, MALL), V(1));
    }
    if (f & VK_TEX) {
        if (f & VK_TEX_IDENTITY) {
            E1(p, OP_MOV, DO(2, MXY), V(3));
        } else {
            E2(p, OP_DP4, DO(2, MX), V(3), C(C_TEX));
            E2(p, OP_DP4, DO(2, MY), V(3), C(C_TEX + 1));
        }
    }
    if (fog) {
        uint32_t d = (pre ? VS_(2, XXXX) : RS(R_P, ZZZZ)) | ABS;
        if (fog == 1) {
            E3(p, OP_MAD, DO(3, MX) | SAT, d, CS(C_FOG, YYYY) | NEG, CS(C_FOG, XXXX));
        } else if (fog == 2) {
            E2(p, OP_MUL, DR(R_F, MX), d, CS(C_FOG, ZZZZ));
            E1(p, OP_EX2, DO(3, MX) | SAT, RS(R_F, XXXX));
        } else {
            E2(p, OP_MUL, DR(R_F, MX), d, CS(C_FOG, WWWW));
            E2(p, OP_MUL, DR(R_F, MX), RS(R_F, XXXX), RS(R_F, XXXX));
            E2(p, OP_MUL, DR(R_F, MX), RS(R_F, XXXX), CS(C_K, WWWW));
            E1(p, OP_EX2, DO(3, MX) | SAT, RS(R_F, XXXX));
        }
    }
    return p->count <= 256u;
}

/* FS registers: r0 colour, r1 texel, r2 and r3 temporaries. */
int fgl_build_fs(uint32_t k, fgl_program *p) {
    p->count = 0;
    p->textures = 0;
    if (k & FK_TEX) {
        uint32_t env = k >> FK_ENV_SHIFT & 7u;
        int rgb = (k & FK_TEX_RGB) != 0, alpha = (k & FK_TEX_ALPHA) != 0;
        E1(p, OP_TEX, DR(1, MALL), V(2)); /* sampler 0 */
        p->textures = 1;
        switch (env) {
        case 1: /* REPLACE */
            E1(p, OP_MOV, DR(0, MXYZ), rgb ? R(1) : V(1));
            E1(p, OP_MOV, DR(0, MW), alpha ? R(1) : V(1));
            break;
        case 2: /* DECAL */
            E2(p, OP_ADD, DR(2, MXYZ), R(1), V(1) | NEG);
            E3(p, OP_MAD, DR(0, MXYZ), R(2), RS(1, WWWW), V(1));
            E1(p, OP_MOV, DR(0, MW), V(1));
            break;
        case 3: /* BLEND */
            if (rgb) {
                E2(p, OP_ADD, DR(2, MXYZ), C(F_ENV), V(1) | NEG);
                E3(p, OP_MAD, DR(0, MXYZ), R(1), R(2), V(1));
            } else {
                E1(p, OP_MOV, DR(0, MXYZ), V(1));
            }
            E2(p, OP_MUL, DR(0, MW), V(1), R(1));
            break;
        case 4: /* ADD */
            if (rgb) E2(p, OP_ADD, DR(0, MXYZ), V(1), R(1));
            else E1(p, OP_MOV, DR(0, MXYZ), V(1));
            E2(p, OP_MUL, DR(0, MW), V(1), R(1));
            break;
        default: /* MODULATE */
            E2(p, OP_MUL, DR(0, MALL), V(1), R(1));
            break;
        }
    } else {
        E1(p, OP_MOV, DR(0, MALL), V(1));
    }
    uint32_t func = k >> FK_ALPHA_SHIFT & 7u; /* GL func - GL_NEVER; 7 = off */
    if (func == 0u) {
        E1(p, OP_KIL, 0, CS(F_K, WWWW) | NEG); /* NEVER: -1 < 0 kills every fragment */
    } else if (func <= 6u) {
        uint32_t a = RS(0, WWWW), ref = CS(F_K, XXXX);
        switch (func) {
        case 1: E2(p, OP_SLT, DR(3, MX), a, ref); break;            /* LESS */
        case 3: E2(p, OP_SGE, DR(3, MX), ref, a); break;            /* LEQUAL */
        case 4: E2(p, OP_SLT, DR(3, MX), ref, a); break;            /* GREATER */
        case 6: E2(p, OP_SGE, DR(3, MX), a, ref); break;            /* GEQUAL */
        default:                                                     /* EQUAL, NOTEQUAL */
            E2(p, OP_SGE, DR(3, MX), a, ref);
            E2(p, OP_SGE, DR(3, MY), ref, a);
            E2(p, OP_MUL, DR(3, MX), RS(3, XXXX), RS(3, YYYY));
            if (func == 5) E2(p, OP_ADD, DR(3, MX), RS(3, XXXX) | NEG, CS(F_K, WWWW));
            break;
        }
        E2(p, OP_ADD, DR(3, MX), RS(3, XXXX), CS(F_K, YYYY) | NEG);
        E1(p, OP_KIL, 0, RS(3, XXXX));
    }
    if (k & FK_FOG) {
        E2(p, OP_ADD, DR(2, MXYZ), R(0), C(F_FOG) | NEG);
        E3(p, OP_MAD, DR(0, MXYZ), R(2), VS_(3, XXXX), C(F_FOG));
    }
    E1(p, OP_MOV, DO(0, MALL), R(0));
    return p->count <= 64u;
}
