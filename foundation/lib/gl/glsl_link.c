/* GLSL compile and link: dead code removal, temporary register allocation
 * and the VSI encoding (doc/spec_Foundation_gl.md §5.3). */
#include "glsl_int.h"

static int componentwise(uint32_t op) {
    return op == I_MOV || op == I_ADD || op == I_MUL || op == I_MAD || op == I_MIN || op == I_MAX || op == I_SLT ||
           op == I_SGE || op == I_CMP || op == I_FRC || op == I_FLR;
}

/* The lanes of source k that an instruction reads. */
static uint32_t read_lanes(const iins *i, uint32_t k) {
    if (componentwise(i->op)) return i->mask;
    switch (i->op) {
    case I_DP3: return 7u;
    case I_DP4:
    case I_KIL: return 15u;
    case I_TEX: return 3u;
    case I_LDC: return k == 1u ? 1u : 0u;
    default: return 1u; /* RCP, RSQ, EX2, LG2 */
    }
}

/* ---- Dead code -------------------------------------------------------------------- */

static void eliminate(iprogram *p, uint8_t *live) {
    for (uint32_t v = 0; v < MAX_VREGS; ++v) live[v] = 0;
    for (uint32_t n = p->count; n-- > 0;) {
        iins *i = &p->code[n];
        if (i->op != I_KIL && i->dbank == B_R) {
            i->mask &= live[i->dst];
            if (!i->mask) {
                i->op = 0; /* removed */
                continue;
            }
        }
        for (uint32_t k = 0; k < i->nsrc; ++k) {
            if (i->s[k].bank != B_R) continue;
            uint32_t lanes = read_lanes(i, k);
            for (uint32_t l = 0; l < 4u; ++l)
                if (lanes >> l & 1u) live[i->s[k].index] |= (uint8_t)(1u << i->s[k].swz[l]);
        }
    }
    uint32_t at = 0;
    for (uint32_t n = 0; n < p->count; ++n)
        if (p->code[n].op) p->code[at++] = p->code[n];
    p->count = at;
}

/* "MOV o, r" where r has one definition and no other use writes o directly. */
static void coalesce_outputs(iprogram *p, uint32_t *uses, uint32_t *defs) {
    for (uint32_t v = 0; v < MAX_VREGS; ++v) uses[v] = defs[v] = 0;
    for (uint32_t n = 0; n < p->count; ++n) {
        const iins *i = &p->code[n];
        if (i->op != I_KIL && i->dbank == B_R) defs[i->dst] = defs[i->dst] ? ~0u : n + 1u;
        for (uint32_t k = 0; k < i->nsrc; ++k)
            if (i->s[k].bank == B_R) uses[i->s[k].index]++;
    }
    for (uint32_t n = 0; n < p->count; ++n) {
        iins *i = &p->code[n];
        if (i->op != I_MOV || i->dbank != B_O || i->s[0].bank != B_R || i->s[0].neg || i->s[0].abs) continue;
        uint32_t v = i->s[0].index;
        if (uses[v] != 1u || !defs[v] || defs[v] == ~0u) continue;
        iins *d = &p->code[defs[v] - 1u];
        int identity = d->mask == i->mask;
        for (uint32_t l = 0; l < 4u; ++l)
            if ((i->mask >> l & 1u) && i->s[0].swz[l] != l) identity = 0;
        if (!identity) continue;
        d->dbank = B_O, d->dst = i->dst;
        i->op = 0;
    }
    uint32_t at = 0;
    for (uint32_t n = 0; n < p->count; ++n)
        if (p->code[n].op) p->code[at++] = p->code[n];
    p->count = at;
}

/* ---- Registers ---------------------------------------------------------------------- */

typedef struct {
    uint32_t end;  /* last instruction that uses it */
    uint8_t comps, fixed, placed, reg;
    uint8_t map[4]; /* virtual component -> register component */
} vreg;

