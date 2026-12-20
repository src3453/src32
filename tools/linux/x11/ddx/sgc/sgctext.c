/*
 * Xsgc text: core-font glyphs through the SGC's BLIT.
 *
 * BLIT copies an 8-bit alpha image in VRAM to the surface in the current color (with one ramp
 * step, any alpha > 0 draws the color). So each glyph bitmap is expanded once into an alpha image
 * (0 or 255 per pixel) in an atlas at the end of the window pool and every later use is one
 * 6-word command: PolyText8/16 is SET_COLOR plus a BLIT per glyph, ImageText adds a RECT for the
 * background. The cache is keyed by the address of the glyph bits and a checksum of them, so a
 * font that is closed and another loaded at the same address do not get each other's pictures.
 *
 * Only what the SGC does exactly is accelerated: a solid fill, GXcopy, a full plane mask, an
 * 8 bpp drawable in video memory and a string that lies inside the clip region (one rectangle
 * is all a BLIT clips against). Everything else goes down to fb.
 */
#include "sgc.h"
#include "exa_priv.h"
#include "dixfontstr.h"

#if BITMAP_BIT_ORDER != MSBFirst
#error "the glyph expansion assumes MSB-first bitmaps"
#endif

#define GLYPH_HASH 512
#define GLYPH_MAX 64            /* larger glyphs are left to fb */
#define STRING_MAX 256

typedef struct {
    const void *bits;
    CARD32 sum;
    short w, h;
    CARD32 off;                 /* in the pool */
} GlyphEnt;

static GlyphEnt glyphs[GLYPH_HASH];
static unsigned long atlas_used;
static unsigned atlas_gen;      /* counts atlas resets */
static unsigned long glyphsBlitted, glyphsExpanded;
static GCOps sgcOps;
static CreateGCProcPtr savedCreateGC;

static CARD32
sumBits(const CARD8 *p, int n)
{
    CARD32 s = 2166136261u;

    while (n--)
        s = (s ^ *p++) * 16777619u;
    return s;
}

