/* The advge script core: the compiler of the DSL and its virtual machine (doc/spec_Foundation_advge.md §3-§5).
 * Pure computation: no devices, no allocation, no static state, so it builds for the host tests too. */
#include <foundation/libadvge.h>

/* adv_insn.op */
enum {
    OP_SAY = 1,  /* a char, b text, c literal name */
    OP_CAPTION,  /* the line a menu shows with its choices (fields as OP_SAY); a no-op when run */
    OP_MENU,     /* a = pc after the menu, b = pc of the first OP_CHOICE, c = pc of the OP_CAPTION or -1 */
    OP_CHOICE,   /* a = text, b = condition (expression offset) or -1, c = pc of the next OP_CHOICE or -1;
                    the choice's block starts at the next pc */
    OP_SCENE,    /* a image or -1, b transition */
    OP_SHOW,     /* a image, b transition, c position */
    OP_HIDE,     /* a tag, b transition */
    OP_PAUSE,    /* a = expression or -1 */
    OP_WINDOW,   /* a = 0/1 */
    OP_MODE,     /* a = ADV_MODE_* */
    OP_NVLCLEAR,
    OP_MUSIC,    /* a = path (string offset), -1: stop */
    OP_END,
    OP_JUMP,     /* a = pc, c = label name */
    OP_CALL,     /* a = pc, c = label name */
    OP_RETURN,
    OP_JF,       /* a = expression, b = pc when false */
    OP_GOTO,     /* a = pc */
    OP_SET       /* a = variable, b = '=' '+' '-' '*' '/', c = expression */
};

/* expression bytecode */
enum {
    E_END = 0, E_INT, E_STR, E_VAR, E_ADD, E_SUB, E_MUL, E_DIV, E_MOD, E_NEG, E_NOT,
    E_EQ, E_NE, E_LT, E_LE, E_GT, E_GE, E_JZK, E_JNZK, E_BOOL, E_CALL
};
enum { F_RAND = 1, F_MIN, F_MAX, F_ABS, F_LEN, F_STR, F_INT };

#define FNV_BASIS 2166136261u
#define FNV_PRIME 16777619u

/* ---- small helpers (no libc) ---- */