/* Linear scan over the straight-line code; components of registers are shared. */
static int allocate(iprogram *p, vreg *v, glsl_log *log) {
    for (uint32_t i = 0; i < MAX_VREGS; ++i) {
        v[i].end = 0, v[i].comps = v[i].fixed = v[i].placed = v[i].reg = 0;
        for (int c = 0; c < 4; ++c) v[i].map[c] = (uint8_t)c;
    }
    for (uint32_t n = 0; n < p->count; ++n) {
        const iins *i = &p->code[n];
        if (i->op != I_KIL && i->dbank == B_R) {
            v[i->dst].comps |= i->mask;
            if (i->op == I_TEX || i->op == I_LDC) v[i->dst].fixed = 1; /* lanes cannot move */
            if (v[i->dst].end < n) v[i->dst].end = n;
        }
        for (uint32_t k = 0; k < i->nsrc; ++k)
            if (i->s[k].bank == B_R) v[i->s[k].index].end = n;
    }
    uint32_t busy[16][4];
    for (int r = 0; r < 16; ++r)
        for (int c = 0; c < 4; ++c) busy[r][c] = 0;
    for (uint32_t n = 0; n < p->count; ++n) {
        const iins *i = &p->code[n];
        if (i->op == I_KIL || i->dbank != B_R || v[i->dst].placed) continue;
        vreg *x = &v[i->dst];
        uint32_t need = 0;
        for (int c = 0; c < 4; ++c) need += x->comps >> c & 1u;
        int best = -1;
        uint32_t best_free = 5;
        for (int r = 0; r < 16; ++r) {
            uint32_t free = 0, count = 0;
            for (int c = 0; c < 4; ++c)
                if (busy[r][c] <= n) free |= 1u << c, count++;
            if (x->fixed ? (free & x->comps) != x->comps : count < need) continue;
            if (count < best_free) best = r, best_free = count;
        }
        if (best < 0) {
            glsl_error(log, 0, "the shader needs more than 16 temporary registers", 0);
            return 0;
        }
        x->reg = (uint8_t)best;
        x->placed = 1;
        uint32_t taken = 0;
        if (!x->fixed) {
            for (int c = 0; c < 4; ++c) /* keep a component where it is when possible */
                if ((x->comps >> c & 1u) && busy[best][c] <= n) x->map[c] = (uint8_t)c, taken |= 1u << c;
            for (int c = 0; c < 4; ++c) {
                if (!(x->comps >> c & 1u) || (taken >> c & 1u && x->map[c] == c && busy[best][c] <= n)) continue;
                int to = 0;
                while (to < 3 && (busy[best][to] > n || (taken >> to & 1u))) ++to;
                x->map[c] = (uint8_t)to;
                taken |= 1u << to;
            }
        }
        for (int c = 0; c < 4; ++c)
            if (x->comps >> c & 1u) busy[best][x->map[c]] = x->end > n ? x->end : n + 1u;
    }
    for (uint32_t n = 0; n < p->count; ++n) {
        iins *i = &p->code[n];
        uint8_t lane_to[4] = {0, 1, 2, 3};
        uint8_t mask = i->mask;
        const vreg *d = i->op != I_KIL && i->dbank == B_R ? &v[i->dst] : 0;
        if (d) {
            mask = 0;
            for (int l = 0; l < 4; ++l)
                if (i->mask >> l & 1u) mask |= (uint8_t)(1u << d->map[l]);
        }
        int moves = componentwise(i->op);
        if (d && moves)
            for (int l = 0; l < 4; ++l) lane_to[l] = d->map[l];
        for (uint32_t k = 0; k < i->nsrc; ++k) {
            isrc *s = &i->s[k];
            uint8_t out[4];
            uint32_t lanes = read_lanes(i, k);
            if (!lanes) continue; /* the constant of LDC keeps its swizzle */
            int first = -1;
            for (int l = 0; l < 4; ++l) {
                if (!(lanes >> l & 1u)) continue;
                uint8_t c = s->bank == B_R ? v[s->index].map[s->swz[l]] : s->swz[l];
                out[lane_to[l]] = c;
                if (first < 0) first = lane_to[l];
            }
            uint32_t used = 0;
            for (int l = 0; l < 4; ++l)
                if (lanes >> l & 1u) used |= 1u << lane_to[l];
            for (int l = 0; l < 4; ++l) s->swz[l] = used >> l & 1u ? out[l] : out[first];
            if (s->bank == B_R) s->index = v[s->index].reg;
        }
        if (d) i->dst = d->reg;
        i->mask = mask;
    }
    return 1;
}

