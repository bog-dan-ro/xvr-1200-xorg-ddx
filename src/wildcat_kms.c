/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "edid.h"
#include "micmap.h"
#include "xf86cmap.h"
#include "xf86DDC.h"
#include <X11/extensions/dpmsconst.h>

#include <drm_mode.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static void wildcat_mode_from_kmode(ScrnInfoPtr scrn,
				    const drmModeModeInfo *kmode,
				    DisplayModePtr mode)
{
	memset(mode, 0, sizeof(*mode));
	mode->status = MODE_OK;
	mode->Clock = kmode->clock;
	mode->HDisplay = kmode->hdisplay;
	mode->HSyncStart = kmode->hsync_start;
	mode->HSyncEnd = kmode->hsync_end;
	mode->HTotal = kmode->htotal;
	mode->HSkew = kmode->hskew;
	mode->VDisplay = kmode->vdisplay;
	mode->VSyncStart = kmode->vsync_start;
	mode->VSyncEnd = kmode->vsync_end;
	mode->VTotal = kmode->vtotal;
	mode->VScan = kmode->vscan;
	mode->Flags = kmode->flags;
	mode->name = strdup(kmode->name);
	if (kmode->type & DRM_MODE_TYPE_DRIVER)
		mode->type = M_T_DRIVER;
	if (kmode->type & DRM_MODE_TYPE_PREFERRED)
		mode->type |= M_T_PREFERRED;
	xf86SetModeCrtc(mode, scrn->adjustFlags);
}

static void wildcat_mode_to_kmode(const DisplayModeRec *mode,
				  drmModeModeInfo *kmode)
{
	memset(kmode, 0, sizeof(*kmode));
	kmode->clock = mode->Clock;
	kmode->hdisplay = mode->HDisplay;
	kmode->hsync_start = mode->HSyncStart;
	kmode->hsync_end = mode->HSyncEnd;
	kmode->htotal = mode->HTotal;
	kmode->hskew = mode->HSkew;
	kmode->vdisplay = mode->VDisplay;
	kmode->vsync_start = mode->VSyncStart;
	kmode->vsync_end = mode->VSyncEnd;
	kmode->vtotal = mode->VTotal;
	kmode->vscan = mode->VScan;
	kmode->flags = mode->Flags;
	if (mode->name)
		snprintf(kmode->name, sizeof(kmode->name), "%s", mode->name);
	else
		snprintf(kmode->name, sizeof(kmode->name), "%dx%d",
			 mode->HDisplay, mode->VDisplay);
}

static int wildcat_collect_connectors(xf86CrtcPtr crtc, uint32_t *ids,
				      int max_ids)
{
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(crtc->scrn);
	int count = 0;
	int i;

	for (i = 0; i < config->num_output && count < max_ids; i++) {
		xf86OutputPtr output = config->output[i];
		struct wildcat_output *priv = output->driver_private;

		if (output->crtc == crtc && priv)
			ids[count++] = priv->connector_id;
	}
	return count;
}

static Bool wildcat_crtc_set_mode_major(xf86CrtcPtr crtc,
					DisplayModePtr mode,
					Rotation rotation, int x, int y)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;
	drmModeModeInfo kmode;
	uint32_t connector_ids[32];
	int connector_count;

	if (!wc || !priv || !wc->front.fb_id || !mode ||
	    rotation != RR_Rotate_0)
		return FALSE;
	if (crtc->scrn->pScreen && !wildcat_flush_damage(crtc->scrn->pScreen))
		return FALSE;
	connector_count = wildcat_collect_connectors(crtc, connector_ids,
					       ARRAY_SIZE(connector_ids));
	if (!connector_count)
		return drmModeSetCrtc(wc->dev.fd, priv->id, 0, 0, 0,
				      NULL, 0, NULL) == 0;

	wildcat_mode_to_kmode(mode, &kmode);
	if (drmModeSetCrtc(wc->dev.fd, priv->id, wc->front.fb_id, x, y,
			   connector_ids, connector_count, &kmode)) {
		xf86DrvMsg(crtc->scrn->scrnIndex, X_ERROR,
			   "drmModeSetCrtc(%u, fb %u, %s) failed: %s\n",
			   priv->id, wc->front.fb_id, kmode.name,
			   strerror(errno));
		return FALSE;
	}

	crtc->mode = *mode;
	crtc->rotation = rotation;
	crtc->x = x;
	crtc->y = y;
	crtc->active = TRUE;
	xf86DrvMsg(crtc->scrn->scrnIndex, X_INFO,
		   "CRTC %u set to %s at %d,%d on fb %u\n",
		   priv->id, kmode.name, x, y, wc->front.fb_id);
	return TRUE;
}