static uint32_t slen(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static int32_t seq(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* Copies at most cap - 1 bytes, never cutting a UTF-8 sequence; returns the length. */
static uint32_t scopy(char *out, uint32_t cap, const char *s, uint32_t len) {
    if (!cap) return 0;
    if (len > cap - 1) {
        len = cap - 1;
        while (len && ((uint8_t)s[len] & 0xC0) == 0x80) len--;
    }
    for (uint32_t i = 0; i < len; i++) out[i] = s[i];
    out[len] = 0;
    return len;
}

/* Appends s to the message (cap bytes with the 0), never cutting a UTF-8 sequence. */
static void msg_append(char *msg, uint32_t cap, const char *s) {
    uint32_t n = slen(msg);
    scopy(msg + n, cap - n, s, slen(s));
}

static void set_error(adv_error *err, int32_t line, const char *a, const char *b) {
    err->line = line;
    err->message[0] = 0;
    msg_append(err->message, sizeof err->message, a);
    if (b) {
        msg_append(err->message, sizeof err->message, ": ");
        msg_append(err->message, sizeof err->message, b);
    }
}

static uint32_t int_text(char *out, int32_t v) {
    char t[12];
    uint32_t n = 0, k = 0, u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
    do t[n++] = (char)('0' + u % 10u); while ((u /= 10u) != 0);
    if (v < 0) out[k++] = '-';
    while (n) out[k++] = t[--n];
    out[k] = 0;
    return k;
}

/* ---- the compiler ---- */

#define T_END 0
#define T_IDENT 1
#define T_INT 2
#define T_STR 3
#define T_COLOR 4
#define T_OP 5 /* op[] holds the symbol: = == != < <= > >= + - * / % += -= *= /= ( ) , : $ */

#define MAX_DEFAULTS 256

typedef struct comp {
    adv_script *sc;
    adv_error *err;
    const char *pos, *end; /* the next unread line */
    int32_t next_no;
    /* the current line */
    int32_t have, indent, no;
    const char *lp, *le;
    /* the token cursor in the current line */
    const char *tp;
    int32_t tok, ival;
    char op[3];
    char tstr[ADV_STR_MAX];
    uint32_t tlen;
    int32_t failed;
    int32_t ndefault;
    int32_t default_var[MAX_DEFAULTS], default_expr[MAX_DEFAULTS], default_line[MAX_DEFAULTS];
} comp;

static void fail(comp *c, const char *msg, const char *what) {
    if (c->failed) return;
    c->failed = 1;
    set_error(c->err, c->no, msg, what);
}

/* Reads the next line that is neither blank nor a comment into the current line (have = 0 at the end). */
static void read_line(comp *c) {
    c->have = 0;
    while (c->pos < c->end && !c->failed) {
        const char *p = c->pos, *e = p;
        while (e < c->end && *e != '\n') e++;
        c->pos = e < c->end ? e + 1 : e;
        int32_t no = c->next_no++;
        const char *q = p;
        int32_t indent = 0;
        while (q < e && (*q == ' ' || *q == '\t')) {
            if (*q == '\t') {
                c->no = no;
                fail(c, "tab in indentation", 0);
                return;
            }
            indent++, q++;
        }
        const char *t = e;
        if (t > q && t[-1] == '\r') t--;
        while (t > q && (t[-1] == ' ' || t[-1] == '\t')) t--;
        if (t == q || *q == '#') continue;
        c->have = 1;
        c->indent = indent;
        c->no = no;
        c->lp = q;
        c->le = t;
        c->tp = q;
        return;
    }
}

static int32_t is_alpha(int32_t ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }
static int32_t is_digit(int32_t ch) { return ch >= '0' && ch <= '9'; }

/* The next token of the current line. */
static void next(comp *c) {
    const char *p = c->tp, *e = c->le;
    while (p < e && *p == ' ') p++;
    c->op[0] = c->op[1] = c->op[2] = 0;
    c->tlen = 0;
    c->tstr[0] = 0;
    if (p >= e || *p == '#') {
        c->tok = T_END;
        c->tp = e;
        return;
    }
    if (is_alpha((uint8_t)*p)) {
        uint32_t n = 0;
        while (p < e && (is_alpha((uint8_t)*p) || is_digit((uint8_t)*p) || *p == '.')) {
            if (n >= ADV_NAME_MAX - 1) { c->tp = p; fail(c, "name too long", 0); c->tok = T_END; return; }
            c->tstr[n++] = *p++;
        }
        c->tstr[n] = 0;
        c->tlen = n;
        c->tok = T_IDENT;
    } else if (is_digit((uint8_t)*p)) {
        uint32_t v = 0;
        while (p < e && is_digit((uint8_t)*p)) {
            if (v > 214748364u) { c->tp = p; fail(c, "number too large", 0); c->tok = T_END; return; }
            v = v * 10u + (uint32_t)(*p++ - '0');
        }
        if (v > 2147483647u) { fail(c, "number too large", 0); c->tok = T_END; return; }
        c->ival = (int32_t)v;
        c->tok = T_INT;
    } else if (*p == '"') {
        uint32_t n = 0;
        p++;
        for (;;) {
            if (p >= e) { c->tp = p; fail(c, "unterminated string", 0); c->tok = T_END; return; }
            char ch = *p++;
            if (ch == '"') break;
            if (ch == '\\' && p < e) {
                ch = *p++;
                if (ch == 'n') ch = '\n';
                else if (ch != '"' && ch != '\\') { c->tp = p; fail(c, "unknown escape in a string", 0); c->tok = T_END; return; }
            }
            if (n >= ADV_STR_MAX - 1) { c->tp = p; fail(c, "string too long", 0); c->tok = T_END; return; }
            c->tstr[n++] = ch;
        }
        c->tstr[n] = 0;
        c->tlen = n;
        c->tok = T_STR;
    } else if (*p == '#') {
        c->tok = T_END; /* comment: handled above */
    } else {
        static const char two[][3] = {"==", "!=", "<=", ">=", "+=", "-=", "*=", "/="};
        c->tok = T_OP;
        c->op[0] = *p;
        for (uint32_t i = 0; i < sizeof two / sizeof two[0]; i++)
            if (p + 1 < e && p[0] == two[i][0] && p[1] == two[i][1]) c->op[1] = p[1];
        p += c->op[1] ? 2 : 1;
        if (!c->op[1] && !(c->op[0] == '=' || c->op[0] == '<' || c->op[0] == '>' || c->op[0] == '+' ||
                           c->op[0] == '-' || c->op[0] == '*' || c->op[0] == '/' || c->op[0] == '%' ||
                           c->op[0] == '(' || c->op[0] == ')' || c->op[0] == ',' || c->op[0] == ':' ||
                           c->op[0] == '$')) {
            c->tp = p;
            fail(c, "unexpected character", 0);
            c->tok = T_END;
            return;
        }
    }
    c->tp = p;
}

/* `#rrggbb` after the current token (the lexer reads '#' as a comment, so colors are read here). */
static int32_t read_color(comp *c, uint8_t rgb[3]) {
    const char *p = c->tp, *e = c->le;
    while (p < e && *p == ' ') p++;
    if (p + 7 > e || *p != '#') return 0;
    uint32_t v = 0;
    for (int32_t i = 1; i <= 6; i++) {
        int32_t ch = (uint8_t)p[i], d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else return 0;
        v = v << 4 | (uint32_t)d;
    }
    rgb[0] = (uint8_t)(v >> 16);
    rgb[1] = (uint8_t)(v >> 8);
    rgb[2] = (uint8_t)v;
    c->tp = p + 7;
    next(c);
    return 1;
}

static int32_t is_op(const comp *c, const char *s) { return c->tok == T_OP && seq(c->op, s); }
static int32_t is_word(const comp *c, const char *s) { return c->tok == T_IDENT && seq(c->tstr, s); }

static void expect_end(comp *c) {
    if (c->tok != T_END) fail(c, "unexpected text at the end of the line", 0);
}

static int32_t str_add(comp *c, const char *s, uint32_t len) {
    adv_script *sc = c->sc;
    if ((uint32_t)sc->nstr + len + 1 > ADV_STR_POOL) { fail(c, "too much text in the script", 0); return 0; }
    int32_t off = sc->nstr;
    for (uint32_t i = 0; i < len; i++) sc->str[off + (int32_t)i] = s[i];
    sc->str[off + (int32_t)len] = 0;
    sc->nstr += (int32_t)len + 1;
    return off;
}

static int32_t emit(comp *c, int32_t op, int32_t a, int32_t b, int32_t cc) {
    adv_script *sc = c->sc;
    if (sc->ninsn >= ADV_MAX_INSNS) { fail(c, "too many statements", 0); return 0; }
    adv_insn *in = &sc->insn[sc->ninsn];
    in->op = (uint8_t)op;
    in->flag = 0;
    in->reserved = 0;
    in->line = c->no;
    in->a = a;
    in->b = b;
    in->c = cc;
    return sc->ninsn++;
}

static int32_t find_char(const adv_script *sc, const char *s);

/* Words that cannot name a variable or a character (statements and operators). */
static int32_t is_keyword(const char *s) {
    static const char words[][10] = {"label", "menu", "if", "elif", "else", "while", "scene", "show", "hide",
                                     "jump", "call", "return", "end", "pause", "window", "mode", "nvl",
                                     "character", "image", "default", "palette", "title", "and", "or", "not",
                                     "true", "false", "with", "at", "play", "stop"};
    for (uint32_t k = 0; k < sizeof words / sizeof words[0]; k++)
        if (seq(s, words[k])) return 1;
    return 0;
}

int32_t adv_is_music(const adv_script *sc, int32_t path) {
    for (int32_t i = 0; i < sc->ninsn; i++)
        if (sc->insn[i].op == OP_MUSIC && sc->insn[i].a == path) return 1;
    return 0;
}

int32_t adv_find_var(const adv_script *sc, const char *s) {
    for (int32_t i = 0; i < sc->nvar; i++)
        if (seq(sc->str + sc->var_name[i], s)) return i;
    return -1;
}

static int32_t var_index(comp *c, const char *name) {
    adv_script *sc = c->sc;
    int32_t i = adv_find_var(sc, name);
    if (i >= 0) return i;
    if (is_keyword(name)) { fail(c, "reserved word used as a variable", name); return 0; }
    if (find_char(sc, name) >= 0) { fail(c, "a character id used as a variable", name); return 0; }
    if (sc->nvar >= ADV_MAX_VARS) { fail(c, "too many variables", 0); return 0; }
    sc->var_name[sc->nvar] = str_add(c, name, slen(name));
    return sc->nvar++;
}

int32_t adv_find_label(const adv_script *sc, const char *s) {
    for (int32_t i = 0; i < sc->nlabel; i++)
        if (seq(sc->str + sc->label[i].name, s)) return i;
    return -1;
}

int32_t adv_find_image(const adv_script *sc, const char *s) {
    for (int32_t i = 0; i < sc->nimage; i++)
        if (seq(sc->str + sc->image[i].name, s)) return i;
    return -1;
}

static int32_t find_tag(const adv_script *sc, const char *s) {
    for (int32_t i = 0; i < sc->ntag; i++)
        if (seq(sc->str + sc->tag_name[i], s)) return i;
    return -1;
}

static int32_t find_char(const adv_script *sc, const char *s) {
    for (int32_t i = 0; i < sc->nchar; i++)
        if (seq(sc->str + sc->chr[i].id, s)) return i;
    return -1;
}

/* Checks the [name] references of a text and creates the variables they name. */
static void text_vars(comp *c, const char *s) {
    while (*s) {
        if (s[0] == '[' && s[1] == '[') { s += 2; continue; }
        if (*s != '[') { s++; continue; }
        char name[ADV_NAME_MAX];
        uint32_t n = 0;
        s++;
        while (*s && *s != ']') {
            if (n >= ADV_NAME_MAX - 1) { fail(c, "name too long in [ ]", 0); return; }
            name[n++] = *s++;
        }
        if (*s != ']' || !n || !is_alpha((uint8_t)name[0])) { fail(c, "bad [name] in a text", 0); return; }
        name[n] = 0;
        var_index(c, name);
        s++;
    }
}

static int32_t text_add(comp *c) {
    text_vars(c, c->tstr);
    return str_add(c, c->tstr, c->tlen);
}

/* -- expressions -- */

static void ebyte(comp *c, uint32_t v) {
    if (c->sc->nexpr >= ADV_EXPR_POOL) { fail(c, "expressions too large", 0); return; }
    c->sc->expr[c->sc->nexpr++] = (uint8_t)v;
}

static void eword(comp *c, uint32_t v) {
    ebyte(c, v >> 24);
    ebyte(c, v >> 16);
    ebyte(c, v >> 8);
    ebyte(c, v);
}

static void patch_word(comp *c, int32_t at, uint32_t v) {
    if (c->failed) return;
    c->sc->expr[at] = (uint8_t)(v >> 24);
    c->sc->expr[at + 1] = (uint8_t)(v >> 16);
    c->sc->expr[at + 2] = (uint8_t)(v >> 8);
    c->sc->expr[at + 3] = (uint8_t)v;
}

static void expr_or(comp *c, int32_t depth);

static void expr_primary(comp *c, int32_t depth) {
    if (depth > 32) { fail(c, "expression too deep", 0); return; }
    if (c->tok == T_INT) {
        ebyte(c, E_INT);
        eword(c, (uint32_t)c->ival);
        next(c);
    } else if (c->tok == T_STR) {
        ebyte(c, E_STR);
        eword(c, (uint32_t)text_add(c));
        next(c);
    } else if (is_op(c, "(")) {
        next(c);
        expr_or(c, depth + 1);
        if (!is_op(c, ")")) { fail(c, "missing )", 0); return; }
        next(c);
    } else if (is_word(c, "true") || is_word(c, "false")) {
        ebyte(c, E_INT);
        eword(c, is_word(c, "true") ? 1u : 0u);
        next(c);
    } else if (c->tok == T_IDENT) {
        char name[ADV_NAME_MAX];
        scopy(name, sizeof name, c->tstr, c->tlen);
        next(c);
        if (is_op(c, "(")) {
            static const char fns[][5] = {"rand", "min", "max", "abs", "len", "str", "int"};
            static const uint8_t lo[] = {1, 2, 2, 1, 1, 1, 1}, hi[] = {2, 2, 2, 1, 1, 1, 1};
            int32_t f = -1, argc = 0;
            for (uint32_t i = 0; i < sizeof fns / sizeof fns[0]; i++)
                if (seq(name, fns[i])) f = (int32_t)i;
            if (f < 0) { fail(c, "unknown function", name); return; }
            next(c);
            if (!is_op(c, ")")) {
                for (;;) {
                    expr_or(c, depth + 1);
                    argc++;
                    if (!is_op(c, ",")) break;
                    next(c);
                }
            }
            if (!is_op(c, ")")) { fail(c, "missing )", 0); return; }
            next(c);
            if (argc < lo[f] || argc > hi[f]) { fail(c, "wrong number of arguments", name); return; }
            ebyte(c, E_CALL);
            ebyte(c, (uint32_t)f + F_RAND);
            ebyte(c, (uint32_t)argc);
        } else {
            int32_t v = var_index(c, name);
            ebyte(c, E_VAR);
            ebyte(c, (uint32_t)v >> 8);
            ebyte(c, (uint32_t)v);
        }
    } else {
        fail(c, "expression expected", 0);
    }
}

static void expr_unary(comp *c, int32_t depth) {
    if (is_op(c, "-")) {
        next(c);
        expr_unary(c, depth + 1);
        ebyte(c, E_NEG);
    } else {
        expr_primary(c, depth);
    }
}

static void expr_mul(comp *c, int32_t depth) {
    expr_unary(c, depth);
    while (!c->failed && (is_op(c, "*") || is_op(c, "/") || is_op(c, "%"))) {
        int32_t op = c->op[0] == '*' ? E_MUL : c->op[0] == '/' ? E_DIV : E_MOD;
        next(c);
        expr_unary(c, depth);
        ebyte(c, (uint32_t)op);
    }
}

static void expr_add(comp *c, int32_t depth) {
    expr_mul(c, depth);
    while (!c->failed && (is_op(c, "+") || is_op(c, "-"))) {
        int32_t op = c->op[0] == '+' ? E_ADD : E_SUB;
        next(c);
        expr_mul(c, depth);
        ebyte(c, (uint32_t)op);
    }
}

static void expr_cmp(comp *c, int32_t depth) {
    static const char ops[][3] = {"==", "!=", "<", "<=", ">", ">="};
    expr_add(c, depth);
    for (uint32_t i = 0; i < sizeof ops / sizeof ops[0]; i++) {
        if (is_op(c, ops[i])) {
            next(c);
            expr_add(c, depth);
            ebyte(c, E_EQ + i);
            return;
        }
    }
}

static void expr_not(comp *c, int32_t depth) {
    if (is_word(c, "not")) {
        next(c);
        expr_not(c, depth + 1);
        ebyte(c, E_NOT);
    } else {
        expr_cmp(c, depth);
    }
}

/* a and b: a, JZK end (keeps a when false), b, BOOL, end. */
static void expr_and(comp *c, int32_t depth) {
    expr_not(c, depth);
    while (!c->failed && is_word(c, "and")) {
        next(c);
        ebyte(c, E_JZK);
        int32_t at = c->sc->nexpr;
        eword(c, 0);
        expr_not(c, depth);
        ebyte(c, E_BOOL);
        patch_word(c, at, (uint32_t)c->sc->nexpr);
    }
}

static void expr_or(comp *c, int32_t depth) {
    expr_and(c, depth);
    while (!c->failed && is_word(c, "or")) {
        next(c);
        ebyte(c, E_JNZK);
        int32_t at = c->sc->nexpr;
        eword(c, 0);
        expr_and(c, depth);
        ebyte(c, E_BOOL);
        patch_word(c, at, (uint32_t)c->sc->nexpr);
    }
}

static int32_t expression(comp *c) {
    int32_t at = c->sc->nexpr;
    expr_or(c, 0);
    ebyte(c, E_END);
    return at;
}

/* -- statements -- */

static void block(comp *c, int32_t indent);

/* Reads the line's ':' and the block under it. */
static void sub_block(comp *c) {
    if (!is_op(c, ":")) { fail(c, "missing : at the end of the line", 0); return; }
    next(c);
    expect_end(c);
    if (c->failed) return;
    int32_t indent = c->indent, no = c->no;
    read_line(c);
    if (!c->have || c->indent <= indent) {
        c->no = no;
        fail(c, "indented block expected", 0);
        return;
    }
    block(c, c->indent);
}

/* The words of an image name up to `at`, `with` or the end. */
static void image_words(comp *c, char *out, uint32_t cap) {
    uint32_t n = 0;
    out[0] = 0;
    while (c->tok == T_IDENT && !is_word(c, "at") && !is_word(c, "with")) {
        if (n + c->tlen + 2 > cap) { fail(c, "image name too long", 0); return; }
        if (n) out[n++] = ' ';
        for (uint32_t i = 0; i < c->tlen; i++) out[n++] = c->tstr[i];
        out[n] = 0;
        next(c);
    }
}

static int32_t transition(comp *c) {
    if (!is_word(c, "with")) return ADV_TR_NONE;
    next(c);
    int32_t t = is_word(c, "fade") ? ADV_TR_FADE : is_word(c, "none") ? ADV_TR_NONE : -1;
    if (t < 0) { fail(c, "unknown transition (fade or none)", c->tok == T_IDENT ? c->tstr : 0); return 0; }
    next(c);
    return t;
}

/* A say line starting at the current token: "text", speaker "text" or "name" "text". Fills a, b, c. */
static int32_t say_fields(comp *c, int32_t *a, int32_t *b, int32_t *cc) {
    *a = -1;
    *cc = -1;
    if (c->tok == T_IDENT) {
        *a = find_char(c->sc, c->tstr);
        if (*a < 0) return 0;
        next(c);
        if (c->tok != T_STR) return 0;
    } else if (c->tok == T_STR) {
        const char *save = c->tp;
        char name[ADV_STR_MAX];
        uint32_t nlen = scopy(name, sizeof name, c->tstr, c->tlen);
        next(c);
        if (c->tok == T_STR) {
            *cc = str_add(c, name, nlen);
        } else {
            c->tp = save; /* back to the single string */
            c->tok = T_STR;
            c->tlen = scopy(c->tstr, sizeof c->tstr, name, nlen);
        }
    } else {
        return 0;
    }
    *b = text_add(c);
    next(c);
    return 1;
}

static void stmt_menu(comp *c) {
    int32_t indent = c->indent, caption = -1, first = -1, prev = -1, nchoice = 0;
    next(c);
    if (!is_op(c, ":")) { fail(c, "missing : after menu", 0); return; }
    next(c);
    expect_end(c);
    int32_t menu_line = c->no;
    read_line(c);
    if (!c->have || c->indent <= indent) { c->no = menu_line; fail(c, "menu needs choices", 0); return; }
    int32_t inner = c->indent;
    int32_t menu = -1, ends[ADV_MAX_CHOICES], nend = 0;
    while (!c->failed && c->have && c->indent == inner) {
        next(c);
        int32_t a, b, cc;
        if (nchoice == 0 && caption < 0 && menu < 0) {
            /* a say line without ':' is the caption */
            const char *p = c->le;
            if (p > c->lp && p[-1] != ':') {
                if (!say_fields(c, &a, &b, &cc)) { fail(c, "caption or choice expected", 0); return; }
                expect_end(c);
                caption = emit(c, OP_CAPTION, a, b, cc);
                read_line(c);
                continue;
            }
        }
        if (menu < 0) menu = emit(c, OP_MENU, 0, 0, caption);
        if (c->tok != T_STR) { fail(c, "choice text expected", 0); return; }
        if (nchoice >= ADV_MAX_CHOICES) { fail(c, "too many choices", 0); return; }
        int32_t text = text_add(c), cond = -1;
        next(c);
        if (is_word(c, "if")) {
            next(c);
            cond = expression(c);
        }
        int32_t at = emit(c, OP_CHOICE, text, cond, -1);
        if (prev >= 0) c->sc->insn[prev].c = at;
        else first = at;
        prev = at;
        nchoice++;
        sub_block(c);
        ends[nend++] = emit(c, OP_GOTO, 0, 0, 0);
    }
    if (c->failed) return;
    if (menu < 0) { c->no = menu_line; fail(c, "menu needs choices", 0); return; }
    int32_t after = c->sc->ninsn;
    c->sc->insn[menu].a = after;
    c->sc->insn[menu].b = first;
    for (int32_t i = 0; i < nend; i++) c->sc->insn[ends[i]].a = after;
    if (c->have && c->indent > indent && c->indent != inner) fail(c, "bad indentation", 0);
}

static void stmt_if(comp *c, int32_t indent) {
    int32_t ends[64], nend = 0;
    next(c); /* past if */
    for (;;) {
        int32_t cond = expression(c);
        int32_t jf = emit(c, OP_JF, cond, 0, 0);
        sub_block(c);
        if (c->failed) return;
        int32_t kind = 0; /* 1 elif, 2 else */
        if (c->have && c->indent == indent) {
            c->tp = c->lp;
            next(c);
            kind = is_word(c, "elif") ? 1 : is_word(c, "else") ? 2 : 0;
        }
        if (kind) {
            if (nend >= 64) { fail(c, "too many elif", 0); return; }
            ends[nend++] = emit(c, OP_GOTO, 0, 0, 0);
        }
        c->sc->insn[jf].b = c->sc->ninsn;
        if (!kind) break;
        next(c); /* past elif / else */
        if (kind == 2) {
            sub_block(c);
            break;
        }
    }
    if (c->failed) return;
    for (int32_t i = 0; i < nend; i++) c->sc->insn[ends[i]].a = c->sc->ninsn;
}

/* One statement on the current line (already the first token read); reads the following line. */
static void statement(comp *c) {
    adv_script *sc = c->sc;
    int32_t indent = c->indent;
    if (c->tok == T_STR || (c->tok == T_IDENT && find_char(sc, c->tstr) >= 0)) {
        int32_t a, b, cc;
        if (!say_fields(c, &a, &b, &cc)) { fail(c, "text expected after the speaker", 0); return; }
        expect_end(c);
        emit(c, OP_SAY, a, b, cc);
        read_line(c);
        return;
    }
    if (is_op(c, "$")) {
        next(c);
        if (c->tok != T_IDENT) { fail(c, "variable expected after $", 0); return; }
        int32_t v = var_index(c, c->tstr);
        next(c);
        int32_t op = is_op(c, "=") ? '=' : is_op(c, "+=") ? '+' : is_op(c, "-=") ? '-' : is_op(c, "*=") ? '*'
                   : is_op(c, "/=") ? '/' : 0;
        if (!op) { fail(c, "= expected", 0); return; }
        next(c);
        int32_t e = expression(c);
        expect_end(c);
        emit(c, OP_SET, v, op, e);
        read_line(c);
        return;
    }
    if (c->tok != T_IDENT) { fail(c, "statement expected", 0); return; }
    char word[ADV_NAME_MAX];
    scopy(word, sizeof word, c->tstr, c->tlen);
    if (seq(word, "menu")) { stmt_menu(c); return; }
    if (seq(word, "if")) { stmt_if(c, indent); return; }
    if (seq(word, "elif") || seq(word, "else")) { fail(c, "elif/else without if", 0); return; }
    if (seq(word, "while")) {
        next(c);
        int32_t top = sc->ninsn, cond = expression(c);
        int32_t jf = emit(c, OP_JF, cond, 0, 0);
        sub_block(c);
        emit(c, OP_GOTO, top, 0, 0);
        if (!c->failed) sc->insn[jf].b = sc->ninsn;
        return;
    }
    next(c);
    if (seq(word, "scene")) {
        char name[ADV_STR_MAX];
        image_words(c, name, sizeof name);
        int32_t img = name[0] ? adv_find_image(sc, name) : -1;
        if (name[0] && img < 0 && !seq(name, "black")) { fail(c, "unknown image", name); return; }
        int32_t tr = transition(c);
        expect_end(c);
        emit(c, OP_SCENE, img, tr, 0);
    } else if (seq(word, "show")) {
        char name[ADV_STR_MAX];
        image_words(c, name, sizeof name);
        int32_t img = adv_find_image(sc, name), pos = ADV_POS_KEEP;
        if (img < 0) { fail(c, "unknown image", name[0] ? name : 0); return; }
        if (is_word(c, "at")) {
            next(c);
            pos = is_word(c, "left") ? ADV_POS_LEFT : is_word(c, "center") ? ADV_POS_CENTER
                : is_word(c, "right") ? ADV_POS_RIGHT : -1;
            if (pos < 0) { fail(c, "position expected (left, center or right)", 0); return; }
            next(c);
        }
        int32_t tr = transition(c);
        expect_end(c);
        emit(c, OP_SHOW, img, tr, pos);
    } else if (seq(word, "hide")) {
        if (c->tok != T_IDENT) { fail(c, "image tag expected", 0); return; }
        int32_t tag = find_tag(sc, c->tstr);
        if (tag < 0) { fail(c, "unknown image tag", c->tstr); return; }
        next(c);
        int32_t tr = transition(c);
        expect_end(c);
        emit(c, OP_HIDE, tag, tr, 0);
    } else if (seq(word, "jump") || seq(word, "call")) {
        if (c->tok != T_IDENT) { fail(c, "label expected", 0); return; }
        int32_t name = str_add(c, c->tstr, c->tlen);
        next(c);
        expect_end(c);
        emit(c, seq(word, "jump") ? OP_JUMP : OP_CALL, -1, 0, name);
    } else if (seq(word, "return")) {
        expect_end(c);
        emit(c, OP_RETURN, 0, 0, 0);
    } else if (seq(word, "end")) {
        expect_end(c);
        emit(c, OP_END, 0, 0, 0);
    } else if (seq(word, "pause")) {
        int32_t e = c->tok == T_END ? -1 : expression(c);
        expect_end(c);
        emit(c, OP_PAUSE, e, 0, 0);
    } else if (seq(word, "window")) {
        int32_t on = is_word(c, "show") ? 1 : is_word(c, "hide") ? 0 : -1;
        if (on < 0) { fail(c, "window show or window hide", 0); return; }
        next(c);
        expect_end(c);
        emit(c, OP_WINDOW, on, 0, 0);
    } else if (seq(word, "mode")) {
        int32_t m = is_word(c, "adv") ? ADV_MODE_ADV : is_word(c, "nvl") ? ADV_MODE_NVL : -1;
        if (m < 0) { fail(c, "mode adv or mode nvl", 0); return; }
        next(c);
        expect_end(c);
        emit(c, OP_MODE, m, 0, 0);
    } else if (seq(word, "nvl")) {
        if (!is_word(c, "clear")) { fail(c, "nvl clear", 0); return; }
        next(c);
        expect_end(c);
        emit(c, OP_NVLCLEAR, 0, 0, 0);
    } else if (seq(word, "play")) {
        if (!is_word(c, "music")) { fail(c, "play music \"file.sgub\"", 0); return; }
        next(c);
        if (c->tok != T_STR || !c->tlen) { fail(c, "play music \"file.sgub\"", 0); return; }
        int32_t path = str_add(c, c->tstr, c->tlen);
        next(c);
        expect_end(c);
        emit(c, OP_MUSIC, path, 0, 0);
    } else if (seq(word, "stop")) {
        if (!is_word(c, "music")) { fail(c, "stop music", 0); return; }
        next(c);
        expect_end(c);
        emit(c, OP_MUSIC, -1, 0, 0);
    } else if (seq(word, "label") || seq(word, "character") || seq(word, "image") || seq(word, "default") ||
               seq(word, "palette") || seq(word, "title")) {
        fail(c, "only allowed at the top level", word);
        return;
    } else {
        fail(c, "unknown statement", word);
        return;
    }
    read_line(c);
}

static void block(comp *c, int32_t indent) {
    while (!c->failed && c->have && c->indent == indent) {
        c->tp = c->lp;
        next(c);
        statement(c);
    }
    if (!c->failed && c->have && c->indent > indent) fail(c, "unexpected indentation", 0);
}

static void top_level(comp *c) {
    adv_script *sc = c->sc;
    char word[ADV_NAME_MAX];
    scopy(word, sizeof word, c->tstr, c->tlen);
    if (c->tok != T_IDENT) { fail(c, "label or definition expected at the top level", 0); return; }
    next(c);
    if (seq(word, "label")) {
        if (c->tok != T_IDENT) { fail(c, "label name expected", 0); return; }
        if (adv_find_label(sc, c->tstr) >= 0) { fail(c, "label defined twice", c->tstr); return; }
        if (sc->nlabel >= ADV_MAX_LABELS) { fail(c, "too many labels", 0); return; }
        sc->label[sc->nlabel].name = str_add(c, c->tstr, c->tlen);
        sc->label[sc->nlabel].pc = sc->ninsn;
        sc->nlabel++;
        next(c);
        sub_block(c);
        return;
    }
    if (seq(word, "character")) {
        if (c->tok != T_IDENT) { fail(c, "character id expected", 0); return; }
        if (is_keyword(c->tstr)) { fail(c, "reserved word used as a character id", c->tstr); return; }
        if (find_char(sc, c->tstr) >= 0 || adv_find_var(sc, c->tstr) >= 0) { fail(c, "name already used", c->tstr); return; }
        if (sc->nchar >= ADV_MAX_CHARS) { fail(c, "too many characters", 0); return; }
        adv_character *ch = &sc->chr[sc->nchar];
        ch->id = str_add(c, c->tstr, c->tlen);
        next(c);
        if (c->tok != T_STR) { fail(c, "character name expected", 0); return; }
        ch->name = str_add(c, c->tstr, c->tlen);
        ch->color = ADV_PAL_TEXT;
        next(c);
        if (is_word(c, "color")) {
            uint8_t rgb[3];
            if (!read_color(c, rgb)) { fail(c, "color #rrggbb expected", 0); return; }
            uint32_t used = 0;
            for (int32_t i = 0; i < sc->nchar; i++)
                if (sc->chr[i].color >= ADV_PAL_CHAR0) used++;
            if (used >= ADV_UI_COLORS - ADV_PAL_CHAR0) { fail(c, "too many character colors", 0); return; }
            ch->color = ADV_PAL_CHAR0 + (int32_t)used;
            for (int32_t k = 0; k < 3; k++) sc->palette[ch->color * 3 + k] = rgb[k];
            sc->palette_set |= 1u << ch->color;
        }
        expect_end(c);
        sc->nchar++;
    } else if (seq(word, "image")) {
        char name[ADV_STR_MAX];
        image_words(c, name, sizeof name);
        if (!name[0]) { fail(c, "image name expected", 0); return; }
        if (!is_op(c, "=")) { fail(c, "= expected", 0); return; }
        next(c);
        if (c->tok != T_STR) { fail(c, "image file name expected", 0); return; }
        if (adv_find_image(sc, name) >= 0) { fail(c, "image defined twice", name); return; }
        if (sc->nimage >= ADV_MAX_IMAGES) { fail(c, "too many images", 0); return; }
        adv_image *im = &sc->image[sc->nimage];
        im->path = str_add(c, c->tstr, c->tlen);
        im->name = str_add(c, name, slen(name));
        char tag[ADV_NAME_MAX];
        uint32_t n = 0;
        while (name[n] && name[n] != ' ' && n < ADV_NAME_MAX - 1) { tag[n] = name[n]; n++; }
        tag[n] = 0;
        im->tag = find_tag(sc, tag);
        if (im->tag < 0) {
            if (sc->ntag >= ADV_MAX_TAGS) { fail(c, "too many image tags", 0); return; }
            sc->tag_name[sc->ntag] = str_add(c, tag, n);
            im->tag = sc->ntag++;
        }
        next(c);
        expect_end(c);
        sc->nimage++;
    } else if (seq(word, "default")) {
        if (c->tok != T_IDENT) { fail(c, "variable expected", 0); return; }
        if (find_char(sc, c->tstr) >= 0) { fail(c, "name already used", c->tstr); return; }
        int32_t v = var_index(c, c->tstr);
        next(c);
        if (!is_op(c, "=")) { fail(c, "= expected", 0); return; }
        next(c);
        int32_t e = expression(c);
        expect_end(c);
        for (int32_t i = 0; i < c->ndefault; i++)
            if (c->default_var[i] == v) { fail(c, "default given twice", 0); return; }
        if (c->ndefault >= MAX_DEFAULTS) { fail(c, "too many defaults", 0); return; }
        c->default_var[c->ndefault] = v;
        c->default_expr[c->ndefault] = e;
        c->default_line[c->ndefault++] = c->no;
    } else if (seq(word, "palette")) {
        static const char names[][7] = {"black", "text", "window", "border", "button", "hot", "accent", "dim"};
        int32_t slot = -1;
        for (uint32_t i = 0; i < sizeof names / sizeof names[0]; i++)
            if (is_word(c, names[i])) slot = ADV_PAL_BLACK + (int32_t)i;
        if (slot < 0) { fail(c, "unknown palette entry", c->tok == T_IDENT ? c->tstr : 0); return; }
        uint8_t rgb[3];
        if (!read_color(c, rgb)) { fail(c, "color #rrggbb expected", 0); return; }
        expect_end(c);
        for (int32_t k = 0; k < 3; k++) sc->palette[slot * 3 + k] = rgb[k];
        sc->palette_set |= 1u << slot;
    } else if (seq(word, "title")) {
        if (c->tok != T_STR) { fail(c, "title text expected", 0); return; }
        sc->title = str_add(c, c->tstr, c->tlen);
        next(c);
        expect_end(c);
    } else {
        fail(c, "label or definition expected at the top level", word);
        return;
    }
    read_line(c);
}

int32_t adv_compile(adv_script *sc, const char *src, uint32_t len, adv_error *err) {
    comp cs, *c = &cs;
    __builtin_memset(c, 0, sizeof cs);
    sc->ninsn = sc->nlabel = sc->nvar = sc->nimage = sc->ntag = sc->nchar = sc->nstr = sc->nexpr = 0;
    sc->title = -1;
    sc->palette_set = 0;
    for (uint32_t i = 0; i < sizeof sc->palette; i++) sc->palette[i] = 0;
    uint32_t h = FNV_BASIS;
    for (uint32_t i = 0; i < len; i++) h = (h ^ (uint8_t)src[i]) * FNV_PRIME;
    sc->checksum = h;
    err->line = 0;
    err->message[0] = 0;
    c->sc = sc;
    c->err = err;
    c->pos = src;
    c->end = src + len;
    c->next_no = 1;
    if (len >= 3 && (uint8_t)src[0] == 0xEF && (uint8_t)src[1] == 0xBB && (uint8_t)src[2] == 0xBF) c->pos += 3;
    str_add(c, "", 0); /* offset 0 is the empty string */
    read_line(c);
    while (!c->failed && c->have) {
        if (c->indent != 0) { fail(c, "unexpected indentation", 0); break; }
        next(c);
        top_level(c);
    }
    if (!c->failed) {
        c->no = 0;
        emit(c, OP_END, 0, 0, 0); /* falling off the last label ends the game */
        sc->entry = sc->ninsn;
        for (int32_t i = 0; i < c->ndefault; i++) {
            c->no = c->default_line[i];
            emit(c, OP_SET, c->default_var[i], '=', c->default_expr[i]);
        }
        int32_t start = adv_find_label(sc, "start");
        c->no = 0;
        if (start < 0) fail(c, "no label start", 0);
        else emit(c, OP_GOTO, sc->label[start].pc, 0, 0);
    }
    for (int32_t i = 0; !c->failed && i < sc->ninsn; i++) {
        adv_insn *in = &sc->insn[i];
        if (in->op == OP_JUMP || in->op == OP_CALL) {
            int32_t l = adv_find_label(sc, sc->str + in->c);
            if (l < 0) { c->no = in->line; fail(c, "unknown label", sc->str + in->c); break; }
            in->a = sc->label[l].pc;
        }
    }
    return c->failed ? -1 : 0;
}

/* ---- the virtual machine ---- */

#define EVAL_STACK 16

static void vm_error(adv_vm *vm, int32_t pc, const char *msg) {
    if (vm->ended) return;
    set_error(&vm->err, pc >= 0 && pc < vm->sc->ninsn ? vm->sc->insn[pc].line : 0, msg, 0);
    vm->ended = 2;
}

void adv_vm_init(adv_vm *vm, const adv_script *sc, uint32_t seed) {
    __builtin_memset(vm, 0, sizeof *vm);
    vm->sc = sc;
    vm->pc = sc->entry;
    vm->rng = seed ? seed : 0x2545F491u;
}

static uint32_t next_rand(adv_vm *vm) {
    uint32_t x = vm->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    vm->rng = x;
    return x;
}

static void set_int(adv_value *v, int32_t i) {
    v->type = ADV_VAL_INT;
    v->i = i;
    v->s[0] = 0;
}

static void set_str(adv_value *v, const char *s, uint32_t len) {
    v->type = ADV_VAL_STR;
    v->i = 0;
    scopy(v->s, sizeof v->s, s, len);
}

static int32_t truth(const adv_value *v) { return v->type == ADV_VAL_INT ? v->i != 0 : v->s[0] != 0; }

/* The text of a value (an int in decimal). */
static uint32_t value_text(const adv_value *v, char *out) {
    if (v->type == ADV_VAL_INT) return int_text(out, v->i);
    uint32_t n = slen(v->s);
    for (uint32_t i = 0; i <= n; i++) out[i] = v->s[i];
    return n;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int32_t to_int(const adv_value *v) {
    if (v->type == ADV_VAL_INT) return v->i;
    const char *s = v->s;
    int32_t neg = *s == '-';
    uint32_t n = 0;
    if (neg) s++;
    while (is_digit((uint8_t)*s)) n = n * 10u + (uint32_t)(*s++ - '0');
    return neg ? -(int32_t)n : (int32_t)n;
}

/* Evaluates the expression at off into *out; returns 0, or -1 after vm_error. */
static int32_t eval(adv_vm *vm, int32_t pc, int32_t off, adv_value *out) {
    const adv_script *sc = vm->sc;
    adv_value st[EVAL_STACK];
    int32_t sp = 0;
    const uint8_t *code = sc->expr;
    for (;;) {
        if (off < 0 || off >= sc->nexpr) { vm_error(vm, pc, "bad expression"); return -1; }
        uint8_t op = code[off++];
        if (op == E_END) break;
        if (op == E_INT || op == E_STR || op == E_VAR) {
            if (sp >= EVAL_STACK) { vm_error(vm, pc, "expression too complex"); return -1; }
            if (op == E_INT) { set_int(&st[sp], (int32_t)rd32(code + off)); off += 4; }
            else if (op == E_STR) { const char *s = sc->str + rd32(code + off); set_str(&st[sp], s, slen(s)); off += 4; }
            else { st[sp] = vm->var[(code[off] << 8) | code[off + 1]]; off += 2; }
            sp++;
            continue;
        }
        if (op == E_JZK || op == E_JNZK) {
            int32_t t = truth(&st[sp - 1]);
            if ((op == E_JZK && !t) || (op == E_JNZK && t)) {
                set_int(&st[sp - 1], t);
                off = (int32_t)rd32(code + off);
            } else {
                sp--;
                off += 4;
            }
            continue;
        }
        if (op == E_BOOL) { set_int(&st[sp - 1], truth(&st[sp - 1])); continue; }
        if (op == E_NEG) { set_int(&st[sp - 1], -to_int(&st[sp - 1])); continue; }
        if (op == E_NOT) { set_int(&st[sp - 1], !truth(&st[sp - 1])); continue; }
        if (op == E_CALL) {
            int32_t f = code[off], argc = code[off + 1];
            off += 2;
            adv_value *a = &st[sp - argc];
            int32_t x = to_int(&a[0]), y = argc > 1 ? to_int(&a[1]) : 0;
            if (f == F_RAND) {
                int32_t lo = argc > 1 ? x : 0, hi = argc > 1 ? y : x - 1;
                if (hi < lo) { vm_error(vm, pc, "rand: empty range"); return -1; }
                uint32_t span = (uint32_t)hi - (uint32_t)lo + 1u;
                set_int(&a[0], span ? (int32_t)((uint32_t)lo + next_rand(vm) % span) : (int32_t)next_rand(vm));
            } else if (f == F_MIN) set_int(&a[0], x < y ? x : y);
            else if (f == F_MAX) set_int(&a[0], x > y ? x : y);
            else if (f == F_ABS) set_int(&a[0], x < 0 ? -x : x);
            else if (f == F_LEN) {
                char t[ADV_STR_MAX];
                uint32_t n = value_text(&a[0], t), chars = 0;
                for (uint32_t i = 0; i < n; i++) chars += ((uint8_t)t[i] & 0xC0) != 0x80;
                set_int(&a[0], (int32_t)chars);
            } else if (f == F_STR) {
                char t[ADV_STR_MAX];
                uint32_t n = value_text(&a[0], t);
                set_str(&a[0], t, n);
            } else {
                set_int(&a[0], x);
            }
            sp -= argc - 1;
            continue;
        }
        /* binary operators */
        adv_value *l = &st[sp - 2], *r = &st[sp - 1];
        sp--;
        if (op == E_ADD && (l->type == ADV_VAL_STR || r->type == ADV_VAL_STR)) {
            char t[ADV_STR_MAX * 2];
            uint32_t n = value_text(l, t);
            n += value_text(r, t + n);
            set_str(l, t, n);
            continue;
        }
        if ((op == E_EQ || op == E_NE) && (l->type == ADV_VAL_STR || r->type == ADV_VAL_STR)) {
            char a[ADV_STR_MAX], b[ADV_STR_MAX];
            value_text(l, a);
            value_text(r, b);
            int32_t eq = seq(a, b);
            set_int(l, op == E_EQ ? eq : !eq);
            continue;
        }
        int32_t x = to_int(l), y = to_int(r), v = 0;
        switch (op) {
        case E_ADD: v = (int32_t)((uint32_t)x + (uint32_t)y); break;
        case E_SUB: v = (int32_t)((uint32_t)x - (uint32_t)y); break;
        case E_MUL: v = (int32_t)((uint32_t)x * (uint32_t)y); break;
        case E_DIV:
        case E_MOD:
            if (y == 0) { vm_error(vm, pc, "division by zero"); return -1; }
            if (x == (int32_t)0x80000000 && y == -1) v = op == E_DIV ? x : 0;
            else v = op == E_DIV ? x / y : x % y;
            break;
        case E_EQ: v = x == y; break;
        case E_NE: v = x != y; break;
        case E_LT: v = x < y; break;
        case E_LE: v = x <= y; break;
        case E_GT: v = x > y; break;
        case E_GE: v = x >= y; break;
        default: vm_error(vm, pc, "bad expression"); return -1;
        }
        set_int(l, v);
    }
    if (sp != 1) { vm_error(vm, pc, "bad expression"); return -1; }
    *out = st[0];
    return 0;
}

static void fill_say(adv_event *ev, const adv_insn *in) {
    ev->a = in->a;
    ev->b = in->b;
    ev->c = in->c;
}

int32_t adv_vm_next(adv_vm *vm, adv_event *ev) {
    const adv_script *sc = vm->sc;
    ev->nchoice = 0;
    ev->a = ev->b = ev->c = -1;
    for (uint32_t steps = 0;; steps++) {
        if (vm->ended) {
            ev->type = vm->ended == 2 ? ADV_EV_ERROR : ADV_EV_END;
            ev->pc = vm->pc;
            return ev->type;
        }
        if (steps > 100000u) { vm_error(vm, vm->pc, "too many statements without a pause (endless loop?)"); continue; }
        int32_t pc = vm->pc;
        if (pc < 0 || pc >= sc->ninsn) { vm_error(vm, pc, "bad program counter"); continue; }
        const adv_insn *in = &sc->insn[pc];
        ev->pc = pc;
        vm->pc = pc + 1;
        switch (in->op) {
        case OP_SAY:
            ev->type = ADV_EV_SAY;
            fill_say(ev, in);
            return ev->type;
        case OP_CAPTION:
            break;
        case OP_MENU: {
            vm->nchoice = 0;
            for (int32_t at = in->b; at >= 0; at = sc->insn[at].c) {
                const adv_insn *ch = &sc->insn[at];
                if (ch->b >= 0) {
                    adv_value v;
                    if (eval(vm, at, ch->b, &v) < 0) break;
                    if (!truth(&v)) continue;
                }
                ev->choice[vm->nchoice] = ch->a;
                vm->choice_pc[vm->nchoice++] = at + 1;
            }
            if (vm->ended) break;
            if (!vm->nchoice) { vm->pc = in->a; break; } /* every choice hidden: go on after the menu */
            ev->type = ADV_EV_MENU;
            ev->nchoice = vm->nchoice;
            if (in->c >= 0) {
                fill_say(ev, &sc->insn[in->c]);
                ev->pc = in->c;
            }
            vm->pc = pc; /* waits here until adv_vm_choose */
            return ev->type;
        }
        case OP_CHOICE: /* a menu's choices are entered only through OP_MENU */
            vm_error(vm, pc, "bad statement");
            break;
        case OP_SCENE:
        case OP_SHOW:
        case OP_HIDE:
            ev->type = in->op == OP_SCENE ? ADV_EV_SCENE : in->op == OP_SHOW ? ADV_EV_SHOW : ADV_EV_HIDE;
            ev->a = in->a;
            ev->b = in->b;
            ev->c = in->c;
            return ev->type;
        case OP_PAUSE: {
            ev->type = ADV_EV_PAUSE;
            ev->a = -1;
            if (in->a >= 0) {
                adv_value v;
                if (eval(vm, pc, in->a, &v) < 0) break;
                ev->a = to_int(&v) < 0 ? 0 : to_int(&v);
            }
            return ev->type;
        }
        case OP_WINDOW:
            ev->type = ADV_EV_WINDOW;
            ev->a = in->a;
            return ev->type;
        case OP_MODE:
            ev->type = ADV_EV_MODE;
            ev->a = in->a;
            return ev->type;
        case OP_NVLCLEAR:
            ev->type = ADV_EV_NVL_CLEAR;
            return ev->type;
        case OP_MUSIC:
            ev->type = ADV_EV_MUSIC;
            ev->a = in->a;
            return ev->type;
        case OP_END:
            vm->ended = 1;
            vm->pc = pc;
            break;
        case OP_JUMP:
        case OP_GOTO:
            vm->pc = in->a;
            break;
        case OP_CALL:
            if (vm->sp >= ADV_MAX_CALLS) { vm_error(vm, pc, "call nested too deeply"); break; }
            vm->calls[vm->sp++] = pc + 1;
            vm->pc = in->a;
            break;
        case OP_RETURN:
            if (!vm->sp) { vm->ended = 1; vm->pc = pc; break; } /* return from the outermost label ends the game */
            vm->pc = vm->calls[--vm->sp];
            break;
        case OP_JF: {
            adv_value v;
            if (eval(vm, pc, in->a, &v) < 0) break;
            if (!truth(&v)) vm->pc = in->b;
            break;
        }
        case OP_SET: {
            adv_value v;
            if (eval(vm, pc, in->c, &v) < 0) break;
            adv_value *dst = &vm->var[in->a];
            if (in->b == '=') { *dst = v; break; }
            if (in->b == '+' && (dst->type == ADV_VAL_STR || v.type == ADV_VAL_STR)) {
                char t[ADV_STR_MAX * 2];
                uint32_t n = value_text(dst, t);
                n += value_text(&v, t + n);
                set_str(dst, t, n);
                break;
            }
            int32_t x = to_int(dst), y = to_int(&v);
            if (in->b == '/' && y == 0) { vm_error(vm, pc, "division by zero"); break; }
            set_int(dst, in->b == '+' ? (int32_t)((uint32_t)x + (uint32_t)y) : in->b == '-' ? (int32_t)((uint32_t)x - (uint32_t)y)
                       : in->b == '*' ? (int32_t)((uint32_t)x * (uint32_t)y)
                       : (x == (int32_t)0x80000000 && y == -1) ? x : x / y);
            break;
        }
        default:
            vm_error(vm, pc, "bad statement");
            break;
        }
    }
}

void adv_vm_choose(adv_vm *vm, int32_t k) {
    if (k < 0 || k >= vm->nchoice) return;
    vm->pc = vm->choice_pc[k];
    vm->nchoice = 0;
}

int32_t adv_vm_jump(adv_vm *vm, const char *label) {
    int32_t l = adv_find_label(vm->sc, label);
    if (l < 0) return -1;
    vm->pc = vm->sc->label[l].pc;
    vm->ended = 0;
    vm->nchoice = 0;
    return 0;
}

uint32_t adv_format(const adv_vm *vm, int32_t str, char *out, uint32_t cap) {
    const char *s = adv_str(vm->sc, str);
    uint32_t n = 0;
    if (!cap) return 0;
    while (*s) {
        char t[ADV_STR_MAX];
        uint32_t tn;
        if (s[0] == '[' && s[1] == '[') {
            t[0] = '[';
            tn = 1;
            s += 2;
        } else if (s[0] == '[') {
            char name[ADV_NAME_MAX];
            uint32_t k = 0;
            s++;
            while (*s && *s != ']' && k < ADV_NAME_MAX - 1) name[k++] = *s++;
            name[k] = 0;
            if (*s == ']') s++;
            int32_t v = adv_find_var(vm->sc, name);
            tn = v >= 0 ? value_text(&vm->var[v], t) : 0;
        } else {
            t[0] = *s++;
            tn = 1;
        }
        for (uint32_t i = 0; i < tn; i++) {
            if (n + 1 >= cap) goto done;
            out[n++] = t[i];
        }
    }
done:
    { /* never end inside a UTF-8 sequence */
        uint32_t k = n;
        while (k && ((uint8_t)out[k - 1] & 0xC0) == 0x80) k--;
        if (k) {
            uint8_t lead = (uint8_t)out[k - 1];
            uint32_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            if (n - (k - 1) < need) n = k - 1;
        }
    }
    out[n] = 0;
    return n;
}

/* ---- saves: big-endian words ---- */

#define SAVE_MAGIC 0x41445653u /* "ADVS" */
#define SAVE_VERSION 1u

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

uint32_t adv_vm_save(const adv_vm *vm, int32_t pc, uint8_t *out, uint32_t cap) {
    const adv_script *sc = vm->sc;
    uint32_t need = 4u * (6u + (uint32_t)vm->sp);
    for (int32_t i = 0; i < sc->nvar; i++)
        need += 8u + (vm->var[i].type == ADV_VAL_STR ? (slen(vm->var[i].s) + 4u) & ~3u : 0u);
    if (need > cap) return 0;
    uint32_t n = 0;
    put32(out + n, SAVE_MAGIC); n += 4;
    put32(out + n, SAVE_VERSION); n += 4;
    put32(out + n, sc->checksum); n += 4;
    put32(out + n, (uint32_t)pc); n += 4;
    put32(out + n, vm->rng); n += 4;
    put32(out + n, (uint32_t)vm->sp); n += 4;
    for (int32_t i = 0; i < vm->sp; i++) { put32(out + n, (uint32_t)vm->calls[i]); n += 4; }
    for (int32_t i = 0; i < sc->nvar; i++) {
        const adv_value *v = &vm->var[i];
        uint32_t len = v->type == ADV_VAL_STR ? slen(v->s) : 0;
        put32(out + n, (uint32_t)v->type << 24 | len); n += 4;
        put32(out + n, (uint32_t)v->i); n += 4;
        if (v->type == ADV_VAL_STR) {
            uint32_t padded = (len + 4u) & ~3u;
            for (uint32_t k = 0; k < padded; k++) out[n + k] = k < len ? (uint8_t)v->s[k] : 0;
            n += padded;
        }
    }
    return n;
}

int32_t adv_vm_load(adv_vm *vm, const uint8_t *in, uint32_t len) {
    const adv_script *sc = vm->sc;
    if (len < 24 || rd32(in) != SAVE_MAGIC || rd32(in + 4) != SAVE_VERSION || rd32(in + 8) != sc->checksum) return -1;
    int32_t pc = (int32_t)rd32(in + 12);
    uint32_t sp = rd32(in + 20), n = 24;
    if (pc < 0 || pc >= sc->ninsn || sp > ADV_MAX_CALLS || n + sp * 4u > len) return -1;
    int32_t calls[ADV_MAX_CALLS];
    for (uint32_t i = 0; i < sp; i++) {
        int32_t at = (int32_t)rd32(in + n);
        if (at < 0 || at >= sc->ninsn) return -1;
        calls[i] = at;
        n += 4;
    }
    uint32_t start = n;
    for (int32_t i = 0; i < sc->nvar; i++) { /* check everything before changing the VM */
        if (n + 8 > len) return -1;
        uint32_t head = rd32(in + n), type = head >> 24, slen_ = head & 0xFFFFFFu;
        if (type > ADV_VAL_STR || slen_ >= ADV_STR_MAX || (type == ADV_VAL_INT && slen_)) return -1;
        n += 8 + (type == ADV_VAL_STR ? (slen_ + 4u) & ~3u : 0u);
        if (n > len) return -1;
    }
    n = start;
    for (int32_t i = 0; i < sc->nvar; i++) {
        uint32_t head = rd32(in + n), type = head >> 24, l = head & 0xFFFFFFu;
        adv_value *v = &vm->var[i];
        if (type == ADV_VAL_STR) set_str(v, (const char *)in + n + 8, l);
        else set_int(v, (int32_t)rd32(in + n + 4));
        n += 8 + (type == ADV_VAL_STR ? (l + 4u) & ~3u : 0u);
    }
    vm->pc = pc;
    vm->rng = rd32(in + 16);
    vm->sp = (int32_t)sp;
    for (uint32_t i = 0; i < sp; i++) vm->calls[i] = calls[i];
    vm->ended = 0;
    vm->nchoice = 0;
    return (int32_t)n;
}
