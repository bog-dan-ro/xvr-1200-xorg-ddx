/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <limits.h>
#include <string.h>

#include "exa.h"
#include "xf86Module.h"

static struct {
	ExaDriverPtr (*driver_alloc)(void);
	Bool (*driver_init)(ScreenPtr screen, ExaDriverPtr exa);
	void (*driver_fini)(ScreenPtr screen);
	void *(*get_pixmap_private)(PixmapPtr pixmap);
} wildcat_exa_api;

Bool wildcat_exa_load(ScrnInfoPtr scrn, void *module)
{
	wildcat_exa_api.driver_alloc =
		LoaderSymbolFromModule(module, "exaDriverAlloc");
	wildcat_exa_api.driver_init =
		LoaderSymbolFromModule(module, "exaDriverInit");
	wildcat_exa_api.driver_fini =
		LoaderSymbolFromModule(module, "exaDriverFini");
	wildcat_exa_api.get_pixmap_private =
		LoaderSymbolFromModule(module, "exaGetPixmapDriverPrivate");
	if (!wildcat_exa_api.driver_alloc || !wildcat_exa_api.driver_init ||
	    !wildcat_exa_api.driver_fini ||
	    !wildcat_exa_api.get_pixmap_private) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "EXA module is missing the required driver API\n");
		memset(&wildcat_exa_api, 0, sizeof(wildcat_exa_api));
		return FALSE;
	}
	return TRUE;
}

void *wildcat_exa_pixmap_private(PixmapPtr pixmap)
{
	if (!pixmap || !wildcat_exa_api.get_pixmap_private)
		return NULL;
	return wildcat_exa_api.get_pixmap_private(pixmap);
}

static Bool wildcat_is_front(PixmapPtr pixmap)
{
	ScreenPtr screen;

	if (!pixmap)
		return FALSE;
	screen = pixmap->drawable.pScreen;
	return screen && pixmap == screen->GetScreenPixmap(screen);
}

void wildcat_exa_forget_hardware(struct wildcat_screen *wc)
{
	if (wc && wc->hardware_valid_initialized)
		RegionEmpty(&wc->hardware_valid);
}

/*
 * Declare the whole scanout hardware-owned.  Same meaning as the per-rectangle
 * record below -- these pixels are already correct in VRAM, so the shadow
 * upload must not touch them -- but for a full-screen 3D frame rather than a
 * 2D blit.  Used by ScanoutDirect; see wildcat_present.c.
 */
void wildcat_exa_claim_scanout(struct wildcat_screen *wc, ScreenPtr screen)
{
	BoxRec box = {
		.x1 = 0,
		.y1 = 0,
		.x2 = screen->width,
		.y2 = screen->height,
	};
	RegionRec all;

	if (!wc || !wc->hardware_valid_initialized)
		return;
	if (wc->x11_initialized)
		RegionEmpty(&wc->present_valid);
	RegionInit(&all, &box, 1);
	RegionUnion(&wc->hardware_valid, &wc->hardware_valid, &all);
	RegionUninit(&all);
}

static void wildcat_exa_record_hardware(struct wildcat_screen *wc,
					const struct wildcat_rect *rect)
{
	BoxRec box = {
		.x1 = rect->x1,
		.y1 = rect->y1,
		.x2 = rect->x2,
		.y2 = rect->y2,
	};
	RegionRec one;

	if (!wc->hardware_valid_initialized)
		return;
	if (wc->x11_initialized)
		RegionEmpty(&wc->present_valid);
	RegionInit(&one, &box, 1);
	RegionUnion(&wc->hardware_valid, &wc->hardware_valid, &one);
	RegionUninit(&one);
}

static Bool wildcat_exa_rect(struct wildcat_screen *wc, int x, int y,
			     int width, int height,
			     struct wildcat_rect *rect)
{
	if (!wc || x < 0 || y < 0 || width <= 0 || height <= 0 ||
	    (uint64_t)(unsigned)x + (unsigned)width > wc->front.width ||
	    (uint64_t)(unsigned)y + (unsigned)height > wc->front.height)
		return FALSE;
	*rect = (struct wildcat_rect){
		.x1 = x,
		.y1 = y,
		.x2 = x + width,
		.y2 = y + height,
	};
	return TRUE;
}

