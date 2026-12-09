#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include "marker.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return 1000.0 * ts.tv_sec + ts.tv_nsec / 1.0e6;
}
static int component(unsigned long v, unsigned long mask) {
    if (!mask)
        return 0;
    while (!(mask & 1)) {
        mask >>= 1;
        v >>= 1;
    }
    return (int)((v & mask) * 255 / mask);
}
int main(int argc, char **argv) {
    if (argc != 2) {
        fputs("usage: host-observe WESTON_XID\n", stderr);
        return 2;
    }
    Display *d = XOpenDisplay(NULL);
    if (!d)
        return 1;
    Window root = DefaultRootWindow(d), w = strtoul(argv[1], NULL, 0), child = None;
    int x, y, last = 0, pending = 0, prior = 0, sent = 0;
    XWindowAttributes attrs;
    if (!XGetWindowAttributes(d, w, &attrs) || attrs.map_state != IsViewable ||
        !XTranslateCoordinates(d, w, root, attrs.width / 2, attrs.height / 2, &x, &y, &child))
        return 1;

    int event_base, error_base, major, minor;
    if (!XTestQueryExtension(d, &event_base, &error_base, &major, &minor))
        return 1;

    KeyCode key = XKeysymToKeycode(d, XK_F8);
    if (!key)
        return 1;
    XRaiseWindow(d, w);
    XSetInputFocus(d, w, RevertToParent, CurrentTime);
    XSync(d, False);
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("OBSERVER host-x11-root point=%d,%d window=%#lx\n", x, y, w);
    struct timespec pause = {0, 1000000};
    double deadline = now_ms() + 90000;
    struct sample_cadence cadence = {0};
    while (now_ms() < deadline) {
        XImage *im = XGetImage(d, root, x, y, 1, 1, AllPlanes, ZPixmap);
        if (!im)
            return 1;
        unsigned long p = XGetPixel(im, 0, 0);
        int state = 0;
        int id = marker_decode(component(p, im->red_mask), component(p, im->green_mask),
                               component(p, im->blue_mask), &state);
        double t = now_ms();
        if (last)
            sample_tick(&cadence, t);
        XDestroyImage(im);
        if (id && id != last) {
            printf("VISIBLE %d %d %.3f\n", id, state, t);
            if (id == frame_count) {
                printf("SAMPLING %u %.3f %.3f\n", cadence.samples, sample_p95(&cadence),
                       cadence.longest);
                XCloseDisplay(d);
                return 0;
            }
            last = id;
            if (pending && state != prior)
                pending = 0;
            if (!pending && sent < max_inputs && id >= 12 + sent * 17 && id < frame_count - 5) {
                double start = now_ms();
                XTestFakeKeyEvent(d, key, True, CurrentTime);
                XTestFakeKeyEvent(d, key, False, CurrentTime);
                XFlush(d);
                ++sent;
                prior = state;
                pending = 1;
                printf("INPUT %d %d %.3f\n", sent, state ^ 1, start);
            }
        }
        nanosleep(&pause, NULL);
    }
    return 1;
}
