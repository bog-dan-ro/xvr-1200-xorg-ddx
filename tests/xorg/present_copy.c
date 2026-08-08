/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <xcb/present.h>
#include <xcb/xcb.h>

#define TEST_WIDTH 257
#define TEST_HEIGHT 129
#define EVENT_TIMEOUT_MS 5000
#define FLIP_CYCLES 8

struct completion {
	uint64_t ust;
	uint64_t msc;
	uint8_t mode;
};

static uint32_t pattern(uint32_t x, uint32_t y, uint32_t salt)
{
	return ((x * 0x00010101U) ^ (y * 0x00030b11U) ^ salt) &
		0x00ffffffU;
}

static int64_t monotonic_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return -1;
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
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

static int request_ok(xcb_connection_t *connection, xcb_void_cookie_t cookie,
		      const char *name)
{
	xcb_generic_error_t *error = xcb_request_check(connection, cookie);

	if (!error)
		return 0;
	fprintf(stderr, "%s failed: error=%u major=%u minor=%u\n",
		name, error->error_code, error->major_code, error->minor_code);
	free(error);
	return -EIO;
}

static int roundtrip(xcb_connection_t *connection)
{
	xcb_generic_error_t *error = NULL;
	xcb_get_input_focus_reply_t *reply = xcb_get_input_focus_reply(connection,
		xcb_get_input_focus(connection), &error);
	int ret = reply && !error ? 0 : -EIO;

	free(reply);
	free(error);
	return ret;
}

static int fill_pattern(xcb_connection_t *connection, xcb_pixmap_t pixmap,
			uint16_t width, uint16_t height, uint32_t salt)
{
	size_t size = (size_t)width * height * 4;
	uint32_t *pixels = malloc(size);
	xcb_gcontext_t gc;
	uint32_t x;
	uint32_t y;
	int ret;

	if (!pixels)
		return -ENOMEM;
	for (y = 0; y < height; ++y) {
		for (x = 0; x < width; ++x)
			pixels[(size_t)y * width + x] = pattern(x, y, salt);
	}
	gc = xcb_generate_id(connection);
	xcb_create_gc(connection, gc, pixmap, 0, NULL);
	ret = request_ok(connection,
		xcb_put_image_checked(connection, XCB_IMAGE_FORMAT_Z_PIXMAP,
			pixmap, gc, width, height, 0, 0, 0, 24, size,
			(const uint8_t *)pixels),
		"PutImage");
	xcb_free_gc(connection, gc);
	free(pixels);
	return ret;
}

static int fill_solid(xcb_connection_t *connection, xcb_pixmap_t pixmap,
		      uint16_t width, uint16_t height, uint32_t color)
{
	xcb_rectangle_t rectangle = { 0, 0, width, height };
	xcb_gcontext_t gc = xcb_generate_id(connection);
	uint32_t value = color;
	int ret;

	xcb_create_gc(connection, gc, pixmap, XCB_GC_FOREGROUND, &value);
	ret = request_ok(connection,
		xcb_poly_fill_rectangle_checked(connection, pixmap, gc, 1,
			&rectangle),
		"PolyFillRectangle");
	xcb_free_gc(connection, gc);
	return ret;
}

static int check_pattern(xcb_connection_t *connection, xcb_drawable_t drawable,
			 uint16_t width, uint16_t height, uint32_t salt)
{
	xcb_generic_error_t *error = NULL;
	xcb_get_image_reply_t *reply;
	const uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	int length;

	reply = xcb_get_image_reply(connection,
		xcb_get_image(connection, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable,
			0, 0, width, height, UINT32_MAX), &error);
	if (!reply || error) {
		free(error);
		free(reply);
		return -EIO;
	}
	length = xcb_get_image_data_length(reply);
	if (length < (int)((size_t)width * height * 4)) {
		free(reply);
		return -EIO;
	}
	pixels = (const uint32_t *)xcb_get_image_data(reply);
	for (y = 0; y < height; ++y) {
		for (x = 0; x < width; ++x) {
			if ((pixels[(size_t)y * width + x] & 0x00ffffffU) !=
			    pattern(x, y, salt)) {
				free(reply);
				return -EIO;
			}
		}
	}
	free(reply);
	return 0;
}

