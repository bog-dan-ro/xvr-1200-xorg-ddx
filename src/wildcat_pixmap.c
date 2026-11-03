/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include <drm_fourcc.h>

static Bool wildcat_pixmap_is_front(PixmapPtr pixmap)
{
	ScreenPtr screen;

	if (!pixmap)
		return FALSE;
	screen = pixmap->drawable.pScreen;
	return screen && pixmap == screen->GetScreenPixmap(screen);
}

static uint32_t wildcat_pixmap_format(int depth, int bpp)
{
	if (depth == 24 && bpp == 32)
		return wildcat_format_host_xrgb8888();
	if (depth == 32 && bpp == 32)
		return wildcat_format_host_argb8888();
	if (depth == 16 && bpp == 16) {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		return DRM_FORMAT_BGR565;
#else
		return DRM_FORMAT_RGB565;
#endif
	}
	if (depth == 8 && bpp == 8)
		return DRM_FORMAT_R8;
	return 0;
}

static struct wildcat_screen *wildcat_pixmap_screen(PixmapPtr pixmap)
{
	if (!pixmap || !pixmap->drawable.pScreen)
		return NULL;
	return WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));
}

static struct wildcat_pixmap *wildcat_pixmap_private(PixmapPtr pixmap)
{
	return wildcat_exa_pixmap_private(pixmap);
}

static struct wildcat_bo *wildcat_pixmap_bo(PixmapPtr pixmap,
					    struct wildcat_pixmap **private)
{
	struct wildcat_screen *wc = wildcat_pixmap_screen(pixmap);
	struct wildcat_pixmap *pixmap_private;

	if (private)
		*private = NULL;
	if (!wc)
		return NULL;
	if (wildcat_pixmap_is_front(pixmap))
		return &wc->front;
	pixmap_private = wildcat_pixmap_private(pixmap);
	if (!pixmap_private || !pixmap_private->bo.handle)
		return NULL;
	if (private)
		*private = pixmap_private;
	return &pixmap_private->bo;
}

struct wildcat_bo *wildcat_pixmap_get_bo(PixmapPtr pixmap)
{
	return wildcat_pixmap_bo(pixmap, NULL);
}

void *wildcat_pixmap_create(ScreenPtr screen, int width, int height,
			    int depth, int usage_hint, int bpp,
			    int *new_pitch)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_pixmap *pixmap;
	uint32_t format;
	int ret;

	(void)usage_hint;
	if (!wc || !new_pitch || width < 0 || height < 0)
		return NULL;
	format = wildcat_pixmap_format(depth, bpp);
	if (!format)
		return NULL;

	pixmap = calloc(1, sizeof(*pixmap));
	if (!pixmap) {
		wc->pixmap_create_failures++;
		return NULL;
	}
	pixmap->bo.prime_fd = -1;
	pixmap->width = width;
	pixmap->height = height;
	pixmap->depth = depth;
	pixmap->bpp = bpp;
	pixmap->format = format;
	*new_pitch = 0;

	/* Shared scratch pixmaps receive their actual BO in SetSharedPixmapBacking. */
	if (width && height) {
		ret = wildcat_bo_create_dumb(&wc->dev, &pixmap->bo, width, height,
					      bpp);
		if (ret)
			goto fail;
		pixmap->bo.format = format;
		ret = wildcat_bo_map(&wc->dev, &pixmap->bo);
		if (ret)
			goto fail;
		pixmap->stride = pixmap->bo.pitch;
		pixmap->authority = WILDCAT_PIXMAP_AUTHORITY_SHMEM;
		*new_pitch = pixmap->stride;
	}

	wc->pixmap_create_calls++;
	wc->pixmap_live++;
	if (wc->pixmap_live > wc->pixmap_peak)
		wc->pixmap_peak = wc->pixmap_live;
	return pixmap;

fail:
	wc->pixmap_create_failures++;
	wildcat_bo_destroy(&wc->dev, &pixmap->bo);
	free(pixmap);
	return NULL;
}

