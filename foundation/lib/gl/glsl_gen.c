/* GLSL ES 1.00 code generation: type checking and straight-line VSI IR
 * (doc/spec_Foundation_gl.md §5.3).
 *
 * A value is one reference per scalar component (a register component or a
 * literal), so swizzles, constructors and variables emit no instructions.
 * Branches become selects under a condition ("mask") and loops are unrolled,
 * so the program is a single basic block in SSA form. */
#include "glsl_int.h"

#define MAX_LOOP 256
#define MAX_INLINE 12

typedef struct {
    uint8_t bank, neg, abs, comp;
    uint16_t index; /* register, or sampler unit */
    float lit;
} ref;

typedef struct {
    gtype t;
    ref *r;
} val;

enum { V_LOCAL, V_CONST, V_UNIFORM, V_INPUT, V_OUTPUT };

typedef struct var var;
struct var {
    const char *name;
    gtype t;
    uint8_t kind;
    int16_t reg;  /* V_UNIFORM: first constant register */
    ref *v;       /* n components */
    ref mask;     /* the condition it was declared under */
    var *next;
};

typedef struct {
    const glsl_shader *shader;
    const iface *io;
    iprogram *ir;
    glsl_arena *arena;
    glsl_log *log;
    int failed, line;
    var *scope, *globals;
    ref cond, ret_alive, brk_alive, cnt_alive, mask;
    var *retvar;
    int depth, loops;
} gen;

static void fail(gen *g, const char *message, const char *detail) {
    if (!g->failed) glsl_error(g->log, g->line, message, detail);
    g->failed = 1;
}

int glsl_components(gtype t) { return t.cols * t.rows * (t.array ? t.array : 1); }

static gtype type_of(uint8_t base, uint8_t cols, uint8_t rows) {
    gtype t = {base, cols, rows, 0};
    return t;
}
#define SCALAR(base) type_of((base), 1, 1)
#define VECTOR(base, n) type_of((base), 1, (uint8_t)(n))

static int same_type(gtype a, gtype b) {
    return a.base == b.base && a.cols == b.cols && a.rows == b.rows && a.array == b.array;
}
static int is_scalar(gtype t) { return !t.array && t.cols == 1 && t.rows == 1; }
static int is_vector(gtype t) { return !t.array && t.cols == 1 && t.rows > 1; }
static int is_matrix(gtype t) { return !t.array && t.cols > 1; }

/* ---- References and values --------------------------------------------------- */

static ref lit(float x) {
    ref r = {B_LIT, 0, 0, 0, 0, x};
    return r;
}
static ref temp(uint32_t index, uint32_t comp) {
    ref r = {B_R, 0, 0, (uint8_t)comp, (uint16_t)index, 0.0f};
    return r;
}
static uint32_t bits(float f) {
    union {
        float f;
        uint32_t u;
    } v;
    v.f = f;
    return v.u;
}
static int is_lit(ref r, float x) { return r.bank == B_LIT && r.lit == x; }
static int same_ref(ref a, ref b) {
    if (a.bank != b.bank) return 0;
    if (a.bank == B_LIT) return bits(a.lit) == bits(b.lit);
    return a.index == b.index && a.comp == b.comp && a.neg == b.neg && a.abs == b.abs;
}
static ref negate(ref r) {
    if (r.bank == B_LIT) r.lit = -r.lit;
    else r.neg ^= 1;
    return r;
}
static ref absolute(ref r) {
    if (r.bank == B_LIT) r.lit = r.lit < 0.0f ? -r.lit : r.lit;
    else r.abs = 1, r.neg = 0;
    return r;
}

static ref *refs(gen *g, int n) {
    static ref spare[64];
    ref *r = glsl_alloc(g->arena, (uint32_t)(n < 1 ? 1 : n) * sizeof(ref));
    if (!r) {
        fail(g, "shader too complex (out of memory)", 0);
        return spare;
    }
    for (int i = 0; i < n; ++i) r[i] = lit(0.0f);
    return r;
}

static val value(gen *g, gtype t) {
    int n = glsl_components(t);
    if (n > 256) {
        fail(g, "array too large", 0);
        n = 1, t = SCALAR(GLSL_FLOAT);
    }
    val v = {t, refs(g, n)};
    return v;
}
static val scalar(gen *g, uint8_t base, ref r) {
    val v = value(g, SCALAR(base));
    v.r[0] = r;
    return v;
}
static val error_value(gen *g) { return value(g, SCALAR(GLSL_FLOAT)); }

/* ---- Instructions -------------------------------------------------------------- */

static iins *append(gen *g) {
    static iins spare;
    iprogram *p = g->ir;
    if (p->count >= MAX_IR) {
        fail(g, "shader too long", 0);
        return &spare;
    }
    return &p->code[p->count++];
}

static uint32_t new_vreg(gen *g) {
    if (g->ir->vregs >= MAX_VREGS) {
        fail(g, "shader too long", 0);
        return 0;
    }
    return g->ir->vregs++;
}

/* A constant register holding the n values, shared between literals. */
static isrc literal_source(gen *g, const float *x, int n) {
    iprogram *p = g->ir;
    isrc s;
    s.bank = B_C, s.neg = s.abs = s.unused = 0;
    for (uint32_t k = p->first_literal; k <= p->constants && k < 256u; ++k) {
        float v[4];
        uint8_t used = k < p->constants ? p->used[k] : 0;
        for (int c = 0; c < 4; ++c) v[c] = p->values[k][c];
        int i = 0;
        for (; i < n; ++i) {
            int c = 0;
            while (c < 4 && !((used >> c & 1) && bits(v[c]) == bits(x[i]))) ++c;
            if (c == 4) {
                c = 0;
                while (c < 4 && (used >> c & 1)) ++c;
                if (c == 4) break;
                v[c] = x[i];
                used |= (uint8_t)(1 << c);
            }
            s.swz[i] = (uint8_t)c;
        }
        if (i < n) continue;
        for (int c = 0; c < 4; ++c) p->values[k][c] = v[c];
        p->used[k] = used;
        if (k == p->constants) p->constants++;
        for (; i < 4; ++i) s.swz[i] = s.swz[n - 1];
        s.index = (uint16_t)k;
        return s;
    }
    fail(g, "too many constants", 0);
    s.index = 0;
    for (int i = 0; i < 4; ++i) s.swz[i] = 0;
    return s;
}

static void add_instruction(gen *g, uint32_t op, uint32_t dst, uint32_t mask, const isrc *src, uint32_t nsrc,
                            uint32_t sampler) {
    iins *i = append(g);
    i->op = (uint8_t)op, i->sampler = (uint8_t)sampler, i->nsrc = (uint8_t)nsrc, i->mask = (uint8_t)mask;
    i->dbank = B_R, i->dst = (uint16_t)dst;
    for (uint32_t k = 0; k < 3u; ++k) {
        if (k < nsrc) i->s[k] = src[k];
        else i->s[k].bank = B_V, i->s[k].index = 0, i->s[k].neg = i->s[k].abs = 0;
    }
}

static int same_register(ref a, ref b) {
    return a.bank != B_LIT && a.bank == b.bank && a.index == b.index && a.neg == b.neg && a.abs == b.abs;
}

/* A source operand delivering r[0..n) in lanes 0..n. */
static isrc source(gen *g, const ref *r, int n) {
    isrc s;
    s.unused = 0;
    int together = 1, literal = 1;
    for (int i = 0; i < n; ++i) {
        if (i && !same_register(r[0], r[i])) together = 0;
        if (r[i].bank != B_LIT) literal = 0;
    }
    if (literal) {
        float x[4];
        for (int i = 0; i < n; ++i) x[i] = r[i].lit;
        return literal_source(g, x, n);
    }
    if (together && r[0].bank != B_LIT) {
        s.bank = r[0].bank, s.index = r[0].index, s.neg = r[0].neg, s.abs = r[0].abs;
        for (int i = 0; i < 4; ++i) s.swz[i] = r[i < n ? i : n - 1].comp;
        return s;
    }
    /* Gather the components into one temporary. */
    uint32_t t = new_vreg(g), done = 0;
    for (int i = 0; i < n; ++i) {
        if (done >> i & 1u) continue;
        uint32_t mask = 0;
        for (int k = i; k < n; ++k)
            if (r[i].bank == B_LIT ? r[k].bank == B_LIT : same_register(r[i], r[k])) mask |= 1u << k;
        done |= mask;
        isrc from;
        if (r[i].bank == B_LIT) {
            float x[4];
            int m = 0;
            for (int k = 0; k < n; ++k)
                if (mask >> k & 1u) x[m++] = r[k].lit;
            isrc c = literal_source(g, x, m);
            from = c;
            for (int k = 0, at = 0; k < 4; ++k) from.swz[k] = (mask >> k & 1u) ? c.swz[at++] : c.swz[0];
        } else {
            from.bank = r[i].bank, from.index = r[i].index, from.neg = r[i].neg, from.abs = r[i].abs, from.unused = 0;
            for (int k = 0; k < 4; ++k) from.swz[k] = (mask >> k & 1u) ? r[k].comp : r[i].comp;
        }
        add_instruction(g, I_MOV, t, mask, &from, 1, 0);
    }
    s.bank = B_R, s.index = (uint16_t)t, s.neg = s.abs = 0;
    for (int i = 0; i < 4; ++i) s.swz[i] = (uint8_t)(i < n ? i : n - 1);
    return s;
}

