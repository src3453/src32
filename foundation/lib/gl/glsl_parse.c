/* GLSL ES 1.00: preprocessor, lexer and parser (doc/spec_Foundation_gl.md §5). */
#include "glsl_int.h"

#define MAX_TOKENS 12000
#define MAX_MACROS 64
#define MAX_IF_DEPTH 16

void *glsl_alloc(glsl_arena *a, uint32_t bytes) {
    bytes = (bytes + 3u) & ~3u;
    if (bytes > a->size - a->used) return 0;
    uint32_t *p = (uint32_t *)(void *)(a->base + a->used);
    a->used += bytes;
    for (uint32_t i = 0; i < bytes / 4u; ++i) p[i] = 0;
    return p;
}

static void put(glsl_log *log, const char *s) {
    while (*s && log->used + 1u < log->size) log->data[log->used++] = *s++;
    if (log->size) log->data[log->used] = 0;
}

void glsl_log_text(glsl_log *log, const char *text) { put(log, text); }

static void put_number(glsl_log *log, uint32_t n) {
    char text[12];
    int i = 11;
    text[i] = 0;
    do text[--i] = (char)('0' + n % 10u);
    while (n /= 10u);
    put(log, text + i);
}

void glsl_error(glsl_log *log, int line, const char *message, const char *detail) {
    if (!log || log->used) return; /* the first error only */
    put(log, "ERROR: 0:");
    put_number(log, (uint32_t)line);
    put(log, ": ");
    if (detail && *detail) {
        put(log, "'");
        put(log, detail);
        put(log, "' : ");
    }
    put(log, message);
    put(log, "\n");
}

