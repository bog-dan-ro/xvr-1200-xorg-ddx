/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "fb.h"
#include "micmap.h"
#include "mipointer.h"
#include <X11/extensions/dpmsconst.h>

#include <xf86drm.h>

static Bool wildcat_set_master(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (wc->server_fd) {
		wc->master = TRUE;
		return TRUE;
	}
	if (!drmSetMaster(wc->dev.fd)) {
		wc->master = TRUE;
		return TRUE;
	}
	xf86DrvMsg(scrn->scrnIndex, X_ERROR, "drmSetMaster failed: %s\n",
		   strerror(errno));
	return FALSE;
}

Bool wildcat_flush_damage(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	RegionPtr region;
	RegionRec submit;
	BoxPtr boxes;
	struct wildcat_rect *rects;
	int count;
	int i;
	int ret = -EIO;

	if (!wc || !wc->damage || !wc->master)
		return TRUE;
	region = DamageRegion(wc->damage);
	if (!RegionNumRects(region))
		return TRUE;
	RegionInit(&submit, NullBox, 0);
	if (!RegionCopy(&submit, region)) {
		RegionUninit(&submit);
		return FALSE;
	}
	if (wc->hardware_valid_initialized)
		RegionSubtract(&submit, &submit, &wc->hardware_valid);
	count = RegionNumRects(&submit);
	if (!count) {
		DamageEmpty(wc->damage);
		wildcat_exa_forget_hardware(wc);
		RegionUninit(&submit);
		wc->marker_flushed = wc->marker_next;
		return TRUE;
	}
	boxes = RegionRects(&submit);
	rects = calloc(count, sizeof(*rects));
	if (!rects) {
		RegionUninit(&submit);
		return FALSE;
	}

	for (i = 0; i < count; i++) {
		rects[i].x1 = boxes[i].x1;
		rects[i].y1 = boxes[i].y1;
		rects[i].x2 = boxes[i].x2;
		rects[i].y2 = boxes[i].y2;
		wc->dirty_pixels +=
			(uint64_t)(boxes[i].x2 - boxes[i].x1) *
			(uint64_t)(boxes[i].y2 - boxes[i].y1);
	}
	{
		BoxPtr extents = RegionExtents(&submit);

		wc->dirty_bbox_pixels +=
			(uint64_t)(extents->x2 - extents->x1) *
			(uint64_t)(extents->y2 - extents->y1);
	}
	wc->dirty_calls++;
	wc->dirty_rects += count;
	if (wc->x11_initialized)
		RegionEmpty(&wc->present_valid);
	ret = wildcat_dirty_submit(&wc->dev, &wc->front, rects, count);
	free(rects);
	if (ret) {
		RegionUninit(&submit);
		wc->dirty_failures++;
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "DirtyFB submission of %d rectangles failed: %s (%d)\n",
			   count, strerror(-ret), ret);
		return FALSE;
	}
	DamageEmpty(wc->damage);
	wildcat_exa_forget_hardware(wc);
	RegionUninit(&submit);
	wc->marker_flushed = wc->marker_next;
	return TRUE;
}

static void wildcat_block_handler(ScreenPtr screen, void *timeout)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	screen->BlockHandler = wc->block_handler;
	screen->BlockHandler(screen, timeout);
	wc->block_handler = screen->BlockHandler;
	screen->BlockHandler = wildcat_block_handler;
	if (wildcat_flush_damage(screen))
		wc->marker_flushed = wc->marker_next;
}

static Bool wildcat_create_screen_resources(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	PixmapPtr root;
	struct wildcat_rect full;
	Bool ret;

	screen->CreateScreenResources = wc->create_screen_resources;
	ret = screen->CreateScreenResources(screen);
	screen->CreateScreenResources = wildcat_create_screen_resources;
	if (!ret)
		return FALSE;

	root = screen->GetScreenPixmap(screen);
	if (!screen->ModifyPixmapHeader(root, -1, -1, -1, -1,
					wc->front.pitch, wc->front.map))
		return FALSE;
	if (!wildcat_kms_set_desired_modes(scrn))
		return FALSE;

	wc->damage = DamageCreate(NULL, NULL, DamageReportNone, TRUE,
				  screen, root);
	if (!wc->damage)
		return FALSE;
	/* A native CopyArea flushes older shadow damage before drawing. Publish
	 * its own damage only once the copy has claimed the destination. */
	DamageSetReportAfterOp(wc->damage, TRUE);
	DamageRegister(&root->drawable, wc->damage);

	full = (struct wildcat_rect) {
		.x1 = 0,
		.y1 = 0,
		.x2 = scrn->virtualX,
		.y2 = scrn->virtualY,
	};
	if (wildcat_dirty_submit(&wc->dev, &wc->front, &full, 1))
		return FALSE;
	return TRUE;
}