/* The pool offset of the alpha image of glyph PCI, or ~0 if it does not fit. */
static CARD32
glyphImage(CharInfoPtr pci, void *base)
{
    const CARD8 *bits = (const CARD8 *)FONTGLYPHBITS(base, pci);
    int w = GLYPHWIDTHPIXELS(pci), h = GLYPHHEIGHTPIXELS(pci);
    int rowbytes = GLYPHWIDTHBYTESPADDED(pci);
    CARD32 sum = sumBits(bits, rowbytes * h);
    unsigned idx = (((unsigned long)bits >> 2) ^ (sum * 31)) & (GLYPH_HASH - 1);
    GlyphEnt *e = &glyphs[idx];
    unsigned long need = ((unsigned long)w * h + 3) & ~3UL;
    CARD8 *dst, tmp[GLYPH_MAX * GLYPH_MAX];
    int x, y;

    if (e->bits == bits && e->sum == sum && e->w == w && e->h == h)
        return e->off;
    if (atlas_used + need > SGC_ATLAS_BYTES) {
        sgcSync();              /* queued BLITs still read the old images */
        memset(glyphs, 0, sizeof(glyphs));
        atlas_used = 0;
        atlas_gen++;
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            tmp[y * w + x] = (bits[y * rowbytes + (x >> 3)] & (0x80 >> (x & 7))) ? 0xff : 0;
    e->off = sgcCard.atlas_off + atlas_used;
    dst = sgcCard.pool + e->off;
    memcpy(dst, tmp, w * h);
    atlas_used += need;
    e->bits = bits;
    e->sum = sum;
    e->w = w;
    e->h = h;
    glyphsExpanded++;
    return e->off;
}

static Bool
sgcGlyphs(DrawablePtr pDraw, GCPtr pGC, int x, int y, unsigned nglyph, CharInfoPtr *ppci, void *base,
          Bool image)
{
    PixmapPtr pix;
    CARD32 offs[STRING_MAX];
    BoxRec box;
    int xoff = 0, yoff = 0, gx, gy, i, tries, x0;
    int backx = 0, backw = 0, backy = 0, backh = 0;
    Bool any;
    unsigned gen;
    CARD32 c[6];

    if (nglyph == 0 || nglyph > STRING_MAX || pGC->fillStyle != FillSolid ||
        (!image && pGC->alu != GXcopy) || (pGC->planemask & 0xff) != 0xff ||
        pDraw->bitsPerPixel != 8 || !exaDrawableIsOffscreen(pDraw))
        return FALSE;
    if (pDraw->type == DRAWABLE_WINDOW) {
        pix = pDraw->pScreen->GetWindowPixmap((WindowPtr)pDraw);
        xoff = -pix->screen_x;
        yoff = -pix->screen_y;
    }
    else
        pix = (PixmapPtr)pDraw;
    x += pDraw->x + xoff;
    y += pDraw->y + yoff;

    for (tries = 0; ; tries++) {
        if (tries == 2)
            return FALSE;       /* the atlas filled up twice during one string */
        gen = atlas_gen;
        box.x1 = box.y1 = 32767;
        box.x2 = box.y2 = -32768;
        any = FALSE;
        x0 = x;
        if (image) {
            int total = 0;

            for (i = 0; i < nglyph; i++)
                total += ppci[i]->metrics.characterWidth;
            backx = total < 0 ? x + total : x;
            backw = total < 0 ? -total : total;
            backy = y - FONTASCENT(pGC->font);
            backh = FONTASCENT(pGC->font) + FONTDESCENT(pGC->font);
            if (backw > 0 && backh > 0) {
                box.x1 = backx; box.y1 = backy; box.x2 = backx + backw; box.y2 = backy + backh;
                any = TRUE;
            }
        }
        for (i = 0; i < nglyph; i++) {
            CharInfoPtr pci = ppci[i];
            int w = GLYPHWIDTHPIXELS(pci), h = GLYPHHEIGHTPIXELS(pci);

            offs[i] = ~0u;
            if (w && h) {
                if (w > GLYPH_MAX || h > GLYPH_MAX)
                    return FALSE;
                offs[i] = glyphImage(pci, base);
                gx = x0 + pci->metrics.leftSideBearing;
                gy = y - pci->metrics.ascent;
                if (gx < box.x1) box.x1 = gx;
                if (gy < box.y1) box.y1 = gy;
                if (gx + w > box.x2) box.x2 = gx + w;
                if (gy + h > box.y2) box.y2 = gy + h;
                any = TRUE;
            }
            x0 += pci->metrics.characterWidth;
        }
        if (gen == atlas_gen)
            break;
    }
    if (!any)
        return TRUE;
    switch (RegionContainsRect(pGC->pCompositeClip, &box)) {
    case rgnOUT:
        return TRUE;            /* nothing of it is visible */
    case rgnIN:
        break;
    default:
        return FALSE;
    }
    if (!sgcSetTarget(pix))
        return FALSE;

    if (image && backw > 0 && backh > 0) {
        c[0] = (SGC_OP_SET_COLOR << 24) | (pGC->bgPixel & 0xff);
        sgcQueue(1, c);
        c[0] = SGC_OP_RECT << 24;
        c[1] = backx & 0xffff; c[2] = backy & 0xffff;
        c[3] = (backx + backw) & 0xffff; c[4] = (backy + backh) & 0xffff;
        sgcQueue(5, c);
    }
    c[0] = (SGC_OP_SET_COLOR << 24) | (pGC->fgPixel & 0xff);
    sgcQueue(1, c);
    x0 = x;
    for (i = 0; i < nglyph; i++) {
        CharInfoPtr pci = ppci[i];

        if (offs[i] != ~0u) {
            c[0] = (SGC_OP_BLIT << 24) | (1 << 16);     /* one step: any alpha draws the color */
            c[1] = SGC_POOL_START + offs[i];
            c[2] = (GLYPHHEIGHTPIXELS(pci) << 16) | GLYPHWIDTHPIXELS(pci);
            c[3] = GLYPHWIDTHPIXELS(pci);               /* stride of the alpha image */
            c[4] = (x0 + pci->metrics.leftSideBearing) & 0xffff;
            c[5] = (y - pci->metrics.ascent) & 0xffff;
            sgcQueue(6, c);
            glyphsBlitted++;
        }
        x0 += pci->metrics.characterWidth;
    }
    sgcFlush();
    exaMarkSync(pDraw->pScreen);
    return TRUE;
}

static void
sgcPolyGlyphBlt(DrawablePtr pDraw, GCPtr pGC, int x, int y, unsigned nglyph, CharInfoPtr *ppci,
                void *base)
{
    if (!sgcGlyphs(pDraw, pGC, x, y, nglyph, ppci, base, FALSE))
        ExaCheckPolyGlyphBlt(pDraw, pGC, x, y, nglyph, ppci, base);
}

static void
sgcImageGlyphBlt(DrawablePtr pDraw, GCPtr pGC, int x, int y, unsigned nglyph, CharInfoPtr *ppci,
                 void *base)
{
    if (!sgcGlyphs(pDraw, pGC, x, y, nglyph, ppci, base, TRUE))
        ExaCheckImageGlyphBlt(pDraw, pGC, x, y, nglyph, ppci, base);
}

static Bool
sgcCreateGC(GCPtr pGC)
{
    ScreenPtr pScreen = pGC->pScreen;
    Bool ret;

    pScreen->CreateGC = savedCreateGC;
    ret = (*pScreen->CreateGC) (pGC);
    pScreen->CreateGC = sgcCreateGC;
    if (ret && pGC->ops == &exaOps)
        pGC->ops = &sgcOps;
    return ret;
}

void
sgcTextInit(ScreenPtr pScreen)
{
    sgcOps = exaOps;
    sgcOps.PolyGlyphBlt = sgcPolyGlyphBlt;
    sgcOps.ImageGlyphBlt = sgcImageGlyphBlt;
    savedCreateGC = pScreen->CreateGC;
    pScreen->CreateGC = sgcCreateGC;
}

void
sgcTextStats(void)
{
    ErrorF("Xsgc: %lu glyphs went to the SGC (%lu images expanded)\n", glyphsBlitted, glyphsExpanded);
}
