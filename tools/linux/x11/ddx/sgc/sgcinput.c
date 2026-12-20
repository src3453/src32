/* Xsgc input: evdev keyboard and mouse (the PeC devices of drivers/input/keyboard/cpt32_keys.c). */
#include "sgc.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include "inputstr.h"
#include "os.h"

/* The kernel's record: 32-bit time fields (musl's struct input_event would be bigger). */
struct evrec {
    CARD32 sec, usec;
    CARD16 type, code;
    INT32 value;
};

typedef struct {
    int fd;
    int dx, dy;                 /* relative motion since the last SYN */
    int wheel;
    unsigned buttons;
} SgcDev;

#define BITS_LONG (8 * sizeof(unsigned long))
#define TEST_BIT(a, b) ((a)[(b) / BITS_LONG] >> ((b) % BITS_LONG) & 1)

/* The first /dev/input/eventN that has KEY_A (keyboard) or REL_X and BTN_LEFT (mouse). */
static int
sgcOpenInput(Bool keyboard, const char *name)
{
    int i;

    if (name && *name)
        return open(name, O_RDONLY | O_NONBLOCK);
    for (i = 0; i < 32; i++) {
        char path[32];
        unsigned long ev[(EV_MAX + BITS_LONG) / BITS_LONG] = {0};
        unsigned long key[(KEY_MAX + BITS_LONG) / BITS_LONG] = {0};
        unsigned long rel[(REL_MAX + BITS_LONG) / BITS_LONG] = {0};
        int fd, ok;

        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key)), key);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel);
        if (keyboard)
            ok = TEST_BIT(ev, EV_KEY) && TEST_BIT(key, KEY_A);
        else
            ok = TEST_BIT(ev, EV_REL) && TEST_BIT(rel, REL_X) && TEST_BIT(key, BTN_LEFT);
        if (ok)
            return fd;
        close(fd);
    }
    return -1;
}

/* ---- keyboard ---- */

static void
sgcKeyboardRead(int fd, int ready, void *data)
{
    KdKeyboardInfo *ki = data;
    struct evrec ev[32];
    ssize_t n;

    while ((n = read(fd, ev, sizeof(ev))) > 0) {
        int i;

        for (i = 0; i < n / (int)sizeof(ev[0]); i++) {
            if (ev[i].type != EV_KEY || ev[i].value == 2)   /* 2: autorepeat, the server does it */
                continue;
            if (ev[i].code < 8 || ev[i].code > 247)
                continue;
            KdEnqueueKeyboardEvent(ki, ev[i].code + 8, ev[i].value == 0);
        }
    }
}

static Status
sgcKeyboardInit(KdKeyboardInfo *ki)
{
    SgcDev *d = calloc(1, sizeof(*d));

    if (!d)
        return BadAlloc;
    d->fd = -1;
    ki->driverPrivate = d;
    ki->minScanCode = KD_MIN_KEYCODE;
    ki->maxScanCode = KD_MAX_KEYCODE;
    free(ki->name);
    ki->name = strdup("CPT32 PeC keyboard");
    return Success;
}

static Status
sgcKeyboardEnable(KdKeyboardInfo *ki)
{
    SgcDev *d = ki->driverPrivate;

    d->fd = sgcOpenInput(TRUE, ki->path);
    if (d->fd < 0) {
        ErrorF("Xsgc: no keyboard (/dev/input/event*)\n");
        return BadMatch;
    }
    SetNotifyFd(d->fd, sgcKeyboardRead, X_NOTIFY_READ, ki);
    return Success;
}

static void
sgcKeyboardDisable(KdKeyboardInfo *ki)
{
    SgcDev *d = ki->driverPrivate;

    if (d && d->fd >= 0) {
        RemoveNotifyFd(d->fd);
        close(d->fd);
        d->fd = -1;
    }
}

static void
sgcKeyboardFini(KdKeyboardInfo *ki)
{
    free(ki->driverPrivate);
    ki->driverPrivate = NULL;
}

static void
sgcKeyboardLeds(KdKeyboardInfo *ki, int leds)
{
}

