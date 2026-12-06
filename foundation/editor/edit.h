/* /bin/edit, the Foundation screen editor (doc/spec_Foundation_edit.md):
 * buffer.c holds the text, the undo history and the files, syntax.c the
 * highlighting, bin/edit.c the screen and the keys. */
#ifndef FOUNDATION_EDIT_H
#define FOUNDATION_EDIT_H
#include <stdint.h>

#include <foundation/libtcon.h>

/* ---- memory (buffer.c) ----
 * The libfnd heap is first fit over a list of all blocks, too slow for one
 * block per line: small blocks come from power-of-two free lists instead.
 * ed_alloc rounds *cap up to what it gives; ed_free takes that value back. */
void *ed_alloc(uint32_t size, uint32_t *cap);
void ed_free(void *p, uint32_t cap);
void ed_copy(void *to, const void *from, uint32_t len);

/* ---- text ---- */

/* A line without its newline. cap 0: data points into the loaded file. */
typedef struct {
    char *data;
    uint32_t len, cap;
    uint32_t ver;   /* changes with every change; unique over all lines */
    uint32_t state; /* highlighting state at the start of the line */
} line_t;

typedef struct {
    uint32_t y, x; /* line, byte offset */
} pos_t;

typedef struct {
    uint32_t insert; /* 1: text was inserted, 0: deleted */
    uint32_t group, serial;
    pos_t from, to;  /* the text occupied [from, to) when present */
    pos_t before;    /* the cursor before the edit */
    char *text;
    uint32_t len, cap;
} change_t;

typedef struct {
    change_t *items;
    uint32_t count, cap, bytes;
} history_t;

#define PATH_CAP 256u

typedef struct {
    line_t **lines;
    uint32_t count, cap_bytes; /* cap_bytes: of the lines array */
    char *file;                /* the loaded file, borrowed by lines */
    char path[PATH_CAP];       /* "" until named */
    uint32_t lang;
    uint32_t crlf, bom, final_newline, lone_newline;
    uint32_t state_valid; /* lines [0, state_valid) have their state */
    history_t undo, redo;
    uint32_t saved_serial, base_serial; /* modified when the history top differs */
    /* the view */
    pos_t cursor, anchor;
    uint32_t selecting;
    uint32_t top, left, want_col;
} buffer_t;

buffer_t *buf_new(void);
void buf_free(buffer_t *b);
/* Reads path into an empty buffer; a file that does not exist gives an empty
 * one with that name. */
fnd_status buf_load(buffer_t *b, const char *path);
fnd_status buf_save(buffer_t *b);
int buf_modified(const buffer_t *b);

/* The edits all go through these two and are recorded for undo under group.
 * insert returns 0 when memory ran out (nothing changed). *end gets the
 * position after the inserted text. */
int buf_insert(buffer_t *b, pos_t at, const char *text, uint32_t len, uint32_t group, pos_t *end);
int buf_delete(buffer_t *b, pos_t from, pos_t to, uint32_t group);
/* Bytes of [from, to), newlines included; copies them to out if not null. */
uint32_t buf_extract(const buffer_t *b, pos_t from, pos_t to, char *out);
/* Undo or redo one group; *cursor gets where to go. 0: nothing to do. */
int buf_undo(buffer_t *b, pos_t *cursor);
int buf_redo(buffer_t *b, pos_t *cursor);

/* ---- highlighting (syntax.c) ---- */

enum { HL_TEXT, HL_KEYWORD, HL_TYPE, HL_STRING, HL_NUMBER, HL_COMMENT, HL_PREPROC, HL_COUNT };

uint32_t syntax_detect(const char *path);
const char *syntax_name(uint32_t lang);
/* Scans one line starting in state and returns the state of the next line.
 * hl, if not null, receives an HL_* for each of the len bytes. */
uint32_t syntax_line(uint32_t lang, const char *s, uint32_t len, uint32_t state, uint8_t *hl);

#endif
