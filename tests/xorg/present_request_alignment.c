/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <xcb/present.h>
#include <xcb/xcb.h>

#define PROBE_PAIRS 8

static xcb_screen_t *connection_screen(xcb_connection_t *connection,
				       int screen_number)
{
	xcb_screen_iterator_t iterator =
		xcb_setup_roots_iterator(xcb_get_setup(connection));

	while (screen_number-- > 0)
		xcb_screen_next(&iterator);
	return iterator.data;
}

static int roundtrip(xcb_connection_t *connection)
{
	xcb_generic_error_t *error = NULL;
	xcb_get_input_focus_reply_t *reply = xcb_get_input_focus_reply(connection,
		xcb_get_input_focus(connection), &error);
	int ret = reply && !error ? 0 : -1;

	free(reply);
	free(error);
	return ret;
}

int main(void)
{
	xcb_connection_t *connection;
	xcb_screen_t *screen;
	const xcb_query_extension_reply_t *extension;
	xcb_window_t window = XCB_NONE;
	xcb_pixmap_t pixmap = XCB_NONE;
	uint32_t serial = 1;
	int screen_number;
	int i;
	int ret = EXIT_FAILURE;

	connection = xcb_connect(NULL, &screen_number);
	if (!connection || xcb_connection_has_error(connection))
		goto out;
	screen = connection_screen(connection, screen_number);
	if (!screen)
		goto out;
	extension = xcb_get_extension_data(connection, &xcb_present_id);
	if (!extension || !extension->present)
		goto out;

	window = xcb_generate_id(connection);
	xcb_create_window(connection, screen->root_depth, window, screen->root,
		0, 0, 16, 16, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
		screen->root_visual, 0, NULL);
	pixmap = xcb_generate_id(connection);
	xcb_create_pixmap(connection, screen->root_depth, pixmap, window, 16, 16);
	xcb_map_window(connection, window);
	if (roundtrip(connection))
		goto out;

	/*
	 * Each NoOperation is four bytes.  Pairing it with a Present request whose
	 * size is a multiple of eight alternates the request start between 0 and 4
	 * mod 8 in one input batch.  See docs/12-buffers-and-presentation.md section
	 * 12.10.6 for the strict-alignment failure this covers.
	 */
	for (i = 0; i < PROBE_PAIRS; i++) {
		xcb_no_operation(connection);
		xcb_present_pixmap(connection, window, pixmap, serial++,
			XCB_NONE, XCB_NONE, 0, 0, XCB_NONE, XCB_NONE, XCB_NONE,
			XCB_PRESENT_OPTION_NONE, 0, 0, 0, 0, NULL);
	}
	for (i = 0; i < PROBE_PAIRS; i++) {
		xcb_no_operation(connection);
		xcb_present_notify_msc(connection, window, serial++, 0, 0, 0);
	}
	if (xcb_flush(connection) <= 0 || roundtrip(connection))
		goto out;
	ret = EXIT_SUCCESS;

out:
	if (connection) {
		if (pixmap != XCB_NONE)
			xcb_free_pixmap(connection, pixmap);
		if (window != XCB_NONE)
			xcb_destroy_window(connection, window);
		xcb_disconnect(connection);
	}
	if (ret) {
		fprintf(stderr, "Present request alignment probe failed\n");
		return ret;
	}
	printf("PASS: PresentPixmap and NotifyMSC survived both 8-byte "
	       "request alignments\n");
	return ret;
}
