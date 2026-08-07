/* SPDX-License-Identifier: MIT */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/XShm.h>

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>

#define TEST_WIDTH 257
#define TEST_HEIGHT 193
#define TEST_X 37
#define TEST_Y 41

static unsigned long pattern_pixel(int x, int y)
{
	static const unsigned long colors[4] = {
		0x00e12367UL,
		0x0019c4a7UL,
		0x007a35d1UL,
		0x00f29b0dUL,
	};
	unsigned int quadrant = (x >= TEST_WIDTH / 2) |
		((y >= TEST_HEIGHT / 2) << 1);

	return colors[quadrant];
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

int main(void)
{
	Display *display;
	Window root;
	Visual *visual;
	XShmSegmentInfo segment = { 0 };
	XImage *upload = NULL;
	XImage *download = NULL;
	unsigned long rgb_mask;
	uint64_t hash = UINT64_C(1469598103934665603);
	int screen;
	int depth;
	int x;
	int y;
	int mismatches = 0;
	Cursor cursor = None;

	display = XOpenDisplay(NULL);
	if (!display) {
		fprintf(stderr, "XOpenDisplay failed\n");
		return 1;
	}
	if (!XShmQueryExtension(display)) {
		fprintf(stderr, "MIT-SHM is unavailable\n");
		XCloseDisplay(display);
		return 1;
	}

	screen = DefaultScreen(display);
	root = RootWindow(display, screen);
	visual = DefaultVisual(display, screen);
	depth = DefaultDepth(display, screen);
	rgb_mask = visual->red_mask | visual->green_mask | visual->blue_mask;
	if (depth != 24 || rgb_mask != 0x00ffffffUL) {
		fprintf(stderr, "unexpected visual: depth=%d rgb-mask=0x%08lx\n",
			depth, rgb_mask);
		XCloseDisplay(display);
		return 1;
	}

	upload = XShmCreateImage(display, visual, depth, ZPixmap, NULL,
				 &segment, TEST_WIDTH, TEST_HEIGHT);
	if (!upload) {
		fprintf(stderr, "XShmCreateImage failed\n");
		XCloseDisplay(display);
		return 1;
	}
	segment.shmid = shmget(IPC_PRIVATE,
			       (size_t)upload->bytes_per_line * upload->height,
			       IPC_CREAT | 0600);
	if (segment.shmid < 0) {
		fprintf(stderr, "shmget failed: %s\n", strerror(errno));
		goto fail;
	}
	segment.shmaddr = shmat(segment.shmid, NULL, 0);
	if (segment.shmaddr == (char *)-1) {
		fprintf(stderr, "shmat failed: %s\n", strerror(errno));
		segment.shmaddr = NULL;
		goto fail;
	}
	segment.readOnly = False;
	upload->data = segment.shmaddr;
	if (!XShmAttach(display, &segment)) {
		fprintf(stderr, "XShmAttach failed\n");
		goto fail;
	}
	XSync(display, False);
	shmctl(segment.shmid, IPC_RMID, NULL);
	segment.shmid = -1;

	for (y = 0; y < TEST_HEIGHT; y++)
		for (x = 0; x < TEST_WIDTH; x++)
			XPutPixel(upload, x, y, pattern_pixel(x, y));

	if (!XShmPutImage(display, root, DefaultGC(display, screen), upload,
			  0, 0, TEST_X, TEST_Y, TEST_WIDTH, TEST_HEIGHT, False)) {
		fprintf(stderr, "XShmPutImage failed\n");
		goto fail_attached;
	}
	XSync(display, False);
	usleep(200000);
	download = XGetImage(display, root, TEST_X, TEST_Y,
			     TEST_WIDTH, TEST_HEIGHT, AllPlanes, ZPixmap);
	if (!download) {
		fprintf(stderr, "XGetImage failed\n");
		goto fail_attached;
	}

	for (y = 0; y < TEST_HEIGHT; y++) {
		for (x = 0; x < TEST_WIDTH; x++) {
			unsigned long expected = pattern_pixel(x, y) & rgb_mask;
			unsigned long actual = XGetPixel(download, x, y) & rgb_mask;

			hash = hash_pixel(hash, actual);
			if (actual != expected && mismatches++ < 8)
				fprintf(stderr,
					"mismatch at %d,%d: expected=%08lx actual=%08lx\n",
					x, y, expected, actual);
		}
	}
	if (mismatches) {
		fprintf(stderr, "FAIL: %d pixel mismatches, hash=%016" PRIx64 "\n",
			mismatches, hash);
		goto fail_attached;
	}

	/* Exercise the permanent software-cursor fallback without relying on a
	 * physical input device being attached to the isolated server. */
	cursor = XCreateFontCursor(display, XC_crosshair);
	XDefineCursor(display, root, cursor);
	XWarpPointer(display, None, root, 0, 0, 0, 0,
		     TEST_X + TEST_WIDTH + 20, TEST_Y + TEST_HEIGHT + 20);
	XSync(display, False);

	printf("PASS: MIT-SHM PutImage/XGetImage %dx%d at %d,%d hash=%016" PRIx64
	       " byte-order=%s bitmap-unit=%d bitmap-pad=%d\n",
	       TEST_WIDTH, TEST_HEIGHT, TEST_X, TEST_Y, hash,
	       ImageByteOrder(display) == MSBFirst ? "MSBFirst" : "LSBFirst",
	       BitmapUnit(display), BitmapPad(display));
	if (cursor != None)
		XFreeCursor(display, cursor);
	XDestroyImage(download);
	XShmDetach(display, &segment);
	upload->data = NULL;
	XDestroyImage(upload);
	shmdt(segment.shmaddr);
	XCloseDisplay(display);
	return 0;

fail_attached:
	if (download)
		XDestroyImage(download);
	XShmDetach(display, &segment);
fail:
	if (upload) {
		upload->data = NULL;
		XDestroyImage(upload);
	}
	if (segment.shmaddr)
		shmdt(segment.shmaddr);
	if (segment.shmid >= 0)
		shmctl(segment.shmid, IPC_RMID, NULL);
	XCloseDisplay(display);
	return 1;
}
