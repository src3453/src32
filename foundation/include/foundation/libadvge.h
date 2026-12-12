#ifndef FOUNDATION_LIBADVGE_H
#define FOUNDATION_LIBADVGE_H
#include <stdint.h>

/* libadvge: the 2D novel game engine of Foundation. See doc/spec_Foundation_advge.md.
 *
 * Two layers:
 *  - the script core (lib/advge/script.c): the compiler of the advge DSL and its virtual machine. Pure
 *    computation (no devices, no allocation, no static state), so it also builds on the host for tests.
 *    The VM runs statements until one needs the player or the screen and returns it as an adv_event.
 *  - the engine (lib/advge/engine.c): a full-screen session on /dev/fb0 (the scene: background and
 *    sprites, composed by the DMAC from images kept in the SGC window pool) and /dev/sgc (the UI plane:
 *    libgui commands drawn by the SGC), with /dev/input. Exported as the WAL "advge" 1.0. */

#define ADV_MAX_INSNS 8192
#define ADV_MAX_LABELS 512
#define ADV_MAX_VARS 256
#define ADV_MAX_IMAGES 256
#define ADV_MAX_TAGS 128
#define ADV_MAX_CHARS 32
#define ADV_MAX_CHOICES 16
#define ADV_MAX_CALLS 32
#define ADV_STR_POOL (128 * 1024)
#define ADV_EXPR_POOL (32 * 1024)
#define ADV_STR_MAX 128 /* a string value, with its terminating 0 */
#define ADV_NAME_MAX 32 /* identifiers, with the terminating 0 */
#define ADV_UI_COLORS 16 /* CLUT 0..15 belong to the UI (0 is transparent on the UI plane) */

/* adv_event.type and the result of adv_vm_next */
#define ADV_EV_SAY 1       /* a = character (-1 none), b = text, c = literal speaker name (-1 none) */
#define ADV_EV_MENU 2      /* nchoice, choice[]; a, b, c = a caption line as in SAY (b = -1: none) */
#define ADV_EV_SCENE 3     /* a = image (-1: black), b = transition */
#define ADV_EV_SHOW 4      /* a = image, b = transition, c = position */
#define ADV_EV_HIDE 5      /* a = tag, b = transition */
#define ADV_EV_PAUSE 6     /* a = frames (60 per second), -1 = until the player continues */
#define ADV_EV_WINDOW 7    /* a = 1 show, 0 hide */
#define ADV_EV_MODE 8      /* a = ADV_MODE_ADV or ADV_MODE_NVL */
#define ADV_EV_NVL_CLEAR 9
#define ADV_EV_END 10
#define ADV_EV_ERROR 11    /* vm->err */
#define ADV_EV_MUSIC 12    /* a = SGUB path (string offset), -1 = stop */

#define ADV_TR_NONE 0
#define ADV_TR_FADE 1

#define ADV_POS_KEEP 0 /* the tag's current position, or center */
#define ADV_POS_LEFT 1
#define ADV_POS_CENTER 2
#define ADV_POS_RIGHT 3

#define ADV_MODE_ADV 0
#define ADV_MODE_NVL 1

/* UI palette slots (CLUT indices) that `palette <name> #rrggbb` sets. Images use 16..255. */
#define ADV_PAL_CLEAR 0  /* transparent on the UI plane; black on the scene */
#define ADV_PAL_BLACK 1
#define ADV_PAL_TEXT 2
#define ADV_PAL_WINDOW 3
#define ADV_PAL_BORDER 4
#define ADV_PAL_BUTTON 5
#define ADV_PAL_HOT 6
#define ADV_PAL_ACCENT 7
#define ADV_PAL_DIM 8
#define ADV_PAL_CHAR0 9  /* character name colors take 9..15 in order of definition */
#define ADV_PAL_IMAGE 16 /* the fixed image palette: 16 + r * 40 + g * 5 + b, r 0..5, g 0..7, b 0..4 */

typedef struct adv_error {
    int32_t line; /* 1-based script line, 0 when none */
    char message[96];
} adv_error;

typedef struct adv_insn {
    uint8_t op, flag;
    uint16_t reserved;
    int32_t line, a, b, c;
} adv_insn;

typedef struct adv_image {
    int32_t name, tag, path; /* string offsets, tag index, string offset */
} adv_image;

typedef struct adv_character {
    int32_t id, name, color; /* string offsets; color is a CLUT index (ADV_PAL_TEXT unless given) */
} adv_character;

typedef struct adv_label {
    int32_t name, pc;
} adv_label;

