/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <xcb/dri3.h>
#include <xcb/xcb.h>

#define TEST_WIDTH 257
#define TEST_HEIGHT 129

static uint32_t pattern(uint32_t x, uint32_t y, uint32_t salt)
{
	return 0x6d000000U ^ (x * 0x00010101U) ^ (y * 0x00030b11U) ^ salt;
}

static int fill_bo(struct wildcat_bo *bo, uint32_t salt)
{
	uint32_t x;
	uint32_t y;
	int ret;

	ret = wildcat_bo_cpu_begin(bo, true);
	if (ret)
		return ret;
	for (y = 0; y < bo->height; ++y) {
		uint32_t *row = (uint32_t *)((uint8_t *)bo->map +
					    (size_t)y * bo->pitch);

		for (x = 0; x < bo->width; ++x)
			row[x] = pattern(x, y, salt);
	}
	return wildcat_bo_cpu_end(bo, true);
}

static int check_bo(struct wildcat_bo *bo, uint32_t salt)
{
	uint32_t x;
	uint32_t y;
	int ret;

	ret = wildcat_bo_cpu_begin(bo, false);
	if (ret)
		return ret;
	for (y = 0; y < bo->height; ++y) {
		const uint32_t *row = (const uint32_t *)((const uint8_t *)bo->map +
							  (size_t)y * bo->pitch);

		for (x = 0; x < bo->width; ++x) {
			if (row[x] != pattern(x, y, salt)) {
				wildcat_bo_cpu_end(bo, false);
				return -EIO;
			}
		}
	}
	return wildcat_bo_cpu_end(bo, false);
}

static int check_drawable(xcb_connection_t *connection,
			  xcb_drawable_t drawable, uint32_t salt)
{
	xcb_generic_error_t *error = NULL;
	xcb_get_image_reply_t *reply;
	const uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	int length;

	reply = xcb_get_image_reply(connection,
		xcb_get_image(connection, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable,
			      0, 0, TEST_WIDTH, TEST_HEIGHT, UINT32_MAX),
		&error);
	if (!reply || error) {
		free(error);
		free(reply);
		return -EIO;
	}
	length = xcb_get_image_data_length(reply);
	if (length < TEST_WIDTH * TEST_HEIGHT * 4) {
		free(reply);
		return -EIO;
	}
	pixels = (const uint32_t *)xcb_get_image_data(reply);
	for (y = 0; y < TEST_HEIGHT; ++y) {
		for (x = 0; x < TEST_WIDTH; ++x) {
			if (pixels[(size_t)y * TEST_WIDTH + x] !=
			    pattern(x, y, salt)) {
				free(reply);
				return -EIO;
			}
		}
	}
	free(reply);
	return 0;
}

static xcb_screen_t *connection_screen(xcb_connection_t *connection,
				       int screen_number)
{
	xcb_screen_iterator_t iterator =
		xcb_setup_roots_iterator(xcb_get_setup(connection));

	while (screen_number-- > 0)
		xcb_screen_next(&iterator);
	return iterator.data;
}