static void wildcat_crtc_dpms(xf86CrtcPtr crtc, int mode)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;

	if (!wc || !priv || !wc->master)
		return;
	/* Atomic ACTIVE cannot encode standby/suspend. The Wildcat connector
	 * property preserves timing while programming the DAC's four states.
	 * Keep the older kernel fallback for installed drivers without it.
	 */
	{
		uint32_t ids[32];
		int count = wildcat_collect_connectors(crtc, ids, ARRAY_SIZE(ids));
		int i;
		Bool handled = count > 0;

		for (i = 0; i < count; i++) {
			drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(
				wc->dev.fd, ids[i], DRM_MODE_OBJECT_CONNECTOR);
			uint32_t j, property_id = 0;

			if (props) {
				for (j = 0; j < props->count_props; j++) {
					drmModePropertyPtr prop = drmModeGetProperty(
						wc->dev.fd, props->props[j]);

					if (prop && !strcmp(prop->name, "WILDCAT_DPMS"))
						property_id = prop->prop_id;
					if (prop)
						drmModeFreeProperty(prop);
				}
				drmModeFreeObjectProperties(props);
			}
			if (!property_id) {
				handled = FALSE;
				continue;
			}
			if (drmModeConnectorSetProperty(wc->dev.fd, ids[i],
						property_id, mode)) {
				xf86DrvMsg(crtc->scrn->scrnIndex, X_WARNING,
					   "DPMS %d failed: %s\n", mode, strerror(errno));
				return;
			}
		}
		if (handled)
			return;
	}
	if (mode == DPMSModeOn && crtc->mode.HDisplay) {
		wildcat_crtc_set_mode_major(crtc, &crtc->mode, crtc->rotation,
					    crtc->x, crtc->y);
		return;
	}
	if (mode != DPMSModeOn) {
		drmModeSetCrtc(wc->dev.fd, priv->id, 0, 0, 0, NULL, 0, NULL);
		crtc->active = FALSE;
	}
}

static void wildcat_crtc_gamma_set(xf86CrtcPtr crtc, CARD16 *red,
				   CARD16 *green, CARD16 *blue, int size)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;

	if (!wc || !priv || size <= 0)
		return;
	if (drmModeCrtcSetGamma(wc->dev.fd, priv->id, size,
				red, green, blue) && errno != ENOSYS)
		xf86DrvMsg(crtc->scrn->scrnIndex, X_WARNING,
			   "CRTC %u gamma update failed: %s\n",
			   priv->id, strerror(errno));
}

static void wildcat_crtc_destroy(xf86CrtcPtr crtc)
{
	struct wildcat_screen *wc = WILDCATPTR(crtc->scrn);
	struct wildcat_crtc *priv = crtc->driver_private;

	if (wc && priv)
		wildcat_bo_destroy(&wc->dev, &priv->cursor);
	free(crtc->driver_private);
	crtc->driver_private = NULL;
}

static const xf86CrtcFuncsRec wildcat_crtc_funcs = {
	.dpms = wildcat_crtc_dpms,
	.gamma_set = wildcat_crtc_gamma_set,
	.destroy = wildcat_crtc_destroy,
	.set_mode_major = wildcat_crtc_set_mode_major,
	.set_cursor_position = wildcat_cursor_set_position,
	.show_cursor_check = wildcat_cursor_show,
	.hide_cursor = wildcat_cursor_hide,
	.load_cursor_argb_check = wildcat_cursor_load_argb,
};

static drmModeConnectorPtr wildcat_output_refresh(xf86OutputPtr output)
{
	struct wildcat_screen *wc = WILDCATPTR(output->scrn);
	struct wildcat_output *priv = output->driver_private;
	drmModeConnectorPtr connector;

	connector = drmModeGetConnector(wc->dev.fd, priv->connector_id);
	if (!connector)
		return NULL;
	if (priv->connector)
		drmModeFreeConnector(priv->connector);
	priv->connector = connector;
	output->mm_width = connector->mmWidth;
	output->mm_height = connector->mmHeight;
	return connector;
}

