/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"
#include <wildcat_drm.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <xf86drm.h>

#include "os.h"
#include "present.h"

enum wildcat_present_event_type {
	WILDCAT_PRESENT_VBLANK,
	WILDCAT_PRESENT_FLIP,
	WILDCAT_PRESENT_UNFLIP,
};

struct wildcat_present_event {
	struct wildcat_present_event *next;
	struct wildcat_screen *wc;
	xf86CrtcPtr crtc;
	uint64_t event_id;
	uint32_t sequence;
	enum wildcat_present_event_type type;
};

/*
 * DRM's legacy event ABIs return only user_data.  Keep user_data as a small
 * integer rather than a pointer: an aborted event can then arrive after its
 * X object has gone away without dereferencing freed memory.
 */
static struct wildcat_present_event *wildcat_present_events;
static uint32_t wildcat_present_sequence;

static uint64_t wildcat_present_msc(struct wildcat_crtc *crtc,
				    uint64_t sequence, Bool is_64bit)
{
	if (is_64bit) {
		crtc->msc_prev = sequence;
		crtc->msc_high = sequence & 0xffffffff00000000ULL;
		return sequence;
	}

	if ((int64_t)sequence < (int64_t)crtc->msc_prev - 0x40000000LL)
		crtc->msc_high += 0x100000000ULL;
	if ((int64_t)sequence > (int64_t)crtc->msc_prev + 0x40000000LL)
		crtc->msc_high -= 0x100000000ULL;
	crtc->msc_prev = sequence;
	return crtc->msc_high + sequence;
}

static struct wildcat_present_event *
wildcat_present_event_alloc(struct wildcat_screen *wc, xf86CrtcPtr crtc,
			    uint64_t event_id,
			    enum wildcat_present_event_type type)
{
	struct wildcat_present_event *event = calloc(1, sizeof(*event));

	if (!event)
		return NULL;
	if (!wildcat_present_sequence)
		wildcat_present_sequence++;
	event->wc = wc;
	event->crtc = crtc;
	event->event_id = event_id;
	event->sequence = wildcat_present_sequence++;
	event->type = type;
	event->next = wildcat_present_events;
	wildcat_present_events = event;
	return event;
}

static void wildcat_present_event_free(struct wildcat_present_event *event)
{
	struct wildcat_present_event **link = &wildcat_present_events;

	while (*link) {
		if (*link == event) {
			*link = event->next;
			free(event);
			return;
		}
		link = &(*link)->next;
	}
}

static struct wildcat_present_event *
wildcat_present_event_take(uint32_t sequence)
{
	struct wildcat_present_event **link = &wildcat_present_events;

	while (*link) {
		struct wildcat_present_event *event = *link;

		if (event->sequence == sequence) {
			*link = event->next;
			event->next = NULL;
			return event;
		}
		link = &event->next;
	}
	return NULL;
}

static void wildcat_present_event_complete(uint64_t sequence, uint64_t ns,
					   uint64_t user_data,
					   Bool is_64bit)
{
	struct wildcat_present_event *event =
		wildcat_present_event_take((uint32_t)user_data);
	struct wildcat_crtc *crtc;
	uint64_t msc;

	if (!event)
		return;
	crtc = event->crtc->driver_private;
	if (!crtc) {
		free(event);
		return;
	}
	msc = wildcat_present_msc(crtc, sequence, is_64bit);
	switch (event->type) {
	case WILDCAT_PRESENT_VBLANK:
		event->wc->present_vblank_completed++;
		break;
	case WILDCAT_PRESENT_FLIP:
		event->wc->present_flip_pending = FALSE;
		event->wc->present_flipped = TRUE;
		event->wc->present_flip_completed++;
		break;
	case WILDCAT_PRESENT_UNFLIP:
		event->wc->present_flip_pending = FALSE;
		event->wc->present_flipped = FALSE;
		break;
	}
	present_event_notify(event->event_id, ns / 1000, msc);
	free(event);
}

static void wildcat_present_event_handler(int fd, unsigned int sequence,
					  unsigned int sec,
					  unsigned int usec,
					  void *user_data)
{
	uint64_t ns = ((uint64_t)sec * 1000000ULL + usec) * 1000ULL;

	(void)fd;
	wildcat_present_event_complete(sequence, ns,
		(uint32_t)(uintptr_t)user_data, FALSE);
}

static void wildcat_present_sequence_handler(int fd, uint64_t sequence,
					     uint64_t ns,
					     uint64_t user_data)
{
	(void)fd;
	wildcat_present_event_complete(sequence, ns, user_data, TRUE);
}

static drmEventContext wildcat_present_event_context = {
	.version = 4,
	.vblank_handler = wildcat_present_event_handler,
	.page_flip_handler = wildcat_present_event_handler,
	.sequence_handler = wildcat_present_sequence_handler,
};

