/* SPDX-License-Identifier: MIT */
#ifndef WILDCAT_DRIVER_H
#define WILDCAT_DRIVER_H

#include <stdint.h>

#include "xorg-server.h"

#include <wildcat/wildcat.h>

#include <xf86drmMode.h>

#include "xf86.h"
#include "xf86Crtc.h"
#include "damage.h"
#include "exa.h"
#include "regionstr.h"

enum wildcat_option {
	OPTION_KMSDEV,
	OPTION_NO_ACCEL,
	OPTION_DEBUG,
	OPTION_ACCEL_UPLOAD,
	OPTION_ACCEL_SOLID,
	OPTION_ACCEL_COPY,
	OPTION_DRIVER_PIXMAPS,
	OPTION_DRI3_PIXMAPS,
	OPTION_DRI3_OPEN,
	OPTION_PRESENT,
	OPTION_HW_CURSOR,
	OPTION_MIN_SOLID_PIXELS,
	OPTION_MIN_COPY_PIXELS,
	OPTION_SCANOUT_DIRECT,
};

enum wildcat_size_bucket {
	WILDCAT_SIZE_TINY,
	WILDCAT_SIZE_SMALL,
	WILDCAT_SIZE_MEDIUM,
	WILDCAT_SIZE_LARGE,
	WILDCAT_SIZE_BUCKETS,
};

/* The upload-bucket edges wildcat_exa.c sorts a pixmap by (square pixel
 * counts; the buckets are the driver's own statistics classes, not hardware). */
#define WILDCAT_SIZE_TINY_MAX_PIXELS	(32 * 32)
#define WILDCAT_SIZE_SMALL_MAX_PIXELS	(128 * 128)
#define WILDCAT_SIZE_MEDIUM_MAX_PIXELS	(512 * 512)

/* Default for MinSolidPixels / MinCopyPixels: fills and copies smaller than
 * this stay on the CPU (wildcat_options.c). */
#define WILDCAT_DEFAULT_MIN_ACCEL_PIXELS	65536


enum wildcat_pixmap_authority {
	WILDCAT_PIXMAP_AUTHORITY_NONE,
	WILDCAT_PIXMAP_AUTHORITY_SHMEM,
};

struct wildcat_pixmap {
	struct wildcat_bo bo;
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	uint32_t bpp;
	uint32_t stride;
	uint32_t format;
	uint32_t map_count;
	enum wildcat_pixmap_authority authority;
	Bool cpu_write;
	Bool imported;
	Bool exported;
};

struct wildcat_crtc {
	uint32_t id;
	uint32_t msc_prev;
	uint64_t msc_high;
	struct wildcat_bo cursor;
	Bool cursor_loaded;
	Bool cursor_up;
};

struct wildcat_output {
	uint32_t connector_id;
	drmModeConnectorPtr connector;
};