static enum wildcat_size_bucket wildcat_exa_size_bucket(uint64_t pixels)
{
	if (pixels <= WILDCAT_SIZE_TINY_MAX_PIXELS)
		return WILDCAT_SIZE_TINY;
	if (pixels <= WILDCAT_SIZE_SMALL_MAX_PIXELS)
		return WILDCAT_SIZE_SMALL;
	if (pixels <= WILDCAT_SIZE_MEDIUM_MAX_PIXELS)
		return WILDCAT_SIZE_MEDIUM;
	return WILDCAT_SIZE_LARGE;
}

static Bool wildcat_exa_prepare_solid(PixmapPtr pixmap, int alu,
				      Pixel planemask, Pixel foreground)
{
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));

	if (!wc->accel_solid) {
		wc->solid_rejected_disabled++;
		wc->solid_prepare_rejected++;
		return FALSE;
	}
	if (!wildcat_is_front(pixmap)) {
		wc->solid_rejected_front++;
		wc->solid_prepare_rejected++;
		return FALSE;
	}
	if (alu != GXcopy) {
		wc->solid_rejected_alu++;
		wc->solid_prepare_rejected++;
		return FALSE;
	}
	if ((planemask & 0x00ffffffUL) != 0x00ffffffUL) {
		wc->solid_rejected_planemask++;
		wc->solid_prepare_rejected++;
		return FALSE;
	}
	wc->solid_color = foreground & 0x00ffffffUL;
	wc->solid_prepare_accepted++;
	return TRUE;
}

static void wildcat_exa_solid(PixmapPtr pixmap, int x1, int y1,
			      int x2, int y2)
{
	ScreenPtr screen = pixmap->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_rect rect;
	uint64_t pixels;
	uint32_t y;
	int ret;

	if (!wildcat_exa_rect(wc, x1, y1, x2 - x1, y2 - y1, &rect)) {
		wc->solid_invalid_rects++;
		return;
	}
	pixels = (uint64_t)(x2 - x1) * (y2 - y1);
	wc->solid_calls++;
	wc->solid_pixels += pixels;
	wc->solid_buckets[wildcat_exa_size_bucket(pixels)]++;

	if (pixels >= (uint64_t)wc->min_solid_pixels &&
	    wildcat_flush_damage(screen)) {
		for (y = rect.y1; y < rect.y2; ++y) {
			uint32_t *row = (uint32_t *)((uint8_t *)wc->front.map +
						    (size_t)y * wc->front.pitch);
			uint32_t x;

			for (x = rect.x1; x < rect.x2; ++x)
				row[x] = wc->solid_color;
		}
		ret = wildcat_2d_fill(&wc->dev, &wc->front, &rect,
				      wc->solid_color);
		if (!ret) {
			wc->solid_hw_calls++;
			wildcat_exa_record_hardware(wc, &rect);
			return;
		}
		wc->solid_failures++;
		if (ret == -ETIMEDOUT)
			wc->solid_timeouts++;
		wc->solid_disable_errno = ret;
		wc->accel_solid = FALSE;
		xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
			   "disabling 2D Solid after ioctl failure: %s (%d); "
			   "the shmem mirror will be recovered by DirtyFB\n",
			   strerror(-ret), ret);
		return;
	}

	wildcat_exa_forget_hardware(wc);
	for (y = rect.y1; y < rect.y2; ++y) {
		uint32_t *row = (uint32_t *)((uint8_t *)wc->front.map +
					    (size_t)y * wc->front.pitch);
		uint32_t x;

		for (x = rect.x1; x < rect.x2; ++x)
			row[x] = wc->solid_color;
	}
	wc->solid_sw_calls++;
}

static void wildcat_exa_done_solid(PixmapPtr pixmap)
{
	(void)pixmap;
}

