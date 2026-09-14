/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <stdlib.h>
#include <string.h>

/*
 * Defaults are the production configuration: a bare Xorg with no xorg.conf
 * must come up with GL usable (driver pixmaps + DRI3 + DRI2 AIGLX + Present)
 * and the hardware cursor.  The measured 2D engine hooks (Upload, Solid,
 * Copy) stay off: see docs/05-2d-engine.md section 5.17 -- every one of them lost
 * the application gate against the cached-shmem DirtyFB path.  ScanoutDirect
 * keeps a native fullscreen GL frame on the glass (the shadow upload of an
 * exactly screen-sized presented window is what would wipe it).
 */

static const OptionInfoRec wildcat_options[] = {
	{ OPTION_KMSDEV, "kmsdev", OPTV_STRING, { 0 }, FALSE },
	{ OPTION_NO_ACCEL, "NoAccel", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_DEBUG, "Debug", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_ACCEL_UPLOAD, "AccelUpload", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_ACCEL_SOLID, "AccelSolid", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_ACCEL_COPY, "AccelCopy", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_DRIVER_PIXMAPS, "DriverPixmaps", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_DRI3_PIXMAPS, "DRI3Pixmaps", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_DRI3_OPEN, "DRI3Open", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_PRESENT, "Present", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_HW_CURSOR, "HWCursor", OPTV_BOOLEAN, { 0 }, FALSE },
	{ OPTION_MIN_SOLID_PIXELS, "MinSolidPixels", OPTV_INTEGER, { 0 }, FALSE },
	{ OPTION_MIN_COPY_PIXELS, "MinCopyPixels", OPTV_INTEGER, { 0 }, FALSE },
	{ OPTION_SCANOUT_DIRECT, "ScanoutDirect", OPTV_BOOLEAN, { 0 }, FALSE },
	{ -1, NULL, OPTV_NONE, { 0 }, FALSE },
};

const OptionInfoRec *wildcat_available_options(int chipid, int busid)
{
	(void)chipid;
	(void)busid;
	return wildcat_options;
}

Bool wildcat_options_init(ScrnInfoPtr scrn, struct wildcat_screen *wc)
{
	wc->options = malloc(sizeof(wildcat_options));
	if (!wc->options)
		return FALSE;
	memcpy(wc->options, wildcat_options, sizeof(wildcat_options));

	xf86CollectOptions(scrn, NULL);
	xf86ProcessOptions(scrn->scrnIndex, scrn->options, wc->options);
	wc->no_accel = xf86ReturnOptValBool(wc->options, OPTION_NO_ACCEL, FALSE);
	wc->debug = xf86ReturnOptValBool(wc->options, OPTION_DEBUG, FALSE);
	wc->accel_upload =
		xf86ReturnOptValBool(wc->options, OPTION_ACCEL_UPLOAD, FALSE);
	wc->accel_solid =
		xf86ReturnOptValBool(wc->options, OPTION_ACCEL_SOLID, FALSE);
	wc->accel_copy =
		xf86ReturnOptValBool(wc->options, OPTION_ACCEL_COPY, FALSE);
	wc->driver_pixmaps =
		xf86ReturnOptValBool(wc->options, OPTION_DRIVER_PIXMAPS, TRUE);
	wc->dri3_pixmaps =
		xf86ReturnOptValBool(wc->options, OPTION_DRI3_PIXMAPS, TRUE);
	wc->dri3_open =
		xf86ReturnOptValBool(wc->options, OPTION_DRI3_OPEN, TRUE);
	wc->present =
		xf86ReturnOptValBool(wc->options, OPTION_PRESENT, TRUE);
	wc->hw_cursor =
		xf86ReturnOptValBool(wc->options, OPTION_HW_CURSOR, TRUE);
	wc->scanout_direct =
		xf86ReturnOptValBool(wc->options, OPTION_SCANOUT_DIRECT, TRUE);
	wc->min_solid_pixels = WILDCAT_DEFAULT_MIN_ACCEL_PIXELS;
	wc->min_copy_pixels = WILDCAT_DEFAULT_MIN_ACCEL_PIXELS;
	xf86GetOptValInteger(wc->options, OPTION_MIN_SOLID_PIXELS,
			     &wc->min_solid_pixels);
	xf86GetOptValInteger(wc->options, OPTION_MIN_COPY_PIXELS,
			     &wc->min_copy_pixels);
	if (wc->min_solid_pixels < 1)
		wc->min_solid_pixels = 1;
	if (wc->min_copy_pixels < 1)
		wc->min_copy_pixels = 1;
	return TRUE;
}