static void wildcat_present_fd_handler(int fd, int ready, void *data)
{
	(void)ready;
	(void)data;
	drmHandleEvent(fd, &wildcat_present_event_context);
}

static RRCrtcPtr wildcat_present_get_crtc(WindowPtr window)
{
	ScreenPtr screen = window->drawable.pScreen;
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	xf86CrtcPtr best = NULL;
	int best_area = 0;
	int i;

	if (!wc->master || !scrn->vtSema)
		return NULL;
	for (i = 0; i < config->num_crtc; i++) {
		xf86CrtcPtr crtc = config->crtc[i];
		int x1;
		int y1;
		int x2;
		int y2;
		int area;

		if (!crtc->enabled || !crtc->active || !crtc->randr_crtc ||
		    !crtc->mode.HDisplay || !crtc->mode.VDisplay)
			continue;
		x1 = window->drawable.x > crtc->x ? window->drawable.x : crtc->x;
		y1 = window->drawable.y > crtc->y ? window->drawable.y : crtc->y;
		x2 = window->drawable.x + window->drawable.width <
			crtc->x + crtc->mode.HDisplay ?
			window->drawable.x + window->drawable.width :
			crtc->x + crtc->mode.HDisplay;
		y2 = window->drawable.y + window->drawable.height <
			crtc->y + crtc->mode.VDisplay ?
			window->drawable.y + window->drawable.height :
			crtc->y + crtc->mode.VDisplay;
		area = x2 > x1 && y2 > y1 ? (x2 - x1) * (y2 - y1) : 0;
		if (area > best_area) {
			best_area = area;
			best = crtc;
		}
	}
	return best ? best->randr_crtc : NULL;
}

static int wildcat_present_get_ust_msc(RRCrtcPtr rr_crtc, CARD64 *ust,
					CARD64 *msc)
{
	xf86CrtcPtr xf86_crtc = rr_crtc->devPrivate;
	struct wildcat_screen *wc = WILDCATPTR(xf86_crtc->scrn);
	struct wildcat_crtc *crtc = xf86_crtc->driver_private;
	drmVBlank vblank = { 0 };
	uint64_t sequence;
	uint64_t ns;
	int ret;

	if (!wc->master || !xf86_crtc->active)
		return BadMatch;
	if (wc->present_has_queue_sequence ||
	    !wc->present_tried_queue_sequence) {
		wc->present_tried_queue_sequence = TRUE;
		ret = drmCrtcGetSequence(wc->dev.fd, crtc->id, &sequence, &ns);
		if (!ret) {
			wc->present_has_queue_sequence = TRUE;
			*ust = ns / 1000;
			*msc = wildcat_present_msc(crtc, sequence, TRUE);
			return Success;
		}
		if (errno != ENOTTY && errno != EINVAL) {
			wc->present_has_queue_sequence = TRUE;
			return BadMatch;
		}
	}

	vblank.request.type = DRM_VBLANK_RELATIVE;
	if (drmWaitVBlank(wc->dev.fd, &vblank))
		return BadMatch;
	*ust = (uint64_t)vblank.reply.tval_sec * 1000000ULL +
		vblank.reply.tval_usec;
	*msc = wildcat_present_msc(crtc, vblank.reply.sequence, FALSE);
	return Success;
}

static int wildcat_present_queue_vblank(RRCrtcPtr rr_crtc,
					uint64_t event_id, uint64_t msc)
{
	xf86CrtcPtr xf86_crtc = rr_crtc->devPrivate;
	struct wildcat_screen *wc = WILDCATPTR(xf86_crtc->scrn);
	struct wildcat_crtc *crtc = xf86_crtc->driver_private;
	struct wildcat_present_event *event;
	drmVBlank vblank = { 0 };
	uint64_t queued;
	int ret;

	event = wildcat_present_event_alloc(wc, xf86_crtc, event_id,
					    WILDCAT_PRESENT_VBLANK);
	if (!event)
		return BadAlloc;
	if (wc->present_has_queue_sequence ||
	    !wc->present_tried_queue_sequence) {
		wc->present_tried_queue_sequence = TRUE;
		ret = drmCrtcQueueSequence(wc->dev.fd, crtc->id, 0, msc,
					   &queued, event->sequence);
		if (!ret) {
			wc->present_has_queue_sequence = TRUE;
			wc->present_vblank_queued++;
			return Success;
		}
		if (errno != ENOTTY && errno != EINVAL) {
			wc->present_has_queue_sequence = TRUE;
			goto fail;
		}
	}

	vblank.request.type = DRM_VBLANK_EVENT | DRM_VBLANK_ABSOLUTE;
	vblank.request.sequence = msc;
	vblank.request.signal = event->sequence;
	if (drmWaitVBlank(wc->dev.fd, &vblank))
		goto fail;
	wc->present_vblank_queued++;
	return Success;

fail:
	wildcat_present_event_free(event);
	return BadAlloc;
}