int main(int argc, char **argv)
{
	const char *node = "/dev/dri/card0";
	int expect_open = 0;
	struct wildcat_device source_dev = { .fd = -1 };
	struct wildcat_device returned_dev = { .fd = -1 };
	struct wildcat_bo source = { 0 };
	struct wildcat_bo returned = { 0 };
	xcb_connection_t *connection = NULL;
	xcb_screen_t *screen;
	xcb_query_extension_reply_t const *extension;
	xcb_dri3_query_version_reply_t *version = NULL;
	xcb_dri3_buffer_from_pixmap_reply_t *buffer_reply = NULL;
	xcb_generic_error_t *error = NULL;
	xcb_pixmap_t pixmap;
	xcb_window_t window;
	xcb_gcontext_t gc;
	uint32_t window_values[1];
	int source_prime_fd = -1;
	int returned_prime_fd = -1;
	int screen_number;
	int i;
	int ret = -EIO;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--expect-open"))
			expect_open = 1;
		else
			node = argv[i];
	}

	connection = xcb_connect(NULL, &screen_number);
	if (!connection || xcb_connection_has_error(connection))
		goto out;
	screen = connection_screen(connection, screen_number);
	if (!screen || screen->root_depth != 24)
		goto out;
	extension = xcb_get_extension_data(connection, &xcb_dri3_id);
	if (!extension || !extension->present)
		goto out;
	version = xcb_dri3_query_version_reply(connection,
		xcb_dri3_query_version(connection, 1, 4), &error);
	if (!version || error || version->major_version != 1 ||
	    version->minor_version != 0)
		goto out;
	free(version);
	version = NULL;

	/* Check the configured DRI3 device-open policy as well as pixmap I/O. */
	{
		xcb_dri3_open_reply_t *open_reply;
		int open_fd = -1;

		open_reply = xcb_dri3_open_reply(connection,
			xcb_dri3_open(connection, screen->root, XCB_NONE), &error);
		if (expect_open) {
			if (!open_reply || error || open_reply->nfd != 1) {
				free(open_reply);
				goto out;
			}
			open_fd = xcb_dri3_open_reply_fds(connection, open_reply)[0];
			if (open_fd < 0) {
				free(open_reply);
				goto out;
			}
			close(open_fd);
		} else if (open_reply || !error) {
			free(open_reply);
			goto out;
		}
		free(open_reply);
		free(error);
		error = NULL;
	}

	ret = wildcat_device_open(&source_dev, node);
	if (ret)
		goto out;
	ret = wildcat_bo_create_dumb(&source_dev, &source, TEST_WIDTH,
				      TEST_HEIGHT, 32);
	if (ret)
		goto out;
	ret = wildcat_bo_map(&source_dev, &source);
	if (ret)
		goto out;
	ret = fill_bo(&source, 0x12345678U);
	if (ret)
		goto out;
	ret = wildcat_bo_export_prime(&source_dev, &source, &source_prime_fd);
	if (ret)
		goto out;
	if (source.size > UINT32_MAX || source.pitch > UINT16_MAX) {
		ret = -EOVERFLOW;
		goto out;
	}
	/* Every remaining success condition is an X11/DRI3 round trip. */
	ret = -EIO;

	pixmap = xcb_generate_id(connection);
	{
		xcb_void_cookie_t cookie = xcb_dri3_pixmap_from_buffer_checked(
			connection, pixmap, screen->root, source.size,
			TEST_WIDTH, TEST_HEIGHT, source.pitch, 24, 32,
			source_prime_fd);

		xcb_flush(connection);
		error = xcb_request_check(connection, cookie);
	}
	close(source_prime_fd);
	source_prime_fd = -1;
	if (error) {
		fprintf(stderr,
			"PixmapFromBuffer failed: error=%u major=%u minor=%u\n",
			error->error_code, error->major_code, error->minor_code);
		goto out;
	}

	window = xcb_generate_id(connection);
	window_values[0] = screen->black_pixel;
	xcb_create_window(connection, 24, window, screen->root, 32, 32,
			  TEST_WIDTH, TEST_HEIGHT, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
			  screen->root_visual, XCB_CW_BACK_PIXEL, window_values);
	gc = xcb_generate_id(connection);
	xcb_create_gc(connection, gc, window, 0, NULL);
	xcb_map_window(connection, window);
	xcb_copy_area(connection, pixmap, window, gc, 0, 0, 0, 0,
		      TEST_WIDTH, TEST_HEIGHT);
	ret = check_drawable(connection, pixmap, 0x12345678U);
	if (ret)
		goto out;
	ret = check_drawable(connection, window, 0x12345678U);
	if (ret)
		goto out;

	buffer_reply = xcb_dri3_buffer_from_pixmap_reply(connection,
		xcb_dri3_buffer_from_pixmap(connection, pixmap), &error);
	if (!buffer_reply || error || buffer_reply->nfd != 1 ||
	    buffer_reply->width != TEST_WIDTH ||
	    buffer_reply->height != TEST_HEIGHT || buffer_reply->depth != 24 ||
	    buffer_reply->bpp != 32 || buffer_reply->stride < TEST_WIDTH * 4 ||
	    buffer_reply->size < (uint32_t)buffer_reply->stride * TEST_HEIGHT) {
		if (error)
			fprintf(stderr,
				"BufferFromPixmap failed: error=%u major=%u minor=%u\n",
				error->error_code, error->major_code,
				error->minor_code);
		goto out;
	}
	returned_prime_fd =
		xcb_dri3_buffer_from_pixmap_reply_fds(connection, buffer_reply)[0];
	ret = wildcat_device_open(&returned_dev, node);
	if (ret)
		goto out;
	ret = wildcat_bo_import_prime(&returned_dev, &returned,
				      returned_prime_fd, TEST_WIDTH, TEST_HEIGHT, 32,
				      wildcat_format_host_xrgb8888(),
				      buffer_reply->stride, buffer_reply->size);
	if (ret)
		goto out;
	ret = wildcat_bo_map(&returned_dev, &returned);
	if (ret)
		goto out;
	close(returned_prime_fd);
	returned_prime_fd = -1;
	free(buffer_reply);
	buffer_reply = NULL;
	ret = check_bo(&returned, 0x12345678U);
	if (ret)
		goto out;
	ret = fill_bo(&returned, 0x89abcdefU);
	if (ret)
		goto out;

	ret = check_drawable(connection, pixmap, 0x89abcdefU);
	if (ret)
		goto out;
	xcb_copy_area(connection, pixmap, window, gc, 0, 0, 0, 0,
		      TEST_WIDTH, TEST_HEIGHT);
	ret = check_drawable(connection, window, 0x89abcdefU);
	if (ret)
		goto out;

	xcb_free_pixmap(connection, pixmap);
	xcb_free_gc(connection, gc);
	xcb_destroy_window(connection, window);
	{
		xcb_get_input_focus_reply_t *roundtrip =
			xcb_get_input_focus_reply(connection,
				xcb_get_input_focus(connection), NULL);

		free(roundtrip);
	}
	ret = 0;

out:
	if (source_prime_fd >= 0)
		close(source_prime_fd);
	if (returned_prime_fd >= 0)
		close(returned_prime_fd);
	free(error);
	free(version);
	free(buffer_reply);
	if (connection)
		xcb_disconnect(connection);
	wildcat_bo_destroy(&returned_dev, &returned);
	wildcat_bo_destroy(&source_dev, &source);
	wildcat_device_close(&returned_dev);
	wildcat_device_close(&source_dev);
	if (ret) {
		fprintf(stderr, "DRI3 PRIME pixmap test failed: %s (%d)\n",
			strerror(-ret), ret);
		return EXIT_FAILURE;
	}
	printf("PASS: DRI3 PRIME pixmap import/export, XGetImage, display, "
	       "bidirectional coherence, device-open=%s\n",
	       expect_open ? "enabled" : "gated");
	return EXIT_SUCCESS;
}