static int check_pixel(xcb_connection_t *connection, xcb_drawable_t drawable,
		       int16_t x, int16_t y, uint32_t color)
{
	xcb_generic_error_t *error = NULL;
	xcb_get_image_reply_t *reply;
	const uint32_t *pixel;

	reply = xcb_get_image_reply(connection,
		xcb_get_image(connection, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable,
			x, y, 1, 1, UINT32_MAX), &error);
	if (!reply || error || xcb_get_image_data_length(reply) < 4) {
		free(error);
		free(reply);
		return -EIO;
	}
	pixel = (const uint32_t *)xcb_get_image_data(reply);
	if ((*pixel & 0x00ffffffU) != (color & 0x00ffffffU)) {
		free(reply);
		return -EIO;
	}
	free(reply);
	return 0;
}

static int wait_events(xcb_connection_t *connection, uint8_t present_opcode,
		       xcb_present_event_t event_id, uint32_t serial,
		       uint8_t kind, xcb_pixmap_t pixmap, int need_idle,
		       struct completion *completion)
{
	int64_t deadline = monotonic_ms() + EVENT_TIMEOUT_MS;
	int got_complete = 0;
	int got_idle = !need_idle;

	while (!got_complete || !got_idle) {
		xcb_generic_event_t *event;

		while ((event = xcb_poll_for_event(connection)) != NULL) {
			if ((event->response_type & 0x7f) == XCB_GE_GENERIC) {
				xcb_ge_generic_event_t *generic =
					(xcb_ge_generic_event_t *)event;

				if (generic->extension == present_opcode &&
				    generic->event_type == XCB_PRESENT_COMPLETE_NOTIFY) {
					xcb_present_complete_notify_event_t *complete =
						(xcb_present_complete_notify_event_t *)event;

					if (complete->event == event_id &&
					    complete->serial == serial &&
					    complete->kind == kind) {
						completion->ust = complete->ust;
						completion->msc = complete->msc;
						completion->mode = complete->mode;
						got_complete = 1;
					}
				} else if (generic->extension == present_opcode &&
					   generic->event_type == XCB_PRESENT_IDLE_NOTIFY) {
					xcb_present_idle_notify_event_t *idle =
						(xcb_present_idle_notify_event_t *)event;

					if (idle->event == event_id &&
					    idle->serial == serial &&
					    idle->pixmap == pixmap)
						got_idle = 1;
				}
			} else if (event->response_type == 0) {
				free(event);
				return -EIO;
			}
			free(event);
		}
		if (xcb_connection_has_error(connection))
			return -EIO;
		if (!got_complete || !got_idle) {
			struct pollfd descriptor = {
				.fd = xcb_get_file_descriptor(connection),
				.events = POLLIN,
			};
			int64_t now = monotonic_ms();
			int timeout = now < deadline ? (int)(deadline - now) : 0;
			int ret;

			if (timeout <= 0)
				return -ETIMEDOUT;
			ret = poll(&descriptor, 1, timeout);
			if (ret < 0 && errno == EINTR)
				continue;
			if (ret <= 0)
				return ret == 0 ? -ETIMEDOUT : -errno;
		}
	}
	return 0;
}

static int wait_idle(xcb_connection_t *connection, uint8_t present_opcode,
		     xcb_present_event_t event_id, uint32_t serial,
		     xcb_pixmap_t pixmap)
{
	int64_t deadline = monotonic_ms() + EVENT_TIMEOUT_MS;

	for (;;) {
		xcb_generic_event_t *event;

		while ((event = xcb_poll_for_event(connection)) != NULL) {
			if ((event->response_type & 0x7f) == XCB_GE_GENERIC) {
				xcb_ge_generic_event_t *generic =
					(xcb_ge_generic_event_t *)event;

				if (generic->extension == present_opcode &&
				    generic->event_type == XCB_PRESENT_IDLE_NOTIFY) {
					xcb_present_idle_notify_event_t *idle =
						(xcb_present_idle_notify_event_t *)event;

					if (idle->event == event_id &&
					    idle->serial == serial &&
					    idle->pixmap == pixmap) {
						free(event);
						return 0;
					}
				}
			} else if (event->response_type == 0) {
				free(event);
				return -EIO;
			}
			free(event);
		}
		if (xcb_connection_has_error(connection))
			return -EIO;
		{
			struct pollfd descriptor = {
				.fd = xcb_get_file_descriptor(connection),
				.events = POLLIN,
			};
			int64_t now = monotonic_ms();
			int timeout = now < deadline ? (int)(deadline - now) : 0;
			int ret;

			if (timeout <= 0)
				return -ETIMEDOUT;
			ret = poll(&descriptor, 1, timeout);
			if (ret < 0 && errno == EINTR)
				continue;
			if (ret <= 0)
				return ret == 0 ? -ETIMEDOUT : -errno;
		}
	}
}