static float floorf_(float x) {
    if (!(x > -8388608.0f && x < 8388608.0f)) return x;
    float t = (float)(int)x;
    return t > x ? t - 1.0f : t;
}

static float fold(uint32_t op, float a, float b, float c) {
    switch (op) {
    case I_MOV: return a;
    case I_ADD: return a + b;
    case I_MUL: return a * b;
    case I_MAD: return a * b + c;
    case I_MIN: return b < a ? b : a;
    case I_MAX: return b > a ? b : a;
    case I_SLT: return a < b ? 1.0f : 0.0f;
    case I_SGE: return a >= b ? 1.0f : 0.0f;
    case I_CMP: return a < 0.0f ? b : c;
    case I_FRC: return a - floorf_(a);
    case I_FLR: return floorf_(a);
    default: return 1.0f / a; /* RCP */
    }
}

/* A componentwise op over n components (any n), written to out. */
static void apply(gen *g, uint32_t op, ref *out, int n, const ref *a, const ref *b, const ref *c) {
    for (int at = 0; at < n; at += 4) {
        int k = n - at > 4 ? 4 : n - at, nsrc = c ? 3 : b ? 2 : 1;
        int literal = 1;
        for (int i = 0; i < k; ++i)
            if (a[at + i].bank != B_LIT || (b && b[at + i].bank != B_LIT) || (c && c[at + i].bank != B_LIT))
                literal = 0;
        if (literal) {
            for (int i = 0; i < k; ++i)
                out[at + i] = lit(fold(op, a[at + i].lit, b ? b[at + i].lit : 0.0f, c ? c[at + i].lit : 0.0f));
            continue;
        }
        isrc s[3];
        s[0] = source(g, a + at, k);
        if (b) s[1] = source(g, b + at, k);
        if (c) s[2] = source(g, c + at, k);
        uint32_t t = new_vreg(g);
        add_instruction(g, op, t, (1u << k) - 1u, s, (uint32_t)nsrc, 0);
        for (int i = 0; i < k; ++i) out[at + i] = temp(t, (uint32_t)i);
    }
}

static ref op2(gen *g, uint32_t op, ref a, ref b) {
    ref r;
    apply(g, op, &r, 1, &a, &b, 0);
    return r;
}
static ref op1(gen *g, uint32_t op, ref a) {
    ref r;
    apply(g, op, &r, 1, &a, 0, 0);
    return r;
}
static ref op3(gen *g, uint32_t op, ref a, ref b, ref c) {
    ref r;
    apply(g, op, &r, 1, &a, &b, &c);
    return r;
}
static ref add(gen *g, ref a, ref b) {
    if (is_lit(a, 0.0f)) return b;
    if (is_lit(b, 0.0f)) return a;
    return op2(g, I_ADD, a, b);
}
static ref sub(gen *g, ref a, ref b) { return add(g, a, negate(b)); }
static ref mul(gen *g, ref a, ref b) {
    if (is_lit(a, 1.0f)) return b;
    if (is_lit(b, 1.0f)) return a;
    return op2(g, I_MUL, a, b);
}
static ref mad(gen *g, ref a, ref b, ref c) { return op3(g, I_MAD, a, b, c); }

/* The scalar ops of VSI (RCP, RSQ, EX2, LG2): one instruction per component. */
static ref unary_scalar(gen *g, uint32_t op, ref a) {
    if (a.bank == B_LIT && op == I_RCP) return lit(1.0f / a.lit);
    isrc s = source(g, &a, 1);
    uint32_t t = new_vreg(g);
    add_instruction(g, op, t, 1, &s, 1, 0);
    return temp(t, 0);
}
static ref rcp(gen *g, ref a) { return unary_scalar(g, I_RCP, a); }
static ref divide(gen *g, ref a, ref b) {
    if (a.bank == B_LIT && b.bank == B_LIT) return lit(a.lit / b.lit);
    return mul(g, a, rcp(g, b));
}
static ref square_root(gen *g, ref a) { return rcp(g, unary_scalar(g, I_RSQ, a)); } /* 0 -> inf -> 0 */

/* Rounds toward zero; bias makes a quotient that is a hair below an integer count. */
static ref truncate(gen *g, ref a, float bias) {
    ref m = absolute(a);
    if (bias != 0.0f) m = mul(g, m, lit(1.0f + bias));
    ref f = op1(g, I_FLR, m);
    return op3(g, I_CMP, a, negate(f), f);
}

static ref dot(gen *g, const ref *a, const ref *b, int n) {
    if (n == 1) return mul(g, a[0], b[0]);
    if (n == 2) {
        ref p[2];
        apply(g, I_MUL, p, 2, a, b, 0);
        return add(g, p[0], p[1]);
    }
    isrc s[2];
    s[0] = source(g, a, n);
    s[1] = source(g, b, n);
    uint32_t t = new_vreg(g);
    add_instruction(g, n == 3 ? I_DP3 : I_DP4, t, 1, s, 2, 0);
    return temp(t, 0);
}

static ref *splat(gen *g, ref x, int n) {
    ref *r = refs(g, n);
    for (int i = 0; i < n; ++i) r[i] = x;
    return r;
}

/* ---- Masks --------------------------------------------------------------------- */

static ref and_(gen *g, ref a, ref b) {
    if (is_lit(a, 0.0f) || is_lit(b, 0.0f)) return lit(0.0f);
    return mul(g, a, b);
}
static ref not_(gen *g, ref a) { return add(g, lit(1.0f), negate(a)); }

static void update_mask(gen *g) {
    g->mask = and_(g, and_(g, g->cond, g->ret_alive), and_(g, g->brk_alive, g->cnt_alive));
}

/* out = mask ? a : b. */
static void choose(gen *g, ref mask, ref *out, int n, const ref *a, const ref *b) {
    if (is_lit(mask, 1.0f) || is_lit(mask, 0.0f)) {
        for (int i = 0; i < n; ++i) out[i] = is_lit(mask, 1.0f) ? a[i] : b[i];
        return;
    }
    apply(g, I_CMP, out, n, splat(g, negate(mask), n), a, b);
}

/* ---- Variables ------------------------------------------------------------------ */

static var *find_var(gen *g, const char *name) {
    for (var *v = g->scope; v; v = v->next)
        if (glsl_same(v->name, name)) return v;
    return 0;
}

static var *declare(gen *g, const char *name, gtype t, int kind, const ref *init) {
    static var spare;
    var *v = glsl_alloc(g->arena, sizeof(var));
    if (!v) {
        fail(g, "shader too complex (out of memory)", 0);
        v = &spare;
    }
    int n = glsl_components(t);
    v->name = name, v->t = t, v->kind = (uint8_t)kind, v->reg = -1;
    v->v = refs(g, n);
    if (init)
        for (int i = 0; i < n && !g->failed; ++i) v->v[i] = init[i];
    v->mask = g->mask;
    v->next = g->scope;
    g->scope = v;
    return v;
}

/* ---- Expressions ------------------------------------------------------------------ */

static val eval(gen *g, const gnode *n);
static void exec(gen *g, const gnode *n);

typedef struct {
    var *v;
    gtype t;
    uint16_t *idx; /* MAX_LVALUE entries in the arena */
    int n;
} lvalue;

#define MAX_LVALUE 64

static lvalue new_lvalue(gen *g) {
    static uint16_t spare[MAX_LVALUE];
    lvalue l = {0, {0, 1, 1, 0}, glsl_alloc(g->arena, MAX_LVALUE * sizeof(uint16_t)), 0};
    if (!l.idx) {
        fail(g, "shader too complex (out of memory)", 0);
        l.idx = spare;
    }
    return l;
}

static int swizzle_index(char c, int *set) {
    static const char sets[3][5] = {"xyzw", "rgba", "stpq"};
    for (int s = 0; s < 3; ++s)
        for (int i = 0; i < 4; ++i)
            if (sets[s][i] == c) {
                *set = s;
                return i;
            }
    return -1;
}

/* Parses a swizzle into idx; returns its length or 0. */
static int swizzle(gen *g, const char *name, int rows, int *idx) {
    int n = 0, set = -1;
    for (; name[n] && n < 4; ++n) {
        int s = 0, i = swizzle_index(name[n], &s);
        if (i < 0 || i >= rows || (set >= 0 && s != set)) break;
        set = s;
        idx[n] = i;
    }
    if (!n || name[n]) {
        fail(g, "bad swizzle or field", name);
        return 0;
    }
    return n;
}

static gtype element_type(gtype t) {
    if (t.array) t.array = 0;
    else if (t.cols > 1) t.cols = 1;
    else t.rows = 1;
    return t;
}

static int constant_int(ref r, int *out) {
    if (r.bank != B_LIT) return 0;
    *out = (int)r.lit;
    return 1;
}