static xf86OutputStatus wildcat_output_detect(xf86OutputPtr output)
{
	drmModeConnectorPtr connector = wildcat_output_refresh(output);

	if (!connector)
		return XF86OutputStatusUnknown;
	switch (connector->connection) {
	case DRM_MODE_CONNECTED:
		return XF86OutputStatusConnected;
	case DRM_MODE_DISCONNECTED:
		return XF86OutputStatusDisconnected;
	default:
		return XF86OutputStatusUnknown;
	}
}

static void wildcat_output_read_edid(xf86OutputPtr output)
{
	struct wildcat_screen *wc = WILDCATPTR(output->scrn);
	struct wildcat_output *priv = output->driver_private;
	drmModeConnectorPtr connector = priv->connector;
	int i;

	if (!connector)
		return;
	for (i = 0; i < connector->count_props; i++) {
		drmModePropertyPtr property =
			drmModeGetProperty(wc->dev.fd, connector->props[i]);
		drmModePropertyBlobPtr blob;
		xf86MonPtr monitor;

		if (!property)
			continue;
		if (strcmp(property->name, "EDID") ||
		    !(property->flags & DRM_MODE_PROP_BLOB)) {
			drmModeFreeProperty(property);
			continue;
		}
		blob = drmModeGetPropertyBlob(wc->dev.fd,
					      connector->prop_values[i]);
		drmModeFreeProperty(property);
		if (!blob || blob->length < 128) {
			if (blob)
				drmModeFreePropertyBlob(blob);
			continue;
		}
		monitor = xf86InterpretEDID(output->scrn->scrnIndex, blob->data);
		if (monitor && blob->length > 128)
			monitor->flags |= MONITOR_EDID_COMPLETE_RAWDATA;
		xf86OutputSetEDID(output, monitor);
		drmModeFreePropertyBlob(blob);
		return;
	}
}

static DisplayModePtr wildcat_output_get_modes(xf86OutputPtr output)
{
	drmModeConnectorPtr connector = wildcat_output_refresh(output);
	DisplayModePtr modes = NULL;
	int i;

	if (!connector)
		return NULL;
	wildcat_output_read_edid(output);
	for (i = 0; i < connector->count_modes; i++) {
		DisplayModePtr mode = xnfalloc(sizeof(*mode));

		wildcat_mode_from_kmode(output->scrn, &connector->modes[i], mode);
		modes = xf86ModesAdd(modes, mode);
	}
	return modes;
}

static int wildcat_output_mode_valid(xf86OutputPtr output,
				     DisplayModePtr mode)
{
	(void)output;
	(void)mode;
	return MODE_OK;
}

static void wildcat_output_dpms(xf86OutputPtr output, int mode)
{
	(void)output;
	(void)mode;
}

static void wildcat_output_create_resources(xf86OutputPtr output)
{
	(void)output;
}

static Bool wildcat_output_set_property(xf86OutputPtr output, Atom property,
					RRPropertyValuePtr value)
{
	(void)output;
	(void)property;
	(void)value;
	return TRUE;
}

static Bool wildcat_output_get_property(xf86OutputPtr output, Atom property)
{
	(void)output;
	(void)property;
	return TRUE;
}

static void wildcat_output_destroy(xf86OutputPtr output)
{
	struct wildcat_output *priv = output->driver_private;

	if (!priv)
		return;
	if (priv->connector)
		drmModeFreeConnector(priv->connector);
	free(priv);
	output->driver_private = NULL;
}

static const xf86OutputFuncsRec wildcat_output_funcs = {
	.create_resources = wildcat_output_create_resources,
	.dpms = wildcat_output_dpms,
	.mode_valid = wildcat_output_mode_valid,
	.detect = wildcat_output_detect,
	.get_modes = wildcat_output_get_modes,
	.set_property = wildcat_output_set_property,
	.get_property = wildcat_output_get_property,
	.destroy = wildcat_output_destroy,
};

static const char *wildcat_connector_type_name(unsigned int type)
{
	switch (type) {
	case DRM_MODE_CONNECTOR_VGA: return "VGA";
	case DRM_MODE_CONNECTOR_DVII: return "DVI-I";
	case DRM_MODE_CONNECTOR_DVID: return "DVI-D";
	case DRM_MODE_CONNECTOR_DVIA: return "DVI-A";
	case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
	case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
	default: return "Unknown";
	}
}

