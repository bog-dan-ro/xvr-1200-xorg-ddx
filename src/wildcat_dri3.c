/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>

#include "dri3.h"
#if defined(XSYNC) && defined(HAVE_XSHMFENCE)
#include "misyncshm.h"
#endif

#ifdef DRI3

static PixmapPtr wildcat_dri3_pixmap_from_fds(ScreenPtr screen, CARD8 num_fds,
					      const int *fds, CARD16 width,
					      CARD16 height,
					      const CARD32 *strides,
					      const CARD32 *offsets,
					      CARD8 depth, CARD8 bpp,
					      CARD64 modifier)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	PixmapPtr pixmap;
	int owned_fd;

	wc->dri3_import_calls++;
	if (num_fds != 1 || !fds || !strides || !offsets || !width || !height ||
	    depth != 24 || bpp != 32 || offsets[0] != 0 ||
	    modifier != DRM_FORMAT_MOD_INVALID ||
	    strides[0] < (uint32_t)width * 4 || strides[0] > INT_MAX) {
		wc->dri3_import_failures++;
		return NULL;
	}
	owned_fd = fcntl(fds[0], F_DUPFD_CLOEXEC, 3);
	if (owned_fd < 0) {
		wc->dri3_import_failures++;
		return NULL;
	}

	pixmap = screen->CreatePixmap(screen, 0, 0, depth,
				      CREATE_PIXMAP_USAGE_SHARED);
	if (!pixmap) {
		close(owned_fd);
		wc->dri3_import_failures++;
		return NULL;
	}
	if (!screen->ModifyPixmapHeader(pixmap, width, height, depth, bpp,
					strides[0], NULL)) {
		close(owned_fd);
		screen->DestroyPixmap(pixmap);
		wc->dri3_import_failures++;
		return NULL;
	}
	/* SetSharedPixmapBacking consumes owned_fd on both success and failure. */
	if (!screen->SetSharedPixmapBacking(pixmap,
					    (void *)(intptr_t)owned_fd)) {
		screen->DestroyPixmap(pixmap);
		wc->dri3_import_failures++;
		return NULL;
	}
	return pixmap;
}

static PixmapPtr wildcat_dri3_pixmap_from_fd(ScreenPtr screen, int fd,
					     CARD16 width, CARD16 height,
					     CARD16 stride, CARD8 depth,
					     CARD8 bpp)
{
	const CARD32 strides[1] = { stride };
	const CARD32 offsets[1] = { 0 };

	return wildcat_dri3_pixmap_from_fds(screen, 1, &fd, width, height,
					    strides, offsets, depth, bpp,
					    DRM_FORMAT_MOD_INVALID);
}

static int wildcat_dri3_export(PixmapPtr pixmap, int *fd, uint32_t *stride,
			       uint64_t *size)
{
	ScreenPtr screen = pixmap->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_bo *bo;
	void *handle = NULL;

	wc->dri3_export_calls++;
	if (!screen->SharePixmapBacking ||
	    !screen->SharePixmapBacking(pixmap, screen, &handle)) {
		wc->dri3_export_failures++;
		return -1;
	}
	bo = wildcat_pixmap_get_bo(pixmap);
	if (!bo || !bo->handle || !bo->map || !bo->pitch || !bo->size) {
		close((int)(intptr_t)handle);
		wc->dri3_export_failures++;
		return -1;
	}
	*fd = (int)(intptr_t)handle;
	*stride = bo->pitch;
	*size = bo->size;
	return 0;
}

static int wildcat_dri3_fd_from_pixmap(ScreenPtr screen, PixmapPtr pixmap,
				       CARD16 *stride, CARD32 *size)
{
	uint32_t stride32;
	uint64_t size64;
	int fd = -1;

	(void)screen;
	if (!stride || !size ||
	    wildcat_dri3_export(pixmap, &fd, &stride32, &size64) ||
	    stride32 > UINT16_MAX || size64 > UINT32_MAX) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	*stride = stride32;
	*size = size64;
	return fd;
}

static int wildcat_dri3_fds_from_pixmap(ScreenPtr screen, PixmapPtr pixmap,
					int *fds, uint32_t *strides,
					uint32_t *offsets,
					uint64_t *modifier)
{
	uint64_t size;

	(void)screen;
	if (!fds || !strides || !offsets || !modifier ||
	    wildcat_dri3_export(pixmap, &fds[0], &strides[0], &size))
		return 0;
	offsets[0] = 0;
	*modifier = DRM_FORMAT_MOD_INVALID;
	return 1;
}

/*
 * Resolve the primary node path for this fd.  Asking libdrm for the device
 * and taking nodes[DRM_NODE_PRIMARY] is unambiguous; wc->dev.node cannot be
 * trusted, because the server-fd path stores the literal "server-fd" when
 * the platform device carried no path.
 */
char *wildcat_primary_node(int fd)
{
	drmDevicePtr device;
	char *path = NULL;

	if (drmGetDevice2(fd, 0, &device))
		return NULL;
	if ((device->available_nodes & (1 << DRM_NODE_PRIMARY)) &&
	    device->nodes[DRM_NODE_PRIMARY])
		path = strdup(device->nodes[DRM_NODE_PRIMARY]);
	drmFreeDevice(&device);
	return path;
}