static int lvalue_of(gen *g, const gnode *n, lvalue *l) {
    if (n->kind == N_IDENT) {
        var *v = find_var(g, n->name);
        if (!v) {
            fail(g, "undeclared identifier", n->name);
            return 0;
        }
        if (v->kind == V_CONST || v->kind == V_UNIFORM || v->kind == V_INPUT) {
            fail(g, "cannot assign to it", n->name);
            return 0;
        }
        l->v = v, l->t = v->t, l->n = glsl_components(v->t);
        if (l->n > 64) {
            fail(g, "cannot assign a whole array this large", n->name);
            return 0;
        }
        for (int i = 0; i < l->n; ++i) l->idx[i] = (uint16_t)i;
        return 1;
    }
    if (n->kind == N_INDEX) {
        val index = eval(g, n->b);
        int k = 0;
        if (index.t.base != GLSL_INT || !is_scalar(index.t)) {
            fail(g, "index must be an int", 0);
            return 0;
        }
        /* The base may be a long array: walk it without listing every component. */
        lvalue base = new_lvalue(g);
        const gnode *a = n->a;
        var *v = a->kind == N_IDENT ? find_var(g, a->name) : 0;
        if (v && v->t.array && v->kind != V_CONST && v->kind != V_UNIFORM && v->kind != V_INPUT) {
            base.v = v, base.t = v->t;
        } else if (!lvalue_of(g, a, &base)) {
            return 0;
        }
        int limit = base.t.array ? base.t.array : base.t.cols > 1 ? base.t.cols : base.t.rows;
        if (!constant_int(index.r[0], &k)) {
            fail(g, "only uniform arrays can be indexed by a variable", 0);
            return 0;
        }
        if (k < 0 || k >= limit || is_scalar(base.t)) {
            fail(g, "index out of range", 0);
            return 0;
        }
        l->v = base.v, l->t = element_type(base.t), l->n = glsl_components(l->t);
        for (int i = 0; i < l->n; ++i)
            l->idx[i] = base.n ? base.idx[k * l->n + i] : (uint16_t)(k * l->n + i);
        return 1;
    }
    if (n->kind == N_FIELD) {
        lvalue base = new_lvalue(g);
        if (!lvalue_of(g, n->a, &base)) return 0;
        int idx[4];
        if (!is_vector(base.t)) {
            fail(g, "only vectors can be swizzled", n->name);
            return 0;
        }
        int k = swizzle(g, n->name, base.t.rows, idx);
        if (!k) return 0;
        l->v = base.v, l->t = VECTOR(base.t.base, k), l->n = k;
        for (int i = 0; i < k; ++i) {
            l->idx[i] = base.idx[idx[i]];
            for (int j = 0; j < i; ++j)
                if (idx[i] == idx[j]) {
                    fail(g, "a component is assigned twice", n->name);
                    return 0;
                }
        }
        return 1;
    }
    fail(g, "not an lvalue", 0);
    return 0;
}

static void store(gen *g, const lvalue *l, const ref *x) {
    if (g->failed || is_lit(g->mask, 0.0f)) return;
    ref *old = refs(g, l->n), *out = refs(g, l->n), *in = refs(g, l->n);
    if (g->failed) return;
    for (int i = 0; i < l->n; ++i) old[i] = l->v->v[l->idx[i]], in[i] = x[i];
    if (same_ref(g->mask, l->v->mask)) {
        for (int i = 0; i < l->n; ++i) out[i] = in[i];
    } else {
        choose(g, g->mask, out, l->n, in, old);
    }
    for (int i = 0; i < l->n; ++i) l->v->v[l->idx[i]] = out[i];
}

static val load(gen *g, const lvalue *l) {
    val v = value(g, l->t);
    for (int i = 0; i < l->n; ++i) v.r[i] = l->v->v[l->idx[i]];
    return v;
}

static val arithmetic(gen *g, int op, val a, val b) {
    gtype ta = a.t, tb = b.t;
    if (ta.array || tb.array || ta.base != tb.base || (ta.base != GLSL_FLOAT && ta.base != GLSL_INT)) {
        fail(g, "wrong operand types for arithmetic", 0);
        return error_value(g);
    }
    if (op == O_MUL && !is_scalar(ta) && !is_scalar(tb) && (is_matrix(ta) || is_matrix(tb))) {
        if (is_matrix(ta) && is_vector(tb) && ta.cols == tb.rows) { /* column sum */
            val r = value(g, VECTOR(ta.base, ta.rows));
            ref *acc = refs(g, ta.rows), *next = refs(g, ta.rows);
            apply(g, I_MUL, acc, ta.rows, a.r, splat(g, b.r[0], ta.rows), 0);
            for (int c = 1; c < ta.cols; ++c) {
                apply(g, I_MAD, next, ta.rows, a.r + c * ta.rows, splat(g, b.r[c], ta.rows), acc);
                for (int i = 0; i < ta.rows; ++i) acc[i] = next[i];
            }
            for (int i = 0; i < ta.rows; ++i) r.r[i] = acc[i];
            return r;
        }
        if (is_vector(ta) && is_matrix(tb) && ta.rows == tb.rows) {
            val r = value(g, VECTOR(ta.base, tb.cols));
            for (int c = 0; c < tb.cols; ++c) r.r[c] = dot(g, a.r, b.r + c * tb.rows, tb.rows);
            return r;
        }
        if (is_matrix(ta) && is_matrix(tb) && ta.cols == tb.rows) {
            val r = value(g, ta);
            for (int c = 0; c < tb.cols; ++c) {
                val column = {VECTOR(tb.base, tb.rows), b.r + c * tb.rows};
                val product = arithmetic(g, O_MUL, a, column);
                for (int i = 0; i < ta.rows; ++i) r.r[c * ta.rows + i] = product.r[i];
            }
            return r;
        }
        fail(g, "matrix sizes do not match", 0);
        return error_value(g);
    }
    int na = glsl_components(ta), nb = glsl_components(tb), n = na > nb ? na : nb;
    if (!is_scalar(ta) && !is_scalar(tb) && !same_type(ta, tb)) {
        fail(g, "operand sizes do not match", 0);
        return error_value(g);
    }
    val r = value(g, is_scalar(ta) ? tb : ta);
    const ref *x = na == n ? a.r : splat(g, a.r[0], n), *y = nb == n ? b.r : splat(g, b.r[0], n);
    ref *out = r.r;
    switch (op) {
    case O_ADD: apply(g, I_ADD, out, n, x, y, 0); break;
    case O_MUL: apply(g, I_MUL, out, n, x, y, 0); break;
    case O_SUB: {
        ref *m = refs(g, n);
        for (int i = 0; i < n; ++i) m[i] = negate(y[i]);
        apply(g, I_ADD, out, n, x, m, 0);
        break;
    }
    default: { /* O_DIV */
        ref *inv = refs(g, n);
        for (int i = 0; i < n; ++i) {
            if (i && same_ref(y[i], y[i - 1])) inv[i] = inv[i - 1];
            else inv[i] = rcp(g, y[i]);
        }
        apply(g, I_MUL, out, n, x, inv, 0);
        if (ta.base == GLSL_INT)
            for (int i = 0; i < n; ++i) out[i] = truncate(g, out[i], 1.0f / 524288.0f);
        break;
    }
    }
    return r;
}

static ref equal_ref(gen *g, ref a, ref b) { return mul(g, op2(g, I_SGE, a, b), op2(g, I_SGE, b, a)); }

/* Is the whole value equal? */
static ref all_equal(gen *g, val a, val b) {
    int n = glsl_components(a.t);
    ref r = equal_ref(g, a.r[0], b.r[0]);
    for (int i = 1; i < n; ++i) r = op2(g, I_MIN, r, equal_ref(g, a.r[i], b.r[i]));
    return r;
}

static val binary(gen *g, const gnode *n) {
    int op = n->op;
    if (op == O_AND || op == O_OR) { /* the right side runs only where it matters */
        val a = eval(g, n->a);
        if (a.t.base != GLSL_BOOL || !is_scalar(a.t)) {
            fail(g, "&& and || need booleans", 0);
            return error_value(g);
        }
        ref saved = g->cond;
        g->cond = and_(g, g->cond, op == O_AND ? a.r[0] : not_(g, a.r[0]));
        update_mask(g);
        val b = eval(g, n->b);
        g->cond = saved;
        update_mask(g);
        if (b.t.base != GLSL_BOOL || !is_scalar(b.t)) {
            fail(g, "&& and || need booleans", 0);
            return error_value(g);
        }
        return scalar(g, GLSL_BOOL, op == O_AND ? and_(g, a.r[0], b.r[0]) : op2(g, I_MAX, a.r[0], b.r[0]));
    }
    val a = eval(g, n->a), b = eval(g, n->b);
    if (op == O_ADD || op == O_SUB || op == O_MUL || op == O_DIV) return arithmetic(g, op, a, b);
    if (!same_type(a.t, b.t) || a.t.array) {
        fail(g, "operand types do not match", 0);
        return error_value(g);
    }
    if (op == O_EQ || op == O_NE) {
        ref e = all_equal(g, a, b);
        return scalar(g, GLSL_BOOL, op == O_EQ ? e : not_(g, e));
    }
    if (op == O_XOR && a.t.base == GLSL_BOOL && is_scalar(a.t))
        return scalar(g, GLSL_BOOL, not_(g, equal_ref(g, a.r[0], b.r[0])));
    if (!is_scalar(a.t) || (a.t.base != GLSL_FLOAT && a.t.base != GLSL_INT)) {
        fail(g, "comparison needs two numbers", 0);
        return error_value(g);
    }
    ref x = a.r[0], y = b.r[0];
    switch (op) {
    case O_LT: return scalar(g, GLSL_BOOL, op2(g, I_SLT, x, y));
    case O_GT: return scalar(g, GLSL_BOOL, op2(g, I_SLT, y, x));
    case O_LE: return scalar(g, GLSL_BOOL, op2(g, I_SGE, y, x));
    default: return scalar(g, GLSL_BOOL, op2(g, I_SGE, x, y));
    }
}