static void wildcat_present_abort_vblank(RRCrtcPtr rr_crtc,
					 uint64_t event_id, uint64_t msc)
{
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(rr_crtc->pScreen));
	struct wildcat_present_event *event = wildcat_present_events;
	struct wildcat_present_event *next;

	(void)msc;
	while (event) {
		next = event->next;
		if (event->wc == wc && event->event_id == event_id &&
		    event->type == WILDCAT_PRESENT_VBLANK) {
			wildcat_present_event_free(event);
			return;
		}
		event = next;
	}
}

/*
 * A direct scanout claim requires a full clip and an unredirected root pixmap,
 * at least as strict as X's own Present-flip visibility check.  Size alone
 * admits an obscured fullscreen GL
 * window: its direct swap then hides an X window above it and XGetImage omits
 * the GL frame.  See docs/12-buffers-and-presentation.md section 12.10.5.
 */
static Bool wildcat_present_window_is_scanout(ScreenPtr screen,
					      WindowPtr window)
{
	WindowPtr root = screen->root;

	return root && window->drawable.x == 0 && window->drawable.y == 0 &&
	       window->drawable.width == screen->width &&
	       window->drawable.height == screen->height &&
	       RegionEqual(&window->clipList, &root->winSize) &&
	       screen->GetWindowPixmap(window) == screen->GetScreenPixmap(screen);
}

static void wildcat_present_flush(WindowPtr window)
{
	ScreenPtr screen = window->drawable.pScreen;
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	wc->present_flush_calls++;
	/*
	 * ScanoutDirect (on by default).  A native GL client has already drawn
	 * this frame straight into the scanout; the shadow copy Present just
	 * made holds only whatever software wrote (for the wildcat Gallium
	 * driver, the clear colour -- draws have no software fallback).
	 * Uploading it would wipe the engine's frame, which is precisely what
	 * was measured: 232 presents, 244 full-screen DirtyFB uploads, and a
	 * flat colour on the glass.
	 *
	 * Claiming the screen as hardware-owned makes wildcat_flush_damage
	 * subtract it, exactly as it does for EXA-accelerated regions, so the
	 * engine's pixels survive.
	 */
	wildcat_x11_update(screen);
	if (!wildcat_flush_damage(screen))
		wc->present_flush_failures++;
}

static Bool wildcat_present_check_flip(RRCrtcPtr crtc, WindowPtr window,
				       PixmapPtr pixmap, Bool sync_flip,
				       PresentFlipReason *reason)
{
	ScreenPtr screen = window->drawable.pScreen;
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	xf86CrtcPtr xf86_crtc = crtc ? crtc->devPrivate : NULL;
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(pixmap);

	if (reason)
		*reason = PRESENT_FLIP_REASON_UNKNOWN;
	if (bo) {
		struct drm_wildcat_x11 query = {
			.size = sizeof(query), .op = DRM_WILDCAT_X11_QUERY,
			.gem_handle = bo->handle,
		};

		/* Native pixels live in an IMAGE or snapshot, not this shmem BO.
		 * Present's flip redirects the window to that BO and would revoke
		 * the producer's real-clip permission. Keep the clipped copy path. */
		if (!drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_X11, &query) &&
		    (query.flags & DRM_WILDCAT_X11_REGISTERED)) {
			wc->present_flip_rejections++;
			return FALSE;
		}
	}
	if (!xf86_crtc || xf86_crtc->scrn != scrn || !sync_flip ||
	    !wc->master || !scrn->vtSema || wc->closing ||
	    !wc->present_notify_registered || !xf86_crtc->enabled ||
	    !xf86_crtc->active || xf86_crtc->rotation != RR_Rotate_0 ||
	    xf86_crtc->x || xf86_crtc->y ||
	    xf86_crtc->mode.HDisplay != screen->width ||
	    xf86_crtc->mode.VDisplay != screen->height ||
	    !wildcat_present_window_is_scanout(screen, window) ||
	    pixmap->drawable.width != screen->width ||
	    pixmap->drawable.height != screen->height ||
	    pixmap->drawable.depth != scrn->depth ||
	    pixmap->drawable.bitsPerPixel != scrn->bitsPerPixel || !bo ||
	    bo->width != pixmap->drawable.width ||
	    bo->height != pixmap->drawable.height ||
	    bo->bpp != pixmap->drawable.bitsPerPixel ||
	    bo->format != wildcat_format_host_xrgb8888()) {
		wc->present_flip_rejections++;
		return FALSE;
	}
	return TRUE;
}