/* A compiled script (about 380 KiB; the caller allocates it). Strings are offsets into str. */
typedef struct adv_script {
    uint32_t checksum; /* FNV-1a of the source: saves of another script are refused */
    int32_t ninsn, nlabel, nvar, nimage, ntag, nchar, nstr, nexpr;
    int32_t entry;    /* pc of the prologue: the `default`s, then a jump to `start` */
    int32_t title;    /* `title "..."`, -1 when none */
    uint32_t palette_set; /* bit n: palette[n] was given */
    uint8_t palette[ADV_UI_COLORS * 3];
    adv_insn insn[ADV_MAX_INSNS];
    adv_label label[ADV_MAX_LABELS];
    int32_t var_name[ADV_MAX_VARS];
    adv_image image[ADV_MAX_IMAGES];
    int32_t tag_name[ADV_MAX_TAGS];
    adv_character chr[ADV_MAX_CHARS];
    char str[ADV_STR_POOL];
    uint8_t expr[ADV_EXPR_POOL];
} adv_script;

#define ADV_VAL_INT 0
#define ADV_VAL_STR 1
typedef struct adv_value {
    int32_t type, i;
    char s[ADV_STR_MAX];
} adv_value;

typedef struct adv_event {
    int32_t type, pc; /* pc: the statement, which runs again when a save made now is loaded */
    int32_t a, b, c;
    int32_t nchoice;
    int32_t choice[ADV_MAX_CHOICES]; /* the text (string offset) of each choice shown */
} adv_event;

typedef struct adv_vm {
    const adv_script *sc;
    int32_t pc, sp, ended;
    int32_t calls[ADV_MAX_CALLS];
    uint32_t rng;
    int32_t nchoice;
    int32_t choice_pc[ADV_MAX_CHOICES]; /* where each choice of the pending menu goes */
    adv_value var[ADV_MAX_VARS];
    adv_error err;
} adv_vm;

static inline const char *adv_str(const adv_script *sc, int32_t off) { return off < 0 ? "" : sc->str + off; }

/* ---- the script core (script.c) ---- */

/* Compiles src (UTF-8, len bytes) into *sc. Returns 0, or -1 with *err set. */
int32_t adv_compile(adv_script *sc, const char *src, uint32_t len, adv_error *err);
/* Starts a new game: variables 0, the `default`s run, then the label `start`. */
void adv_vm_init(adv_vm *vm, const adv_script *sc, uint32_t seed);
/* Runs statements until one needs the engine. Returns ev->type. After ADV_EV_END and ADV_EV_ERROR it
 * returns the same again. */
int32_t adv_vm_next(adv_vm *vm, adv_event *ev);
/* The player picked choice k (0-based among those shown) of the pending menu. */
void adv_vm_choose(adv_vm *vm, int32_t k);
/* Continues at the label; returns -1 when there is no such label. */
int32_t adv_vm_jump(adv_vm *vm, const char *label);
/* Index of the label / variable / image / tag named s, or -1. */
int32_t adv_find_label(const adv_script *sc, const char *s);
int32_t adv_find_var(const adv_script *sc, const char *s);
int32_t adv_find_image(const adv_script *sc, const char *s);
/* 1 when some `play music` of the script names the string at this offset (checks a save). */
int32_t adv_is_music(const adv_script *sc, int32_t path);
/* The text at string offset str with [name] replaced by the variable's value ("[[" is "["), cut to
 * cap - 1 bytes on a UTF-8 boundary. Returns the length. */
uint32_t adv_format(const adv_vm *vm, int32_t str, char *out, uint32_t cap);
/* The VM state (variables, call stack, the statement pc to resume at, the random state) as bytes.
 * Returns the length, 0 when cap is too small. */
uint32_t adv_vm_save(const adv_vm *vm, int32_t pc, uint8_t *out, uint32_t cap);
/* Restores what adv_vm_save wrote; returns the bytes read, or -1 (another script, damaged). */
int32_t adv_vm_load(adv_vm *vm, const uint8_t *in, uint32_t len);

/* ---- the engine (engine.c, WAL "advge" 1.0) ---- */

#define ADV_PLAY_NO_TITLE 1u /* start the game at once instead of the title menu */

/* Loads and compiles a game: path is a .adv script, or a directory with main.adv. Images and saves are
 * relative to the script's directory. Returns FND_OK, or an error status with *err (line and message)
 * when the script does not compile. *out is freed with adv_free. */
int32_t adv_load(const char *path, void **out, adv_error *err);
/* Plays the game full screen until the player quits; the console comes back afterwards. */
int32_t adv_play(void *game, uint32_t flags, adv_error *err);
void adv_free(void *game);
/* Statements and labels of a loaded game (for `advge -c`). */
int32_t adv_info(void *game, int32_t *labels);

#endif