static void encode(const iprogram *p, uint32_t *words) {
    for (uint32_t n = 0; n < p->count; ++n) {
        const iins *i = &p->code[n];
        uint32_t *w = words + n * 4u;
        w[0] = (uint32_t)i->op << 24;
        if (i->op != I_KIL) {
            uint32_t m = i->mask, reversed = (m & 1u) << 3 | (m & 2u) << 1 | (m & 4u) >> 1 | (m & 8u) >> 3;
            w[0] |= (uint32_t)i->dbank << 22 | (uint32_t)i->dst << 14 | reversed << 10 | (uint32_t)i->sampler << 5;
        }
        for (uint32_t k = 0; k < 3u; ++k) {
            w[1 + k] = 0;
            if (k >= i->nsrc) continue;
            const isrc *s = &i->s[k];
            uint32_t swz = (uint32_t)s->swz[0] << 6 | (uint32_t)s->swz[1] << 4 | (uint32_t)s->swz[2] << 2 | s->swz[3];
            w[1 + k] = (uint32_t)s->bank << 30 | (uint32_t)s->index << 22 | swz << 14 | (uint32_t)s->neg << 13 |
                       (uint32_t)s->abs << 12;
        }
    }
}

/* ---- Compile and link -------------------------------------------------------------- */

static const gnode *global(const glsl_shader *s, const char *name, int qual) {
    for (const gnode *d = s->top; d; d = d->next)
        if (d->kind == N_DECL && d->qual == qual && glsl_same(d->name, name)) return d;
    return 0;
}

static uint32_t registers(const glsl_uniform *u) { return (uint32_t)u->cols * (u->array ? u->array : 1u); }

/* Attribute locations (bound names first) and the constant registers of uniforms. */
static int layout(const glsl_shader *vs, const glsl_shader *fs, const glsl_binding *bind, uint32_t nbind,
                  glsl_program *p, glsl_log *log) {
    p->attrib_mask = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < p->attrib_count; ++i) {
            glsl_attrib *a = &p->attribs[i];
            uint32_t need = (1u << a->cols) - 1u, at = 0;
            if (a->location != 255u) continue;
            int bound = -1;
            for (uint32_t k = 0; k < nbind; ++k)
                if (glsl_same(bind[k].name, a->name)) bound = (int)bind[k].location;
            if ((pass == 0) != (bound >= 0)) continue;
            if (bound >= 0) {
                at = (uint32_t)bound;
            } else {
                while (at + a->cols <= 16u && (p->attrib_mask & need << at)) ++at;
            }
            if (at + a->cols > 16u) {
                glsl_error(log, 0, "too many attributes", a->name);
                return 0;
            }
            a->location = (uint8_t)at;
            p->attrib_mask |= need << at;
        }
    uint32_t vreg_count = 0, freg_count = 0;
    for (uint32_t i = 0; i < p->uniform_count; ++i) {
        glsl_uniform *u = &p->uniforms[i];
        if (u->base == GLSL_SAMPLER2D) continue;
        if (vs && global(vs, u->name, Q_UNIFORM)) u->vs_reg = (int16_t)vreg_count, vreg_count += registers(u);
        if (fs && global(fs, u->name, Q_UNIFORM)) u->fs_reg = (int16_t)freg_count, freg_count += registers(u);
        if (vreg_count > 254u || freg_count > 254u) {
            glsl_error(log, 0, "too many uniform components", u->name);
            return 0;
        }
    }
    p->adjust = (int32_t)vreg_count;
    p->frag_origin = (int32_t)freg_count;
    return 1;
}

static void clear(void *q, uint32_t bytes) {
    uint32_t *w = q;
    for (uint32_t i = 0; i < bytes / 4u; ++i) w[i] = 0;
}