static ref convert(gen *g, ref x, uint8_t from, uint8_t to) {
    if (from == to || from == GLSL_BOOL) return x;
    if (to == GLSL_INT) return from == GLSL_FLOAT ? truncate(g, x, 0.0f) : x;
    if (to == GLSL_BOOL) return not_(g, equal_ref(g, x, lit(0.0f)));
    return x; /* int to float */
}

static val constructor(gen *g, gtype t, val *args, int argc) {
    val r = value(g, t);
    int need = glsl_components(t), have = 0;
    if (t.array || !t.base || t.base == GLSL_SAMPLER2D || !argc) {
        fail(g, "bad constructor", 0);
        return r;
    }
    for (int i = 0; i < argc; ++i)
        if (args[i].t.array || args[i].t.base == GLSL_SAMPLER2D || !args[i].t.base) {
            fail(g, "bad constructor argument", 0);
            return r;
        }
    if (argc == 1 && is_scalar(args[0].t) && need > 1) {
        ref x = convert(g, args[0].r[0], args[0].t.base, t.base);
        for (int c = 0; c < t.cols; ++c)
            for (int i = 0; i < t.rows; ++i) r.r[c * t.rows + i] = t.cols == 1 || i == c ? x : lit(0.0f);
        return r;
    }
    if (argc == 1 && is_matrix(args[0].t) && t.cols > 1) {
        for (int c = 0; c < t.cols; ++c)
            for (int i = 0; i < t.rows; ++i)
                r.r[c * t.rows + i] = c < args[0].t.cols && i < args[0].t.rows ? args[0].r[c * args[0].t.rows + i]
                                                                              : lit(i == c ? 1.0f : 0.0f);
        return r;
    }
    for (int i = 0; i < argc; ++i) {
        if (have >= need) {
            fail(g, "too many constructor arguments", 0);
            return r;
        }
        int n = glsl_components(args[i].t);
        for (int k = 0; k < n && have < need; ++k) r.r[have++] = convert(g, args[i].r[k], args[i].t.base, t.base);
    }
    if (have < need) fail(g, "not enough constructor arguments", 0);
    return r;
}

/* ---- Built-in functions ---------------------------------------------------------- */

#define HALF_PI 1.5707963268f

/* sin(2 pi (turns)) from turns + 1/4: a triangle wave and an odd polynomial. */
static ref sine(gen *g, ref x, float offset) {
    ref u = op1(g, I_FRC, mad(g, x, lit(0.15915494309f), lit(offset)));
    ref v = add(g, lit(1.0f), negate(absolute(mad(g, u, lit(4.0f), lit(-2.0f)))));
    ref v2 = mul(g, v, v);
    ref p = mad(g, v2, lit(-0.0046817541f), lit(0.0796926262f));
    p = mad(g, negate(v2), p, lit(0.6459640975f));
    p = mad(g, negate(v2), p, lit(1.5707963268f));
    return mul(g, v, p);
}

static ref atan2_(gen *g, ref y, ref x) {
    ref ax = absolute(x), ay = absolute(y);
    ref mx = op2(g, I_MAX, ax, ay), mn = op2(g, I_MIN, ax, ay);
    ref a = mul(g, mn, rcp(g, op2(g, I_MAX, mx, lit(1e-30f))));
    ref s = mul(g, a, a);
    ref p = mad(g, s, lit(-0.0464964749f), lit(0.15931422f));
    p = mad(g, p, s, lit(-0.327622764f));
    p = mad(g, mul(g, p, s), a, a);
    p = op3(g, I_CMP, sub(g, ax, ay), add(g, lit(HALF_PI), negate(p)), p);
    p = op3(g, I_CMP, x, add(g, lit(2.0f * HALF_PI), negate(p)), p);
    return op3(g, I_CMP, y, negate(p), p);
}

static ref exp2_(gen *g, ref x) { return unary_scalar(g, I_EX2, x); }
static ref log2_(gen *g, ref x) { return unary_scalar(g, I_LG2, x); }

enum {
    F_RADIANS, F_DEGREES, F_SIN, F_COS, F_TAN, F_ASIN, F_ACOS, F_ATAN, F_POW, F_EXP, F_LOG, F_EXP2, F_LOG2,
    F_SQRT, F_INVSQRT, F_ABS, F_SIGN, F_FLOOR, F_CEIL, F_FRACT, F_MOD, F_MIN, F_MAX, F_CLAMP, F_MIX, F_STEP,
    F_SMOOTHSTEP, F_LENGTH, F_DISTANCE, F_DOT, F_CROSS, F_NORMALIZE, F_FACEFORWARD, F_REFLECT, F_REFRACT,
    F_MATCOMPMULT, F_LT, F_LE, F_GT, F_GE, F_EQ, F_NE, F_ANY, F_ALL, F_NOT, F_TEX, F_TEXPROJ, F_COUNT,
};

static const struct {
    const char *name;
    uint8_t lo, hi; /* argument counts */
} functions[F_COUNT] = {
    {"radians", 1, 1}, {"degrees", 1, 1}, {"sin", 1, 1}, {"cos", 1, 1}, {"tan", 1, 1}, {"asin", 1, 1},
    {"acos", 1, 1}, {"atan", 1, 2}, {"pow", 2, 2}, {"exp", 1, 1}, {"log", 1, 1}, {"exp2", 1, 1}, {"log2", 1, 1},
    {"sqrt", 1, 1}, {"inversesqrt", 1, 1}, {"abs", 1, 1}, {"sign", 1, 1}, {"floor", 1, 1}, {"ceil", 1, 1},
    {"fract", 1, 1}, {"mod", 2, 2}, {"min", 2, 2}, {"max", 2, 2}, {"clamp", 3, 3}, {"mix", 3, 3},
    {"step", 2, 2}, {"smoothstep", 3, 3}, {"length", 1, 1}, {"distance", 2, 2}, {"dot", 2, 2},
    {"cross", 2, 2}, {"normalize", 1, 1}, {"faceforward", 3, 3}, {"reflect", 2, 2}, {"refract", 3, 3},
    {"matrixCompMult", 2, 2}, {"lessThan", 2, 2}, {"lessThanEqual", 2, 2}, {"greaterThan", 2, 2},
    {"greaterThanEqual", 2, 2}, {"equal", 2, 2}, {"notEqual", 2, 2}, {"any", 1, 1}, {"all", 1, 1},
    {"not", 1, 1}, {"texture2D", 2, 2}, {"texture2DProj", 2, 2},
};

static val sample(gen *g, int f, val s, val c) {
    val r = value(g, VECTOR(GLSL_FLOAT, 4));
    int cn = glsl_components(c.t);
    if (s.t.base != GLSL_SAMPLER2D || s.r[0].bank != B_SAMPLER || c.t.base != GLSL_FLOAT ||
        (f == F_TEX ? cn != 2 : cn < 3)) {
        fail(g, "wrong arguments of a texture function", 0);
        return r;
    }
    if (g->shader->stage != GLSL_FRAGMENT) {
        fail(g, "texture lookups are only supported in fragment shaders", 0);
        return r;
    }
    ref uv[2] = {c.r[0], c.r[1]};
    if (f == F_TEXPROJ) {
        ref inv = rcp(g, c.r[cn - 1]);
        uv[0] = mul(g, uv[0], inv), uv[1] = mul(g, uv[1], inv);
    }
    isrc src = source(g, uv, 2);
    uint32_t t = new_vreg(g);
    add_instruction(g, I_TEX, t, 15, &src, 1, s.r[0].index);
    for (int i = 0; i < 4; ++i) r.r[i] = temp(t, (uint32_t)i);
    return r;
}

