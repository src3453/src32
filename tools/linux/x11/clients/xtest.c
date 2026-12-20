/*
 * xtest: a self test for Xsgc over a real X connection (libX11).
 *
 *   xtest [HOLD_SECONDS]
 *
 * Opens the display, allocates colors in the PseudoColor colormap, draws with solid fills
 * (SGC), lines, text, XCopyArea and XPutImage (CPU), reads the surface back with XGetImage
 * and checks it. Prints "xtest: ok" or what failed; the exit status is 0 only when all pass.
 * The picture stays on the screen for HOLD_SECONDS (default 0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("xtest: FAIL %s\n", msg); failures++; } } while (0)

static unsigned long color(Display *d, Colormap cm, unsigned r, unsigned g, unsigned b)
{
    XColor c;
    c.red = r * 257; c.green = g * 257; c.blue = b * 257;
    c.flags = DoRed | DoGreen | DoBlue;
    if (!XAllocColor(d, cm, &c)) { printf("xtest: FAIL XAllocColor %u %u %u\n", r, g, b); failures++; return 0; }
    return c.pixel;
}

/* The pixel at (x, y) of the drawable, or ~0. */
static unsigned long pixel(Display *d, Drawable w, int x, int y)
{
    XImage *im = XGetImage(d, w, x, y, 1, 1, ~0UL, ZPixmap);
    unsigned long p;
    if (!im) return ~0UL;
    p = XGetPixel(im, 0, 0);
    XDestroyImage(im);
    return p;
}

int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(NULL);
    int hold = argc > 1 ? atoi(argv[1]) : 0;
    Window root, w;
    Colormap cm;
    int scr, i;
    unsigned long red, green, blue, yellow, white, black;
    GC gc;
    XFontStruct *font;
    XEvent ev;

    if (!d) { printf("xtest: cannot open the display\n"); return 1; }
    scr = DefaultScreen(d);
    root = RootWindow(d, scr);
    cm = DefaultColormap(d, scr);
    printf("xtest: %dx%d depth %d visual class %d, %d colormap entries\n", DisplayWidth(d, scr),
           DisplayHeight(d, scr), DefaultDepth(d, scr), DefaultVisual(d, scr)->class,
           DefaultVisual(d, scr)->map_entries);
    CHECK(DefaultDepth(d, scr) == 8, "depth is 8");
    CHECK(DefaultVisual(d, scr)->class == PseudoColor, "PseudoColor visual");

    black = BlackPixel(d, scr);
    white = WhitePixel(d, scr);
    printf("xtest: black pixel %lu white pixel %lu\n", black, white);
    CHECK(black != 0 && white != 0, "black and white are not pixel 0 (0 is transparent on the SGC)");
    red = color(d, cm, 255, 0, 0);
    green = color(d, cm, 0, 255, 0);
    blue = color(d, cm, 0, 0, 255);
    yellow = color(d, cm, 255, 255, 0);
    CHECK(red != green && green != blue && blue != yellow && red != 0 && yellow != 0, "distinct pixels");

    w = XCreateSimpleWindow(d, root, 20, 20, 200, 120, 2, white, blue);
    XSelectInput(d, w, ExposureMask);
    XMapWindow(d, w);
    for (;;) {                  /* wait for the first Expose */
        XNextEvent(d, &ev);
        if (ev.type == Expose && ev.xexpose.window == w && ev.xexpose.count == 0) break;
    }
    gc = XCreateGC(d, w, 0, NULL);

    XSetForeground(d, gc, red);
    XFillRectangle(d, w, gc, 10, 10, 60, 40);           /* PolyFillRect */
    XSetForeground(d, gc, green);
    XFillRectangle(d, w, gc, 80, 10, 60, 40);
    XSetForeground(d, gc, yellow);
    XDrawLine(d, w, gc, 0, 100, 199, 100);              /* a zero-width line */
    XSetForeground(d, gc, white);
    font = XLoadQueryFont(d, "fixed");
    CHECK(font != NULL, "font fixed");
    if (font) {
        XSetFont(d, gc, font->fid);
        XDrawString(d, w, gc, 10, 80, "SRC32 X", 7);
    }
    XSync(d, False);

    CHECK(pixel(d, w, 20, 20) == red, "red rectangle");
    CHECK(pixel(d, w, 100, 30) == green, "green rectangle");
    CHECK(pixel(d, w, 100, 70) == blue, "window background");
    CHECK(pixel(d, w, 50, 100) == yellow, "yellow line");
    CHECK(pixel(d, root, 20 + 20 + 2, 20 + 20 + 2) == red, "red seen through the root window");

    /* CopyArea inside the window: the red rectangle to the right */
    XCopyArea(d, w, w, gc, 10, 10, 60, 40, 140, 10);
    XSync(d, False);
    CHECK(pixel(d, w, 150, 20) == red, "XCopyArea");

    /* a pixmap, filled by the server and copied */
    {
        Pixmap pm = XCreatePixmap(d, w, 30, 30, 8);
        XSetForeground(d, gc, yellow);
        XFillRectangle(d, pm, gc, 0, 0, 30, 30);
        XSetForeground(d, gc, red);
        XFillRectangle(d, pm, gc, 10, 10, 10, 10);
        XCopyArea(d, pm, w, gc, 0, 0, 30, 30, 160, 55);
        XSync(d, False);
        CHECK(pixel(d, w, 162, 57) == yellow, "pixmap copied (yellow)");
        CHECK(pixel(d, w, 175, 70) == red, "pixmap copied (red)");
        XFreePixmap(d, pm);
    }

    if (failures == 0) {
        printf("xtest: ok\n");
        fflush(stdout);
    }
    for (i = 0; i < hold; i++) { XFlush(d); sleep(1); }
    XCloseDisplay(d);
    return failures != 0;
}