int glsl_same(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

/* ---- Tokens ----------------------------------------------------------------- */

enum { TK_END, TK_IDENT, TK_NUMBER, TK_PUNCT };

typedef struct {
    uint8_t kind, is_int, nl;
    uint16_t line;
    const char *text; /* 0-terminated */
    float num;
} token;

typedef struct {
    const char *name;
    uint32_t first, count; /* body in macro_tokens */
    int active;
} macro;

typedef struct {
    glsl_arena *arena;
    glsl_log *log;
    int failed;
    token *tokens;
    uint32_t count, capacity;
    token *body;
    uint32_t body_count;
    macro macros[MAX_MACROS];
    uint32_t macro_count;
    uint32_t pos; /* parser */
} parser;

static void fail(parser *p, int line, const char *message, const char *detail) {
    if (!p->failed) glsl_error(p->log, line, message, detail);
    p->failed = 1;
}

static const char *copy(parser *p, const char *s, uint32_t n) {
    char *d = glsl_alloc(p->arena, n + 1u);
    if (!d) {
        fail(p, 0, "out of memory", 0);
        return "";
    }
    for (uint32_t i = 0; i < n; ++i) d[i] = s[i];
    return d;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

/* One token from *s (which is not at a space or a comment). */
static void lex_one(parser *p, const char **s, token *t, int line) {
    static const char *const punct[] = {"<<=", ">>=", "++", "--", "<=", ">=", "==", "!=", "&&", "||", "^^",
                                        "+=", "-=", "*=", "/=", "<<", ">>", "(", ")", "[", "]", "{", "}", ".",
                                        ",", ";", ":", "?", "+", "-", "*", "/", "%", "<", ">", "=", "!", "&",
                                        "|", "^", "~", "#"};
    const char *c = *s;
    t->line = (uint16_t)line;
    t->num = 0.0f;
    t->is_int = 0;
    if (is_alpha(*c)) {
        while (is_alpha(*c) || is_digit(*c)) ++c;
        t->kind = TK_IDENT;
        t->text = copy(p, *s, (uint32_t)(c - *s));
    } else if (is_digit(*c) || (*c == '.' && is_digit(c[1]))) {
        float v = 0.0f, scale = 1.0f;
        int is_int = 1;
        t->kind = TK_NUMBER;
        if (*c == '0' && (c[1] == 'x' || c[1] == 'X')) {
            for (c += 2; is_digit(*c) || (*c >= 'a' && *c <= 'f') || (*c >= 'A' && *c <= 'F'); ++c)
                v = v * 16.0f + (float)(is_digit(*c) ? *c - '0' : (*c | 32) - 'a' + 10);
        } else {
            float base = (*c == '0') ? 8.0f : 10.0f;
            float decimal = 0.0f;
            for (; is_digit(*c); ++c) v = v * base + (float)(*c - '0'), decimal = decimal * 10.0f + (float)(*c - '0');
            if (*c == '.') {
                is_int = 0;
                for (++c; is_digit(*c); ++c) decimal = decimal * 10.0f + (float)(*c - '0'), scale *= 10.0f;
            }
            if (*c == 'e' || *c == 'E') {
                int sign = 1, e = 0;
                is_int = 0;
                ++c;
                if (*c == '+' || *c == '-') sign = *c++ == '-' ? -1 : 1;
                for (; is_digit(*c); ++c) e = e < 100 ? e * 10 + (*c - '0') : e;
                for (int i = 0; i < e; ++i) {
                    if (sign > 0) decimal *= 10.0f;
                    else scale *= 10.0f;
                }
            }
            if (!is_int) v = decimal / scale;
        }
        t->num = v;
        t->is_int = (uint8_t)is_int;
        t->text = copy(p, *s, (uint32_t)(c - *s));
    } else {
        for (uint32_t i = 0; i < sizeof punct / sizeof punct[0]; ++i) {
            uint32_t n = 0;
            while (punct[i][n] && punct[i][n] == c[n]) ++n;
            if (!punct[i][n]) {
                t->kind = TK_PUNCT;
                t->text = punct[i];
                *s = c + n;
                return;
            }
        }
        fail(p, line, "unexpected character", 0);
        t->kind = TK_END;
        t->text = "";
        ++c;
    }
    *s = c;
}

static macro *find_macro(parser *p, const char *name) {
    for (uint32_t i = 0; i < p->macro_count; ++i)
        if (p->macros[i].active && glsl_same(p->macros[i].name, name)) return &p->macros[i];
    return 0;
}

static void push_token(parser *p, const token *t, int depth) {
    macro *m = t->kind == TK_IDENT ? find_macro(p, t->text) : 0;
    if (m && depth < 8) {
        for (uint32_t i = 0; i < m->count; ++i) {
            token body = p->body[m->first + i];
            body.line = t->line;
            push_token(p, &body, depth + 1);
        }
        return;
    }
    if (p->count + 1u >= p->capacity) {
        fail(p, t->line, "shader too long", 0);
        return;
    }
    p->tokens[p->count++] = *t;
}

/* Skips spaces and comments; stops at a newline unless across_lines. */
static const char *skip(const char *s, int *line, int across_lines) {
    for (;;) {
        if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\f' || *s == '\v') {
            ++s;
        } else if (*s == '\\' && (s[1] == '\n' || (s[1] == '\r' && s[2] == '\n'))) {
            s += s[1] == '\r' ? 3 : 2;
            ++*line;
        } else if (*s == '\n' && across_lines) {
            ++s;
            ++*line;
        } else if (s[0] == '/' && s[1] == '/') {
            while (*s && *s != '\n') ++s;
        } else if (s[0] == '/' && s[1] == '*') {
            for (s += 2; *s && !(s[0] == '*' && s[1] == '/'); ++s)
                if (*s == '\n') ++*line;
            if (*s) s += 2;
        } else {
            return s;
        }
    }
}

/* #if expressions: integers, defined, !, &&, ||, ==, != and parentheses. */
typedef struct {
    token t[32];
    uint32_t n, pos;
} condition;

static int cond_or(parser *p, condition *c, int depth);

static int cond_is(condition *c, const char *s) { return c->pos < c->n && glsl_same(c->t[c->pos].text, s); }

static int cond_primary(parser *p, condition *c, int depth) {
    if (c->pos >= c->n || depth > 16) return 0;
    if (cond_is(c, "!")) {
        ++c->pos;
        return !cond_primary(p, c, depth + 1);
    }
    if (cond_is(c, "(")) {
        ++c->pos;
        int v = cond_or(p, c, depth + 1);
        if (cond_is(c, ")")) ++c->pos;
        return v;
    }
    token *t = &c->t[c->pos++];
    if (t->kind == TK_NUMBER) return (int)t->num;
    if (glsl_same(t->text, "defined")) {
        int paren = cond_is(c, "(");
        c->pos += (uint32_t)paren;
        const char *name = c->pos < c->n ? c->t[c->pos++].text : "";
        if (paren && cond_is(c, ")")) ++c->pos;
        return find_macro(p, name) != 0 || glsl_same(name, "GL_ES") || glsl_same(name, "__VERSION__");
    }
    if (glsl_same(t->text, "__VERSION__")) return 100;
    if (glsl_same(t->text, "GL_ES")) return 1;
    macro *m = find_macro(p, t->text);
    return m && m->count == 1 && p->body[m->first].kind == TK_NUMBER ? (int)p->body[m->first].num : 0;
}

static int cond_compare(parser *p, condition *c, int depth) {
    int v = cond_primary(p, c, depth);
    while (cond_is(c, "==") || cond_is(c, "!=")) {
        int eq = cond_is(c, "==");
        ++c->pos;
        int w = cond_primary(p, c, depth);
        v = eq ? v == w : v != w;
    }
    return v;
}

static int cond_or(parser *p, condition *c, int depth) {
    int v = cond_compare(p, c, depth);
    while (cond_is(c, "&&")) {
        ++c->pos;
        v = cond_compare(p, c, depth) && v;
    }
    while (cond_is(c, "||")) {
        ++c->pos;
        v = cond_or(p, c, depth + 1) || v;
    }
    return v;
}

static void preprocess(parser *p, const char *s) {
    /* state of each open #if: 1 taking, 0 waiting for a branch, 2 done */
    uint8_t stack[MAX_IF_DEPTH];
    uint32_t depth = 0;
    int line = 1, at_line_start = 1;
    while (!p->failed) {
        int before = line;
        s = skip(s, &line, 1);
        if (line != before) at_line_start = 1;
        if (!*s) break;
        int skipping = 0;
        for (uint32_t i = 0; i < depth; ++i) skipping |= stack[i] != 1;
        if (*s == '#' && at_line_start) {
            ++s;
            condition c;
            c.n = c.pos = 0;
            token t[64];
            uint32_t n = 0;
            int directive_line = line;
            for (;;) {
                s = skip(s, &line, 0);
                if (!*s || *s == '\n') break;
                if (skipping && !is_alpha(*s)) {
                    ++s;
                    continue;
                }
                token one;
                lex_one(p, &s, &one, line);
                if (n < 64u) t[n++] = one;
                else if (!skipping) fail(p, line, "directive too long", 0);
            }
            if (!n) continue;
            const char *d = t[0].text;
            for (uint32_t i = 1; i < n && c.n < 32u; ++i) c.t[c.n++] = t[i];
            if (glsl_same(d, "if") || glsl_same(d, "ifdef") || glsl_same(d, "ifndef")) {
                if (depth == MAX_IF_DEPTH) {
                    fail(p, directive_line, "#if nested too deeply", 0);
                    return;
                }
                int v = 0;
                if (!skipping) {
                    if (d[2] == 0) v = cond_or(p, &c, 0);
                    else {
                        const char *name = n > 1u ? t[1].text : "";
                        v = find_macro(p, name) != 0 || glsl_same(name, "GL_ES") || glsl_same(name, "__VERSION__");
                        if (glsl_same(d, "ifndef")) v = !v;
                    }
                }
                stack[depth++] = skipping ? 2 : v ? 1 : 0;
            } else if (glsl_same(d, "elif") || glsl_same(d, "else")) {
                if (!depth) {
                    fail(p, directive_line, "#else without #if", 0);
                    return;
                }
                uint8_t *top = &stack[depth - 1u];
                if (*top == 1) *top = 2;
                else if (*top == 0) *top = glsl_same(d, "else") || cond_or(p, &c, 0) ? 1 : 0;
            } else if (glsl_same(d, "endif")) {
                if (!depth) {
                    fail(p, directive_line, "#endif without #if", 0);
                    return;
                }
                --depth;
            } else if (skipping) {
                continue;
            } else if (glsl_same(d, "version")) {
                if (n < 2u || (int)t[1].num != 100) fail(p, directive_line, "only #version 100 is supported", 0);
            } else if (glsl_same(d, "define")) {
                if (n < 2u || t[1].kind != TK_IDENT || p->macro_count == MAX_MACROS) {
                    fail(p, directive_line, "bad or too many #define", 0);
                    return;
                }
                macro *m = &p->macros[p->macro_count++];
                m->name = t[1].text;
                m->first = p->body_count;
                m->active = 1;
                /* A function-like macro has '(' right after its name. */
                if (n > 2u && glsl_same(t[2].text, "(")) fail(p, directive_line, "function-like macros are not supported", m->name);
                for (uint32_t i = 2; i < n && p->body_count < 1024u; ++i) p->body[p->body_count++] = t[i];
                m->count = p->body_count - m->first;
            } else if (glsl_same(d, "undef")) {
                macro *m = n > 1u ? find_macro(p, t[1].text) : 0;
                if (m) m->active = 0;
            } else if (glsl_same(d, "error")) {
                fail(p, directive_line, "#error", 0);
            } else if (!glsl_same(d, "extension") && !glsl_same(d, "pragma") && !glsl_same(d, "line")) {
                fail(p, directive_line, "unknown directive", d);
            }
            continue;
        }
        at_line_start = 0;
        if (skipping) {
            ++s;
            continue;
        }
        token t;
        lex_one(p, &s, &t, line);
        push_token(p, &t, 0);
    }
    if (depth) fail(p, line, "missing #endif", 0);
    token end;
    end.kind = TK_END, end.is_int = 0, end.nl = 0, end.line = (uint16_t)line, end.text = "", end.num = 0.0f;
    p->tokens[p->count] = end;
}

/* ---- Parser ------------------------------------------------------------------ */

static token *peek(parser *p) { return &p->tokens[p->failed ? p->count : p->pos]; }

static int is(parser *p, const char *s) { return peek(p)->kind != TK_END && glsl_same(peek(p)->text, s); }

static int accept(parser *p, const char *s) {
    if (!is(p, s)) return 0;
    ++p->pos;
    return 1;
}

static void expect(parser *p, const char *s) {
    if (!accept(p, s)) fail(p, peek(p)->line, "expected", s);
}

static gnode *node(parser *p, uint8_t kind) {
    static gnode spare;
    gnode *n = glsl_alloc(p->arena, sizeof(gnode));
    if (!n) {
        fail(p, 0, "out of memory", 0);
        n = &spare;
    }
    n->kind = kind;
    n->line = peek(p)->line;
    return n;
}

static int type_name(const char *s, gtype *t) {
    static const struct {
        const char *name;
        uint8_t base, cols, rows;
    } types[] = {{"void", 0, 1, 1}, {"float", GLSL_FLOAT, 1, 1}, {"int", GLSL_INT, 1, 1}, {"bool", GLSL_BOOL, 1, 1},
                 {"vec2", GLSL_FLOAT, 1, 2}, {"vec3", GLSL_FLOAT, 1, 3}, {"vec4", GLSL_FLOAT, 1, 4},
                 {"ivec2", GLSL_INT, 1, 2}, {"ivec3", GLSL_INT, 1, 3}, {"ivec4", GLSL_INT, 1, 4},
                 {"bvec2", GLSL_BOOL, 1, 2}, {"bvec3", GLSL_BOOL, 1, 3}, {"bvec4", GLSL_BOOL, 1, 4},
                 {"mat2", GLSL_FLOAT, 2, 2}, {"mat3", GLSL_FLOAT, 3, 3}, {"mat4", GLSL_FLOAT, 4, 4},
                 {"sampler2D", GLSL_SAMPLER2D, 1, 1}};
    for (uint32_t i = 0; i < sizeof types / sizeof types[0]; ++i)
        if (glsl_same(s, types[i].name)) {
            t->base = types[i].base, t->cols = types[i].cols, t->rows = types[i].rows, t->array = 0;
            return 1;
        }
    return 0;
}

static int accept_precision(parser *p) { return accept(p, "lowp") || accept(p, "mediump") || accept(p, "highp"); }

static int starts_declaration(parser *p) {
    gtype t;
    return peek(p)->kind == TK_IDENT &&
           (is(p, "const") || is(p, "lowp") || is(p, "mediump") || is(p, "highp") || is(p, "struct") ||
            (type_name(peek(p)->text, &t) && glsl_same(p->tokens[p->pos + 1u].text, "(") == 0));
}

static gnode *expression(parser *p, int depth);
static gnode *assignment(parser *p, int depth);

static gnode *arguments(parser *p, int depth) {
    gnode *first = 0, **tail = &first;
    if (accept(p, ")")) return 0;
    if (accept(p, "void")) {
        expect(p, ")");
        return 0;
    }
    do {
        gnode *a = assignment(p, depth + 1);
        *tail = a;
        tail = &a->next;
    } while (accept(p, ","));
    expect(p, ")");
    return first;
}

static gnode *primary(parser *p, int depth) {
    token *t = peek(p);
    if (depth > 64) {
        fail(p, t->line, "expression nested too deeply", 0);
        return node(p, N_NUM);
    }
    if (accept(p, "(")) {
        gnode *e = expression(p, depth + 1);
        expect(p, ")");
        return e;
    }
    if (t->kind == TK_NUMBER) {
        gnode *n = node(p, N_NUM);
        n->num = t->num;
        n->is_int = t->is_int;
        ++p->pos;
        return n;
    }
    if (t->kind != TK_IDENT) {
        fail(p, t->line, "syntax error", t->text);
        return node(p, N_NUM);
    }
    if (is(p, "true") || is(p, "false")) {
        gnode *n = node(p, N_BOOL);
        n->num = is(p, "true") ? 1.0f : 0.0f;
        ++p->pos;
        return n;
    }
    gnode *n = node(p, N_IDENT);
    n->name = t->text;
    int constructor = type_name(t->text, &n->type);
    ++p->pos;
    if (accept(p, "(")) {
        n->kind = N_CALL;
        n->op = (uint8_t)constructor;
        n->list = arguments(p, depth);
    } else if (constructor) {
        fail(p, t->line, "syntax error", n->name);
    }
    return n;
}

static gnode *postfix(parser *p, int depth) {
    gnode *e = primary(p, depth);
    for (;;) {
        gnode *n;
        if (accept(p, "[")) {
            n = node(p, N_INDEX);
            n->a = e;
            n->b = expression(p, depth + 1);
            expect(p, "]");
        } else if (accept(p, ".")) {
            n = node(p, N_FIELD);
            n->a = e;
            n->name = peek(p)->text;
            ++p->pos;
        } else if (is(p, "++") || is(p, "--")) {
            n = node(p, N_POSTINC);
            n->a = e;
            n->op = is(p, "++") ? O_ADD : O_SUB;
            ++p->pos;
        } else {
            return e;
        }
        e = n;
    }
}

static gnode *unary(parser *p, int depth) {
    if (depth > 64) {
        fail(p, peek(p)->line, "expression nested too deeply", 0);
        return node(p, N_NUM);
    }
    if (is(p, "++") || is(p, "--")) {
        gnode *n = node(p, N_PREINC);
        n->op = is(p, "++") ? O_ADD : O_SUB;
        ++p->pos;
        n->a = unary(p, depth + 1);
        return n;
    }
    if (is(p, "-") || is(p, "!") || is(p, "+")) {
        gnode *n = node(p, N_UNARY);
        n->op = is(p, "-") ? O_NEG : is(p, "!") ? O_NOT : O_PLUS;
        ++p->pos;
        n->a = unary(p, depth + 1);
        return n;
    }
    return postfix(p, depth);
}

static const struct {
    const char *text;
    uint8_t op, level;
} binaries[] = {{"||", O_OR, 1}, {"^^", O_XOR, 2}, {"&&", O_AND, 3}, {"==", O_EQ, 4}, {"!=", O_NE, 4},
                {"<", O_LT, 5},  {">", O_GT, 5},   {"<=", O_LE, 5},  {">=", O_GE, 5}, {"+", O_ADD, 6},
                {"-", O_SUB, 6}, {"*", O_MUL, 7},  {"/", O_DIV, 7}};

static gnode *binary(parser *p, int level, int depth) {
    gnode *left = unary(p, depth);
    for (;;) {
        uint32_t i = 0, n = sizeof binaries / sizeof binaries[0];
        while (i < n && !(binaries[i].level >= level && is(p, binaries[i].text))) ++i;
        if (i == n) return left;
        gnode *b = node(p, N_BINARY);
        b->op = binaries[i].op;
        ++p->pos;
        b->a = left;
        b->b = binary(p, binaries[i].level + 1, depth + 1);
        left = b;
    }
}

static gnode *conditional(parser *p, int depth) {
    gnode *c = binary(p, 1, depth);
    if (!accept(p, "?")) return c;
    gnode *n = node(p, N_COND);
    n->a = c;
    n->b = expression(p, depth + 1);
    expect(p, ":");
    n->c = assignment(p, depth + 1);
    return n;
}

static gnode *assignment(parser *p, int depth) {
    gnode *left = conditional(p, depth);
    uint8_t op;
    if (is(p, "=")) op = O_NONE;
    else if (is(p, "+=")) op = O_ADD;
    else if (is(p, "-=")) op = O_SUB;
    else if (is(p, "*=")) op = O_MUL;
    else if (is(p, "/=")) op = O_DIV;
    else return left;
    gnode *n = node(p, N_ASSIGN);
    n->op = op;
    ++p->pos;
    n->a = left;
    n->b = assignment(p, depth + 1);
    return n;
}

static gnode *expression(parser *p, int depth) {
    gnode *e = assignment(p, depth);
    while (accept(p, ",")) {
        gnode *n = node(p, N_COMMA);
        n->a = e;
        n->b = assignment(p, depth);
        e = n;
    }
    return e;
}

/* "[n]" after a declarator: the size is a constant expression the generator evaluates. */
static gnode *array_size(parser *p) {
    if (!accept(p, "[")) return 0;
    gnode *e = expression(p, 0);
    expect(p, "]");
    return e;
}

/* The declarators after a type, up to ';'. Returns a list of N_DECL. */
static gnode *declarators(parser *p, uint8_t qual, gtype type, const char *name) {
    gnode *first = 0, **tail = &first;
    for (;;) {
        gnode *d = node(p, N_DECL);
        d->qual = qual;
        d->type = type;
        d->name = name;
        d->b = array_size(p);
        if (accept(p, "=")) d->a = assignment(p, 0);
        *tail = d;
        tail = &d->next;
        if (!accept(p, ",")) break;
        if (peek(p)->kind != TK_IDENT) {
            fail(p, peek(p)->line, "expected a name", 0);
            break;
        }
        name = peek(p)->text;
        ++p->pos;
    }
    expect(p, ";");
    return first;
}

/* [qualifiers] type name; sets *qual and *type and returns the name. */
static const char *typed_name(parser *p, uint8_t *qual, gtype *type) {
    *qual = Q_NONE;
    for (;;) {
        if (accept(p, "const")) *qual = Q_CONST;
        else if (accept(p, "attribute")) *qual = Q_ATTRIBUTE;
        else if (accept(p, "uniform")) *qual = Q_UNIFORM;
        else if (accept(p, "varying")) *qual = Q_VARYING;
        else if (!accept(p, "invariant") && !accept_precision(p)) break;
    }
    if (is(p, "struct")) fail(p, peek(p)->line, "structures are not supported", 0);
    if (!type_name(peek(p)->text, type)) fail(p, peek(p)->line, "unknown type", peek(p)->text);
    ++p->pos;
    if (peek(p)->kind != TK_IDENT) {
        if (!is(p, ")")) fail(p, peek(p)->line, "expected a name", peek(p)->text);
        return "";
    }
    const char *name = peek(p)->text;
    ++p->pos;
    return name;
}

static gnode *statement(parser *p, int depth);

static gnode *block(parser *p, int depth) {
    gnode *b = node(p, N_BLOCK), **tail = &b->list;
    while (!p->failed && !accept(p, "}")) {
        if (peek(p)->kind == TK_END) {
            fail(p, peek(p)->line, "expected", "}");
            break;
        }
        *tail = statement(p, depth + 1);
        while (*tail) tail = &(*tail)->next;
    }
    return b;
}

static gnode *statement(parser *p, int depth) {
    if (depth > 48) {
        fail(p, peek(p)->line, "statements nested too deeply", 0);
        return node(p, N_EMPTY);
    }
    if (accept(p, "{")) return block(p, depth);
    if (accept(p, ";")) return node(p, N_EMPTY);
    if (accept(p, "precision")) {
        while (!p->failed && peek(p)->kind != TK_END && !accept(p, ";")) ++p->pos;
        return node(p, N_EMPTY);
    }
    if (starts_declaration(p)) {
        uint8_t qual;
        gtype type;
        const char *name = typed_name(p, &qual, &type);
        return declarators(p, qual, type, name);
    }
    gnode *n;
    if (accept(p, "if")) {
        n = node(p, N_IF);
        expect(p, "(");
        n->a = expression(p, 0);
        expect(p, ")");
        n->b = statement(p, depth + 1);
        if (accept(p, "else")) n->c = statement(p, depth + 1);
    } else if (accept(p, "for")) {
        n = node(p, N_FOR);
        expect(p, "(");
        n->a = statement(p, depth + 1); /* takes the ';' */
        if (!is(p, ";")) n->b = expression(p, 0);
        expect(p, ";");
        if (!is(p, ")")) n->c = expression(p, 0);
        expect(p, ")");
        n->d = statement(p, depth + 1);
    } else if (is(p, "while") || is(p, "do")) {
        fail(p, peek(p)->line, "only for loops are supported", peek(p)->text);
        n = node(p, N_EMPTY);
    } else if (accept(p, "return")) {
        n = node(p, N_RETURN);
        if (!is(p, ";")) n->a = expression(p, 0);
        expect(p, ";");
    } else if (accept(p, "break")) {
        n = node(p, N_BREAK);
        expect(p, ";");
    } else if (accept(p, "continue")) {
        n = node(p, N_CONTINUE);
        expect(p, ";");
    } else if (accept(p, "discard")) {
        n = node(p, N_DISCARD);
        expect(p, ";");
    } else {
        n = node(p, N_EXPR);
        n->a = expression(p, 0);
        expect(p, ";");
    }
    return n;
}

static gnode *external(parser *p) {
    if (accept(p, "precision")) {
        while (!p->failed && peek(p)->kind != TK_END && !accept(p, ";")) ++p->pos;
        return 0;
    }
    if (accept(p, ";")) return 0;
    uint8_t qual;
    gtype type;
    if (is(p, "invariant") && !type_name(p->tokens[p->pos + 1u].text, &type) &&
        !glsl_same(p->tokens[p->pos + 1u].text, "varying")) {
        while (!p->failed && peek(p)->kind != TK_END && !accept(p, ";")) ++p->pos;
        return 0;
    }
    const char *name = typed_name(p, &qual, &type);
    if (!accept(p, "(")) return declarators(p, qual, type, name);
    gnode *f = node(p, N_FUNCTION), **tail = &f->list;
    f->name = name;
    f->type = type;
    if (!accept(p, ")")) {
        if (accept(p, "void")) {
            expect(p, ")");
        } else {
            do {
                gnode *a = node(p, N_PARAM);
                uint8_t dir = Q_IN;
                int constant = accept(p, "const");
                if (accept(p, "out")) dir = Q_OUT;
                else if (accept(p, "inout")) dir = Q_INOUT;
                else (void)accept(p, "in");
                uint8_t q;
                a->name = typed_name(p, &q, &a->type);
                a->qual = constant ? Q_IN : dir;
                a->b = array_size(p);
                *tail = a;
                tail = &a->next;
            } while (accept(p, ",") && !p->failed);
            expect(p, ")");
        }
    }
    if (accept(p, ";")) return 0; /* a prototype: the definition is what counts */
    expect(p, "{");
    f->a = block(p, 0);
    return f;
}

glsl_shader *glsl_parse_shader(glsl_arena *arena, const char *source, int stage, glsl_log *log) {
    parser *p = glsl_alloc(arena, sizeof(parser));
    glsl_shader *s = glsl_alloc(arena, sizeof(glsl_shader));
    if (!p || !s) {
        glsl_error(log, 0, "out of memory", 0);
        return 0;
    }
    p->arena = arena;
    p->log = log;
    /* Sized by the source; the extra covers macro expansion. */
    uint32_t length = 0;
    while (source[length] && length < MAX_TOKENS) ++length;
    p->capacity = 2u * length + 256u < MAX_TOKENS ? 2u * length + 256u : MAX_TOKENS;
    p->tokens = glsl_alloc(arena, p->capacity * sizeof(token));
    p->body = glsl_alloc(arena, 1024 * sizeof(token));
    if (!p->tokens || !p->body) {
        glsl_error(log, 0, "out of memory", 0);
        return 0;
    }
    preprocess(p, source);
    s->stage = stage;
    gnode **tail = &s->top;
    while (!p->failed && peek(p)->kind != TK_END) {
        *tail = external(p);
        while (*tail) tail = &(*tail)->next;
    }
    return p->failed ? 0 : s;
}