static val builtin(gen *g, int f, val *a, int argc) {
    if (f >= F_TEX) return sample(g, f, a[0], a[1]);
    int n = glsl_components(a[0].t);
    for (int i = 0; i < argc; ++i)
        if (a[i].t.array || !a[i].t.base || a[i].t.base == GLSL_SAMPLER2D) goto bad;
    if (f >= F_LT && f <= F_NOT) {
        if (!is_vector(a[0].t)) goto bad;
        if (f == F_ANY || f == F_ALL) {
            if (a[0].t.base != GLSL_BOOL) goto bad;
            ref r = a[0].r[0];
            for (int i = 1; i < n; ++i) r = op2(g, f == F_ANY ? I_MAX : I_MIN, r, a[0].r[i]);
            return scalar(g, GLSL_BOOL, r);
        }
        val r = value(g, VECTOR(GLSL_BOOL, n));
        if (f == F_NOT) {
            if (a[0].t.base != GLSL_BOOL) goto bad;
            for (int i = 0; i < n; ++i) r.r[i] = not_(g, a[0].r[i]);
            return r;
        }
        if (!same_type(a[0].t, a[1].t)) goto bad;
        if (f == F_EQ || f == F_NE) {
            for (int i = 0; i < n; ++i) {
                ref e = equal_ref(g, a[0].r[i], a[1].r[i]);
                r.r[i] = f == F_EQ ? e : not_(g, e);
            }
        } else if (f == F_LT) {
            apply(g, I_SLT, r.r, n, a[0].r, a[1].r, 0);
        } else if (f == F_GT) {
            apply(g, I_SLT, r.r, n, a[1].r, a[0].r, 0);
        } else if (f == F_LE) {
            apply(g, I_SGE, r.r, n, a[1].r, a[0].r, 0);
        } else {
            apply(g, I_SGE, r.r, n, a[0].r, a[1].r, 0);
        }
        return r;
    }
    if (f == F_MATCOMPMULT) {
        if (!is_matrix(a[0].t) || !same_type(a[0].t, a[1].t)) goto bad;
        val r = value(g, a[0].t);
        apply(g, I_MUL, r.r, n, a[0].r, a[1].r, 0);
        return r;
    }
    for (int i = 0; i < argc; ++i)
        if (is_matrix(a[i].t)) goto bad;
    /* Scalar arguments stand for every component where GLSL allows it. */
    int width = n;
    for (int i = 1; i < argc; ++i)
        if (glsl_components(a[i].t) > width) width = glsl_components(a[i].t);
    ref *x[3];
    for (int i = 0; i < argc; ++i) {
        int m = glsl_components(a[i].t);
        if (m != width && m != 1) goto bad;
        x[i] = m == width ? a[i].r : splat(g, a[i].r[0], width);
    }
    if (f == F_LENGTH) return scalar(g, GLSL_FLOAT, square_root(g, dot(g, a[0].r, a[0].r, n)));
    if (f == F_DISTANCE) {
        val d = arithmetic(g, O_SUB, a[0], a[1]);
        int m = glsl_components(d.t);
        return scalar(g, GLSL_FLOAT, square_root(g, dot(g, d.r, d.r, m)));
    }
    if (f == F_DOT) return scalar(g, GLSL_FLOAT, dot(g, x[0], x[1], width));
    if (f == F_CROSS) {
        if (width != 3) goto bad;
        val r = value(g, VECTOR(GLSL_FLOAT, 3));
        ref p[3] = {a[0].r[1], a[0].r[2], a[0].r[0]}, q[3] = {a[1].r[2], a[1].r[0], a[1].r[1]};
        ref s[3] = {negate(a[0].r[2]), negate(a[0].r[0]), negate(a[0].r[1])}, t[3] = {a[1].r[1], a[1].r[2], a[1].r[0]};
        ref *m = refs(g, 3);
        apply(g, I_MUL, m, 3, p, q, 0);
        apply(g, I_MAD, r.r, 3, s, t, m);
        return r;
    }
    /* The result takes the type of the widest argument. */
    gtype rt = a[0].t;
    for (int i = 1; i < argc; ++i)
        if (glsl_components(a[i].t) > glsl_components(rt)) rt = a[i].t;
    if (f == F_STEP) rt = a[1].t;
    if (f == F_SMOOTHSTEP) rt = a[2].t;
    val r = value(g, rt);
    ref *o = r.r;
    switch (f) {
    case F_RADIANS:
        for (int i = 0; i < n; ++i) o[i] = mul(g, x[0][i], lit(0.01745329252f));
        return r;
    case F_DEGREES:
        for (int i = 0; i < n; ++i) o[i] = mul(g, x[0][i], lit(57.29577951f));
        return r;
    case F_SIN:
        for (int i = 0; i < n; ++i) o[i] = sine(g, x[0][i], 0.25f);
        return r;
    case F_COS:
        for (int i = 0; i < n; ++i) o[i] = sine(g, x[0][i], 0.5f);
        return r;
    case F_TAN:
        for (int i = 0; i < n; ++i) o[i] = divide(g, sine(g, x[0][i], 0.25f), sine(g, x[0][i], 0.5f));
        return r;
    case F_ASIN:
    case F_ACOS:
        for (int i = 0; i < n; ++i) {
            ref v = x[0][i];
            ref c = square_root(g, op2(g, I_MAX, add(g, lit(1.0f), negate(mul(g, v, v))), lit(0.0f)));
            o[i] = f == F_ASIN ? atan2_(g, v, c) : atan2_(g, c, v);
        }
        return r;
    case F_ATAN:
        for (int i = 0; i < width; ++i) o[i] = atan2_(g, x[0][i], argc == 2 ? x[1][i] : lit(1.0f));
        return r;
    case F_POW:
        for (int i = 0; i < width; ++i) o[i] = exp2_(g, mul(g, log2_(g, x[0][i]), x[1][i]));
        return r;
    case F_EXP:
        for (int i = 0; i < n; ++i) o[i] = exp2_(g, mul(g, x[0][i], lit(1.44269504f)));
        return r;
    case F_LOG:
        for (int i = 0; i < n; ++i) o[i] = mul(g, log2_(g, x[0][i]), lit(0.69314718f));
        return r;
    case F_EXP2:
        for (int i = 0; i < n; ++i) o[i] = exp2_(g, x[0][i]);
        return r;
    case F_LOG2:
        for (int i = 0; i < n; ++i) o[i] = log2_(g, x[0][i]);
        return r;
    case F_SQRT:
        for (int i = 0; i < n; ++i) o[i] = square_root(g, x[0][i]);
        return r;
    case F_INVSQRT:
        for (int i = 0; i < n; ++i) o[i] = unary_scalar(g, I_RSQ, x[0][i]);
        return r;
    case F_ABS:
        for (int i = 0; i < n; ++i) o[i] = absolute(x[0][i]);
        return r;
    case F_SIGN:
        for (int i = 0; i < n; ++i)
            o[i] = sub(g, op2(g, I_SLT, lit(0.0f), x[0][i]), op2(g, I_SLT, x[0][i], lit(0.0f)));
        return r;
    case F_FLOOR: apply(g, I_FLR, o, n, x[0], 0, 0); return r;
    case F_CEIL:
        for (int i = 0; i < n; ++i) o[i] = negate(op1(g, I_FLR, negate(x[0][i])));
        return r;
    case F_FRACT: apply(g, I_FRC, o, n, x[0], 0, 0); return r;
    case F_MOD:
        for (int i = 0; i < width; ++i) {
            ref q = op1(g, I_FLR, divide(g, x[0][i], x[1][i]));
            o[i] = mad(g, negate(x[1][i]), q, x[0][i]);
        }
        return r;
    case F_MIN: apply(g, I_MIN, o, width, x[0], x[1], 0); return r;
    case F_MAX: apply(g, I_MAX, o, width, x[0], x[1], 0); return r;
    case F_CLAMP: {
        ref *low = refs(g, width);
        apply(g, I_MAX, low, width, x[0], x[1], 0);
        apply(g, I_MIN, o, width, low, x[2], 0);
        return r;
    }
    case F_MIX: {
        ref *d = refs(g, width), *m = refs(g, width);
        for (int i = 0; i < width; ++i) m[i] = negate(x[0][i]);
        apply(g, I_ADD, d, width, x[1], m, 0);
        apply(g, I_MAD, o, width, d, x[2], x[0]);
        return r;
    }
    case F_STEP: apply(g, I_SGE, o, width, x[1], x[0], 0); return r;
    case F_SMOOTHSTEP:
        for (int i = 0; i < width; ++i) {
            ref t = divide(g, sub(g, x[2][i], x[0][i]), sub(g, x[1][i], x[0][i]));
            t = op2(g, I_MIN, op2(g, I_MAX, t, lit(0.0f)), lit(1.0f));
            o[i] = mul(g, mul(g, t, t), mad(g, t, lit(-2.0f), lit(3.0f)));
        }
        return r;
    case F_NORMALIZE: {
        ref inv = unary_scalar(g, I_RSQ, dot(g, x[0], x[0], n));
        apply(g, I_MUL, o, n, x[0], splat(g, inv, n), 0);
        return r;
    }
    case F_FACEFORWARD: {
        ref d = dot(g, x[2], x[1], width);
        ref *m = refs(g, width);
        for (int i = 0; i < width; ++i) m[i] = negate(x[0][i]);
        apply(g, I_CMP, o, width, splat(g, d, width), x[0], m);
        return r;
    }
    case F_REFLECT: {
        ref k = mul(g, dot(g, x[1], x[0], width), lit(-2.0f));
        apply(g, I_MAD, o, width, x[1], splat(g, k, width), x[0]);
        return r;
    }
    case F_REFRACT: { /* x0 = I, x1 = N, x2 = eta */
        ref eta = a[2].r[0];
        ref d = dot(g, x[1], x[0], width);
        ref k = add(g, lit(1.0f), negate(mul(g, mul(g, eta, eta), add(g, lit(1.0f), negate(mul(g, d, d))))));
        ref m = add(g, mul(g, eta, d), square_root(g, op2(g, I_MAX, k, lit(0.0f))));
        for (int i = 0; i < width; ++i) {
            ref v = mad(g, x[1][i], negate(m), mul(g, eta, x[0][i]));
            o[i] = op3(g, I_CMP, k, lit(0.0f), v);
        }
        return r;
    }
    default: break;
    }
bad:
    fail(g, "wrong arguments", functions[f].name);
    return error_value(g);
}