static Bool wildcat_close_screen(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	Bool ret;

	if (!wc)
		return TRUE;
	wc->closing = TRUE;
	wildcat_flush_damage(screen);
	if (wc->x11_initialized)
		xf86DrvMsg(scrn->scrnIndex, X_INFO,
			   "Presentation area: %" PRIu64 " requested, %" PRIu64
			   " copied, %" PRIu64 " skipped pixels\n",
			   wc->present_requested_pixels, wc->present_copied_pixels,
			   wc->present_skipped_pixels);
	wildcat_present_fini(screen);
	wildcat_dri2_fini(screen);
	if (wc->damage) {
		DamageUnregister(wc->damage);
		DamageDestroy(wc->damage);
		wc->damage = NULL;
	}
	if (scrn->vtSema)
		wildcat_leave_vt(scrn);
	wildcat_cursor_fini(screen);

	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "shutdown counters: DirtyFB calls=%" PRIu64
		   " rects=%" PRIu64 " pixels=%" PRIu64
		   " bbox-pixels=%" PRIu64
		   " failures=%" PRIu64 "\n",
		   wc->dirty_calls, wc->dirty_rects, wc->dirty_pixels,
		   wc->dirty_bbox_pixels, wc->dirty_failures);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "RandR resize: calls=%" PRIu64 " failures=%" PRIu64 "\n",
		   wc->resize_calls, wc->resize_failures);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA counters: upload=%" PRIu64 " bytes=%" PRIu64
		   " rejected=%" PRIu64 "(front=%" PRIu64
		   " source=%" PRIu64 " pitch=%" PRIu64
		   " bounds=%" PRIu64 ")"
		   " download=%" PRIu64 " access=%" PRIu64 "/%" PRIu64
		   " waits=%" PRIu64 "\n",
		   wc->upload_calls, wc->upload_bytes, wc->upload_rejected,
		   wc->upload_rejected_front, wc->upload_rejected_source,
		   wc->upload_rejected_pitch, wc->upload_rejected_bounds,
			   wc->download_calls,
			   wc->prepare_access_calls, wc->finish_access_calls,
			   wc->wait_marker_calls);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA Upload: calls=%" PRIu64 " hw=%" PRIu64
		   " sw=%" PRIu64 " bytes=%" PRIu64
		   " failures=%" PRIu64 " timeouts=%" PRIu64
		   " disable-errno=%d\n",
		   wc->upload_calls, wc->upload_hw_calls, wc->upload_sw_calls,
		   wc->upload_bytes, wc->upload_failures, wc->upload_timeouts,
		   wc->upload_disable_errno);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA pixmaps: create=%" PRIu64 " failures=%" PRIu64
		   " destroy=%" PRIu64 " live=%" PRIu64 " peak=%" PRIu64
		   " import=%" PRIu64 " failures=%" PRIu64
		   " export=%" PRIu64 " failures=%" PRIu64
		   " access=%" PRIu64 "/%" PRIu64 "\n",
		   wc->pixmap_create_calls, wc->pixmap_create_failures,
		   wc->pixmap_destroy_calls, wc->pixmap_live, wc->pixmap_peak,
		   wc->pixmap_import_calls, wc->pixmap_import_failures,
		   wc->pixmap_export_calls, wc->pixmap_export_failures,
		   wc->pixmap_prepare_access_calls,
		   wc->pixmap_finish_access_calls);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "DRI3 pixmaps: import=%" PRIu64 " failures=%" PRIu64
		   " export=%" PRIu64 " failures=%" PRIu64
		   "; device open=%" PRIu64 " failures=%" PRIu64 "\n",
		   wc->dri3_import_calls, wc->dri3_import_failures,
		   wc->dri3_export_calls, wc->dri3_export_failures,
		   wc->dri3_open_calls, wc->dri3_open_failures);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "Present: flush=%" PRIu64 " failures=%" PRIu64
		   " flip-rejections=%" PRIu64 " scanout-claims=%" PRIu64
		   " vblank=%" PRIu64 "/%" PRIu64
		   " flip=%" PRIu64 "/%" PRIu64
		   " flip-failures=%" PRIu64 " unflip=%" PRIu64 "\n",
		   wc->present_flush_calls, wc->present_flush_failures,
		   wc->present_flip_rejections, wc->present_scanout_claims,
		   wc->present_vblank_completed, wc->present_vblank_queued,
		   wc->present_flip_completed, wc->present_flip_queued,
		   wc->present_flip_failures, wc->present_unflip_queued);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "Hardware cursor: load=%" PRIu64 " show=%" PRIu64
		   " hide=%" PRIu64 " move=%" PRIu64 " failures=%" PRIu64
		   "\n",
		   wc->cursor_load_calls, wc->cursor_show_calls,
		   wc->cursor_hide_calls, wc->cursor_move_calls,
		   wc->cursor_failures);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA size buckets (<=1K, <=16K, <=256K, >256K pixels): "
		   "Upload=%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
		   " Solid=%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
		   " Copy=%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
		   "\n",
		   wc->upload_buckets[0], wc->upload_buckets[1],
		   wc->upload_buckets[2], wc->upload_buckets[3],
		   wc->solid_buckets[0], wc->solid_buckets[1],
		   wc->solid_buckets[2], wc->solid_buckets[3],
		   wc->copy_buckets[0], wc->copy_buckets[1],
		   wc->copy_buckets[2], wc->copy_buckets[3]);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA Solid: prepare=%" PRIu64 "/%" PRIu64
		   " reject(disabled/front/alu/mask)=%" PRIu64 "/%" PRIu64
		   "/%" PRIu64 "/%" PRIu64 " invalid=%" PRIu64
		   " calls=%" PRIu64 " hw=%" PRIu64 " sw=%" PRIu64
		   " pixels=%" PRIu64 " failures=%" PRIu64
		   " timeouts=%" PRIu64 " disable-errno=%d"
		   "; Copy: prepare=%" PRIu64 "/%" PRIu64
		   " reject(disabled/front/pixmap/alu/mask)=%" PRIu64
		   "/%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
		   " invalid=%" PRIu64
		   " calls=%" PRIu64 " hw=%" PRIu64 " sw=%" PRIu64
		   " pixels=%" PRIu64 " failures=%" PRIu64
		   " timeouts=%" PRIu64 " disable-errno=%d\n",
		   wc->solid_prepare_accepted, wc->solid_prepare_rejected,
		   wc->solid_rejected_disabled, wc->solid_rejected_front,
		   wc->solid_rejected_alu, wc->solid_rejected_planemask,
		   wc->solid_invalid_rects,
		   wc->solid_calls, wc->solid_hw_calls, wc->solid_sw_calls,
		   wc->solid_pixels, wc->solid_failures, wc->solid_timeouts,
		   wc->solid_disable_errno,
		   wc->copy_prepare_accepted, wc->copy_prepare_rejected,
		   wc->copy_rejected_disabled, wc->copy_rejected_front,
		   wc->copy_rejected_pixmap, wc->copy_rejected_alu,
		   wc->copy_rejected_planemask, wc->copy_invalid_rects,
		   wc->copy_calls, wc->copy_hw_calls, wc->copy_sw_calls,
		   wc->copy_pixels, wc->copy_failures, wc->copy_timeouts,
		   wc->copy_disable_errno);

	screen->CreateScreenResources = wc->create_screen_resources;
	screen->BlockHandler = wc->block_handler;
	screen->CloseScreen = wc->close_screen;
	ret = screen->CloseScreen(screen);
	wildcat_exa_fini(screen);
	wildcat_bo_destroy(&wc->dev, &wc->front);
	free(wc->dri3_node);
	wc->dri3_node = NULL;
	return ret;
}