void wildcat_pixmap_destroy(ScreenPtr screen, void *driver_private)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_pixmap *pixmap = driver_private;

	if (!wc || !pixmap)
		return;
	if (pixmap->map_count)
		wildcat_bo_cpu_end(&pixmap->bo, pixmap->cpu_write);
	wildcat_bo_destroy(&wc->dev, &pixmap->bo);
	free(pixmap);
	wc->pixmap_destroy_calls++;
	if (wc->pixmap_live)
		wc->pixmap_live--;
}

Bool wildcat_pixmap_modify_header(PixmapPtr pixmap, int width, int height,
				  int depth, int bpp, int stride,
				  void *pixmap_data)
{
	struct wildcat_pixmap *private = wildcat_pixmap_private(pixmap);
	uint64_t required;

	if (!private || pixmap_data)
		return FALSE;
	if (width <= 0)
		width = pixmap->drawable.width;
	if (height <= 0)
		height = pixmap->drawable.height;
	if (depth <= 0)
		depth = pixmap->drawable.depth;
	if (bpp <= 0)
		bpp = pixmap->drawable.bitsPerPixel;
	if (stride <= 0)
		stride = private->bo.handle ? private->bo.pitch : private->stride;
	if (width < 0 || height < 0 || stride < 0 ||
	    wildcat_pixmap_format(depth, bpp) != private->format)
		return FALSE;
	if (private->bo.handle) {
		required = (uint64_t)stride * height;
		if ((uint64_t)width * bpp > (uint64_t)stride * 8 ||
		    required > private->bo.size)
			return FALSE;
	}

	private->width = width;
	private->height = height;
	private->depth = depth;
	private->bpp = bpp;
	private->stride = stride;
	pixmap->drawable.width = width;
	pixmap->drawable.height = height;
	pixmap->drawable.depth = depth;
	pixmap->drawable.bitsPerPixel = bpp;
	if (!private->bo.handle) {
		pixmap->devPrivate.ptr = NULL;
		pixmap->devKind = stride;
		return TRUE;
	}

	pixmap->devPrivate.ptr = private->bo.map;
	pixmap->devKind = private->bo.pitch;
	return TRUE;
}

Bool wildcat_pixmap_is_offscreen(PixmapPtr pixmap)
{
	struct wildcat_pixmap *private;

	if (wildcat_pixmap_is_front(pixmap))
		return TRUE;
	private = wildcat_pixmap_private(pixmap);
	return private && private->bo.handle && private->bo.map &&
		private->authority == WILDCAT_PIXMAP_AUTHORITY_SHMEM;
}

Bool wildcat_pixmap_share(PixmapPtr pixmap, ScreenPtr secondary, void **handle)
{
	struct wildcat_screen *wc = wildcat_pixmap_screen(pixmap);
	struct wildcat_pixmap *private = NULL;
	struct wildcat_bo *bo;
	int prime_fd;
	int ret;

	(void)secondary;
	if (!wc || !handle)
		return FALSE;
	bo = wildcat_pixmap_bo(pixmap, &private);
	if (!bo)
		return FALSE;
	ret = wildcat_bo_export_prime(&wc->dev, bo, &prime_fd);
	if (ret) {
		wc->pixmap_export_failures++;
		return FALSE;
	}
	if (private)
		private->exported = TRUE;
	*handle = (void *)(intptr_t)prime_fd;
	wc->pixmap_export_calls++;
	return TRUE;
}