/* ---- Calls ------------------------------------------------------------------------ */

static const gnode *find_function(gen *g, const char *name, const val *args, int argc, int *seen) {
    for (const gnode *f = g->shader->top; f; f = f->next) {
        if (f->kind != N_FUNCTION || !glsl_same(f->name, name)) continue;
        *seen = 1;
        int i = 0;
        const gnode *p = f->list;
        for (; p && i < argc; p = p->next, ++i)
            if (p->type.base != args[i].t.base || p->type.cols != args[i].t.cols || p->type.rows != args[i].t.rows ||
                (p->b != 0) != (args[i].t.array != 0))
                break;
        if (!p && i == argc) return f;
    }
    return 0;
}

static val call(gen *g, const gnode *n) {
    val *args = glsl_alloc(g->arena, 16 * sizeof(val));
    const gnode **exprs = glsl_alloc(g->arena, 16 * sizeof(gnode *));
    lvalue *out = glsl_alloc(g->arena, 16 * sizeof(lvalue));
    var **params = glsl_alloc(g->arena, 16 * sizeof(var *));
    int argc = 0;
    if (!args || !exprs || !out || !params) {
        fail(g, "shader too complex (out of memory)", 0);
        return error_value(g);
    }
    for (const gnode *a = n->list; a; a = a->next) {
        if (argc == 16) {
            fail(g, "too many arguments", n->name);
            return error_value(g);
        }
        exprs[argc] = a;
        args[argc] = eval(g, a);
        ++argc;
    }
    if (g->failed) return error_value(g);
    if (n->op) return constructor(g, n->type, args, argc);
    int seen = 0;
    const gnode *f = find_function(g, n->name, args, argc, &seen);
    if (!f) {
        if (!seen)
            for (int i = 0; i < F_COUNT; ++i)
                if (glsl_same(n->name, functions[i].name)) {
                    if (argc < functions[i].lo || argc > functions[i].hi) break;
                    return builtin(g, i, args, argc);
                }
        fail(g, "no matching function", n->name);
        return error_value(g);
    }
    if (g->depth >= MAX_INLINE) {
        fail(g, "recursion or calls nested too deeply", n->name);
        return error_value(g);
    }
    const gnode *p = f->list;
    for (int i = 0; i < argc; ++i, p = p->next) {
        if (p->qual == Q_IN) continue;
        out[i] = new_lvalue(g);
        if (!lvalue_of(g, exprs[i], &out[i])) return error_value(g);
    }

    var *scope = g->scope, *retvar = g->retvar;
    ref cond = g->cond, ret = g->ret_alive, brk = g->brk_alive, cnt = g->cnt_alive;
    int loops = g->loops;
    g->cond = g->mask;
    g->ret_alive = g->brk_alive = g->cnt_alive = lit(1.0f);
    g->loops = 0;
    g->scope = g->globals;
    update_mask(g);
    var *result = f->type.base ? declare(g, "", f->type, V_LOCAL, 0) : 0;
    g->scope = g->globals; /* the result is not visible by name */
    p = f->list;
    for (int i = 0; i < argc; ++i, p = p->next)
        params[i] = declare(g, p->name, args[i].t, V_LOCAL, p->qual == Q_OUT ? 0 : args[i].r);
    g->retvar = result;
    ++g->depth;
    for (const gnode *s = f->a->list; s && !g->failed; s = s->next) exec(g, s);
    --g->depth;
    g->scope = scope, g->retvar = retvar, g->loops = loops;
    g->cond = cond, g->ret_alive = ret, g->brk_alive = brk, g->cnt_alive = cnt;
    update_mask(g);
    p = f->list;
    for (int i = 0; i < argc && !g->failed; ++i, p = p->next)
        if (p->qual != Q_IN) store(g, &out[i], params[i]->v);
    if (!result) {
        val v = {type_of(0, 1, 1), refs(g, 1)};
        return v;
    }
    val v = {result->t, result->v};
    return v;
}

/* ---- Indexing ---------------------------------------------------------------------- */

static val index_value(gen *g, const gnode *n) {
    val index = eval(g, n->b);
    if (index.t.base != GLSL_INT || !is_scalar(index.t)) {
        fail(g, "index must be an int", 0);
        return error_value(g);
    }
    int k = 0;
    /* A uniform array indexed by a variable reads the constants themselves (LDC). */
    var *u = n->a->kind == N_IDENT ? find_var(g, n->a->name) : 0;
    if (u && u->kind == V_UNIFORM && u->t.array && !constant_int(index.r[0], &k)) {
        gtype t = element_type(u->t);
        val r = value(g, t);
        ref offset = t.cols > 1 ? mul(g, index.r[0], lit((float)t.cols)) : index.r[0];
        isrc src[2];
        src[1] = source(g, &offset, 1);
        for (int c = 0; c < t.cols; ++c) {
            src[0].bank = B_C, src[0].index = (uint16_t)(u->reg + c), src[0].neg = src[0].abs = src[0].unused = 0;
            for (int i = 0; i < 4; ++i) src[0].swz[i] = (uint8_t)i;
            uint32_t v = new_vreg(g);
            add_instruction(g, I_LDC, v, (1u << t.rows) - 1u, src, 2, 0);
            for (int i = 0; i < t.rows; ++i) r.r[c * t.rows + i] = temp(v, (uint32_t)i);
        }
        g->ir->uses_ldc = 1;
        return r;
    }
    val base = eval(g, n->a);
    int limit = base.t.array ? base.t.array : base.t.cols > 1 ? base.t.cols : base.t.rows;
    if (!constant_int(index.r[0], &k)) {
        fail(g, "only uniform arrays can be indexed by a variable", 0);
        return error_value(g);
    }
    if (is_scalar(base.t) || k < 0 || k >= limit) {
        fail(g, "index out of range", 0);
        return error_value(g);
    }
    gtype t = element_type(base.t);
    val r = {t, base.r + k * glsl_components(t)};
    return r;
}

static val eval(gen *g, const gnode *n) {
    if (g->failed) return error_value(g);
    g->line = n->line;
    switch (n->kind) {
    case N_NUM: return scalar(g, n->is_int ? GLSL_INT : GLSL_FLOAT, lit(n->num));
    case N_BOOL: return scalar(g, GLSL_BOOL, lit(n->num));
    case N_IDENT: {
        var *v = find_var(g, n->name);
        if (!v) {
            fail(g, "undeclared identifier", n->name);
            return error_value(g);
        }
        if (glsl_same(n->name, "gl_FragCoord")) g->ir->uses_fragcoord = 1;
        int count = glsl_components(v->t);
        val r = value(g, v->t);
        for (int i = 0; i < count && !g->failed; ++i) r.r[i] = v->v[i];
        return r;
    }
    case N_CALL: return call(g, n);
    case N_UNARY: {
        val a = eval(g, n->a);
        if (n->op == O_NOT) {
            if (a.t.base != GLSL_BOOL || !is_scalar(a.t)) {
                fail(g, "! needs a boolean", 0);
                return error_value(g);
            }
            return scalar(g, GLSL_BOOL, not_(g, a.r[0]));
        }
        if (a.t.base != GLSL_FLOAT && a.t.base != GLSL_INT) {
            fail(g, "wrong operand type", 0);
            return error_value(g);
        }
        if (n->op == O_PLUS) return a;
        val r = value(g, a.t);
        for (int i = 0; i < glsl_components(a.t); ++i) r.r[i] = negate(a.r[i]);
        return r;
    }
    case N_BINARY: return binary(g, n);
    case N_ASSIGN: {
        val x = eval(g, n->b);
        lvalue l = new_lvalue(g);
        if (!lvalue_of(g, n->a, &l)) return error_value(g);
        if (n->op != O_NONE) x = arithmetic(g, n->op, load(g, &l), x);
        if (!same_type(x.t, l.t)) {
            fail(g, "assignment types do not match", 0);
            return error_value(g);
        }
        store(g, &l, x.r);
        return x;
    }
    case N_PREINC:
    case N_POSTINC: {
        lvalue l = new_lvalue(g);
        if (!lvalue_of(g, n->a, &l)) return error_value(g);
        val old = load(g, &l);
        val one = scalar(g, old.t.base, lit(1.0f));
        val now = arithmetic(g, n->op, old, one);
        store(g, &l, now.r);
        return n->kind == N_PREINC ? now : old;
    }
    case N_COND: {
        val c = eval(g, n->a);
        if (c.t.base != GLSL_BOOL || !is_scalar(c.t)) {
            fail(g, "?: needs a boolean", 0);
            return error_value(g);
        }
        ref saved = g->cond;
        g->cond = and_(g, saved, c.r[0]);
        update_mask(g);
        val a = eval(g, n->b);
        g->cond = and_(g, saved, not_(g, c.r[0]));
        update_mask(g);
        val b = eval(g, n->c);
        g->cond = saved;
        update_mask(g);
        if (!same_type(a.t, b.t) || a.t.array) {
            fail(g, "?: needs two values of one type", 0);
            return error_value(g);
        }
        val r = value(g, a.t);
        choose(g, c.r[0], r.r, glsl_components(a.t), a.r, b.r);
        return r;
    }
    case N_INDEX: return index_value(g, n);
    case N_FIELD: {
        val a = eval(g, n->a);
        int idx[4];
        if (!is_vector(a.t)) {
            fail(g, "only vectors can be swizzled", n->name);
            return error_value(g);
        }
        int k = swizzle(g, n->name, a.t.rows, idx);
        if (!k) return error_value(g);
        val r = value(g, VECTOR(a.t.base, k));
        for (int i = 0; i < k; ++i) r.r[i] = a.r[idx[i]];
        return r;
    }
    case N_COMMA: (void)eval(g, n->a); return eval(g, n->b);
    default: fail(g, "bad expression", 0); return error_value(g);
    }
}