Bool wildcat_screen_init(ScreenPtr screen, int argc, char **argv)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	VisualPtr visual;
	char fourcc[5];
	int ret;

	(void)argc;
	(void)argv;
	/*
	 * A server regeneration (the last client disconnecting) runs CloseScreen
	 * and then ScreenInit again on the same ScrnInfo.  CloseScreen's flag
	 * would otherwise outlive it, and the new screen would never grant a
	 * fullscreen GL client exclusivity, accept a Present flip, or flush its
	 * damage when leaving the VT.
	 */
	wc->closing = FALSE;
	scrn->pScreen = screen;
	if (!wildcat_set_master(scrn))
		return FALSE;
	ret = wildcat_bo_create_dumb(&wc->dev, &wc->front,
				      scrn->virtualX, scrn->virtualY, 32);
	if (ret)
		goto fail;
	ret = wildcat_bo_map(&wc->dev, &wc->front);
	if (ret)
		goto fail;
	ret = wildcat_bo_add_fb(&wc->dev, &wc->front, scrn->depth);
	if (ret)
		goto fail;
	memset(wc->front.map, 0, wc->front.size);
	scrn->displayWidth = wc->front.pitch / 4;

	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "front BO handle=%u fb=%u %ux%u pitch=%u size=%" PRIu64
		   " fourcc=%s mmap=cached-shmem\n",
		   wc->front.handle, wc->front.fb_id, wc->front.width,
		   wc->front.height, wc->front.pitch, wc->front.size,
		   wildcat_fourcc_name(wc->front.format, fourcc));

	miClearVisualTypes();
	ret = -EIO;
	if (!miSetVisualTypes(scrn->depth,
			      miGetDefaultVisualMask(scrn->depth),
			      scrn->rgbBits, scrn->defaultVisual) ||
	    !miSetPixmapDepths())
		goto fail;
	if (!fbScreenInit(screen, wc->front.map,
			  scrn->virtualX, scrn->virtualY,
			  scrn->xDpi, scrn->yDpi,
			  scrn->displayWidth, scrn->bitsPerPixel))
		goto fail;

	visual = screen->visuals + screen->numVisuals;
	while (--visual >= screen->visuals) {
		if ((visual->class | DynamicClass) == DirectColor) {
			visual->offsetRed = scrn->offset.red;
			visual->offsetGreen = scrn->offset.green;
			visual->offsetBlue = scrn->offset.blue;
			visual->redMask = scrn->mask.red;
			visual->greenMask = scrn->mask.green;
			visual->blueMask = scrn->mask.blue;
		}
	}
	if (!fbPictureInit(screen, NULL, 0))
		goto fail;
	if (!wildcat_exa_init(screen))
		goto fail;
	if (!wildcat_dri2_init(screen))
		goto fail;
	if (!wildcat_dri3_init(screen))
		goto fail;
	if (!wildcat_present_init(screen))
		goto fail;

	wc->create_screen_resources = screen->CreateScreenResources;
	screen->CreateScreenResources = wildcat_create_screen_resources;
	xf86SetBlackWhitePixels(screen);
	xf86SetBackingStore(screen);
	xf86SetSilkenMouse(screen);
	miDCInitialize(screen, xf86GetPointerScreenFuncs());

	scrn->vtSema = TRUE;
	screen->SaveScreen = xf86SaveScreen;
	wc->close_screen = screen->CloseScreen;
	screen->CloseScreen = wildcat_close_screen;
	wc->block_handler = screen->BlockHandler;
	screen->BlockHandler = wildcat_block_handler;

	ret = -EIO;
	if (!wildcat_kms_screen_init(screen))
		goto fail;
	xf86DPMSInit(screen, xf86DPMSSet, 0);
	if (!wildcat_cursor_init(screen))
		goto fail;
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "X image byte order=%s, bitmap bit order=%s, %s cursor enabled\n",
		   scrn->imageByteOrder == MSBFirst ? "MSBFirst" : "LSBFirst",
		   scrn->bitmapBitOrder == MSBFirst ? "MSBFirst" : "LSBFirst",
		   wc->cursor_initialized ? "hardware" : "software");
	if (serverGeneration == 1)
		xf86ShowUnusedOptions(scrn->scrnIndex, scrn->options);
	return TRUE;

fail:
	xf86DrvMsg(scrn->scrnIndex, X_ERROR,
		   "ScreenInit failed: %s (%d)\n", strerror(-ret), ret);
	wildcat_present_fini(screen);
	wildcat_dri2_fini(screen);
	wildcat_bo_destroy(&wc->dev, &wc->front);
	return FALSE;
}

Bool wildcat_enter_vt(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (!wildcat_set_master(scrn))
		return FALSE;
	scrn->vtSema = TRUE;
	if (wc->front.fb_id && !wildcat_kms_set_desired_modes(scrn))
		return FALSE;
	return TRUE;
}

void wildcat_leave_vt(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (scrn->pScreen && !wc->closing)
		wildcat_flush_damage(scrn->pScreen);
	wildcat_kms_disable(scrn);
	if (!wc->server_fd && wc->master)
		drmDropMaster(wc->dev.fd);
	wc->master = FALSE;
	scrn->vtSema = FALSE;
}
