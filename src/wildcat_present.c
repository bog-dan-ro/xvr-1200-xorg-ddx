/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include "present.h"

/*
 * Does this window cover the whole screen exactly?  That is the only shape for
 * which ScanoutDirect is meaningful: option A renders over the entire scanout
 * regardless of the drawable's size (the hardware viewport maps NDC across the
 * whole target), so a smaller window's GL output does not stay inside it and
 * claiming the screen for it would be a lie about a frame that is wrong anyway.
 */
static Bool wildcat_present_window_is_scanout(ScreenPtr screen,
					      WindowPtr window)
{
	return window->drawable.x == 0 && window->drawable.y == 0 &&
	       window->drawable.width == screen->width &&
	       window->drawable.height == screen->height;
}

static void wildcat_present_flush(WindowPtr window)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(screen));

	wc->present_flush_calls++;
	/*
	 * DIAGNOSTIC, off by default.  A native GL client has already drawn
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
	if (wc->scanout_direct &&
	    wildcat_present_window_is_scanout(screen, window)) {
		wc->present_scanout_claims++;
		wildcat_exa_claim_scanout(wc, screen);
	}
	if (!wildcat_flush_damage(screen))
		wc->present_flush_failures++;
}

static Bool wildcat_present_check_flip(RRCrtcPtr crtc, WindowPtr window,
				       PixmapPtr pixmap, Bool sync_flip,
				       PresentFlipReason *reason)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(screen));

	(void)crtc;
	(void)pixmap;
	(void)sync_flip;
	wc->present_flip_rejections++;
	if (reason)
		*reason = PRESENT_FLIP_REASON_UNKNOWN;
	return FALSE;
}

/*
 * A NULL get_crtc is intentional.  Xorg 21.1.24 then uses its audited fake
 * 60 Hz clock and timer queue.  Returning a real RandR CRTC would require a
 * real get_ust_msc/queue_vblank implementation, which this KMS driver does not
 * have.  check_flip2 remains fail-closed as a second line of defence; the
 * absent flip callback also makes a flip structurally impossible.
 */
static present_screen_info_rec wildcat_present_info = {
	.version = PRESENT_SCREEN_INFO_VERSION,
	.get_crtc = NULL,
	.get_ust_msc = NULL,
	.queue_vblank = NULL,
	.abort_vblank = NULL,
	.flush = wildcat_present_flush,
	.capabilities = PresentCapabilityNone,
	.check_flip = NULL,
	.flip = NULL,
	.unflip = NULL,
	.check_flip2 = wildcat_present_check_flip,
};

Bool wildcat_present_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (!wc->present)
		return TRUE;
	if (!present_screen_init(screen, &wildcat_present_info)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "copy-only Present initialization failed\n");
		return FALSE;
	}
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "copy-only Present enabled: Xorg fake 60 Hz MSC, "
		   "capabilities=0, hardware flips disabled\n");
	return TRUE;
}