struct wildcat_screen {
	ScrnInfoPtr scrn;
	EntityInfoPtr entity;
	OptionInfoPtr options;
	struct wildcat_device dev;
	struct wildcat_bo front;
	Bool no_accel;
	Bool debug;
	Bool accel_upload;
	Bool accel_solid;
	Bool accel_copy;
	Bool driver_pixmaps;
	Bool dri2_initialized;
	char *dri2_node;	/* primary node advertised through DRI2 */
	Bool dri3_pixmaps;
	Bool dri3_open;
	char *dri3_node;	/* primary node path handed to DRI3 clients */
	Bool present;
	/*
	 * DIAGNOSTIC (see docs/12-buffers-and-presentation.md section 12.10).
	 * A native GL client under option A renders straight into the scanout,
	 * so uploading the shadow copy of its window afterwards overwrites the
	 * frame the engine just drew.  When this is on, a present of a window
	 * that exactly covers the screen claims the screen as hardware-owned
	 * instead, and wildcat_flush_damage subtracts it as it already does for
	 * EXA-accelerated regions.
	 *
	 * Not the real fix: X still believes the window's pixmap holds its
	 * contents, so a readback of the window sees the stale shadow.  This
	 * exists to make the hardware frame visible so it can be judged.
	 */
	Bool scanout_direct;
	struct wildcat_x11_client *x11_clients;
	Atom compositor_selection;
	Bool x11_initialized;
	Bool x11_materializing;
	Bool x11_suspend_supported;
	RegionRec native_valid;
	PixmapPtr native_copy_source;
	uint32_t native_copy_address;
	uint32_t native_copy_width, native_copy_height;
	Bool native_copy_exclusive;
	Bool snapshot_damage_supported;
	uint32_t native_copy_serial, native_copy_previous, native_copy_damage[4];
	uint32_t present_address, present_handle, present_serial;
	int present_dx, present_dy;
	RegionRec present_valid;
	uint64_t present_requested_pixels, present_copied_pixels, present_skipped_pixels;
	ClipNotifyProcPtr clip_notify;
	PostValidateTreeProcPtr post_validate_tree;
	DestroyWindowProcPtr destroy_window;
	GetImageProcPtr get_image;
	GetSpansProcPtr get_spans;
	SetWindowPixmapProcPtr set_window_pixmap;
	CreateGCProcPtr create_gc;
	CopyWindowProcPtr copy_window;
	PaintWindowProcPtr paint_window;
	uint64_t present_scanout_claims;
	Bool hw_cursor;
	Bool cursor_initialized;
	int min_solid_pixels;
	int min_copy_pixels;
	Bool server_fd;
	Bool master;
	Bool closing;
	DamagePtr damage;
	ExaDriverPtr exa;
	RegionRec hardware_valid;
	Bool hardware_valid_initialized;
	uint32_t marker_next;
	uint32_t marker_flushed;
	uint64_t dirty_calls;
	uint64_t dirty_rects;
	uint64_t dirty_pixels;
	uint64_t dirty_bbox_pixels;
	uint64_t dirty_failures;
	uint64_t upload_calls;
	uint64_t upload_rejected;
	uint64_t upload_rejected_front;
	uint64_t upload_rejected_source;
	uint64_t upload_rejected_pitch;
	uint64_t upload_rejected_bounds;
	uint64_t upload_bytes;
	uint64_t upload_buckets[WILDCAT_SIZE_BUCKETS];
	Bool upload_hw_disabled;
	uint64_t upload_hw_calls;
	uint64_t upload_sw_calls;
	uint64_t upload_failures;
	uint64_t upload_timeouts;
	int upload_disable_errno;
	uint64_t download_calls;
	uint64_t prepare_access_calls;
	uint64_t finish_access_calls;
	uint64_t wait_marker_calls;
	uint64_t pixmap_create_calls;
	uint64_t pixmap_create_failures;
	uint64_t pixmap_destroy_calls;
	uint64_t pixmap_import_calls;
	uint64_t pixmap_import_failures;
	uint64_t pixmap_export_calls;
	uint64_t pixmap_export_failures;
	uint64_t pixmap_prepare_access_calls;
	uint64_t pixmap_finish_access_calls;
	uint64_t dri3_import_calls;
	uint64_t dri3_import_failures;
	uint64_t dri3_export_calls;
	uint64_t dri3_export_failures;
	uint64_t dri3_open_calls;
	uint64_t dri3_open_failures;
	uint64_t present_flush_calls;
	uint64_t present_flush_failures;
	uint64_t present_flip_rejections;
	uint64_t present_vblank_queued;
	uint64_t present_vblank_completed;
	uint64_t present_flip_queued;
	uint64_t present_flip_completed;
	uint64_t present_flip_failures;
	uint64_t present_unflip_queued;
	Bool present_notify_registered;
	Bool present_tried_queue_sequence;
	Bool present_has_queue_sequence;
	Bool present_flip_pending;
	Bool present_flipped;
	uint64_t cursor_load_calls;
	uint64_t cursor_show_calls;
	uint64_t cursor_hide_calls;
	uint64_t cursor_move_calls;
	uint64_t cursor_failures;
	uint64_t resize_calls;
	uint64_t resize_failures;
	uint64_t pixmap_live;
	uint64_t pixmap_peak;
	uint64_t front_map_count;
	Bool front_cpu_write;
	uint64_t solid_prepare_accepted;
	uint64_t solid_prepare_rejected;
	uint64_t solid_rejected_disabled;
	uint64_t solid_rejected_front;
	uint64_t solid_rejected_alu;
	uint64_t solid_rejected_planemask;
	uint64_t solid_calls;
	uint64_t solid_invalid_rects;
	uint64_t solid_hw_calls;
	uint64_t solid_sw_calls;
	uint64_t solid_pixels;
	uint64_t solid_buckets[WILDCAT_SIZE_BUCKETS];
	uint64_t solid_failures;
	uint64_t solid_timeouts;
	int solid_disable_errno;
	uint64_t copy_prepare_accepted;
	uint64_t copy_prepare_rejected;
	uint64_t copy_rejected_disabled;
	uint64_t copy_rejected_front;
	uint64_t copy_rejected_pixmap;
	uint64_t copy_rejected_alu;
	uint64_t copy_rejected_planemask;
	uint64_t copy_calls;
	uint64_t copy_invalid_rects;
	uint64_t copy_hw_calls;
	uint64_t copy_sw_calls;
	uint64_t copy_pixels;
	uint64_t copy_buckets[WILDCAT_SIZE_BUCKETS];
	uint64_t copy_failures;
	uint64_t copy_timeouts;
	int copy_disable_errno;
	uint32_t solid_color;
	CreateScreenResourcesProcPtr create_screen_resources;
	CloseScreenProcPtr close_screen;
	ScreenBlockHandlerProcPtr block_handler;
};