static Bool wildcat_output_init(ScrnInfoPtr scrn, uint32_t connector_id)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	struct wildcat_output *priv;
	drmModeConnectorPtr connector;
	xf86OutputPtr output;
	char name[32];
	uint32_t possible_crtcs = 0;
	int i;
	static const int subpixel_map[] = {
		SubPixelUnknown,
		SubPixelUnknown,
		SubPixelHorizontalRGB,
		SubPixelHorizontalBGR,
		SubPixelVerticalRGB,
		SubPixelVerticalBGR,
		SubPixelNone,
	};

	connector = drmModeGetConnector(wc->dev.fd, connector_id);
	if (!connector)
		return FALSE;
	priv = calloc(1, sizeof(*priv));
	if (!priv) {
		drmModeFreeConnector(connector);
		return FALSE;
	}
	priv->connector_id = connector_id;
	priv->connector = connector;
	snprintf(name, sizeof(name), "%s-%u",
		 wildcat_connector_type_name(connector->connector_type),
		 connector->connector_type_id);
	output = xf86OutputCreate(scrn, &wildcat_output_funcs, name);
	if (!output) {
		drmModeFreeConnector(priv->connector);
		free(priv);
		return FALSE;
	}
	output->driver_private = priv;
	for (i = 0; i < connector->count_encoders; i++) {
		drmModeEncoderPtr encoder =
			drmModeGetEncoder(wc->dev.fd, connector->encoders[i]);
		if (!encoder)
			continue;
		possible_crtcs |= encoder->possible_crtcs;
		drmModeFreeEncoder(encoder);
	}
	output->possible_crtcs = possible_crtcs;
	output->possible_clones = 0;
	output->interlaceAllowed = TRUE;
	output->doubleScanAllowed = TRUE;
	output->mm_width = connector->mmWidth;
	output->mm_height = connector->mmHeight;
	if (connector->subpixel < ARRAY_SIZE(subpixel_map))
		output->subpixel_order = subpixel_map[connector->subpixel];
	else
		output->subpixel_order = SubPixelUnknown;
	return TRUE;
}

static Bool wildcat_crtc_init(ScrnInfoPtr scrn, uint32_t crtc_id)
{
	struct wildcat_crtc *priv = calloc(1, sizeof(*priv));
	xf86CrtcPtr crtc;

	if (!priv)
		return FALSE;
	priv->id = crtc_id;
	crtc = xf86CrtcCreate(scrn, &wildcat_crtc_funcs);
	if (!crtc) {
		free(priv);
		return FALSE;
	}
	crtc->driver_private = priv;
	return TRUE;
}