Bool wildcat_pixmap_set_shared(PixmapPtr pixmap, void *handle)
{
	struct wildcat_screen *wc = wildcat_pixmap_screen(pixmap);
	struct wildcat_pixmap *private = wildcat_pixmap_private(pixmap);
	int prime_fd = (int)(intptr_t)handle;
	uint64_t minimum_size;
	uint32_t format;
	int ret;

	if (!wc || !private) {
		if (prime_fd >= 0)
			close(prime_fd);
		return FALSE;
	}
	if (prime_fd == -1) {
		wildcat_bo_destroy(&wc->dev, &private->bo);
		private->authority = WILDCAT_PIXMAP_AUTHORITY_NONE;
		private->imported = FALSE;
		return TRUE;
	}
	if (prime_fd < 0)
		return FALSE;
	if (!pixmap->drawable.width || !pixmap->drawable.height ||
	    pixmap->devKind <= 0) {
		close(prime_fd);
		return FALSE;
	}
	format = wildcat_pixmap_format(pixmap->drawable.depth,
				       pixmap->drawable.bitsPerPixel);
	if (!format) {
		close(prime_fd);
		return FALSE;
	}
	minimum_size = (uint64_t)(unsigned)pixmap->devKind *
		(unsigned)pixmap->drawable.height;

	wildcat_bo_destroy(&wc->dev, &private->bo);
	ret = wildcat_bo_import_prime(&wc->dev, &private->bo, prime_fd,
				      pixmap->drawable.width,
				      pixmap->drawable.height,
				      pixmap->drawable.bitsPerPixel, format,
				      pixmap->devKind, minimum_size);
	close(prime_fd);
	if (!ret)
		ret = wildcat_bo_map(&wc->dev, &private->bo);
	if (ret) {
		wildcat_bo_destroy(&wc->dev, &private->bo);
		wc->pixmap_import_failures++;
		return FALSE;
	}
	private->width = private->bo.width;
	private->height = private->bo.height;
	private->depth = pixmap->drawable.depth;
	private->bpp = private->bo.bpp;
	private->stride = private->bo.pitch;
	private->format = format;
	private->authority = WILDCAT_PIXMAP_AUTHORITY_SHMEM;
	private->imported = TRUE;
	wc->pixmap_import_calls++;
	return TRUE;
}

Bool wildcat_pixmap_prepare_access(PixmapPtr pixmap, int index)
{
	struct wildcat_screen *wc = wildcat_pixmap_screen(pixmap);
	struct wildcat_pixmap *private = NULL;
	struct wildcat_bo *bo;
	Bool write;
	int ret;

	if (!wc)
		return FALSE;
	bo = wildcat_pixmap_bo(pixmap, &private);
	if (!bo || !bo->map)
		return FALSE;
	write = index == EXA_PREPARE_DEST || index == EXA_PREPARE_AUX_DEST;
	if (wildcat_pixmap_is_front(pixmap)) {
		if (!wildcat_x11_materialize(pixmap->drawable.pScreen, write))
			return FALSE;
	} else if (!wildcat_x11_read_pixmap(pixmap)) {
		return FALSE;
	}
	ret = wildcat_bo_cpu_begin(bo, write);
	if (ret)
		return FALSE;
	if (wildcat_pixmap_is_front(pixmap)) {
		wildcat_exa_forget_hardware(wc);
		wc->front_map_count++;
		wc->front_cpu_write = write;
		wc->prepare_access_calls++;
	} else {
		private->map_count++;
		private->cpu_write = write;
		wc->pixmap_prepare_access_calls++;
	}
	pixmap->devPrivate.ptr = bo->map;
	pixmap->devKind = bo->pitch;
	return TRUE;
}

void wildcat_pixmap_finish_access(PixmapPtr pixmap, int index)
{
	struct wildcat_screen *wc = wildcat_pixmap_screen(pixmap);
	struct wildcat_pixmap *private = NULL;
	struct wildcat_bo *bo;
	Bool write;

	(void)index;
	if (!wc)
		return;
	bo = wildcat_pixmap_bo(pixmap, &private);
	if (!bo)
		return;
	if (wildcat_pixmap_is_front(pixmap)) {
		if (!wc->front_map_count)
			return;
		wc->front_map_count--;
		write = wc->front_cpu_write;
		wc->finish_access_calls++;
	} else {
		if (!private->map_count)
			return;
		private->map_count--;
		write = private->cpu_write;
		wc->pixmap_finish_access_calls++;
	}
	wildcat_bo_cpu_end(bo, write);
}