#define WILDCATPTR(scrn) ((struct wildcat_screen *)(scrn)->driverPrivate)

const OptionInfoRec *wildcat_available_options(int chipid, int busid);
Bool wildcat_options_init(ScrnInfoPtr scrn, struct wildcat_screen *wc);

Bool wildcat_kms_preinit(ScrnInfoPtr scrn);
Bool wildcat_kms_set_desired_modes(ScrnInfoPtr scrn);
void wildcat_kms_disable(ScrnInfoPtr scrn);
Bool wildcat_kms_screen_init(ScreenPtr screen);

Bool wildcat_screen_init(ScreenPtr screen, int argc, char **argv);
Bool wildcat_flush_damage(ScreenPtr screen);
Bool wildcat_exa_load(ScrnInfoPtr scrn, void *module);
Bool wildcat_exa_init(ScreenPtr screen);
void wildcat_exa_fini(ScreenPtr screen);
void *wildcat_exa_pixmap_private(PixmapPtr pixmap);
void wildcat_exa_forget_hardware(struct wildcat_screen *wc);
void wildcat_exa_claim_scanout(struct wildcat_screen *wc, ScreenPtr screen);
void *wildcat_pixmap_create(ScreenPtr screen, int width, int height,
			    int depth, int usage_hint, int bpp,
			    int *new_pitch);
void wildcat_pixmap_destroy(ScreenPtr screen, void *driver_private);
Bool wildcat_pixmap_modify_header(PixmapPtr pixmap, int width, int height,
				  int depth, int bpp, int stride,
				  void *pixmap_data);
Bool wildcat_pixmap_is_offscreen(PixmapPtr pixmap);
Bool wildcat_pixmap_share(PixmapPtr pixmap, ScreenPtr secondary,
			  void **handle);
Bool wildcat_pixmap_set_shared(PixmapPtr pixmap, void *handle);
Bool wildcat_pixmap_prepare_access(PixmapPtr pixmap, int index);
void wildcat_pixmap_finish_access(PixmapPtr pixmap, int index);
struct wildcat_bo *wildcat_pixmap_get_bo(PixmapPtr pixmap);
char *wildcat_primary_node(int fd);
Bool wildcat_dri2_init(ScreenPtr screen);
void wildcat_dri2_fini(ScreenPtr screen);
Bool wildcat_dri3_init(ScreenPtr screen);
Bool wildcat_present_init(ScreenPtr screen);
void wildcat_present_fini(ScreenPtr screen);
Bool wildcat_x11_init(ScreenPtr screen);
void wildcat_x11_fini(ScreenPtr screen);
Bool wildcat_x11_register(ScreenPtr screen, ClientPtr client, int fd);
void wildcat_x11_update(ScreenPtr screen);
Bool wildcat_x11_materialize(ScreenPtr screen, Bool revoke);
Bool wildcat_x11_read_pixmap(PixmapPtr pixmap);
Bool wildcat_x11_prepare_copy(PixmapPtr source, PixmapPtr destination,
			     int alu, Pixel planemask);
Bool wildcat_x11_copy(PixmapPtr destination, int sx, int sy, int dx, int dy,
		      int width, int height);
Bool wildcat_cursor_init(ScreenPtr screen);
void wildcat_cursor_fini(ScreenPtr screen);
void wildcat_cursor_set_position(xf86CrtcPtr crtc, int x, int y);
Bool wildcat_cursor_show(xf86CrtcPtr crtc);
void wildcat_cursor_hide(xf86CrtcPtr crtc);
Bool wildcat_cursor_load_argb(xf86CrtcPtr crtc, CARD32 *image);
Bool wildcat_enter_vt(ScrnInfoPtr scrn);
void wildcat_leave_vt(ScrnInfoPtr scrn);
Bool wildcat_switch_mode(ScrnInfoPtr scrn, DisplayModePtr mode);
void wildcat_adjust_frame(ScrnInfoPtr scrn, int x, int y);

#endif
