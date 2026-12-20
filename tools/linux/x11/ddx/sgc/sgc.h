/*
 * Xsgc: an X server for the CPT32 SGC (doc/spec_SGC.md) on Linux (/dev/sgc).
 *
 * A kdrive DDX. The screen is one INDEX8 surface in the SGC window pool: /dev/sgc maps the
 * pool, SGC_IOC_SET_DISPLAY shows the surface, and the 256-entry CLUT is the PseudoColor
 * colormap. fb draws into the visible surface with the CPU; EXA hands the primitives the SGC
 * has (solid rectangles) to its command FIFO.
 */
#ifndef XSGC_H
#define XSGC_H

#include <dix-config.h>
#include "kdrive.h"
#include "exa.h"

#include <linux/cpt32_sgc.h>

#define SGC_DEVICE "/dev/sgc"
#define SGC_CMD_WORDS 64
#define SGC_ATLAS_BYTES (192 * 1024)   /* glyph images, at the end of the pool */        /* commands are queued here and sent in one write() */

/* SGC FIFO opcodes (doc/spec_SGC.md section 7) */
#define SGC_OP_SET_COLOR  0x01
#define SGC_OP_LINE       0x10
#define SGC_OP_RECT       0x11
#define SGC_OP_TRIANGLE   0x12
#define SGC_OP_GLYPH      0x13
#define SGC_OP_SCREEN_FILL 0x14
#define SGC_OP_BLIT       0x17

typedef struct {
    int fd;                     /* /dev/sgc */
    CARD8 *pool;                /* the mmap'ed window pool */
    unsigned long pool_size;
    unsigned long atlas_off;    /* of the glyph atlas */
    unsigned long fb_offset;    /* of the screen surface, from the start of the pool */
    int width, height;
    CARD32 cmd[SGC_CMD_WORDS];
    int ncmd;
    Bool pending;               /* FIFO commands were sent since the last WAIT_IDLE */
    CARD8 clut[256][3];
} SgcCard;

extern SgcCard sgcCard;
extern KdCardFuncs sgcFuncs;

/* sgcdraw.c */
Bool sgcDrawInit(ScreenPtr pScreen);
void sgcDrawFini(ScreenPtr pScreen);
void sgcQueue(int nwords, const CARD32 *words);
void sgcFlush(void);
void sgcSync(void);
Bool sgcSetTarget(PixmapPtr pPix);

/* sgctext.c */
void sgcTextInit(ScreenPtr pScreen);
void sgcTextStats(void);

/* sgcinput.c */
extern KdKeyboardDriver SgcKeyboardDriver;
extern KdPointerDriver SgcPointerDriver;

#endif