static void
sgcKeyboardBell(KdKeyboardInfo *ki, int volume, int frequency, int duration)
{
}

KdKeyboardDriver SgcKeyboardDriver = {
    "sgc",
    sgcKeyboardInit,
    sgcKeyboardEnable,
    sgcKeyboardLeds,
    sgcKeyboardBell,
    sgcKeyboardDisable,
    sgcKeyboardFini,
    NULL,
};

/* ---- mouse ---- */

static void
sgcPointerRead(int fd, int ready, void *data)
{
    KdPointerInfo *pi = data;
    SgcDev *d = pi->driverPrivate;
    struct evrec ev[32];
    ssize_t n;

    while ((n = read(fd, ev, sizeof(ev))) > 0) {
        int i;

        for (i = 0; i < n / (int)sizeof(ev[0]); i++) {
            unsigned bit = 0;

            switch (ev[i].type) {
            case EV_REL:
                if (ev[i].code == REL_X)
                    d->dx += ev[i].value;
                else if (ev[i].code == REL_Y)
                    d->dy += ev[i].value;
                else if (ev[i].code == REL_WHEEL)
                    d->wheel += ev[i].value;
                break;
            case EV_KEY:
                if (ev[i].code == BTN_LEFT)
                    bit = KD_BUTTON_1;
                else if (ev[i].code == BTN_MIDDLE)
                    bit = KD_BUTTON_2;
                else if (ev[i].code == BTN_RIGHT)
                    bit = KD_BUTTON_3;
                if (bit) {
                    if (ev[i].value)
                        d->buttons |= bit;
                    else
                        d->buttons &= ~bit;
                    /* a button changes the state even without motion */
                    KdEnqueuePointerEvent(pi, KD_MOUSE_DELTA | d->buttons, d->dx, d->dy, 0);
                    d->dx = d->dy = 0;
                }
                break;
            case EV_SYN:
                if (d->dx || d->dy)
                    KdEnqueuePointerEvent(pi, KD_MOUSE_DELTA | d->buttons, d->dx, d->dy, 0);
                if (d->wheel) {
                    unsigned w = d->wheel > 0 ? KD_BUTTON_4 : KD_BUTTON_5;

                    KdEnqueuePointerEvent(pi, KD_MOUSE_DELTA | d->buttons | w, 0, 0, 0);
                    KdEnqueuePointerEvent(pi, KD_MOUSE_DELTA | d->buttons, 0, 0, 0);
                }
                d->dx = d->dy = d->wheel = 0;
                break;
            }
        }
    }
}

static Status
sgcPointerInit(KdPointerInfo *pi)
{
    SgcDev *d = calloc(1, sizeof(*d));

    if (!d)
        return BadAlloc;
    d->fd = -1;
    pi->driverPrivate = d;
    pi->nAxes = 2;
    pi->nButtons = 5;
    free(pi->name);
    pi->name = strdup("CPT32 PeC mouse");
    return Success;
}

static Status
sgcPointerEnable(KdPointerInfo *pi)
{
    SgcDev *d = pi->driverPrivate;

    d->fd = sgcOpenInput(FALSE, pi->path);
    if (d->fd < 0) {
        ErrorF("Xsgc: no mouse (/dev/input/event*)\n");
        return BadMatch;
    }
    SetNotifyFd(d->fd, sgcPointerRead, X_NOTIFY_READ, pi);
    return Success;
}

static void
sgcPointerDisable(KdPointerInfo *pi)
{
    SgcDev *d = pi->driverPrivate;

    if (d && d->fd >= 0) {
        RemoveNotifyFd(d->fd);
        close(d->fd);
        d->fd = -1;
    }
}

static void
sgcPointerFini(KdPointerInfo *pi)
{
    free(pi->driverPrivate);
    pi->driverPrivate = NULL;
}

KdPointerDriver SgcPointerDriver = {
    "sgc",
    sgcPointerInit,
    sgcPointerEnable,
    sgcPointerDisable,
    sgcPointerFini,
    NULL,
};
