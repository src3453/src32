/* Xsgc: card, screen, colormap and server start-up. */
#include "sgc.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <libgen.h>
#include "colormapst.h"

SgcCard sgcCard = { .fd = -1 };

extern Bool kdHasKbd;
extern Bool kdHasPointer;
extern int dix_main(int argc, char *argv[], char *envp[]);

int
main(int argc, char *argv[], char *envp[])
{
    return dix_main(argc, argv, envp);
}

static Bool
sgcCardInit(KdCardInfo *card)
{
    sgcCard.fd = open(SGC_DEVICE, O_RDWR);
    if (sgcCard.fd < 0) {
        ErrorF("Xsgc: cannot open %s: %s\n", SGC_DEVICE, strerror(errno));
        return FALSE;
    }
    card->driver = &sgcCard;
    return TRUE;
}

/* Hardware set-up for the chosen size: INDEX8 surface in the pool, shown as it is. */
static Bool
sgcHardwareInit(int width, int height)
{
    struct sgc_target t;
    int fd = sgcCard.fd;

    sgcCard.width = width;
    sgcCard.height = height;
    sgcCard.fb_offset = 0;
    sgcCard.pool_size = SGC_POOL_END - SGC_POOL_START;

    if (ioctl(fd, SGC_IOC_RESET) < 0 ||
        ioctl(fd, SGC_IOC_SET_RESOLUTION, (width == 640) ? 1 : 0) < 0 ||
        ioctl(fd, SGC_IOC_SET_FORMAT, 1) < 0) {
        ErrorF("Xsgc: cannot set up the SGC: %s\n", strerror(errno));
        return FALSE;
    }
    if (!sgcCard.pool) {
        void *p = mmap(NULL, sgcCard.pool_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);

        if (p == MAP_FAILED) {
            ErrorF("Xsgc: cannot map the window pool: %s\n", strerror(errno));
            return FALSE;
        }
        sgcCard.pool = p;
    }
    memset(&t, 0, sizeof(t));
    t.offset = SGC_POOL_START + sgcCard.fb_offset;
    t.width = t.stride = width;
    t.height = height;
    if (ioctl(fd, SGC_IOC_SET_TARGET, &t) < 0 ||
        ioctl(fd, SGC_IOC_SET_DISPLAY, t.offset) < 0) {
        ErrorF("Xsgc: cannot show the screen surface: %s\n", strerror(errno));
        return FALSE;
    }
    memset(sgcCard.pool + sgcCard.fb_offset, 0, (size_t)width * height);
    return TRUE;
}

static Bool
sgcScreenInit(KdScreenInfo *screen)
{
    if (!screen->width || !screen->height) {
        screen->width = 640;
        screen->height = 480;
    }
    if (!((screen->width == 640 && screen->height == 480) ||
          (screen->width == 320 && screen->height == 240))) {
        ErrorF("Xsgc: the SGC has 320x240 and 640x480 only, using 640x480\n");
        screen->width = 640;
        screen->height = 480;
    }
    if (screen->fb.depth && screen->fb.depth != 8)
        ErrorF("Xsgc: the depth is 8 (INDEX8)\n");

    if (!sgcHardwareInit(screen->width, screen->height))
        return FALSE;

    screen->rate = 60;
    screen->fb.depth = 8;
    screen->fb.bitsPerPixel = 8;
    screen->fb.visuals = (1 << PseudoColor);
    screen->fb.redMask = screen->fb.greenMask = screen->fb.blueMask = 0;
    screen->fb.pixelStride = screen->width;
    screen->fb.byteStride = screen->width;
    screen->fb.frameBuffer = sgcCard.pool + sgcCard.fb_offset;
    screen->fb.shadow = FALSE;
    screen->softCursor = TRUE;
    return TRUE;
}

/*
 * Pixel 0 is transparent on the SGC (the layer below shows through), so no client may get it:
 * every PseudoColor colormap starts with pixel 0 allocated, as a private black cell that no
 * AllocColor can match. Black and white are then 2 and 1... whichever pixels are free.
 */
static Bool
sgcCreateColormap(ColormapPtr pmap)
{
    unsigned short zero = 0;
    Pixel pix = 0;              /* FindColor starts looking at the pixel it is given */

    if (!fbInitializeColormap(pmap))
        return FALSE;
    if (pmap->pVisual->class == PseudoColor && pmap->red &&
        AllocColor(pmap, &zero, &zero, &zero, &pix, 0) == Success && pix == 0) {
        pmap->red[0].refcnt = AllocPrivate;
        pmap->red[0].fShared = FALSE;
    }
    return TRUE;
}

static Bool
sgcInitScreen(ScreenPtr pScreen)
{
    pScreen->CreateColormap = sgcCreateColormap;
    pScreen->blackPixel = 1;
    pScreen->whitePixel = 2;
    return TRUE;
}

