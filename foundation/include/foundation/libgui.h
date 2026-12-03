#ifndef FOUNDATION_LIBGUI_H
#define FOUNDATION_LIBGUI_H
#include <stdint.h>

/* libgui (fnd-gui): an immediate-mode GUI core. See doc/spec_Foundation_gui.md §6.
 *
 * The application calls the widget functions every frame it runs; a frame runs
 * only when gui_wants_frame says so (input changed, gui_request_frame, or
 * gui_invalidate). The widgets record drawing commands grouped per widget;
 * gui_end compares the groups with the previous frame (by widget id) and
 * produces damage rectangles, so only what changed has to be redrawn or sent.
 *
 * The core is pure computation: no devices, no allocation, no static state, no
 * function pointers in static data (a WAL cannot hold them). The caller owns
 * the gui_ctx, which is a fixed-size struct. Colors are CLUT indices. Text is
 * UTF-8; v0 draws code points below 256 with an 8x16 font supplied by the
 * caller (256 glyphs x 16 bytes, one byte per row, most significant bit left)
 * and advances other code points by two blank cells. */

#define GUI_MAX_CMDS 256
#define GUI_MAX_GROUPS 128
#define GUI_TEXT_BYTES 4096
#define GUI_MAX_DAMAGE 8
#define GUI_MAX_ID_STACK 8
#define GUI_FONT_W 8
#define GUI_FONT_H 16

#define GUI_VERTICAL 0
#define GUI_HORIZONTAL 1

#define GUI_BUTTON_LEFT 1u

/* gui_cmd.op */
#define GUI_OP_RECT 1  /* fill (x, y, w, h) with color */
#define GUI_OP_FRAME 2 /* 1 pixel outline of (x, y, w, h) */
#define GUI_OP_TEXT 3  /* text_len bytes at text[text_off], top-left at (x, y); w, h are the extent */

typedef struct gui_rect { int16_t x, y, w, h; } gui_rect;

typedef struct gui_theme {
    uint8_t bg, panel, fg, border, hot, active, accent, reserved;
} gui_theme;

/* down is the buttons held now; pressed/released are the buttons that changed
 * since the previous gui_begin (as /dev/input reports them). key is 0 or an
 * event code the application defines. */
typedef struct gui_input {
    int16_t mx, my;
    uint8_t down, pressed, released, reserved;
    uint32_t key;
} gui_input;

typedef struct gui_surface {
    uint8_t *pixels; /* INDEX8 */
    int32_t width, height, stride;
} gui_surface;

typedef struct gui_cmd {
    uint8_t op, color, reserved0, reserved1;
    int16_t x, y, w, h;
    uint16_t text_off, text_len;
} gui_cmd;

typedef struct gui_group {
    uint32_t id, hash;
    gui_rect bounds;
    uint16_t first, count; /* commands of the current frame (valid for the current list only) */
} gui_group;

typedef struct gui_ctx {
    int16_t width, height;
    gui_theme theme;
    const uint8_t *font;

    gui_input in, prev_in;
    uint8_t has_prev, force, request, overflow;
    uint32_t hot, active;

    uint16_t ncmd, ntext;
    gui_cmd cmds[GUI_MAX_CMDS];
    char text[GUI_TEXT_BYTES];

    uint8_t cur; /* index of the group list being built */
    uint16_t ngroups[2];
    gui_group groups[2][GUI_MAX_GROUPS];
    int32_t open_group; /* index in groups[cur], -1 when none */

    uint8_t ndamage;
    gui_rect damage[GUI_MAX_DAMAGE];

    uint8_t idn;
    uint32_t idstack[GUI_MAX_ID_STACK];

    int16_t cx, cy, spacing;
    uint8_t dir;
} gui_ctx;

/* Sizes are the screen the commands are clipped to. font may be 0 only if no
 * text is drawn. */
void gui_init(gui_ctx *c, int32_t width, int32_t height, const gui_theme *theme, const uint8_t *font);

/* True when the UI function should run: the first frame, input different from
 * the last frame, or a pending request/invalidate. */
int32_t gui_wants_frame(const gui_ctx *c, const gui_input *in);
/* Run another frame even if the input does not change (animations). */
void gui_request_frame(gui_ctx *c);
/* Treat the whole screen as damaged in the next frame (painter order changed). */
void gui_invalidate(gui_ctx *c);

void gui_begin(gui_ctx *c, const gui_input *in);
void gui_end(gui_ctx *c);

/* Damage of the last gui_end. Returns the count (<= max); the rectangles are
 * clipped to the screen and never empty. */
uint32_t gui_damage(const gui_ctx *c, gui_rect *out, uint32_t max);

void gui_push_id(gui_ctx *c, const char *s);
void gui_pop_id(gui_ctx *c);

/* Layout: a cursor that advances after each widget. gui_next_rect reserves w x h at the cursor
 * and stores it in *out (a WAL call carries only scalars and pointers, so no struct by value). */
void gui_layout(gui_ctx *c, int32_t x, int32_t y, int32_t dir);
void gui_set_spacing(gui_ctx *c, int32_t spacing);
void gui_next_rect(gui_ctx *c, int32_t w, int32_t h, gui_rect *out);

/* Width of s in pixels (8 per cell). */
int32_t gui_text_width(const char *s);

void gui_label(gui_ctx *c, const char *s);
/* Returns 1 on the frame the button is released over itself after being pressed on it. */
int32_t gui_button(gui_ctx *c, const char *s);
/* Returns 1 when *value changed. */
int32_t gui_checkbox(gui_ctx *c, const char *s, int32_t *value);

/* Executes the commands of the current frame into s, only inside clip (the
 * screen when clip is 0). The clip area is first filled with theme.bg. */
void gui_render(const gui_ctx *c, gui_surface *s, const gui_rect *clip);

/* Executes n commands (text is the string area their text_off refer to) into s inside clip, with no
 * background fill. This is what gui_render does after the fill, and what the display server runs for
 * the commands a client sends. font may be 0 only if there is no text. */
void gui_exec(const gui_cmd *cmds, uint32_t n, const char *text, const uint8_t *font, gui_surface *s,
              const gui_rect *clip);

#endif
