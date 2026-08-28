/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <xf86drm.h>

#include "dri2.h"

struct wildcat_dri2_buffer {
	PixmapPtr pixmap;
};

static PixmapPtr wildcat_dri2_drawable_pixmap(DrawablePtr drawable)
{
	if (drawable->type == DRAWABLE_PIXMAP)
		return (PixmapPtr)drawable;
	return drawable->pScreen->GetWindowPixmap((WindowPtr)drawable);
}

static Bool wildcat_dri2_attachment_supported(unsigned int attachment)
{
	switch (attachment) {
	case DRI2BufferAccum:
	case DRI2BufferBackLeft:
	case DRI2BufferBackRight:
	case DRI2BufferFakeFrontLeft:
	case DRI2BufferFakeFrontRight:
	case DRI2BufferFrontLeft:
	case DRI2BufferFrontRight:
		return TRUE;
	default:
		return FALSE;
	}
}

static DRI2BufferPtr wildcat_dri2_create_buffer(DrawablePtr drawable,
						 unsigned int attachment,
						 unsigned int format)
{
	ScreenPtr screen = drawable->pScreen;
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	struct wildcat_dri2_buffer *private;
	struct drm_gem_flink flink = { 0 };
	DRI2BufferPtr buffer;
	struct wildcat_bo *bo;
	PixmapPtr pixmap = NULL;
	int depth;

	buffer = calloc(1, sizeof(*buffer));
	private = calloc(1, sizeof(*private));
	if (!buffer || !private)
		goto fail;

	if (attachment == DRI2BufferFrontLeft) {
		pixmap = wildcat_dri2_drawable_pixmap(drawable);
		if (pixmap)
			pixmap->refcnt++;
	} else if (wildcat_dri2_attachment_supported(attachment)) {
		depth = format ? (int)format : drawable->depth;
		pixmap = screen->CreatePixmap(screen, drawable->width,
					      drawable->height, depth, 0);
	} else {
		xf86DrvMsg(scrn->scrnIndex, X_WARNING,
			   "DRI2 buffer attachment %u is unsupported\n",
			   attachment);
	}
	if (!pixmap)
		goto fail;

	bo = wildcat_pixmap_get_bo(pixmap);
	if (!bo || !bo->handle || !bo->pitch)
		goto fail_pixmap;
	flink.handle = bo->handle;
	if (drmIoctl(wc->dev.fd, DRM_IOCTL_GEM_FLINK, &flink)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "DRI2 failed to flink pixmap BO %u: %s\n",
			   bo->handle, strerror(errno));
		goto fail_pixmap;
	}

	buffer->attachment = attachment;
	buffer->name = flink.name;
	buffer->pitch = bo->pitch;
	buffer->cpp = pixmap->drawable.bitsPerPixel / 8;
	buffer->flags = 0;
	buffer->format = format;
	buffer->driverPrivate = private;
	private->pixmap = pixmap;
	return buffer;

fail_pixmap:
	screen->DestroyPixmap(pixmap);
fail:
	free(private);
	free(buffer);
	return NULL;
}

static void wildcat_dri2_destroy_buffer(DrawablePtr drawable,
					DRI2BufferPtr buffer)
{
	struct wildcat_dri2_buffer *private;

	(void)drawable;
	if (!buffer)
		return;
	private = buffer->driverPrivate;
	if (private) {
		if (private->pixmap)
			private->pixmap->drawable.pScreen->DestroyPixmap(private->pixmap);
		free(private);
	}
	free(buffer);
}

static void wildcat_dri2_copy_region(DrawablePtr drawable, RegionPtr region,
				     DRI2BufferPtr destination,
				     DRI2BufferPtr source)
{
	struct wildcat_dri2_buffer *src_private = source->driverPrivate;
	struct wildcat_dri2_buffer *dst_private = destination->driverPrivate;
	DrawablePtr src;
	DrawablePtr dst;
	RegionPtr clip;
	GCPtr gc;

	if (!src_private || !dst_private || !src_private->pixmap ||
	    !dst_private->pixmap)
		return;
	src = source->attachment == DRI2BufferFrontLeft ?
		drawable : &src_private->pixmap->drawable;
	dst = destination->attachment == DRI2BufferFrontLeft ?
		drawable : &dst_private->pixmap->drawable;

	gc = GetScratchGC(dst->depth, drawable->pScreen);
	if (!gc)
		return;
	clip = RegionCreate(NULL, 0);
	if (!clip || !RegionCopy(clip, region)) {
		if (clip)
			RegionDestroy(clip);
		FreeScratchGC(gc);
		return;
	}
	(*gc->funcs->ChangeClip)(gc, CT_REGION, clip, 0);
	ValidateGC(dst, gc);
	gc->ops->CopyArea(src, dst, gc, 0, 0, drawable->width,
			  drawable->height, 0, 0);
	FreeScratchGC(gc);
}

Bool wildcat_dri2_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	const char *driver_names[] = { "wildcat" };
	DRI2InfoRec info;

	if (!wc->driver_pixmaps) {
		xf86DrvMsg(scrn->scrnIndex, X_INFO,
			   "DRI2 AIGLX provider disabled without DriverPixmaps\n");
		return TRUE;
	}

	wc->dri2_node = wildcat_primary_node(wc->dev.fd);
	if (!wc->dri2_node) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "DRI2 could not resolve the primary DRM node\n");
		return FALSE;
	}

	memset(&info, 0, sizeof(info));
	info.version = 4;
	info.fd = wc->dev.fd;
	info.driverName = "wildcat";
	info.deviceName = wc->dri2_node;
	info.CreateBuffer = wildcat_dri2_create_buffer;
	info.DestroyBuffer = wildcat_dri2_destroy_buffer;
	info.CopyRegion = wildcat_dri2_copy_region;
	info.numDrivers = 1;
	info.driverNames = driver_names;
	if (!DRI2ScreenInit(screen, &info)) {
		free(wc->dri2_node);
		wc->dri2_node = NULL;
		return FALSE;
	}
	wc->dri2_initialized = TRUE;
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "DRI2 AIGLX provider enabled with wildcat on %s\n",
		   wc->dri2_node);
	return TRUE;
}

void wildcat_dri2_fini(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (wc->dri2_initialized) {
		DRI2CloseScreen(screen);
		wc->dri2_initialized = FALSE;
	}
	free(wc->dri2_node);
	wc->dri2_node = NULL;
}
