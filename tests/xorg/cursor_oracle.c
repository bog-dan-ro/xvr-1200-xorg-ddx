/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L

#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CURSOR_SIZE 32
#define OVERSIZE 64
#define RAPID_MOVES 1000

static int x_error;

static int handle_x_error(Display *display, XErrorEvent *event)
{
	char text[256];

	XGetErrorText(display, event->error_code, text, sizeof(text));
	fprintf(stderr, "X error: %s (request=%u minor=%u resource=0x%lx)\n",
		text, event->request_code, event->minor_code,
		event->resourceid);
	x_error = 1;
	return 0;
}

static uint64_t monotonic_ns(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t image_hash(XImage *image)
{
	const unsigned char *bytes = (const unsigned char *)image->data;
	size_t count = (size_t)image->bytes_per_line * image->height;
	uint64_t hash = UINT64_C(1469598103934665603);
	size_t i;

	for (i = 0; i < count; i++) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

static uint64_t window_hash(Display *display, Window window,
			    unsigned int width, unsigned int height)
{
	XImage *image = XGetImage(display, window, 0, 0, width, height,
				 AllPlanes, ZPixmap);
	uint64_t hash;

	if (!image)
		return 0;
	hash = image_hash(image);
	XDestroyImage(image);
	return hash;
}

static Cursor make_cursor(Display *display, const char *name, int size)
{
	XcursorImage *image = XcursorImageCreate(size, size);
	Cursor cursor;
	int x;
	int y;

	if (!image)
		return None;
	image->xhot = size / 3;
	image->yhot = size / 4;
	memset(image->pixels, 0, (size_t)size * size * sizeof(*image->pixels));

	for (y = 0; y < size; y++) {
		for (x = 0; x < size; x++) {
			XcursorPixel pixel;

			if (!strcmp(name, "transparent")) {
				/* Non-zero alpha keeps this an ARGB cursor in Xorg, but
				 * remains transparent at the kernel's alpha<0x80 gate. */
				pixel = (x == 1 && y == 1) ? 0x01010203U : 0;
			} else if (!strcmp(name, "one-colour")) {
				pixel = (x >= y - 1 && x <= y + 1) ?
					0xff102030U : 0;
			} else if (!strcmp(name, "two-colour")) {
				if (x == y || x + y == size - 1)
					pixel = x < size / 2 ? 0xffffffffU :
						0xff000000U;
				else
					pixel = 0;
			} else {
				uint32_t alpha = ((x + y) & 3) ? 0xffU : 0x40U;
				uint32_t red = (uint32_t)(x * 255 / (size - 1));
				uint32_t green = (uint32_t)(y * 255 / (size - 1));
				uint32_t blue = (uint32_t)((x * 29 + y * 53) & 0xff);

				pixel = alpha << 24 | red << 16 | green << 8 | blue;
			}
			image->pixels[(size_t)y * size + x] = pixel;
		}
	}
	cursor = XcursorImageLoadCursor(display, image);
	XcursorImageDestroy(image);
	return cursor;
}

static int exercise_shape(Display *display, Window window, Cursor cursor,
			  const char *name, int size, uint64_t expected_hash)
{
	int i;
	uint64_t hash;

	XDefineCursor(display, window, cursor);
	XSync(display, False);
	for (i = 0; i < 16; i++) {
		XWarpPointer(display, None, window, 0, 0, 0, 0,
			     40 + (i * 37) % 700, 40 + (i * 61) % 440);
		XSync(display, False);
	}
	hash = window_hash(display, window, 800, 520);
	printf("CASE name=%s size=%d warps=16 pixels=%016" PRIx64 "\n",
		name, size, hash);
	return !x_error && hash == expected_hash;
}

int main(void)
{
	static const char *const names[] = {
		"transparent", "one-colour", "two-colour", "complex",
	};
	Display *display = XOpenDisplay(NULL);
	int screen;
	Window root;
	Window window;
	GC gc;
	Cursor cursors[4] = { None, None, None, None };
	Cursor oversized = None;
	unsigned int best_width = OVERSIZE;
	unsigned int best_height = OVERSIZE;
	uint64_t baseline_hash;
	uint64_t start;
	uint64_t elapsed;
	int ok = 1;
	int i;

	if (!display) {
		fprintf(stderr, "cannot open DISPLAY\n");
		return 2;
	}
	XSetErrorHandler(handle_x_error);
	screen = DefaultScreen(display);
	root = RootWindow(display, screen);
	window = XCreateSimpleWindow(display, root, 32, 32, 800, 520, 0,
				   BlackPixel(display, screen),
				   BlackPixel(display, screen));
	gc = XCreateGC(display, window, 0, NULL);
	XMapRaised(display, window);
	XSetForeground(display, gc, 0x17395b);
	XFillRectangle(display, window, gc, 0, 0, 800, 520);
	XSetForeground(display, gc, 0xc4712d);
	for (i = 0; i < 520; i += 31)
		XDrawLine(display, window, gc, 0, i, 799, 519 - i);
	XSync(display, False);
	baseline_hash = window_hash(display, window, 800, 520);
	if (!baseline_hash)
		ok = 0;

	if (!XQueryBestCursor(display, window, OVERSIZE, OVERSIZE,
			      &best_width, &best_height))
		ok = 0;
	printf("CAP requested=%dx%d best=%ux%u\n", OVERSIZE, OVERSIZE,
		best_width, best_height);

	for (i = 0; i < 4; i++) {
		cursors[i] = make_cursor(display, names[i], CURSOR_SIZE);
		if (cursors[i] == None ||
		    !exercise_shape(display, window, cursors[i], names[i],
				    CURSOR_SIZE, baseline_hash))
			ok = 0;
	}

	oversized = make_cursor(display, "complex", OVERSIZE);
	if (oversized == None ||
	    !exercise_shape(display, window, oversized, "oversized-complex",
			    OVERSIZE, baseline_hash))
		ok = 0;

	XDefineCursor(display, window, cursors[2]);
	XSync(display, False);
	start = monotonic_ns();
	for (i = 0; i < RAPID_MOVES; i++) {
		XWarpPointer(display, None, window, 0, 0, 0, 0,
			     8 + (i * 97) % 784, 8 + (i * 193) % 504);
		XSync(display, False);
	}
	elapsed = monotonic_ns() - start;
	printf("BENCH moves=%d elapsed_ns=%" PRIu64 " moves_per_s=%.3f\n",
		RAPID_MOVES, elapsed,
		elapsed ? (double)RAPID_MOVES * 1000000000.0 / elapsed : 0.0);
	if (!elapsed || x_error ||
	    window_hash(display, window, 800, 520) != baseline_hash)
		ok = 0;

	XUndefineCursor(display, window);
	for (i = 0; i < 4; i++)
		if (cursors[i] != None)
			XFreeCursor(display, cursors[i]);
	if (oversized != None)
		XFreeCursor(display, oversized);
	XFreeGC(display, gc);
	XDestroyWindow(display, window);
	XSync(display, False);
	XCloseDisplay(display);

	printf("RESULT %s baseline=%016" PRIx64 "\n",
		ok ? "PASS" : "FAIL", baseline_hash);
	return ok ? 0 : 1;
}