glsl_shader *glsl_compile(glsl_arena *arena, const char *source, int stage, glsl_log *log) {
    glsl_shader *s = glsl_parse_shader(arena, source, stage, log);
    if (!s) return 0;
    /* Type check by generating code on its own, then give the space back. */
    uint32_t mark = arena->used;
    iface *io = glsl_alloc(arena, sizeof(iface));
    glsl_program *p = glsl_alloc(arena, sizeof(glsl_program));
    iprogram *ir = glsl_alloc(arena, sizeof(iprogram));
    int ok = io && p && ir;
    if (ok) {
        io->prog = p;
        ok = glsl_declare(s, io, log) &&
             layout(stage == GLSL_VERTEX ? s : 0, stage == GLSL_FRAGMENT ? s : 0, 0, 0, p, log) &&
             glsl_generate(s, io, ir, arena, log);
    } else {
        glsl_error(log, 0, "out of memory", 0);
    }
    arena->used = mark;
    return ok ? s : 0;
}

int glsl_link(const glsl_shader *vs, const glsl_shader *fs, const glsl_binding *bindings, uint32_t binding_count,
              uint32_t v1_vs, uint32_t v1_fs, int vsi2, glsl_arena *scratch, glsl_program *out, glsl_log *log) {
    scratch->used = 0;
    clear(out, sizeof *out);
    iface *io = glsl_alloc(scratch, sizeof(iface));
    vreg *regs = glsl_alloc(scratch, MAX_VREGS * sizeof(vreg));
    uint32_t *counts = glsl_alloc(scratch, 2 * MAX_VREGS * sizeof(uint32_t));
    uint8_t *live = glsl_alloc(scratch, MAX_VREGS);
    if (!io || !regs || !counts || !live) {
        glsl_error(log, 0, "out of memory", 0);
        return 0;
    }
    if (!vs || !fs || vs->stage != GLSL_VERTEX || fs->stage != GLSL_FRAGMENT) {
        glsl_error(log, 0, "a program needs one vertex and one fragment shader", 0);
        return 0;
    }
    io->prog = out;
    if (!glsl_declare(vs, io, log)) return 0;
    uint32_t written = io->varying_count;
    if (!glsl_declare(fs, io, log)) return 0;
    if (io->varying_count != written) {
        glsl_error(log, 0, "the vertex shader does not declare this varying", io->varyings[written].name);
        return 0;
    }
    if (!layout(vs, fs, bindings, binding_count, out, log)) return 0;

    uint32_t mark = scratch->used;
    for (int stage = 0; stage < 2; ++stage) {
        scratch->used = mark;
        iprogram *ir = glsl_alloc(scratch, sizeof(iprogram));
        if (!ir || !glsl_generate(stage ? fs : vs, io, ir, scratch, log)) {
            glsl_error(log, 0, "out of memory", 0);
            return 0;
        }
        eliminate(ir, live);
        coalesce_outputs(ir, counts, counts + MAX_VREGS);
        if (!allocate(ir, regs, log)) return 0;
        uint32_t v1 = stage ? v1_fs : v1_vs, v2 = stage ? 128u : 256u;
        uint32_t isa = 0;
        if (ir->count > v1 || ir->uses_ldc) {
            isa = 1;
            if (!vsi2 || ir->count > v2) {
                glsl_error(log, 0,
                           ir->uses_ldc && !vsi2 ? "indexing a uniform by a variable needs VSIv2"
                           : stage               ? "the fragment shader is too long"
                                                 : "the vertex shader is too long",
                           0);
                return 0;
            }
        }
        encode(ir, stage ? out->fs_words : out->vs_words);
        float(*values)[4] = stage ? out->fs_values : out->vs_values;
        for (uint32_t k = ir->first_literal; k < ir->constants; ++k)
            for (int c = 0; c < 4; ++c) values[k][c] = ir->values[k][c];
        if (stage) {
            out->fs_count = ir->count, out->fs_isa = isa, out->fs_constants = ir->constants;
            if (!ir->uses_fragcoord) out->frag_origin = -1;
        } else {
            out->vs_count = ir->count, out->vs_isa = isa, out->vs_constants = ir->constants;
        }
    }
    return 1;
}
