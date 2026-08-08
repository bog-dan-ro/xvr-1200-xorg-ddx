/* SPDX-License-Identifier: MIT */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define COMMON_X 31
#define COMMON_Y 37
#define COMMON_WIDTH 127
#define COMMON_HEIGHT 91

static int last_x_error;

static int record_x_error(Display *display, XErrorEvent *event)
{
	(void)display;
	last_x_error = event->error_code;
	return 0;
}

static unsigned long pattern_pixel(int x, int y, unsigned int salt)
{
	static const unsigned long colors[] = {
		0x00e12367UL,
		0x0019c4a7UL,
		0x007a35d1UL,
		0x00f29b0dUL,
		0x003fc976UL,
	};

	return colors[((unsigned)x / 7 + (unsigned)y / 5 + salt) %
		(sizeof(colors) / sizeof(colors[0]))];
}

static uint64_t hash_pixel(uint64_t hash, unsigned long pixel)
{
	int i;

	for (i = 0; i < 4; i++) {
		hash ^= (pixel >> (i * 8)) & 0xff;
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

static Bool root_geometry(Display *display, Window root,
			  unsigned int *width, unsigned int *height)
{
	Window returned_root;
	int x;
	int y;
	unsigned int border;
	unsigned int depth;

	return XGetGeometry(display, root, &returned_root, &x, &y, width, height,
			    &border, &depth);
}

static int upload_pattern(Display *display, Window root, Visual *visual,
			  int depth, int x, int y, int width, int height,
			  unsigned int salt)
{
	XImage *image;
	GC gc;
	int row;
	int column;

	image = XCreateImage(display, visual, depth, ZPixmap, 0, NULL,
			     width, height, BitmapPad(display), 0);
	if (!image)
		return 0;
	image->data = calloc((size_t)image->bytes_per_line, image->height);
	if (!image->data) {
		XDestroyImage(image);
		return 0;
	}
	for (row = 0; row < height; row++)
		for (column = 0; column < width; column++)
			XPutPixel(image, column, row,
				  pattern_pixel(column, row, salt));

	gc = XCreateGC(display, root, 0, NULL);
	if (!gc) {
		XDestroyImage(image);
		return 0;
	}
	XPutImage(display, root, gc, image, 0, 0, x, y, width, height);
	XFreeGC(display, gc);
	XDestroyImage(image);
	XSync(display, False);
	return 1;
}

static int verify_pattern(Display *display, Window root, Visual *visual,
			  int x, int y, int width, int height,
			  unsigned int salt, uint64_t *result_hash)
{
	XImage *image;
	unsigned long rgb_mask = visual->red_mask | visual->green_mask |
		visual->blue_mask;
	uint64_t hash = UINT64_C(1469598103934665603);
	int row;
	int column;
	int mismatches = 0;

	image = XGetImage(display, root, x, y, width, height, AllPlanes, ZPixmap);
	if (!image)
		return 0;
	for (row = 0; row < height; row++) {
		for (column = 0; column < width; column++) {
			unsigned long actual = XGetPixel(image, column, row) & rgb_mask;
			unsigned long expected = pattern_pixel(column, row, salt) &
				rgb_mask;

			hash = hash_pixel(hash, actual);
			if (actual != expected && mismatches++ < 8)
				fprintf(stderr,
					"mismatch at root %d,%d: expected=%08lx "
					"actual=%08lx\n",
					x + column, y + row, expected, actual);
		}
	}
	XDestroyImage(image);
	if (result_hash)
		*result_hash = hash;
	return mismatches == 0;
}

static int set_screen_size(Display *display, Window root, int width, int height,
			   int mm_width, int mm_height)
{
	last_x_error = 0;
	XRRSetScreenSize(display, root, width, height, mm_width, mm_height);
	XSync(display, False);
	return last_x_error;
}

int main(void)
{
	Display *display;
	Window root;
	Visual *visual;
	XRRScreenResources *resources = NULL;
	unsigned int original_width;
	unsigned int original_height;
	unsigned int actual_width;
	unsigned int actual_height;
	uint64_t common_hash;
	int screen;
	int depth;
	int min_width;
	int min_height;
	int max_width;
	int max_height;
	int grown_width;
	int grown_height;
	int original_mm_width;
	int original_mm_height;
	int grown_mm_width;
	int grown_mm_height;
	int active_right = 0;
	int active_bottom = 0;
	int expanded_x;
	int expanded_y;
	int expanded_width;
	int expanded_height;
	int invalid_checked = 0;
	int resized = 0;
	int result = 1;
	int i;

	display = XOpenDisplay(NULL);
	if (!display) {
		fprintf(stderr, "XOpenDisplay failed\n");
		return 1;
	}
	XSetErrorHandler(record_x_error);
	screen = DefaultScreen(display);
	root = RootWindow(display, screen);
	visual = DefaultVisual(display, screen);
	depth = DefaultDepth(display, screen);
	if (depth != 24 ||
	    !root_geometry(display, root, &original_width, &original_height)) {
		fprintf(stderr, "unexpected root drawable\n");
		goto out;
	}
	original_mm_width = DisplayWidthMM(display, screen);
	original_mm_height = DisplayHeightMM(display, screen);
	if (!XRRGetScreenSizeRange(display, root, &min_width, &min_height,
				   &max_width, &max_height)) {
		fprintf(stderr, "XRRGetScreenSizeRange failed\n");
		goto out;
	}

	grown_width = original_width < (unsigned)max_width ?
		(int)original_width + 128 : (int)original_width;
	grown_height = original_height < (unsigned)max_height ?
		(int)original_height + 64 : (int)original_height;
	if (grown_width > max_width)
		grown_width = max_width;
	if (grown_height > max_height)
		grown_height = max_height;
	if (grown_width == (int)original_width &&
	    grown_height == (int)original_height) {
		fprintf(stderr, "no larger RandR framebuffer is available\n");
		goto out;
	}

	if (!upload_pattern(display, root, visual, depth, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 1) ||
	    !verify_pattern(display, root, visual, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 1,
			    &common_hash)) {
		fprintf(stderr, "initial common-area pattern failed\n");
		goto out;
	}

	grown_mm_width = original_mm_width > 0 ?
		(int)((int64_t)original_mm_width * grown_width / original_width) :
		grown_width;
	grown_mm_height = original_mm_height > 0 ?
		(int)((int64_t)original_mm_height * grown_height / original_height) :
		grown_height;
	if (set_screen_size(display, root, grown_width, grown_height,
			    grown_mm_width, grown_mm_height)) {
		fprintf(stderr, "grow request failed with X error %d\n", last_x_error);
		goto out;
	}
	resized = 1;
	if (!root_geometry(display, root, &actual_width, &actual_height) ||
	    actual_width != (unsigned)grown_width ||
	    actual_height != (unsigned)grown_height) {
		fprintf(stderr, "grow geometry is %ux%u, expected %dx%d\n",
			actual_width, actual_height, grown_width, grown_height);
		goto out;
	}
	/* Xorg clears/repaints the root on resize; verify the new binding itself. */
	if (!upload_pattern(display, root, visual, depth, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 2) ||
	    !verify_pattern(display, root, visual, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 2, &common_hash)) {
		fprintf(stderr, "grown common-area pattern failed\n");
		goto out;
	}

	if (grown_width > (int)original_width) {
		expanded_x = original_width + 1;
		expanded_y = 17;
		expanded_width = grown_width - expanded_x;
		expanded_height = 47;
	} else {
		expanded_x = 17;
		expanded_y = original_height + 1;
		expanded_width = 79;
		expanded_height = grown_height - expanded_y;
	}
	if (expanded_width > 79)
		expanded_width = 79;
	if (expanded_height > 47)
		expanded_height = 47;
	if (expanded_width <= 0 || expanded_height <= 0 ||
	    !upload_pattern(display, root, visual, depth, expanded_x, expanded_y,
			    expanded_width, expanded_height, 3) ||
	    !verify_pattern(display, root, visual, expanded_x, expanded_y,
			    expanded_width, expanded_height, 3, NULL)) {
		fprintf(stderr, "expanded-area pattern failed\n");
		goto out;
	}

	if (set_screen_size(display, root, original_width, original_height,
			    original_mm_width, original_mm_height)) {
		fprintf(stderr, "restore request failed with X error %d\n",
			last_x_error);
		goto out;
	}
	resized = 0;
	if (!root_geometry(display, root, &actual_width, &actual_height) ||
	    actual_width != original_width || actual_height != original_height) {
		fprintf(stderr, "original framebuffer was not restored correctly\n");
		goto out;
	}
	if (!upload_pattern(display, root, visual, depth, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 4) ||
	    !verify_pattern(display, root, visual, COMMON_X, COMMON_Y,
			    COMMON_WIDTH, COMMON_HEIGHT, 4, &common_hash)) {
		fprintf(stderr, "restored common-area pattern failed\n");
		goto out;
	}

	resources = XRRGetScreenResourcesCurrent(display, root);
	if (!resources) {
		fprintf(stderr, "XRRGetScreenResourcesCurrent failed\n");
		goto out;
	}
	for (i = 0; i < resources->ncrtc; i++) {
		XRRCrtcInfo *crtc = XRRGetCrtcInfo(display, resources,
						resources->crtcs[i]);

		if (!crtc)
			continue;
		if (crtc->mode != None) {
			if (crtc->x + (int)crtc->width > active_right)
				active_right = crtc->x + crtc->width;
			if (crtc->y + (int)crtc->height > active_bottom)
				active_bottom = crtc->y + crtc->height;
		}
		XRRFreeCrtcInfo(crtc);
	}
	if (active_right > min_width && active_right <= (int)original_width) {
		int invalid_width = active_right - 1;

		invalid_checked = 1;
		if (!set_screen_size(display, root, invalid_width, original_height,
				     original_mm_width, original_mm_height)) {
			fprintf(stderr, "undersized framebuffer was accepted\n");
			resized = 1;
			goto out;
		}
		if (!root_geometry(display, root, &actual_width, &actual_height) ||
		    actual_width != original_width || actual_height != original_height) {
			fprintf(stderr, "failed resize changed root geometry\n");
			goto out;
		}
	}

	printf("RESULT PASS original=%ux%u grown=%dx%d max=%dx%d "
	       "active=%dx%d invalid-shrink=%s common-hash=%016" PRIx64 "\n",
	       original_width, original_height, grown_width, grown_height,
	       max_width, max_height, active_right, active_bottom,
	       invalid_checked ? "rejected" : "not-applicable",
	       common_hash);
	result = 0;

out:
	if (resized)
		set_screen_size(display, root, original_width, original_height,
				original_mm_width, original_mm_height);
	if (resources)
		XRRFreeScreenResources(resources);
	XCloseDisplay(display);
	return result;
}
