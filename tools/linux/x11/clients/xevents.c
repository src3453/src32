/*
 * xevents: prints the key, button and motion events of a window (a small xev) for SECONDS.
 *
 *   xevents [SECONDS]
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(NULL);
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    Window w;
    time_t end;

    if (!d) { printf("xevents: cannot open the display\n"); return 1; }
    w = XCreateSimpleWindow(d, RootWindow(d, 0), 0, 0, DisplayWidth(d, 0), DisplayHeight(d, 0), 0, 0,
                            WhitePixel(d, 0));
    XSelectInput(d, w, KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    XMapWindow(d, w);
    XSync(d, False);
    printf("xevents: ready\n");
    fflush(stdout);
    end = time(NULL) + secs;
    while (time(NULL) < end) {
        XEvent ev;

        while (XPending(d)) {
            XNextEvent(d, &ev);
            switch (ev.type) {
            case KeyPress:
            case KeyRelease: {
                KeySym k = XLookupKeysym(&ev.xkey, 0);
                printf("xevents: %s keycode %u keysym %s\n", ev.type == KeyPress ? "KeyPress" : "KeyRelease",
                       ev.xkey.keycode, k ? XKeysymToString(k) : "none");
                break;
            }
            case ButtonPress:
            case ButtonRelease:
                printf("xevents: %s button %u at %d,%d\n", ev.type == ButtonPress ? "ButtonPress" : "ButtonRelease",
                       ev.xbutton.button, ev.xbutton.x, ev.xbutton.y);
                break;
            case MotionNotify:
                printf("xevents: Motion %d,%d\n", ev.xmotion.x, ev.xmotion.y);
                break;
            }
            fflush(stdout);
        }
        usleep(20000);
    }
    XCloseDisplay(d);
    return 0;
}