static Bool wildcat_exa_prepare_copy(PixmapPtr source, PixmapPtr destination,
				     int x_direction, int y_direction,
				     int alu, Pixel planemask)
{
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(destination->drawable.pScreen));

	(void)x_direction;
	(void)y_direction;
	if (wildcat_x11_prepare_copy(source, destination, alu, planemask))
		return TRUE;
	if (!wc->accel_copy) {
		wc->copy_rejected_disabled++;
		wc->copy_prepare_rejected++;
		return FALSE;
	}
	if (!wildcat_is_front(source)) {
		wc->copy_rejected_front++;
		wc->copy_prepare_rejected++;
		return FALSE;
	}
	if (destination != source) {
		wc->copy_rejected_pixmap++;
		wc->copy_prepare_rejected++;
		return FALSE;
	}
	if (alu != GXcopy) {
		wc->copy_rejected_alu++;
		wc->copy_prepare_rejected++;
		return FALSE;
	}
	if ((planemask & 0x00ffffffUL) != 0x00ffffffUL) {
		wc->copy_rejected_planemask++;
		wc->copy_prepare_rejected++;
		return FALSE;
	}
	wc->copy_prepare_accepted++;
	return TRUE;
}

static void wildcat_exa_mirror_copy(struct wildcat_screen *wc,
				    int source_x, int source_y,
				    int destination_x, int destination_y,
				    int width, int height)
{
	uint8_t *base = wc->front.map;
	int y;

	if (destination_y > source_y) {
		for (y = height - 1; y >= 0; --y) {
			uint8_t *source = base +
				(size_t)(source_y + y) * wc->front.pitch +
				(size_t)source_x * 4;
			uint8_t *destination = base +
				(size_t)(destination_y + y) * wc->front.pitch +
				(size_t)destination_x * 4;

			memmove(destination, source, (size_t)width * 4);
		}
	} else {
		for (y = 0; y < height; ++y) {
			uint8_t *source = base +
				(size_t)(source_y + y) * wc->front.pitch +
				(size_t)source_x * 4;
			uint8_t *destination = base +
				(size_t)(destination_y + y) * wc->front.pitch +
				(size_t)destination_x * 4;

			memmove(destination, source, (size_t)width * 4);
		}
	}
}

static void wildcat_exa_copy(PixmapPtr destination, int source_x,
			     int source_y, int destination_x,
			     int destination_y, int width, int height)
{
	ScreenPtr screen = destination->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_rect rect;
	uint64_t pixels;
	int ret;

	if (wc->native_copy_source) {
		if (!wildcat_x11_copy(destination, source_x, source_y,
				      destination_x, destination_y, width, height))
			xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
				   "native X presentation failed: %s\n", strerror(errno));
		return;
	}
	if (!wildcat_exa_rect(wc, destination_x, destination_y, width, height,
			      &rect) ||
	    source_x < 0 || source_y < 0 ||
	    (uint64_t)(unsigned)source_x + (unsigned)width > wc->front.width ||
	    (uint64_t)(unsigned)source_y + (unsigned)height > wc->front.height) {
		wc->copy_invalid_rects++;
		return;
	}
	pixels = (uint64_t)width * height;
	wc->copy_calls++;
	wc->copy_pixels += pixels;
	wc->copy_buckets[wildcat_exa_size_bucket(pixels)]++;

	if (pixels >= (uint64_t)wc->min_copy_pixels &&
	    wildcat_flush_damage(screen)) {
		wildcat_exa_mirror_copy(wc, source_x, source_y, destination_x,
					destination_y, width, height);
		ret = wildcat_2d_copy(&wc->dev, &wc->front, &rect,
				      source_x, source_y);
		if (!ret) {
			wc->copy_hw_calls++;
			wildcat_exa_record_hardware(wc, &rect);
			return;
		}
		wc->copy_failures++;
		if (ret == -ETIMEDOUT)
			wc->copy_timeouts++;
		wc->copy_disable_errno = ret;
		wc->accel_copy = FALSE;
		xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
			   "disabling 2D Copy after ioctl failure: %s (%d); "
			   "the shmem mirror will be recovered by DirtyFB\n",
			   strerror(-ret), ret);
		return;
	}

	wildcat_exa_forget_hardware(wc);
	wildcat_exa_mirror_copy(wc, source_x, source_y, destination_x,
				destination_y, width, height);
	wc->copy_sw_calls++;
}

static void wildcat_exa_done_copy(PixmapPtr pixmap)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));

	wc->native_copy_source = NULL;
}