static Bool wildcat_resize(ScrnInfoPtr scrn, int width, int height)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	ScreenPtr screen = scrn->pScreen;
	PixmapPtr root;
	struct wildcat_bo old_front;
	struct wildcat_bo new_front = { .prime_fd = -1 };
	struct wildcat_rect full;
	int old_virtual_x;
	int old_virtual_y;
	int old_display_width;
	int cpp;
	int i;
	int ret;
	Bool pixmap_touched = FALSE;
	Bool rollback_ok = TRUE;

	if (width == scrn->virtualX && height == scrn->virtualY)
		return TRUE;
	if (!wc || !screen || width <= 0 || height <= 0 ||
	    scrn->bitsPerPixel <= 0 || scrn->bitsPerPixel % 8 ||
	    wc->front_map_count || wc->present_flip_pending) {
		if (wc)
			wc->resize_failures++;
		return FALSE;
	}

	wc->resize_calls++;
	root = screen->GetScreenPixmap(screen);
	if (!root) {
		wc->resize_failures++;
		return FALSE;
	}

	/* RandR should reject these layouts first; keep the KMS boundary honest. */
	for (i = 0; i < config->num_crtc; i++) {
		xf86CrtcPtr crtc = config->crtc[i];

		if (!crtc->enabled)
			continue;
		if (crtc->rotation != RR_Rotate_0 || crtc->x < 0 || crtc->y < 0 ||
		    (int64_t)crtc->x + crtc->mode.HDisplay > width ||
		    (int64_t)crtc->y + crtc->mode.VDisplay > height) {
			xf86DrvMsg(scrn->scrnIndex, X_ERROR,
				   "cannot resize framebuffer to %dx%d: CRTC %d "
				   "mode %dx%d at %d,%d would not fit\n",
				   width, height, i, crtc->mode.HDisplay,
				   crtc->mode.VDisplay, crtc->x, crtc->y);
			wc->resize_failures++;
			return FALSE;
		}
	}

	if (!wildcat_flush_damage(screen)) {
		wc->resize_failures++;
		return FALSE;
	}

	ret = wildcat_bo_create_dumb(&wc->dev, &new_front, width, height,
				      scrn->bitsPerPixel);
	if (!ret)
		ret = wildcat_bo_map(&wc->dev, &new_front);
	if (!ret)
		ret = wildcat_bo_add_fb(&wc->dev, &new_front, scrn->depth);
	if (ret) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "cannot allocate %dx%d RandR framebuffer: %s (%d)\n",
			   width, height, strerror(-ret), ret);
		goto fail_new;
	}

	memset(new_front.map, 0, new_front.size);
	cpp = scrn->bitsPerPixel / 8;
	if (new_front.pitch % cpp) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "resized framebuffer pitch %u is not %d-byte aligned\n",
			   new_front.pitch, cpp);
		goto fail_new;
	}

	old_front = wc->front;
	old_virtual_x = scrn->virtualX;
	old_virtual_y = scrn->virtualY;
	old_display_width = scrn->displayWidth;
	wc->front = new_front;
	scrn->virtualX = width;
	scrn->virtualY = height;
	scrn->displayWidth = new_front.pitch / cpp;

	/* EXA's live limits and classic framebuffer test use this same record. */
	if (wc->exa) {
		wc->exa->memoryBase = new_front.map;
		wc->exa->memorySize = new_front.size;
		wc->exa->offScreenBase = new_front.size;
		wc->exa->maxX = new_front.width + 1;
		wc->exa->maxY = new_front.height + 1;
		wc->exa->maxPitchBytes = new_front.pitch;
	}
	pixmap_touched = TRUE;
	if (!screen->ModifyPixmapHeader(root, width, height, scrn->depth,
					scrn->bitsPerPixel, new_front.pitch,
					new_front.map)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "cannot bind the root pixmap to the resized framebuffer\n");
		goto rollback;
	}
	if (wc->damage)
		DamageEmpty(wc->damage);
	wildcat_exa_forget_hardware(wc);

	if (wc->master) {
		for (i = 0; i < config->num_crtc; i++) {
			xf86CrtcPtr crtc = config->crtc[i];

			if (crtc->enabled &&
			    !wildcat_crtc_set_mode_major(crtc, &crtc->mode,
							 crtc->rotation,
							 crtc->x, crtc->y))
				goto rollback;
		}
		full = (struct wildcat_rect) {
			.x1 = 0,
			.y1 = 0,
			.x2 = width,
			.y2 = height,
		};
		ret = wildcat_dirty_submit(&wc->dev, &wc->front, &full, 1);
		if (ret) {
			xf86DrvMsg(scrn->scrnIndex, X_ERROR,
				   "cannot upload the resized framebuffer: %s (%d)\n",
				   strerror(-ret), ret);
			goto rollback;
		}
	}

	wildcat_bo_destroy(&wc->dev, &old_front);
	wc->front_map_count = 0;
	wc->front_cpu_write = FALSE;
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "RandR framebuffer resized to %dx%d, pitch %u, fb %u\n",
		   width, height, wc->front.pitch, wc->front.fb_id);
	return TRUE;

rollback:
	/* Restore the software view before asking any switched CRTC to go back. */
	wc->front = old_front;
	scrn->virtualX = old_virtual_x;
	scrn->virtualY = old_virtual_y;
	scrn->displayWidth = old_display_width;
	if (wc->exa) {
		wc->exa->memoryBase = old_front.map;
		wc->exa->memorySize = old_front.size;
		wc->exa->offScreenBase = old_front.size;
		wc->exa->maxX = old_front.width + 1;
		wc->exa->maxY = old_front.height + 1;
		wc->exa->maxPitchBytes = old_front.pitch;
	}
	if (pixmap_touched &&
	    !screen->ModifyPixmapHeader(root, old_virtual_x, old_virtual_y,
					scrn->depth, scrn->bitsPerPixel,
					old_front.pitch, old_front.map)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "failed to restore the root pixmap after resize failure\n");
		rollback_ok = FALSE;
	}
	if (wc->master) {
		for (i = 0; i < config->num_crtc; i++) {
			xf86CrtcPtr crtc = config->crtc[i];

			if (crtc->enabled &&
			    !wildcat_crtc_set_mode_major(crtc, &crtc->mode,
							 crtc->rotation,
							 crtc->x, crtc->y))
				rollback_ok = FALSE;
		}
	}
	if (rollback_ok)
		wildcat_bo_destroy(&wc->dev, &new_front);
	else
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "resize rollback was incomplete; preserving the new BO\n");
	wildcat_exa_forget_hardware(wc);
	if (wc->damage)
		DamageEmpty(wc->damage);
	wc->resize_failures++;
	return FALSE;