/*
 * Hand a DRI3 client its own authenticated fd on the PRIMARY node.
 *
 * Deliberately not the render node, which is what glamor's equivalent
 * normally returns.  The Wildcat uAPI puts submission behind DRM_AUTH, and
 * DRM core refuses a render client every ioctl that is not DRM_RENDER_ALLOW
 * -- which includes MODE_CREATE_DUMB, GETCRTC and GETRESOURCES.  A Mesa
 * client on a render fd would therefore lose its scanout query, its command
 * buffer object and softpipe's own back buffer.  Measured on hardware by
 * drm-wildcat tests/wcauth: CREATE_DUMB on renderD128 is "Permission denied".
 *
 * A fresh fd per call: dri3_send_open_reply() takes ownership of whatever we
 * return (and closes it on failure), and the client closes it when done, so
 * returning the server's own fd -- or a dup of it -- would eventually take
 * the master fd out from under the X server.
 *
 * Authentication mirrors glamor_dri3_open_client(): a fresh primary fd is
 * unauthenticated, so ask it for its magic and have the server's master fd
 * bless it.  drmGetMagic() failing with EACCES means the node handed us a
 * render fd after all, which this driver cannot use, so fail rather than
 * return something the client cannot draw on.
 */
static int wildcat_dri3_open_client(ClientPtr client, ScreenPtr screen,
				    RRProviderPtr provider, int *fdp)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	drm_magic_t magic;
	int fd;

	(void)client;
	(void)provider;
	wc->dri3_open_calls++;
	if (!wc->dri3_node) {
		wc->dri3_open_failures++;
		return BadMatch;
	}
	fd = open(wc->dri3_node, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		wc->dri3_open_failures++;
		return BadAlloc;
	}
	if (drmGetMagic(fd, &magic) < 0 ||
	    drmAuthMagic(wc->dev.fd, magic) < 0) {
		close(fd);
		wc->dri3_open_failures++;
		return BadMatch;
	}
	if (!wildcat_x11_register(screen, client, fd)) {
		close(fd);
		wc->dri3_open_failures++;
		return BadMatch;
	}
	*fdp = fd;
	return Success;
}

static const dri3_screen_info_rec wildcat_dri3_info = {
	.version = 2,
	.open = NULL,
	.pixmap_from_fd = wildcat_dri3_pixmap_from_fd,
	.fd_from_pixmap = wildcat_dri3_fd_from_pixmap,
	.open_client = wildcat_dri3_open_client,
	.pixmap_from_fds = wildcat_dri3_pixmap_from_fds,
	.fds_from_pixmap = wildcat_dri3_fds_from_pixmap,
	/*
	 * Keep protocol negotiation at 1.0. Xorg's v1.2 format mapper hard-codes
	 * depth-24 to canonical XR24, while native big-endian X pixels are BX24.
	 */
	.get_formats = NULL,
	.get_modifiers = NULL,
	.get_drawable_modifiers = NULL,
};

#endif

Bool wildcat_dri3_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
	struct wildcat_screen *wc = WILDCATPTR(scrn);

	if (!wc->dri3_pixmaps)
		return TRUE;
	if (!wc->driver_pixmaps) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "DRI3Pixmaps requires DriverPixmaps\n");
		return FALSE;
	}
#ifdef DRI3
	if (wc->dri3_open) {
		wc->dri3_node = wildcat_primary_node(wc->dev.fd);
		if (!wc->dri3_node)
			xf86DrvMsg(scrn->scrnIndex, X_WARNING,
				   "DRI3Open: no primary node for this device; "
				   "device open stays disabled\n");
	}
	/*
	 * Install the shm-fence screen hooks.  Every DRI3 client follows its
	 * pixmap with DRI3FenceFromFD on the same drawable, and without these
	 * hooks miSyncInitFenceFromFD() has no SyncFdScreenFuncs to call and
	 * returns BadMatch (xorg-server miext/sync/misyncfd.c:52) -- which
	 * fails the client's buffer allocation and leaves it with no colour
	 * buffer at all.  In xorg-server 21.1.24 the only caller of this is
	 * glamor_sync_init(), so a driver that does not use glamor has to do
	 * it itself.
	 */
#if defined(XSYNC) && defined(HAVE_XSHMFENCE)
	if (!miSyncShmScreenInit(screen)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "DRI3: miSyncShmScreenInit failed; DRI3 clients "
			   "could not create their fences\n");
		return FALSE;
	}
#else
#error "DRI3 requires an Xorg SDK with XSYNC and xshmfence"
#endif
	if (!dri3_screen_init(screen, &wildcat_dri3_info))
		return FALSE;
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "DRI3 PRIME pixmap import/export enabled; protocol capped at "
		   "1.0 for host-order BX24, device open %s\n",
		   wc->dri3_node ? wc->dri3_node : "disabled");
	return TRUE;
#else
	xf86DrvMsg(scrn->scrnIndex, X_ERROR,
		   "DRI3Pixmaps requested but this Xorg SDK was built without DRI3\n");
	return FALSE;
#endif
}