static Bool wildcat_exa_upload(PixmapPtr pixmap, int x, int y,
			       int width, int height, char *source,
			       int source_pitch)
{
	struct wildcat_screen *wc =
		WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));
	ScreenPtr screen = pixmap->drawable.pScreen;
	struct wildcat_rect rect;
	uint8_t *destination;
	uint64_t pixels;
	int ret;
	int row;

	if (!wc->accel_upload) {
		wc->upload_rejected++;
		return FALSE;
	}
	if (!wildcat_is_front(pixmap)) {
		wc->upload_rejected++;
		wc->upload_rejected_front++;
		return FALSE;
	}
	if (!source) {
		wc->upload_rejected++;
		wc->upload_rejected_source++;
		return FALSE;
	}
	if (width <= 0 || width > INT_MAX / 4 || source_pitch < width * 4) {
		wc->upload_rejected++;
		wc->upload_rejected_pitch++;
		return FALSE;
	}
	if (!wildcat_exa_rect(wc, x, y, width, height, &rect)) {
		wc->upload_rejected++;
		wc->upload_rejected_bounds++;
		return FALSE;
	}
	pixels = (uint64_t)width * height;
	destination = (uint8_t *)wc->front.map +
		(size_t)y * wc->front.pitch + (size_t)x * 4;

	/*
	 * Flush older shadow damage first so the direct image-write cannot be
	 * overtaken by an upload of stale rows.  Keep the shmem mirror exact in
	 * either arm: DownloadFromScreen reads it, and it is the recovery source
	 * if this ioctl or a later engine operation fails.
	 */
	if (!wc->upload_hw_disabled && wildcat_flush_damage(screen)) {
		for (row = 0; row < height; ++row)
			memcpy(destination + (size_t)row * wc->front.pitch,
			       source + (size_t)row * source_pitch,
			       (size_t)width * 4);
		ret = wildcat_2d_upload(&wc->dev, &wc->front, &rect, source,
					  (uint32_t)source_pitch);
		if (!ret) {
			wc->upload_hw_calls++;
			wildcat_exa_record_hardware(wc, &rect);
			goto counted;
		}
		wc->upload_failures++;
		if (ret == -ETIMEDOUT)
			wc->upload_timeouts++;
		wc->upload_disable_errno = ret;
		wc->upload_hw_disabled = TRUE;
		xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
			   "disabling engine UploadToScreen after ioctl failure: "
			   "%s (%d); retaining the shmem/DirtyFB fallback\n",
			   strerror(-ret), ret);
		wildcat_exa_forget_hardware(wc);
		wc->upload_sw_calls++;
		goto counted;
	}

	/* Old kernel, prior failure, or an older damage flush that must retry. */
	wildcat_exa_forget_hardware(wc);
	for (row = 0; row < height; ++row)
		memcpy(destination + (size_t)row * wc->front.pitch,
		       source + (size_t)row * source_pitch, (size_t)width * 4);
	wc->upload_sw_calls++;

counted:
	wc->upload_calls++;
	wc->upload_bytes += pixels * 4;
	wc->upload_buckets[wildcat_exa_size_bucket(pixels)]++;
	return TRUE;
}

static Bool wildcat_exa_download(PixmapPtr pixmap, int x, int y,
				 int width, int height, char *destination,
				 int destination_pitch)
{
	ScreenPtr screen = pixmap->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_rect rect;
	uint8_t *source;
	int row;

	if (!wildcat_is_front(pixmap) || !destination ||
	    destination_pitch < width * 4 ||
	    !wildcat_exa_rect(wc, x, y, width, height, &rect))
		return FALSE;
	if (!wildcat_x11_materialize(screen, FALSE))
		return FALSE;
	source = (uint8_t *)wc->front.map +
		(size_t)y * wc->front.pitch + (size_t)x * 4;
	for (row = 0; row < height; ++row)
		memcpy(destination + (size_t)row * destination_pitch,
		       source + (size_t)row * wc->front.pitch, (size_t)width * 4);
	wc->download_calls++;
	return TRUE;
}

static int wildcat_exa_mark_sync(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (wc->marker_next >= INT_MAX)
		wc->marker_next = 1;
	else
		wc->marker_next++;
	return wc->marker_next;
}

static void wildcat_exa_wait_marker(ScreenPtr screen, int marker)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	/*
	 * The cached shmem mirror is authoritative and every registered EXA
	 * operation completes its CPU-visible work synchronously.  DirtyFB is a
	 * scanout update, not an EXA CPU-coherence fence; BlockHandler and the
	 * KMS/VT/close paths flush it separately.
	 */
	wc->wait_marker_calls++;
	wc->marker_flushed = marker;
}