static Bool wildcat_present_flip(RRCrtcPtr rr_crtc, uint64_t event_id,
				 uint64_t target_msc, PixmapPtr pixmap,
				 Bool sync_flip)
{
	xf86CrtcPtr xf86_crtc = rr_crtc->devPrivate;
	struct wildcat_screen *wc = WILDCATPTR(xf86_crtc->scrn);
	struct wildcat_crtc *crtc = xf86_crtc->driver_private;
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(pixmap);
	struct wildcat_present_event *event;
	int ret;

	(void)target_msc;
	if (!bo || wc->present_flip_pending || !sync_flip)
		return FALSE;
	if (!bo->fb_id) {
		ret = wildcat_bo_add_fb(&wc->dev, bo, pixmap->drawable.depth);
		if (ret) {
			wc->present_flip_failures++;
			return FALSE;
		}
	}
	event = wildcat_present_event_alloc(wc, xf86_crtc, event_id,
					    WILDCAT_PRESENT_FLIP);
	if (!event)
		return FALSE;
	if (drmModePageFlip(wc->dev.fd, crtc->id, bo->fb_id,
			    DRM_MODE_PAGE_FLIP_EVENT,
			    (void *)(uintptr_t)event->sequence)) {
		wildcat_present_event_free(event);
		wc->present_flip_failures++;
		return FALSE;
	}
	wc->present_flip_pending = TRUE;
	wc->present_flip_queued++;
	return TRUE;
}

static void wildcat_present_unflip(ScreenPtr screen, uint64_t event_id)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcPtr xf86_crtc = xf86CompatCrtc(scrn);
	struct wildcat_crtc *crtc;
	struct wildcat_present_event *event;
	CARD64 ust = 0;
	CARD64 msc = 0;

	if (!xf86_crtc || !wc->master || !wc->front.fb_id)
		goto synchronous;
	crtc = xf86_crtc->driver_private;
	event = wildcat_present_event_alloc(wc, xf86_crtc, event_id,
					    WILDCAT_PRESENT_UNFLIP);
	if (!event)
		goto synchronous;
	if (!drmModePageFlip(wc->dev.fd, crtc->id, wc->front.fb_id,
			     DRM_MODE_PAGE_FLIP_EVENT,
			     (void *)(uintptr_t)event->sequence)) {
		wc->present_flip_pending = TRUE;
		wc->present_unflip_queued++;
		return;
	}
	wildcat_present_event_free(event);
	wc->present_flip_failures++;

synchronous:
	if (wc->master)
		wildcat_kms_set_desired_modes(scrn);
	wc->present_flip_pending = FALSE;
	wc->present_flipped = FALSE;
	if (xf86_crtc && xf86_crtc->randr_crtc)
		wildcat_present_get_ust_msc(xf86_crtc->randr_crtc, &ust, &msc);
	present_event_notify(event_id, ust, msc);
}

static present_screen_info_rec wildcat_present_info = {
	.version = PRESENT_SCREEN_INFO_VERSION,
	.get_crtc = wildcat_present_get_crtc,
	.get_ust_msc = wildcat_present_get_ust_msc,
	.queue_vblank = wildcat_present_queue_vblank,
	.abort_vblank = wildcat_present_abort_vblank,
	.flush = wildcat_present_flush,
	.capabilities = PresentCapabilityNone,
	.check_flip = NULL,
	.flip = wildcat_present_flip,
	.unflip = wildcat_present_unflip,
	.check_flip2 = wildcat_present_check_flip,
};

Bool wildcat_present_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (!wildcat_x11_init(screen))
		return FALSE;
	if (!wc->present)
		return TRUE;
	if (!SetNotifyFd(wc->dev.fd, wildcat_present_fd_handler,
			 X_NOTIFY_READ, screen)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "cannot register the DRM event fd for Present\n");
		return FALSE;
	}
	wc->present_notify_registered = TRUE;
	if (!present_screen_init(screen, &wildcat_present_info)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "hardware Present initialization failed\n");
		wildcat_present_fini(screen);
		return FALSE;
	}
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "hardware Present enabled: DRM MSC/vblank and synchronous "
		   "page flips, capabilities=0\n");
	return TRUE;
}

void wildcat_present_fini(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_present_event *event = wildcat_present_events;
	struct wildcat_present_event *next;

	if (!wc)
		return;
	wildcat_x11_fini(screen);
	if (wc->present_notify_registered) {
		RemoveNotifyFd(wc->dev.fd);
		wc->present_notify_registered = FALSE;
	}
	while (event) {
		next = event->next;
		if (event->wc == wc)
			wildcat_present_event_free(event);
		event = next;
	}
	wc->present_flip_pending = FALSE;
	wc->present_flipped = FALSE;
}