/* ---- Statements ------------------------------------------------------------------- */

static int array_length(gen *g, const gnode *size) {
    val v = eval(g, size);
    int k = 0;
    if (v.t.base != GLSL_INT || !constant_int(v.r[0], &k) || k < 1 || k > 64) {
        fail(g, "bad array size", 0);
        return 1;
    }
    return k;
}

static void declaration(gen *g, const gnode *d) {
    gtype t = d->type;
    if (d->qual != Q_NONE && d->qual != Q_CONST) fail(g, "only const is allowed here", d->name);
    if (!t.base || t.base == GLSL_SAMPLER2D) fail(g, "a local variable cannot have this type", d->name);
    if (d->b) t.array = (uint16_t)array_length(g, d->b);
    if (g->failed) return;
    if (!d->a) {
        if (d->qual == Q_CONST) fail(g, "const needs an initializer", d->name);
        declare(g, d->name, t, V_LOCAL, 0);
        return;
    }
    val x = eval(g, d->a);
    if (!same_type(x.t, t)) {
        fail(g, "initializer type does not match", d->name);
        return;
    }
    declare(g, d->name, t, d->qual == Q_CONST ? V_CONST : V_LOCAL, x.r);
}

static void scoped(gen *g, const gnode *n) {
    var *scope = g->scope;
    for (const gnode *s = n; s && !g->failed; s = s->next) exec(g, s);
    g->scope = scope;
}

static void loop(gen *g, const gnode *n) {
    var *scope = g->scope;
    ref cond = g->cond, brk = g->brk_alive, cnt = g->cnt_alive;
    g->cond = g->mask;
    g->brk_alive = g->cnt_alive = lit(1.0f);
    update_mask(g);
    for (const gnode *s = n->a; s && !g->failed; s = s->next) exec(g, s);
    var *index = g->scope;
    if (n->a->kind != N_DECL || !n->b || !n->c) fail(g, "a for loop needs an index, a condition and a step", 0);
    ++g->loops;
    for (int i = 0; !g->failed; ++i) {
        val c = eval(g, n->b);
        if (c.t.base != GLSL_BOOL || c.r[0].bank != B_LIT) {
            fail(g, "the loop condition must be constant", 0);
            break;
        }
        if (c.r[0].lit == 0.0f) break;
        if (i == MAX_LOOP) {
            fail(g, "the loop runs too many times to unroll", 0);
            break;
        }
        g->cnt_alive = lit(1.0f);
        update_mask(g);
        scoped(g, n->d);
        if (is_lit(g->brk_alive, 0.0f) || is_lit(g->ret_alive, 0.0f)) break;
        ref mask = g->mask;
        g->mask = index->mask; /* the step is not affected by break or continue */
        (void)eval(g, n->c);
        g->mask = mask;
    }
    --g->loops;
    g->scope = scope;
    g->cond = cond, g->brk_alive = brk, g->cnt_alive = cnt;
    update_mask(g);
}

static void exec(gen *g, const gnode *n) {
    if (g->failed) return;
    g->line = n->line;
    switch (n->kind) {
    case N_DECL: declaration(g, n); return;
    case N_BLOCK: scoped(g, n->list); return;
    case N_EXPR: (void)eval(g, n->a); return;
    case N_EMPTY: return;
    case N_IF: {
        val c = eval(g, n->a);
        if (c.t.base != GLSL_BOOL || !is_scalar(c.t)) {
            fail(g, "if needs a boolean", 0);
            return;
        }
        ref saved = g->cond, other = not_(g, c.r[0]);
        var *scope = g->scope;
        g->cond = and_(g, saved, c.r[0]);
        update_mask(g);
        exec(g, n->b);
        g->scope = scope;
        if (n->c) {
            g->cond = and_(g, saved, other);
            update_mask(g);
            exec(g, n->c);
            g->scope = scope;
        }
        g->cond = saved;
        update_mask(g);
        return;
    }
    case N_FOR: loop(g, n); return;
    case N_BREAK:
    case N_CONTINUE: {
        if (!g->loops) {
            fail(g, "break or continue outside a loop", 0);
            return;
        }
        ref *alive = n->kind == N_BREAK ? &g->brk_alive : &g->cnt_alive;
        *alive = and_(g, *alive, not_(g, g->mask));
        update_mask(g);
        return;
    }
    case N_RETURN: {
        if (!n->a != !g->retvar) {
            fail(g, "return does not match the function type", 0);
            return;
        }
        if (n->a) {
            val x = eval(g, n->a);
            if (!same_type(x.t, g->retvar->t)) {
                fail(g, "return type does not match", 0);
                return;
            }
            lvalue l = new_lvalue(g);
            l.v = g->retvar, l.t = x.t, l.n = glsl_components(x.t);
            for (int i = 0; i < l.n && i < 64; ++i) l.idx[i] = (uint16_t)i;
            store(g, &l, x.r);
        }
        g->ret_alive = and_(g, g->ret_alive, not_(g, g->mask));
        update_mask(g);
        return;
    }
    case N_DISCARD: {
        if (g->shader->stage != GLSL_FRAGMENT) {
            fail(g, "discard is only allowed in fragment shaders", 0);
            return;
        }
        if (is_lit(g->mask, 0.0f)) return;
        ref m = negate(g->mask);
        isrc s = source(g, &m, 1);
        add_instruction(g, I_KIL, 0, 0, &s, 1, 0);
        return;
    }
    default: fail(g, "bad statement", 0); return;
    }
}

/* ---- Globals ------------------------------------------------------------------------ */

static int copy_name(gen *g, char *to, const char *from) {
    int i = 0;
    for (; from[i] && i < GLSL_NAME - 1; ++i) to[i] = from[i];
    to[i] = 0;
    if (from[i]) fail(g, "name too long", from);
    return !from[i];
}

int glsl_declare(const glsl_shader *s, iface *io, glsl_log *log) {
    gen g;
    g.failed = 0, g.log = log;
    glsl_program *p = io->prog;
    for (const gnode *d = s->top; d; d = d->next) {
        if (d->kind != N_DECL || d->qual == Q_NONE || d->qual == Q_CONST) continue;
        g.line = d->line;
        gtype t = d->type;
        if (d->b) { /* a literal or a const int with a literal value */
            const gnode *e = d->b;
            if (e->kind == N_IDENT)
                for (const gnode *c = s->top; c; c = c->next)
                    if (c->kind == N_DECL && c->qual == Q_CONST && c->a && glsl_same(c->name, e->name)) e = c->a;
            if (e->kind != N_NUM || !e->is_int || e->num < 1.0f || e->num > 64.0f) {
                fail(&g, "bad array size", d->name);
                break;
            }
            t.array = (uint16_t)e->num;
        }
        if (d->a) fail(&g, "a global of this kind cannot be initialized", d->name);
        if (d->qual == Q_ATTRIBUTE) {
            if (s->stage != GLSL_VERTEX || t.base != GLSL_FLOAT || t.array) {
                fail(&g, "bad attribute", d->name);
            } else if (p->attrib_count == GLSL_MAX_ATTRIBS) {
                fail(&g, "too many attributes", d->name);
            } else {
                glsl_attrib *a = &p->attribs[p->attrib_count++];
                a->cols = t.cols, a->rows = t.rows, a->location = 255;
                copy_name(&g, a->name, d->name);
            }
        } else if (d->qual == Q_UNIFORM) {
            uint32_t i = 0;
            while (i < p->uniform_count && !glsl_same(p->uniforms[i].name, d->name)) ++i;
            if (i < p->uniform_count) {
                glsl_uniform *u = &p->uniforms[i];
                if (u->base != t.base || u->cols != t.cols || u->rows != t.rows || u->array != t.array)
                    fail(&g, "uniform declared differently in the two shaders", d->name);
            } else if (p->uniform_count == GLSL_MAX_UNIFORMS) {
                fail(&g, "too many uniforms", d->name);
            } else if (!t.base) {
                fail(&g, "bad uniform", d->name);
            } else {
                glsl_uniform *u = &p->uniforms[p->uniform_count++];
                u->base = t.base, u->cols = t.cols, u->rows = t.rows, u->array = t.array;
                u->vs_reg = u->fs_reg = u->sampler = -1;
                copy_name(&g, u->name, d->name);
                if (t.base == GLSL_SAMPLER2D) {
                    uint32_t units = t.array ? t.array : 1u;
                    if (p->sampler_count + units > GLSL_MAX_SAMPLERS) fail(&g, "too many samplers", d->name);
                    u->sampler = (int16_t)p->sampler_count;
                    p->sampler_count += units;
                }
            }
        } else if (d->qual == Q_VARYING) {
            if (t.base != GLSL_FLOAT) {
                fail(&g, "a varying must be float, vector or matrix", d->name);
                continue;
            }
            uint32_t i = 0;
            while (i < io->varying_count && !glsl_same(io->varyings[i].name, d->name)) ++i;
            if (i < io->varying_count) {
                if (!same_type(io->varyings[i].type, t)) fail(&g, "varying declared differently", d->name);
                continue;
            }
            uint32_t slots = (uint32_t)t.cols * (t.array ? t.array : 1u), used = 0;
            for (uint32_t k = 0; k < io->varying_count; ++k)
                used += (uint32_t)io->varyings[k].type.cols * (io->varyings[k].type.array ? io->varyings[k].type.array : 1u);
            if (used + slots > 8u || io->varying_count == 16u) {
                fail(&g, "too many varyings", d->name);
                continue;
            }
            io->varyings[io->varying_count].type = t;
            io->varyings[io->varying_count].slot = (uint8_t)used;
            copy_name(&g, io->varyings[io->varying_count].name, d->name);
            io->varying_count++;
        }
    }
    return !g.failed;
}