static Bool
sgcFinishInitScreen(ScreenPtr pScreen)
{
    return TRUE;
}

static void
sgcScreenFini(KdScreenInfo *screen)
{
}

static void
sgcCardFini(KdCardInfo *card)
{
    if (sgcCard.pool) {
        munmap(sgcCard.pool, sgcCard.pool_size);
        sgcCard.pool = NULL;
    }
    if (sgcCard.fd >= 0) {
        close(sgcCard.fd);
        sgcCard.fd = -1;
    }
}

static void
sgcGetColors(ScreenPtr pScreen, int n, xColorItem *pdefs)
{
    while (n--) {
        int p = pdefs->pixel & 0xff;

        pdefs->red = sgcCard.clut[p][0] * 0x101;
        pdefs->green = sgcCard.clut[p][1] * 0x101;
        pdefs->blue = sgcCard.clut[p][2] * 0x101;
        pdefs++;
    }
}

static void
sgcPutColors(ScreenPtr pScreen, int n, xColorItem *pdefs)
{
    int lo = 256, hi = -1;
    struct sgc_data d;

    while (n--) {
        int p = pdefs->pixel & 0xff;

        sgcCard.clut[p][0] = pdefs->red >> 8;
        sgcCard.clut[p][1] = pdefs->green >> 8;
        sgcCard.clut[p][2] = pdefs->blue >> 8;
        if (p < lo)
            lo = p;
        if (p > hi)
            hi = p;
        pdefs++;
    }
    if (hi < 0)
        return;
    d.offset = lo;
    d.length = (hi - lo + 1) * 3;
    d.data = (unsigned long)&sgcCard.clut[lo][0];
    sgcSync();                  /* the CLUT is written through VRAM */
    if (ioctl(sgcCard.fd, SGC_IOC_SET_CLUT, &d) < 0)
        ErrorF("Xsgc: cannot write the colormap: %s\n", strerror(errno));
}

KdCardFuncs sgcFuncs = {
    sgcCardInit,                /* cardinit */
    sgcScreenInit,              /* scrinit */
    sgcInitScreen,              /* initScreen */
    sgcFinishInitScreen,        /* finishInitScreen */
    0,                          /* createRes */
    sgcScreenFini,              /* scrfini */
    sgcCardFini,                /* cardfini */

    0,                          /* initCursor: the cursor is drawn by mi */

    sgcDrawInit,                /* initAccel */
    0,                          /* enableAccel */
    0,                          /* disableAccel */
    sgcDrawFini,                /* finiAccel */

    sgcGetColors,               /* getColors */
    sgcPutColors,               /* putColors */

    0,                          /* closeScreen */
};

/* ---- the server's entry points ---- */

void
InitCard(char *name)
{
    KdCardInfoAdd(&sgcFuncs, 0);
}

void
InitOutput(ScreenInfo *pScreenInfo, int argc, char **argv)
{
    KdInitOutput(pScreenInfo, argc, argv);
}

void
InitInput(int argc, char **argv)
{
    KdKeyboardInfo *ki;
    KdPointerInfo *pi;

    KdAddKeyboardDriver(&SgcKeyboardDriver);
    KdAddPointerDriver(&SgcPointerDriver);

    if (!kdHasKbd) {
        ki = KdNewKeyboard();
        if (!ki)
            FatalError("Xsgc: cannot create the keyboard\n");
        ki->driver = &SgcKeyboardDriver;
        KdAddKeyboard(ki);
    }
    if (!kdHasPointer) {
        pi = KdNewPointer();
        if (!pi)
            FatalError("Xsgc: cannot create the pointer\n");
        pi->driver = &SgcPointerDriver;
        KdAddPointer(pi);
    }
    KdInitInput();
}

void
CloseInput(void)
{
    KdCloseInput();
}

void
ddxUseMsg(void)
{
    KdUseMsg();
    ErrorF("\nXsgc: the screen is 640x480 or 320x240, 8 bits (-screen WxH)\n");
}

int
ddxProcessArgument(int argc, char **argv, int i)
{
    return KdProcessArgument(argc, argv, i);
}

void
OsVendorInit(void)
{
    if (serverGeneration == 1 && !KdCardInfoLast()) {
        KdCardInfo *card;
        KdScreenInfo *screen;

        InitCard(0);
        card = KdCardInfoLast();
        screen = KdScreenInfoAdd(card);
        KdParseScreen(screen, "640x480");
    }
}

#ifdef DDXBEFORERESET
void
ddxBeforeReset(void)
{
}
#endif

#if INPUTTHREAD
void
ddxInputThreadInit(void)
{
}
#endif
