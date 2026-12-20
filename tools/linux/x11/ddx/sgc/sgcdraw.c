/*
 * Xsgc acceleration: EXA with the SGC's command FIFO.
 *
 * The screen and the pixmaps EXA keeps in video memory are INDEX8 surfaces in the SGC window pool
 * (EXA_OFFSCREEN_PIXMAPS, memory after the screen), so the SGC draws into any of them with
 * SET_TARGET. Accelerated: solid rectangles (RECT) for PolyFillRect, fill spans of a solid GC and
 * window backgrounds. Everything else is fb on the mapped memory; EXA waits for the FIFO
 * (WaitMarker) before the CPU touches it.
 */
#include "sgc.h"
#include "exa_priv.h"

#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>

static ExaDriverPtr sgcExa;
static unsigned long sgcFills;      /* RECT commands sent */

void
sgcFlush(void)
{
    const CARD8 *p = (const CARD8 *)sgcCard.cmd;
    int left = sgcCard.ncmd * 4;

    while (left > 0) {
        ssize_t n = write(sgcCard.fd, p, left);

        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            ErrorF("Xsgc: SGC write failed: %s\n", strerror(errno));
            break;
        }
        p += n;
        left -= n;
    }
    if (sgcCard.ncmd)
        sgcCard.pending = TRUE;
    sgcCard.ncmd = 0;
}

void
sgcQueue(int nwords, const CARD32 *words)
{
    if (sgcCard.ncmd + nwords > SGC_CMD_WORDS)
        sgcFlush();
    memcpy(sgcCard.cmd + sgcCard.ncmd, words, nwords * sizeof(CARD32));
    sgcCard.ncmd += nwords;
}

/* Wait until the SGC has drawn everything sent. */
void
sgcSync(void)
{
    sgcFlush();
    if (sgcCard.pending) {
        ioctl(sgcCard.fd, SGC_IOC_WAIT_IDLE, ~0u);
        sgcCard.pending = FALSE;
    }
}

/* Point the SGC at the surface of PIX (SET_TARGET needs an idle SGC). */
Bool
sgcSetTarget(PixmapPtr pPix)
{
    static unsigned long cur_off = ~0UL, cur_pitch, cur_w, cur_h;
    unsigned long off = exaGetPixmapOffset(pPix);
    unsigned long pitch = exaGetPixmapPitch(pPix);
    struct sgc_target t;

    if (off == cur_off && pitch == cur_pitch && pPix->drawable.width == cur_w &&
        pPix->drawable.height == cur_h)
        return TRUE;
    if ((off & 3) || pitch < pPix->drawable.width)
        return FALSE;
    sgcSync();
    t.offset = SGC_POOL_START + off;
    t.width = pPix->drawable.width;
    t.height = pPix->drawable.height;
    t.stride = pitch;
    if (ioctl(sgcCard.fd, SGC_IOC_SET_TARGET, &t) < 0) {
        cur_off = ~0UL;
        return FALSE;
    }
    cur_off = off;
    cur_pitch = pitch;
    cur_w = t.width;
    cur_h = t.height;
    return TRUE;
}

static Bool
sgcPrepareSolid(PixmapPtr pPix, int alu, Pixel pm, Pixel fg)
{
    CARD32 c;

    if (alu != GXcopy || (pm & 0xff) != 0xff || pPix->drawable.bitsPerPixel != 8)
        return FALSE;
    if (!sgcSetTarget(pPix))
        return FALSE;
    c = (SGC_OP_SET_COLOR << 24) | (fg & 0xff);
    sgcQueue(1, &c);
    return TRUE;
}

static void
sgcSolid(PixmapPtr pPix, int x1, int y1, int x2, int y2)
{
    CARD32 c[5];

    c[0] = SGC_OP_RECT << 24;
    c[1] = x1 & 0xffff;
    c[2] = y1 & 0xffff;
    c[3] = x2 & 0xffff;
    c[4] = y2 & 0xffff;
    sgcQueue(5, c);
    sgcFills++;
}

static void
sgcDoneSolid(PixmapPtr pPix)
{
    sgcFlush();
    exaMarkSync(pPix->drawable.pScreen);
}

/* The SGC cannot copy (BitBlt is the DMAC's job): fb does it. */
static Bool
sgcPrepareCopy(PixmapPtr pSrc, PixmapPtr pDst, int dx, int dy, int alu, Pixel pm)
{
    return FALSE;
}

static void
sgcCopy(PixmapPtr pDst, int srcX, int srcY, int dstX, int dstY, int w, int h)
{
}

static void
sgcDoneCopy(PixmapPtr pDst)
{
}

static void
sgcWaitMarker(ScreenPtr pScreen, int marker)
{
    sgcSync();
}

Bool
sgcDrawInit(ScreenPtr pScreen)
{
    ExaDriverPtr exa = exaDriverAlloc();

    if (!exa)
        return FALSE;
    exa->exa_major = EXA_VERSION_MAJOR;
    exa->exa_minor = EXA_VERSION_MINOR;
    exa->memoryBase = sgcCard.pool;
    sgcCard.atlas_off = sgcCard.pool_size - SGC_ATLAS_BYTES;
    exa->memorySize = sgcCard.atlas_off;     /* EXA keeps off the glyph atlas */
    /* The screen surface is at the start of the pool; the rest of it is for pixmaps. */
    exa->offScreenBase = (sgcCard.width * sgcCard.height + 63) & ~63UL;
    exa->pixmapOffsetAlign = 4;
    exa->pixmapPitchAlign = 4;
    exa->maxX = 1023;
    exa->maxY = 1023;
    exa->flags = EXA_OFFSCREEN_PIXMAPS;

    exa->PrepareSolid = sgcPrepareSolid;
    exa->Solid = sgcSolid;
    exa->DoneSolid = sgcDoneSolid;
    exa->PrepareCopy = sgcPrepareCopy;
    exa->Copy = sgcCopy;
    exa->DoneCopy = sgcDoneCopy;
    exa->WaitMarker = sgcWaitMarker;

    if (!exaDriverInit(pScreen, exa)) {
        free(exa);
        return FALSE;
    }
    sgcExa = exa;
    sgcTextInit(pScreen);
    ErrorF("Xsgc: SGC solid fills through EXA\n");
    return TRUE;
}

void
sgcDrawFini(ScreenPtr pScreen)
{
    sgcTextStats();
    ErrorF("Xsgc: %lu solid fills went to the SGC\n", sgcFills);
    if (sgcExa) {
        exaDriverFini(pScreen);
        free(sgcExa);
        sgcExa = NULL;
    }
}

/* Required by exa/ from the DDX (the xorg DDX uses it to hook the VT switch). */
void
exaDDXDriverInit(ScreenPtr pScreen)
{
    ExaScreenPriv(pScreen);

    pExaScr->migration = ExaMigrationSmart;
    pExaScr->checkDirtyCorrectness = TRUE;
}