/* References to a register run: cols components per register. */
static void register_refs(ref *r, gtype t, int bank, int first) {
    int elements = (t.array ? t.array : 1) * t.cols;
    for (int e = 0; e < elements; ++e)
        for (int i = 0; i < t.rows; ++i) {
            ref x = {(uint8_t)bank, 0, 0, (uint8_t)i, (uint16_t)(first + e), 0.0f};
            r[e * t.rows + i] = x;
        }
}

static void output(gen *g, uint32_t index, const ref *x, int n) {
    ref four[4] = {lit(0.0f), lit(0.0f), lit(0.0f), lit(0.0f)};
    for (int i = 0; i < n; ++i) four[i] = x[i];
    isrc s = source(g, four, n);
    iins *i = append(g);
    i->op = I_MOV, i->sampler = 0, i->nsrc = 1, i->mask = (uint8_t)((1 << n) - 1);
    i->dbank = B_O, i->dst = (uint16_t)index;
    i->s[0] = s;
}

int glsl_generate(const glsl_shader *s, const iface *io, iprogram *ir, glsl_arena *arena, glsl_log *log) {
    gen *g = glsl_alloc(arena, sizeof(gen));
    ir->code = glsl_alloc(arena, MAX_IR * sizeof(iins));
    if (!g || !ir->code) {
        glsl_error(log, 0, "out of memory", 0);
        return 0;
    }
    int vertex = s->stage == GLSL_VERTEX;
    const glsl_program *p = io->prog;
    g->shader = s, g->io = io, g->ir = ir, g->arena = arena, g->log = log;
    g->cond = g->ret_alive = g->brk_alive = g->cnt_alive = g->mask = lit(1.0f);

    /* Uniforms take the first registers, then the epilogue's, then literals. */
    uint32_t reg = 0;
    for (uint32_t i = 0; i < p->uniform_count; ++i) {
        int r = vertex ? p->uniforms[i].vs_reg : p->uniforms[i].fs_reg;
        if (r < 0) continue;
        uint32_t end = (uint32_t)r + (uint32_t)p->uniforms[i].cols * (p->uniforms[i].array ? p->uniforms[i].array : 1u);
        if (end > reg) reg = end;
    }
    if (vertex) {
        if (p->adjust >= 0) reg = (uint32_t)p->adjust + 2u;
    } else if (p->frag_origin >= 0) {
        reg = (uint32_t)p->frag_origin + 1u;
    }
    ir->constants = ir->first_literal = reg;

    var *position = 0, *color = 0, *data = 0;
    ref in[4];
    if (vertex) {
        position = declare(g, "gl_Position", VECTOR(GLSL_FLOAT, 4), V_OUTPUT, 0);
        declare(g, "gl_PointSize", SCALAR(GLSL_FLOAT), V_OUTPUT, 0);
    } else {
        gtype one = VECTOR(GLSL_FLOAT, 4);
        color = declare(g, "gl_FragColor", one, V_OUTPUT, 0);
        one.array = 1;
        data = declare(g, "gl_FragData", one, V_OUTPUT, 0);
        /* v0 = (x + 0.5, y from the top, z, 1/w) of the target rectangle. */
        register_refs(in, VECTOR(GLSL_FLOAT, 4), B_V, 0);
        var *coord = declare(g, "gl_FragCoord", VECTOR(GLSL_FLOAT, 4), V_INPUT, in);
        if (p->frag_origin >= 0) {
            ref x = {B_C, 0, 0, 0, (uint16_t)p->frag_origin, 0.0f}, y = x;
            y.comp = 1;
            coord->v[0] = add(g, in[0], x);
            coord->v[1] = add(g, y, negate(in[1]));
        }
    }
    var *varyings[16];
    for (uint32_t i = 0; i < io->varying_count; ++i) varyings[i] = 0;

    /* Globals in source order; initializers of plain and const globals run now. */
    for (const gnode *d = s->top; d && !g->failed; d = d->next) {
        if (d->kind != N_DECL) continue;
        g->line = d->line;
        if (d->qual == Q_NONE || d->qual == Q_CONST) {
            declaration(g, d);
            continue;
        }
        gtype t = d->type;
        if (d->b) t.array = (uint16_t)array_length(g, d->b);
        if (d->qual == Q_ATTRIBUTE) {
            for (uint32_t i = 0; i < p->attrib_count; ++i)
                if (glsl_same(p->attribs[i].name, d->name)) {
                    var *v = declare(g, d->name, t, V_INPUT, 0);
                    register_refs(v->v, t, B_V, p->attribs[i].location);
                }
        } else if (d->qual == Q_UNIFORM) {
            for (uint32_t i = 0; i < p->uniform_count; ++i)
                if (glsl_same(p->uniforms[i].name, d->name)) {
                    const glsl_uniform *u = &p->uniforms[i];
                    var *v = declare(g, d->name, t, V_UNIFORM, 0);
                    int r = vertex ? u->vs_reg : u->fs_reg;
                    v->reg = (int16_t)r;
                    if (t.base == GLSL_SAMPLER2D) {
                        for (int k = 0; k < glsl_components(t); ++k) {
                            ref unit = {B_SAMPLER, 0, 0, 0, (uint16_t)(u->sampler + k), 0.0f};
                            v->v[k] = unit;
                        }
                    } else if (r >= 0) {
                        register_refs(v->v, t, B_C, r);
                    }
                }
        } else if (d->qual == Q_VARYING) {
            for (uint32_t i = 0; i < io->varying_count; ++i)
                if (glsl_same(io->varyings[i].name, d->name)) {
                    var *v = declare(g, d->name, t, vertex ? V_OUTPUT : V_INPUT, 0);
                    if (!vertex) register_refs(v->v, t, B_V, 1 + io->varyings[i].slot);
                    varyings[i] = v;
                }
        }
    }
    g->globals = g->scope;

    const gnode *main_function = 0;
    for (const gnode *f = s->top; f; f = f->next)
        if (f->kind == N_FUNCTION && glsl_same(f->name, "main") && !f->list && !f->type.base) main_function = f;
    if (!main_function) fail(g, "no void main()", 0);
    if (g->failed) return 0;
    for (const gnode *st = main_function->a->list; st && !g->failed; st = st->next) exec(g, st);
    if (g->failed) return 0;

    if (vertex) {
        if (p->adjust >= 0) { /* viewport and depth range (spec_Foundation_gl.md §2.3) */
            ref scale[4], offset[4], w[4], t[4], clip[4];
            register_refs(scale, VECTOR(GLSL_FLOAT, 4), B_C, p->adjust);
            register_refs(offset, VECTOR(GLSL_FLOAT, 4), B_C, p->adjust + 1);
            for (int i = 0; i < 4; ++i) w[i] = position->v[3];
            apply(g, I_MUL, t, 4, w, offset, 0);
            apply(g, I_MAD, clip, 4, position->v, scale, t);
            output(g, 0, clip, 4);
        } else {
            output(g, 0, position->v, 4);
        }
        for (uint32_t i = 0; i < io->varying_count; ++i) {
            var *v = varyings[i];
            if (!v) continue;
            gtype t = v->t;
            int elements = (t.array ? t.array : 1) * t.cols;
            for (int e = 0; e < elements; ++e) output(g, 1u + io->varyings[i].slot + (uint32_t)e, v->v + e * t.rows, t.rows);
        }
    } else {
        int used_data = 0;
        for (int i = 0; i < 4; ++i)
            if (!is_lit(data->v[i], 0.0f)) used_data = 1;
        output(g, 0, used_data ? data->v : color->v, 4);
    }
    return !g->failed;
}