static int notify_msc(xcb_connection_t *connection, uint8_t present_opcode,
		      xcb_present_event_t event_id, xcb_window_t window,
		      uint32_t serial, uint64_t target_msc,
		      struct completion *completion)
{
	int ret = request_ok(connection,
		xcb_present_notify_msc_checked(connection, window, serial,
			target_msc, 0, 0),
		"NotifyMSC");

	if (ret)
		return ret;
	ret = wait_events(connection, present_opcode, event_id, serial,
		XCB_PRESENT_COMPLETE_KIND_NOTIFY_MSC, XCB_NONE, 0, completion);
	if (!ret && completion->mode != XCB_PRESENT_COMPLETE_MODE_COPY)
		return -EIO;
	return ret;
}

static int present_pixmap(xcb_connection_t *connection, uint8_t present_opcode,
			  xcb_present_event_t event_id, xcb_window_t window,
			  xcb_pixmap_t pixmap, uint32_t serial,
			  uint64_t target_msc, uint8_t expected_mode,
			  int need_idle, struct completion *completion)
{
	int ret = request_ok(connection,
		xcb_present_pixmap_checked(connection, window, pixmap, serial,
			XCB_NONE, XCB_NONE, 0, 0, XCB_NONE, XCB_NONE, XCB_NONE,
			XCB_PRESENT_OPTION_NONE, target_msc, 0, 0, 0, NULL),
		"PresentPixmap");

	if (ret)
		return ret;
	ret = wait_events(connection, present_opcode, event_id, serial,
		XCB_PRESENT_COMPLETE_KIND_PIXMAP, pixmap, need_idle,
		completion);
	if (!ret && completion->mode != expected_mode)
		return -EIO;
	return ret;
}

static int pending_client_exit(uint64_t future_msc)
{
	xcb_connection_t *connection;
	xcb_screen_t *screen;
	xcb_window_t window;
	int screen_number;

	connection = xcb_connect(NULL, &screen_number);
	if (!connection || xcb_connection_has_error(connection))
		return -EIO;
	screen = connection_screen(connection, screen_number);
	if (!screen) {
		xcb_disconnect(connection);
		return -EIO;
	}
	window = xcb_generate_id(connection);
	xcb_create_window(connection, screen->root_depth, window, screen->root,
		0, 0, 16, 16, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
		screen->root_visual, 0, NULL);
	xcb_present_notify_msc(connection, window, 0xdeadU, future_msc, 0, 0);
	xcb_flush(connection);
	xcb_disconnect(connection);
	return 0;
}

