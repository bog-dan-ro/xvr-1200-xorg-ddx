/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "cursorstr.h"
#include "xf86Cursor.h"

#include <xf86drmMode.h>

#define WILDCAT_CURSOR_WIDTH 32
#define WILDCAT_CURSOR_HEIGHT 32
#define WILDCAT_CURSOR_BYTES \
	(WILDCAT_CURSOR_WIDTH * WILDCAT_CURSOR_HEIGHT * sizeof(CARD32))

static int wildcat_cursor_set(xf86CrtcPtr crtc)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;
	CursorPtr cursor;
	int ret;

	if (!wc || !priv || !wc->master || !priv->cursor.handle ||
	    !priv->cursor_loaded)
		return -EINVAL;
	cursor = xf86CurrentCursor(crtc->scrn->pScreen);
	if (!cursor)
		return 0;

	ret = drmModeSetCursor2(wc->dev.fd, priv->id, priv->cursor.handle,
				WILDCAT_CURSOR_WIDTH, WILDCAT_CURSOR_HEIGHT,
				cursor->bits->xhot, cursor->bits->yhot);
	/* Old DRM drivers may implement only the original cursor ioctl. */
	if (ret == -EINVAL)
		ret = drmModeSetCursor(wc->dev.fd, priv->id,
				       priv->cursor.handle,
				       WILDCAT_CURSOR_WIDTH,
				       WILDCAT_CURSOR_HEIGHT);
	return ret;
}

void wildcat_cursor_set_position(xf86CrtcPtr crtc, int x, int y)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;

	if (!wc || !priv || !wc->master)
		return;
	wc->cursor_move_calls++;
	if (drmModeMoveCursor(wc->dev.fd, priv->id, x, y)) {
		wc->cursor_failures++;
		if (wc->debug)
			xf86DrvMsg(crtc->scrn->scrnIndex, X_WARNING,
				   "CRTC %u cursor move to %d,%d failed: %s\n",
				   priv->id, x, y, strerror(errno));
	}
}

Bool wildcat_cursor_load_argb(xf86CrtcPtr crtc, CARD32 *image)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;
	int ret;

	if (!wc || !priv || !image || !priv->cursor.map ||
	    priv->cursor.size < WILDCAT_CURSOR_BYTES) {
		if (wc)
			wc->cursor_failures++;
		return FALSE;
	}
	wc->cursor_load_calls++;
	memcpy(priv->cursor.map, image, WILDCAT_CURSOR_BYTES);
	priv->cursor_loaded = TRUE;
	if (!priv->cursor_up)
		return TRUE;

	ret = wildcat_cursor_set(crtc);
	if (ret) {
		wc->cursor_failures++;
		priv->cursor_up = FALSE;
		return FALSE;
	}
	return TRUE;
}

void wildcat_cursor_hide(xf86CrtcPtr crtc)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;

	if (!wc || !priv)
		return;
	wc->cursor_hide_calls++;
	priv->cursor_up = FALSE;
	if (wc->master && drmModeSetCursor(wc->dev.fd, priv->id, 0,
					   WILDCAT_CURSOR_WIDTH,
					   WILDCAT_CURSOR_HEIGHT)) {
		wc->cursor_failures++;
		if (wc->debug)
			xf86DrvMsg(crtc->scrn->scrnIndex, X_WARNING,
				   "CRTC %u cursor hide failed: %s\n",
				   priv->id, strerror(errno));
	}
}

Bool wildcat_cursor_show(xf86CrtcPtr crtc)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;
	int ret;

	if (!wc || !priv)
		return FALSE;
	wc->cursor_show_calls++;
	ret = wildcat_cursor_set(crtc);
	if (ret) {
		wc->cursor_failures++;
		priv->cursor_up = FALSE;
		return FALSE;
	}
	priv->cursor_up = TRUE;
	return TRUE;
}

static void wildcat_cursor_destroy_bos(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	int i;

	for (i = 0; i < config->num_crtc; i++) {
		struct wildcat_crtc *priv = config->crtc[i]->driver_private;

		if (!priv)
			continue;
		wildcat_bo_destroy(&wc->dev, &priv->cursor);
		priv->cursor_loaded = FALSE;
		priv->cursor_up = FALSE;
	}
}

Bool wildcat_cursor_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	int i;
	int ret;

	if (!wc->hw_cursor)
		return TRUE;

	for (i = 0; i < config->num_crtc; i++) {
		struct wildcat_crtc *priv = config->crtc[i]->driver_private;

		if (!priv)
			continue;
		ret = wildcat_bo_create_dumb(&wc->dev, &priv->cursor,
					      WILDCAT_CURSOR_WIDTH,
					      WILDCAT_CURSOR_HEIGHT, 32);
		if (!ret)
			ret = wildcat_bo_map(&wc->dev, &priv->cursor);
		if (ret || priv->cursor.size < WILDCAT_CURSOR_BYTES) {
			wc->cursor_failures++;
			xf86DrvMsg(scrn->scrnIndex, X_WARNING,
				   "CRTC %u cursor BO allocation failed: %s (%d); "
				   "using software cursor\n",
				   priv->id, strerror(ret ? -ret : EINVAL),
				   ret ? ret : -EINVAL);
			wildcat_cursor_destroy_bos(screen);
			wc->hw_cursor = FALSE;
			return TRUE;
		}
		memset(priv->cursor.map, 0, priv->cursor.size);
		xf86DrvMsg(scrn->scrnIndex, X_INFO,
			   "CRTC %u cursor BO handle=%u pitch=%u size=%" PRIu64
			   " (legacy ARGB stride=%u)\n",
			   priv->id, priv->cursor.handle, priv->cursor.pitch,
			   priv->cursor.size, WILDCAT_CURSOR_WIDTH * 4);
	}

	if (!xf86_cursors_init(screen, WILDCAT_CURSOR_WIDTH,
			       WILDCAT_CURSOR_HEIGHT,
			       HARDWARE_CURSOR_UPDATE_UNHIDDEN |
			       HARDWARE_CURSOR_ARGB)) {
		wc->cursor_failures++;
		xf86DrvMsg(scrn->scrnIndex, X_WARNING,
			   "Xorg hardware cursor initialization failed; "
			   "using software cursor\n");
		wildcat_cursor_destroy_bos(screen);
		wc->hw_cursor = FALSE;
		return TRUE;
	}
	wc->cursor_initialized = TRUE;
	return TRUE;
}

void wildcat_cursor_fini(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (!wc)
		return;
	if (wc->cursor_initialized) {
		xf86_cursors_fini(screen);
		wc->cursor_initialized = FALSE;
	}
	wildcat_cursor_destroy_bos(screen);
}