static Bool wildcat_exa_prepare_access(PixmapPtr pixmap, int index)
{
	return wildcat_pixmap_prepare_access(pixmap, index);
}

static void wildcat_exa_finish_access(PixmapPtr pixmap, int index)
{
	wildcat_pixmap_finish_access(pixmap, index);
}

Bool wildcat_exa_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	ExaDriverPtr exa;

	if (wc->no_accel)
		return TRUE;
	if (!wildcat_exa_api.driver_alloc || !wildcat_exa_api.driver_init ||
	    !wildcat_exa_api.driver_fini)
		return FALSE;
	exa = wildcat_exa_api.driver_alloc();
	if (!exa)
		return FALSE;
	exa->exa_major = EXA_VERSION_MAJOR;
	exa->exa_minor = EXA_VERSION_MINOR;
	exa->memoryBase = wc->front.map;
	exa->memorySize = wc->front.size;
	exa->offScreenBase = wc->front.size;
	exa->pixmapOffsetAlign = 1;
	exa->pixmapPitchAlign = 1;
	exa->flags = EXA_OFFSCREEN_PIXMAPS;
	if (wc->driver_pixmaps)
		exa->flags |= EXA_HANDLES_PIXMAPS | EXA_MIXED_PIXMAPS;
	/* Xorg 21.1.23 rejects Copy boxes whose exclusive x2/y2 are >= maxX/Y. */
	exa->maxX = wc->front.width + 1;
	exa->maxY = wc->front.height + 1;
	exa->maxPitchBytes = wc->front.pitch;
	exa->PrepareSolid = wildcat_exa_prepare_solid;
	exa->Solid = wildcat_exa_solid;
	exa->DoneSolid = wildcat_exa_done_solid;
	exa->PrepareCopy = wildcat_exa_prepare_copy;
	exa->Copy = wildcat_exa_copy;
	exa->DoneCopy = wildcat_exa_done_copy;
	exa->UploadToScreen = wc->accel_upload ? wildcat_exa_upload : NULL;
	exa->DownloadFromScreen = wildcat_exa_download;
	exa->MarkSync = wildcat_exa_mark_sync;
	exa->WaitMarker = wildcat_exa_wait_marker;
	exa->PrepareAccess = wildcat_exa_prepare_access;
	exa->FinishAccess = wildcat_exa_finish_access;
	if (wc->driver_pixmaps) {
		exa->CreatePixmap2 = wildcat_pixmap_create;
		exa->DestroyPixmap = wildcat_pixmap_destroy;
		exa->ModifyPixmapHeader = wildcat_pixmap_modify_header;
		exa->PixmapIsOffscreen = wildcat_pixmap_is_offscreen;
		exa->SharePixmapBacking = wildcat_pixmap_share;
		exa->SetSharedPixmapBacking = wildcat_pixmap_set_shared;
	}
	RegionInit(&wc->hardware_valid, NullBox, 0);
	wc->hardware_valid_initialized = TRUE;
	if (!wildcat_exa_api.driver_init(screen, exa)) {
		RegionUninit(&wc->hardware_valid);
		wc->hardware_valid_initialized = FALSE;
		free(exa);
		return FALSE;
	}
	wc->exa = exa;
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "EXA initialized on authoritative cached shmem: "
		   "Upload=%s Solid=%s(min %d px) Copy=%s(min %d px), "
			   "driver pixmaps=%s\n",
			   wc->accel_upload ? "on" : "off",
			   wc->accel_solid ? "on" : "off", wc->min_solid_pixels,
			   wc->accel_copy ? "on" : "off", wc->min_copy_pixels,
			   wc->driver_pixmaps ? "on" : "off");
	return TRUE;
}

void wildcat_exa_fini(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (!wc || !wc->exa)
		return;
	wildcat_exa_api.driver_fini(screen);
	if (wc->hardware_valid_initialized) {
		RegionUninit(&wc->hardware_valid);
		wc->hardware_valid_initialized = FALSE;
	}
	free(wc->exa);
	wc->exa = NULL;
}