int main(void)
{
	xcb_connection_t *connection = NULL;
	xcb_screen_t *screen;
	const xcb_query_extension_reply_t *extension;
	xcb_present_query_version_reply_t *version = NULL;
	xcb_present_query_capabilities_reply_t *capabilities = NULL;
	xcb_generic_error_t *error = NULL;
	xcb_present_event_t event_id;
	xcb_window_t window = XCB_NONE;
	xcb_window_t cover = XCB_NONE;
	xcb_pixmap_t pixmap = XCB_NONE;
	xcb_pixmap_t resize_pixmap = XCB_NONE;
	xcb_pixmap_t occluded_pixmap = XCB_NONE;
	struct completion current = { 0 };
	struct completion future = { 0 };
	struct completion complete = { 0 };
	uint32_t values[1];
	uint32_t configure[4];
	uint8_t present_opcode;
	uint32_t serial = 1;
	uint32_t flip_serial;
	uint64_t initial_msc = 0;
	uint64_t scheduled_msc = 0;
	int screen_number;
	int flip_cycle;
	int ret = -EIO;

	connection = xcb_connect(NULL, &screen_number);
	if (!connection || xcb_connection_has_error(connection))
		goto out;
	screen = connection_screen(connection, screen_number);
	if (!screen || screen->root_depth != 24)
		goto out;
	extension = xcb_get_extension_data(connection, &xcb_present_id);
	if (!extension || !extension->present)
		goto out;
	present_opcode = extension->major_opcode;
	version = xcb_present_query_version_reply(connection,
		xcb_present_query_version(connection, 1, 4), &error);
	if (!version || error || version->major_version != 1)
		goto out;
	free(version);
	version = NULL;

	window = xcb_generate_id(connection);
	values[0] = screen->black_pixel;
	xcb_create_window(connection, screen->root_depth, window, screen->root,
		0, 0, screen->width_in_pixels, screen->height_in_pixels, 0,
		XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
		XCB_CW_BACK_PIXEL, values);
	event_id = xcb_generate_id(connection);
	ret = request_ok(connection,
		xcb_present_select_input_checked(connection, event_id, window,
			XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY |
			XCB_PRESENT_EVENT_MASK_IDLE_NOTIFY),
		"SelectInput");
	if (ret)
		goto out;
	xcb_map_window(connection, window);
	if (roundtrip(connection))
		goto out;

	capabilities = xcb_present_query_capabilities_reply(connection,
		xcb_present_query_capabilities(connection, window), &error);
	if (!capabilities || error ||
	    capabilities->capabilities != XCB_PRESENT_CAPABILITY_NONE)
		goto out;
	free(capabilities);
	capabilities = NULL;

	ret = notify_msc(connection, present_opcode, event_id, window,
		serial++, 0, &current);
	if (ret)
		goto out;
	ret = notify_msc(connection, present_opcode, event_id, window,
		serial++, current.msc + 2, &future);
	if (ret || future.msc < current.msc + 2 || future.ust < current.ust)
		goto out;
	initial_msc = current.msc;
	scheduled_msc = future.msc;

	/* Fullscreen driver pixmaps must use the synchronous KMS flip path. */
	pixmap = xcb_generate_id(connection);
	xcb_create_pixmap(connection, screen->root_depth, pixmap, screen->root,
		screen->width_in_pixels, screen->height_in_pixels);
	ret = fill_solid(connection, pixmap, screen->width_in_pixels,
		screen->height_in_pixels, 0x0013579bU);
	if (ret)
		goto out;
	flip_serial = serial++;
	ret = present_pixmap(connection, present_opcode, event_id, window,
		pixmap, flip_serial, future.msc + 2,
		XCB_PRESENT_COMPLETE_MODE_FLIP, 0, &complete);
	if (ret || check_pixel(connection, window,
			screen->width_in_pixels / 2,
			screen->height_in_pixels / 2, 0x0013579bU))
		goto out;

	configure[0] = 40;
	configure[1] = 40;
	configure[2] = TEST_WIDTH;
	configure[3] = TEST_HEIGHT;
	xcb_configure_window(connection, window,
		XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, configure);
	if (roundtrip(connection))
		goto out;
	ret = wait_idle(connection, present_opcode, event_id, flip_serial,
		pixmap);
	if (ret)
		goto out;

	/* Repeat flip/unflip to cover framebuffer and pixmap ownership changes. */
	for (flip_cycle = 1; flip_cycle < FLIP_CYCLES; flip_cycle++) {
		configure[0] = 0;
		configure[1] = 0;
		configure[2] = screen->width_in_pixels;
		configure[3] = screen->height_in_pixels;
		xcb_configure_window(connection, window,
			XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
			XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
			configure);
		if (roundtrip(connection))
			goto out;
		ret = notify_msc(connection, present_opcode, event_id, window,
			serial++, 0, &current);
		if (ret)
			goto out;
		flip_serial = serial++;
		ret = present_pixmap(connection, present_opcode, event_id, window,
			pixmap, flip_serial, current.msc + 2,
			XCB_PRESENT_COMPLETE_MODE_FLIP, 0, &complete);
		if (ret)
			goto out;

		configure[0] = 40;
		configure[1] = 40;
		configure[2] = TEST_WIDTH;
		configure[3] = TEST_HEIGHT;
		xcb_configure_window(connection, window,
			XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
			XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
			configure);
		if (roundtrip(connection))
			goto out;
		ret = wait_idle(connection, present_opcode, event_id, flip_serial,
			pixmap);
		if (ret)
			goto out;
	}
	resize_pixmap = xcb_generate_id(connection);
	xcb_create_pixmap(connection, screen->root_depth, resize_pixmap,
		screen->root, TEST_WIDTH, TEST_HEIGHT);
	ret = fill_pattern(connection, resize_pixmap, TEST_WIDTH, TEST_HEIGHT,
		0x00123456U);
	if (ret)
		goto out;
	ret = present_pixmap(connection, present_opcode, event_id, window,
		resize_pixmap, serial++, 0, XCB_PRESENT_COMPLETE_MODE_COPY, 1,
		&complete);
	if (ret || check_pattern(connection, window, TEST_WIDTH, TEST_HEIGHT,
			0x00123456U))
		goto out;

	cover = xcb_generate_id(connection);
	values[0] = 0x00010203U;
	xcb_create_window(connection, screen->root_depth, cover, screen->root,
		40, 40, TEST_WIDTH, TEST_HEIGHT, 0,
		XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
		XCB_CW_BACK_PIXEL, values);
	xcb_map_window(connection, cover);
	if (roundtrip(connection))
		goto out;
	occluded_pixmap = xcb_generate_id(connection);
	xcb_create_pixmap(connection, screen->root_depth, occluded_pixmap,
		screen->root, TEST_WIDTH, TEST_HEIGHT);
	ret = fill_pattern(connection, occluded_pixmap, TEST_WIDTH, TEST_HEIGHT,
		0x00654321U);
	if (ret)
		goto out;
	ret = present_pixmap(connection, present_opcode, event_id, window,
		occluded_pixmap, serial++, 0, XCB_PRESENT_COMPLETE_MODE_COPY, 1,
		&complete);
	if (ret)
		goto out;
	xcb_destroy_window(connection, cover);
	cover = XCB_NONE;
	if (roundtrip(connection) ||
	    check_pattern(connection, window, TEST_WIDTH, TEST_HEIGHT,
			  0x00654321U))
		goto out;

	ret = pending_client_exit(future.msc + 10000);
	if (ret || roundtrip(connection))
		goto out;
	ret = present_pixmap(connection, present_opcode, event_id, window,
		resize_pixmap, serial++, 0, XCB_PRESENT_COMPLETE_MODE_COPY, 1,
		&complete);
	if (ret || check_pattern(connection, window, TEST_WIDTH, TEST_HEIGHT,
			0x00123456U))
		goto out;
	ret = 0;

out:
	free(error);
	free(version);
	free(capabilities);
	if (connection) {
		if (cover != XCB_NONE)
			xcb_destroy_window(connection, cover);
		if (pixmap != XCB_NONE)
			xcb_free_pixmap(connection, pixmap);
		if (resize_pixmap != XCB_NONE)
			xcb_free_pixmap(connection, resize_pixmap);
		if (occluded_pixmap != XCB_NONE)
			xcb_free_pixmap(connection, occluded_pixmap);
		if (window != XCB_NONE)
			xcb_destroy_window(connection, window);
		xcb_disconnect(connection);
	}
	if (ret) {
		fprintf(stderr, "Present vblank/flip test failed: %s (%d)\n",
			strerror(-ret), ret);
		return EXIT_FAILURE;
	}
	printf("PASS: hardware Present, capability=0, %d fullscreen "
	       "flip/unflip cycles, "
	       "MSC=%llu->%llu, resize/occlusion/client-exit copy fallback "
	       "coherent\n",
	       FLIP_CYCLES,
	       (unsigned long long)initial_msc,
	       (unsigned long long)scheduled_msc);
	return EXIT_SUCCESS;
}