fail_new:
	wildcat_bo_destroy(&wc->dev, &new_front);
	wc->resize_failures++;
	return FALSE;
}

static const xf86CrtcConfigFuncsRec wildcat_config_funcs = {
	.resize = wildcat_resize,
};

Bool wildcat_kms_preinit(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	drmModeResPtr resources;
	uint64_t dumb = 0;
	int i;

	if (drmGetCap(wc->dev.fd, DRM_CAP_DUMB_BUFFER, &dumb) || dumb != 1) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "Wildcat KMS does not expose dumb buffers\n");
		return FALSE;
	}
	resources = drmModeGetResources(wc->dev.fd);
	if (!resources)
		return FALSE;

	xf86CrtcConfigInit(scrn, &wildcat_config_funcs);
	xf86CrtcSetSizeRange(scrn,
			     resources->min_width ? resources->min_width : 1,
			     resources->min_height ? resources->min_height : 1,
			     resources->max_width, resources->max_height);
	for (i = 0; i < resources->count_crtcs; i++) {
		if (!wildcat_crtc_init(scrn, resources->crtcs[i])) {
			drmModeFreeResources(resources);
			return FALSE;
		}
	}
	for (i = 0; i < resources->count_connectors; i++) {
		if (!wildcat_output_init(scrn, resources->connectors[i])) {
			drmModeFreeResources(resources);
			return FALSE;
		}
	}
	drmModeFreeResources(resources);
	if (XF86_CRTC_CONFIG_PTR(scrn)->num_output == 1)
		xf86OutputUseScreenMonitor(XF86_CRTC_CONFIG_PTR(scrn)->output[0],
					   TRUE);
	xf86InitialConfiguration(scrn, TRUE);
	return TRUE;
}

Bool wildcat_kms_set_desired_modes(ScrnInfoPtr scrn)
{
	return xf86SetDesiredModes(scrn);
}

void wildcat_kms_disable(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc = WILDCATPTR(scrn);
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	int i;

	if (!wc || wc->dev.fd < 0)
		return;
	for (i = 0; i < config->num_crtc; i++) {
		struct wildcat_crtc *priv = config->crtc[i]->driver_private;

		if (priv)
			drmModeSetCrtc(wc->dev.fd, priv->id, 0, 0, 0,
				       NULL, 0, NULL);
		config->crtc[i]->active = FALSE;
	}
}

static void wildcat_load_palette(ScrnInfoPtr scrn, int num_colors,
				 int *indices, LOCO *colors, VisualPtr visual)
{
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	int i;

	(void)visual;
	for (i = 0; i < config->num_crtc; i++) {
		xf86CrtcPtr crtc = config->crtc[i];
		int j;

		for (j = 0; j < num_colors; j++) {
			int index = indices[j];
			if (index < 0 || index >= crtc->gamma_size)
				continue;
			crtc->gamma_red[index] = colors[index].red << 8;
			crtc->gamma_green[index] = colors[index].green << 8;
			crtc->gamma_blue[index] = colors[index].blue << 8;
		}
		crtc->funcs->gamma_set(crtc, crtc->gamma_red, crtc->gamma_green,
				       crtc->gamma_blue, crtc->gamma_size);
	}
}

Bool wildcat_kms_screen_init(ScreenPtr screen)
{
	ScrnInfoPtr scrn = xf86ScreenToScrn(screen);

	if (!xf86CrtcScreenInit(screen))
		return FALSE;
	if (!miCreateDefColormap(screen))
		return FALSE;
	return xf86HandleColormaps(screen, 1 << scrn->rgbBits, 8,
				   wildcat_load_palette, NULL,
				   CMAP_PALETTED_TRUECOLOR |
				   CMAP_RELOAD_ON_MODE_SWITCH);
}

Bool wildcat_switch_mode(ScrnInfoPtr scrn, DisplayModePtr mode)
{
	return xf86SetSingleMode(scrn, mode, RR_Rotate_0);
}

void wildcat_adjust_frame(ScrnInfoPtr scrn, int x, int y)
{
	xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
	xf86OutputPtr output;
	xf86CrtcPtr crtc;

	if (config->compat_output < 0 ||
	    config->compat_output >= config->num_output)
		return;
	output = config->output[config->compat_output];
	crtc = output->crtc;
	if (crtc && crtc->enabled)
		wildcat_crtc_set_mode_major(crtc, &crtc->mode,
					    crtc->rotation, x, y);
}
