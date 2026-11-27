/* SPDX-License-Identifier: MIT */
#include "wildcat_driver.h"

#include <endian.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xf86drm.h>
#include <wildcat_drm.h>
#include <wildcat/wildcat_3d_client.h>

#include "client.h"
#include "dixstruct.h"
#include "resource.h"
#include "selection.h"
#include "windowstr.h"
#include "gcstruct.h"
#include "mi.h"

struct wildcat_x11_client {
	struct wildcat_x11_client *next;
	struct wildcat_screen *wc;
	XID resource;
	int client_index;
	pid_t pid;
	uint32_t cookie;
	WindowPtr granted_window;
	Bool suspended;
};

static RESTYPE wildcat_x11_resource;
static DevPrivateKeyRec wildcat_gc_key;
static Bool create_gc(GCPtr gc);

struct wildcat_gc {
	const GCFuncs *funcs;
	const GCOps *ops;
	GCOps wrapped_ops;
};

static int control(struct wildcat_screen *wc, uint32_t op, uint32_t cookie)
{
	struct drm_wildcat_x11 req = {
		.size = sizeof(req), .op = op, .cookie = cookie,
	};

	return drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_X11, &req);
}

static Bool visible(WindowPtr window)
{
	ScreenPtr screen = window->drawable.pScreen;

	return window->viewable && screen->root &&
	       window->drawable.x == 0 && window->drawable.y == 0 &&
	       window->drawable.width == screen->width &&
	       window->drawable.height == screen->height &&
	       RegionEqual(&window->clipList, &screen->root->winSize) &&
	       screen->GetWindowPixmap(window) == screen->GetScreenPixmap(screen);
}

static int find_window(WindowPtr window, void *data)
{
	struct wildcat_x11_client *entry = data;

	if (CLIENT_ID(window->drawable.id) == entry->client_index && visible(window)) {
		entry->granted_window = window;
		return WT_STOPWALKING;
	}
	return WT_WALKCHILDREN;
}

static Bool same_client(const struct wildcat_x11_client *entry, ClientPtr client)
{
	return client && (entry->client_index == client->index ||
			  (entry->pid > 0 && entry->pid == GetClientPid(client)));
}

static int find_viewable_window(WindowPtr window, void *data)
{
	const struct wildcat_x11_client *entry = data;
	ClientPtr owner = clients[CLIENT_ID(window->drawable.id)];

	return window->viewable && same_client(entry, owner) ?
		WT_STOPWALKING : WT_WALKCHILDREN;
}

static Bool compositor_has_competitor(ScreenPtr screen, ClientPtr compositor)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;

	for (entry = wc->x11_clients; entry; entry = entry->next)
		if (!same_client(entry, compositor) &&
		    WalkTree(screen, find_viewable_window, entry) == WT_STOPWALKING)
			return TRUE;
	return FALSE;
}

/* Only actual X reads/writes pay readback. A normal native Present leaves the
 * authoritative pixels in IMAGE0; this region survives damage consumption. */
Bool wildcat_x11_materialize(ScreenPtr screen, Bool revoke)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;
	struct wildcat_x11_client *exclusive_entry = NULL;
	Bool exclusive = FALSE, ok = TRUE;
	BoxRec full = {0, 0, screen->width, screen->height};
	BoxPtr boxes;
	int i, count;

	if (!wc->x11_initialized || wc->x11_materializing || !wc->master)
		return TRUE;
	if (revoke)
		RegionEmpty(&wc->present_valid);
	wc->x11_materializing = TRUE;
	for (entry = wc->x11_clients; entry; entry = entry->next) {
		struct drm_wildcat_x11 query = {
			.size = sizeof(query), .op = DRM_WILDCAT_X11_QUERY,
			.cookie = entry->cookie,
		};

		if (!drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_X11, &query) &&
		    (query.flags & DRM_WILDCAT_X11_EXCLUSIVE)) {
			exclusive = TRUE;
			exclusive_entry = entry;
		}
	}
	boxes = exclusive ? &full : RegionRects(&wc->native_valid);
	count = exclusive ? 1 : RegionNumRects(&wc->native_valid);
	for (i = 0; i < count; i++) {
		struct drm_wildcat_readback req = {
			.size = sizeof(req), .flags = DRM_WILDCAT_READBACK_FRONT,
			.x = boxes[i].x1, .y = boxes[i].y1,
			.width = boxes[i].x2 - boxes[i].x1,
			.height = boxes[i].y2 - boxes[i].y1,
			.stride = wc->front.pitch,
			.data = (uintptr_t)((uint8_t *)wc->front.map +
				(size_t)boxes[i].y1 * wc->front.pitch + boxes[i].x1 * 4),
			.data_size = (uint64_t)wc->front.pitch *
				(boxes[i].y2 - boxes[i].y1),
		};

		if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_READBACK, &req)) {
			ok = FALSE;
			break;
		}
	}
	if (ok) {
		RegionEmpty(&wc->native_valid);
		if (count)
			wildcat_exa_forget_hardware(wc);
	}
	if (ok && revoke && exclusive_entry) {
		if (control(wc, DRM_WILDCAT_X11_REVOKE, exclusive_entry->cookie) &&
		    errno != ENOENT)
			ok = FALSE;
		exclusive_entry->granted_window = NULL;
	}
	wc->x11_materializing = FALSE;
	return ok;
}

void wildcat_x11_update(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;
	Selection *selection;
	ClientPtr compositor = NULL;
	Bool suspend_compositor = FALSE;

	if (!wc->x11_initialized || !wc->master || wc->closing)
		return;
	if (wc->x11_suspend_supported &&
	    dixLookupSelection(&selection, wc->compositor_selection,
			       serverClient, DixReadAccess) == Success) {
		compositor = selection->client;
		if (compositor)
			suspend_compositor = compositor_has_competitor(screen, compositor);
	}
	for (entry = wc->x11_clients; entry; entry = entry->next) {
		WindowPtr previous = entry->granted_window;
		Bool suspend;

		entry->granted_window = NULL;
		if (wc->scanout_direct)
			WalkTree(screen, find_window, entry);
		/* The output can cover the root while redirected GL clients
		 * are visible. They need IMAGE1 for their own frames. */
		suspend = suspend_compositor && same_client(entry, compositor);
		if (suspend != entry->suspended) {
			uint32_t op = suspend ? DRM_WILDCAT_X11_SUSPEND :
						DRM_WILDCAT_X11_RESUME;

			if ((suspend && previous &&
			     !wildcat_x11_materialize(screen, FALSE)) ||
			    control(wc, op, entry->cookie)) {
				entry->granted_window = previous;
				continue;
			}
			entry->suspended = suspend;
		}
		if (suspend) {
			entry->granted_window = NULL;
			continue;
		}
		if (previous == entry->granted_window)
			continue;
		if (previous) {
			if (!wildcat_x11_materialize(screen, FALSE) ||
			    (control(wc, DRM_WILDCAT_X11_REVOKE, entry->cookie) &&
			     errno != ENOENT)) {
				entry->granted_window = previous;
				continue;
			}
		}
		if (entry->granted_window &&
		    control(wc, DRM_WILDCAT_X11_GRANT, entry->cookie))
			entry->granted_window = NULL;
	}
}

static void selection_changed(CallbackListPtr *callbacks, void *data, void *call)
{
	ScreenPtr screen = data;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	const SelectionInfoRec *info = call;

	if (info->kind == SelectionSetOwner &&
	    info->selection->selection == wc->compositor_selection)
		wildcat_x11_update(screen);
}

static void clip_notify(WindowPtr window, int dx, int dy)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;

	if (RegionNotEmpty(&wc->native_valid))
		(void)wildcat_x11_materialize(screen, FALSE);

	for (entry = wc->x11_clients; entry; entry = entry->next)
		if (entry->granted_window == window && !visible(window)) {
			(void)wildcat_x11_materialize(screen, FALSE);
			(void)control(wc, DRM_WILDCAT_X11_REVOKE, entry->cookie);
			entry->granted_window = NULL;
		}
	screen->ClipNotify = wc->clip_notify;
	if (screen->ClipNotify)
		screen->ClipNotify(window, dx, dy);
	wc->clip_notify = screen->ClipNotify;
	screen->ClipNotify = clip_notify;
}

static void post_validate_tree(WindowPtr parent, WindowPtr child, VTKind kind)
{
	ScreenPtr screen = (parent ? parent : child)->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	RegionEmpty(&wc->present_valid);
	screen->PostValidateTree = wc->post_validate_tree;
	if (screen->PostValidateTree)
		screen->PostValidateTree(parent, child, kind);
	wc->post_validate_tree = screen->PostValidateTree;
	screen->PostValidateTree = post_validate_tree;
	wildcat_x11_update(screen);
}

static Bool destroy_window(WindowPtr window)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;
	Bool ret;

	for (entry = wc->x11_clients; entry; entry = entry->next)
		if (entry->granted_window == window) {
			(void)wildcat_x11_materialize(screen, FALSE);
			(void)control(wc, DRM_WILDCAT_X11_REVOKE, entry->cookie);
			entry->granted_window = NULL;
		}
	screen->DestroyWindow = wc->destroy_window;
	ret = screen->DestroyWindow(window);
	wc->destroy_window = screen->DestroyWindow;
	screen->DestroyWindow = destroy_window;
	return ret;
}

static void set_window_pixmap(WindowPtr window, PixmapPtr pixmap)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;

	for (entry = wc->x11_clients; entry; entry = entry->next)
		if (entry->granted_window == window &&
		    pixmap != screen->GetScreenPixmap(screen)) {
			(void)wildcat_x11_materialize(screen, FALSE);
			(void)control(wc, DRM_WILDCAT_X11_REVOKE, entry->cookie);
			entry->granted_window = NULL;
		}
	screen->SetWindowPixmap = wc->set_window_pixmap;
	screen->SetWindowPixmap(window, pixmap);
	wc->set_window_pixmap = screen->SetWindowPixmap;
	screen->SetWindowPixmap = set_window_pixmap;
}

static void get_image(DrawablePtr drawable, int sx, int sy, int w, int h,
		      unsigned int format, unsigned long mask, char *dst)
{
	ScreenPtr screen = drawable->pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	(void)wildcat_x11_materialize(screen, FALSE);
	screen->GetImage = wc->get_image;
	screen->GetImage(drawable, sx, sy, w, h, format, mask, dst);
	wc->get_image = screen->GetImage;
	screen->GetImage = get_image;
}

static void copy_window(WindowPtr window, DDXPointRec old, RegionPtr source)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (screen->GetWindowPixmap(window) == screen->GetScreenPixmap(screen))
		(void)wildcat_x11_materialize(screen, TRUE);
	screen->CopyWindow = wc->copy_window;
	screen->CopyWindow(window, old, source);
	wc->copy_window = screen->CopyWindow;
	screen->CopyWindow = copy_window;
}

static void paint_window(WindowPtr window, RegionPtr region, int what)
{
	ScreenPtr screen = window->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (screen->GetWindowPixmap(window) == screen->GetScreenPixmap(screen))
		(void)wildcat_x11_materialize(screen, TRUE);
	screen->PaintWindow = wc->paint_window;
	screen->PaintWindow(window, region, what);
	wc->paint_window = screen->PaintWindow;
	screen->PaintWindow = paint_window;
}

static void get_spans(DrawablePtr drawable, int width, DDXPointPtr points,
		      int *widths, int count, char *dst)
{
	ScreenPtr screen = drawable->pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	(void)wildcat_x11_materialize(screen, FALSE);
	screen->GetSpans = wc->get_spans;
	screen->GetSpans(drawable, width, points, widths, count, dst);
	wc->get_spans = screen->GetSpans;
	screen->GetSpans = get_spans;
}

static int delete_client(void *value, XID id)
{
	struct wildcat_x11_client *entry = value;
	struct wildcat_x11_client **link = &entry->wc->x11_clients;
	ScreenPtr screen = entry->wc->scrn->pScreen;

	(void)id;
	(void)wildcat_x11_materialize(screen, FALSE);
	(void)control(entry->wc, DRM_WILDCAT_X11_REVOKE, entry->cookie);
	while (*link && *link != entry)
		link = &(*link)->next;
	if (*link)
		*link = entry->next;
	free(entry);
	wildcat_x11_update(screen);
	return Success;
}

Bool wildcat_x11_register(ScreenPtr screen, ClientPtr client, int fd)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_x11_client *entry;
	struct drm_wildcat_x11 req = {
		.size = sizeof(req), .op = DRM_WILDCAT_X11_REGISTER, .client_fd = fd,
	};

	if (!wc->x11_initialized)
		return FALSE;
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return FALSE;
	if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_X11, &req)) {
		free(entry);
		return FALSE;
	}
	entry->wc = wc;
	entry->cookie = req.cookie;
	entry->client_index = client->index;
	entry->pid = GetClientPid(client);
	entry->resource = FakeClientID(client->index);
	if (!AddResource(entry->resource, wildcat_x11_resource, entry)) {
		return FALSE;
	}
	entry->next = wc->x11_clients;
	wc->x11_clients = entry;
	wildcat_x11_update(screen);
	return TRUE;
}

Bool wildcat_x11_init(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct drm_wildcat_get_info info = {.size = sizeof(info)};
	char selection_name[32];

	if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_GET_INFO, &info) ||
	    info.abi_major != 1 || info.abi_minor < 107) {
		xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
			   "X-aware presentation requires Wildcat ABI 1.107\n");
		return FALSE;
	}
	wildcat_x11_resource = CreateNewResourceType(delete_client, "WildcatClient");
	if (!wildcat_x11_resource)
		return FALSE;
	if (!dixRegisterPrivateKey(&wildcat_gc_key, PRIVATE_GC,
				  sizeof(struct wildcat_gc)))
		return FALSE;
	snprintf(selection_name, sizeof(selection_name), "_NET_WM_CM_S%d",
		 screen->myNum);
	wc->compositor_selection = MakeAtom(selection_name, strlen(selection_name), TRUE);
	if (!wc->compositor_selection ||
	    !AddCallback(&SelectionCallback, selection_changed, screen))
		return FALSE;
	wc->snapshot_damage_supported = info.abi_minor >= 114;
	wc->x11_suspend_supported = info.abi_minor >= 116;
	RegionInit(&wc->present_valid, NullBox, 0);
	RegionInit(&wc->native_valid, NullBox, 0);
	wc->create_gc = screen->CreateGC;
	screen->CreateGC = create_gc;
	wc->clip_notify = screen->ClipNotify;
	screen->ClipNotify = clip_notify;
	wc->post_validate_tree = screen->PostValidateTree;
	screen->PostValidateTree = post_validate_tree;
	wc->destroy_window = screen->DestroyWindow;
	screen->DestroyWindow = destroy_window;
	wc->get_image = screen->GetImage;
	screen->GetImage = get_image;
	wc->get_spans = screen->GetSpans;
	screen->GetSpans = get_spans;
	wc->set_window_pixmap = screen->SetWindowPixmap;
	wc->copy_window = screen->CopyWindow;
	screen->CopyWindow = copy_window;
	wc->paint_window = screen->PaintWindow;
	screen->PaintWindow = paint_window;
	screen->SetWindowPixmap = set_window_pixmap;
	wc->x11_initialized = TRUE;
	return TRUE;
}

void wildcat_x11_fini(ScreenPtr screen)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	if (!wc->x11_initialized)
		return;
	DeleteCallback(&SelectionCallback, selection_changed, screen);
	(void)wildcat_x11_materialize(screen, TRUE);
	while (wc->x11_clients)
		FreeResource(wc->x11_clients->resource, RT_NONE);
	screen->ClipNotify = wc->clip_notify;
	screen->PostValidateTree = wc->post_validate_tree;
	screen->DestroyWindow = wc->destroy_window;
	screen->GetImage = wc->get_image;
	screen->GetSpans = wc->get_spans;
	screen->CopyWindow = wc->copy_window;
	screen->PaintWindow = wc->paint_window;
	screen->SetWindowPixmap = wc->set_window_pixmap;
	screen->CreateGC = wc->create_gc;
	RegionUninit(&wc->present_valid);
	RegionUninit(&wc->native_valid);
	wc->x11_initialized = FALSE;
}

static Bool snapshot(PixmapPtr pixmap, struct drm_wildcat_snapshot *req)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(pixmap);

	if (!bo)
		return FALSE;
	memset(req, 0, sizeof(*req));
	req->size = sizeof(*req);
	req->op = wc->snapshot_damage_supported ?
		DRM_WILDCAT_SNAPSHOT_BIND_DAMAGE : DRM_WILDCAT_SNAPSHOT_BIND;
	req->gem_handle = bo->handle;
	return drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_SNAPSHOT, req) == 0 &&
	       req->width >= bo->width && req->height >= bo->height;
}

Bool wildcat_x11_read_pixmap(PixmapPtr pixmap)
{
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(pixmap->drawable.pScreen));
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(pixmap);
	struct drm_wildcat_snapshot snap;
	struct drm_wildcat_texture req = {0};
	uint8_t *pixels;
	unsigned x, y;

	if (!wc->x11_initialized || !bo || !snapshot(pixmap, &snap))
		return TRUE;
	pixels = malloc((size_t)snap.width * snap.height * 4);
	if (!pixels)
		return FALSE;
	req.size = sizeof(req);
	req.op = DRM_WILDCAT_TEX_READBACK;
	req.target = DRM_WILDCAT_TEX_TARGET_2D;
	req.format = DRM_WILDCAT_TEX_FORMAT_RGBA8;
	req.width = snap.width;
	req.height = snap.height;
	req.depth = 1;
	req.address = snap.tex_address;
	req.data = (uintptr_t)pixels;
	req.data_size = (uint64_t)snap.width * snap.height * 4;
	if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_TEXTURE, &req)) {
		free(pixels);
		return FALSE;
	}
	for (y = 0; y < bo->height; y++) {
		uint32_t *dst = (uint32_t *)((uint8_t *)bo->map + y * bo->pitch);
		const uint8_t *src = pixels + (size_t)(bo->height - 1 - y) * snap.width * 4;

		for (x = 0; x < bo->width; x++)
			dst[x] = 0xff000000u | (src[4*x] << 16) |
				 (src[4*x+1] << 8) | src[4*x+2];
	}
	free(pixels);
	return TRUE;
}

Bool wildcat_x11_prepare_copy(PixmapPtr source, PixmapPtr destination,
			     int alu, Pixel planemask)
{
	ScreenPtr screen = destination->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(source);
	struct drm_wildcat_snapshot snap;
	struct drm_wildcat_x11 query = {
		.size = sizeof(query), .op = DRM_WILDCAT_X11_QUERY,
		.gem_handle = bo ? bo->handle : 0,
	};

	wc->native_copy_source = NULL;
	if (!wc->x11_initialized || destination != screen->GetScreenPixmap(screen) ||
	    source == destination || !bo || alu != GXcopy ||
	    (planemask & 0xffffff) != 0xffffff)
		return FALSE;
	wc->native_copy_exclusive =
		!drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_X11, &query) &&
		(query.flags & DRM_WILDCAT_X11_EXCLUSIVE) &&
		bo->width == wc->front.width && bo->height == wc->front.height;
	if (!wc->native_copy_exclusive) {
		if (!snapshot(source, &snap)) {
			return FALSE;
		}
		wc->native_copy_address = snap.tex_address;
		wc->native_copy_width = snap.width;
		wc->native_copy_height = snap.height;
		wc->native_copy_serial = snap.flags;
		wc->native_copy_previous = snap.grants;
		memcpy(wc->native_copy_damage, snap.reserved, sizeof(snap.reserved));
	}
	wc->native_copy_source = source;
	return TRUE;
}

static Bool wildcat_x11_copy_rect(PixmapPtr destination, int sx, int sy, int dx, int dy,
		      int width, int height)
{
	ScreenPtr screen = destination->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	uint32_t words[2048], wire[2048];
	struct wc3c_entry entries[64];
	struct wc3c_stream stream = {
		.words = words, .capacity = 2048, .entries = entries, .entry_capacity = 64,
	};
	struct wc3c_texture_state tex = {
		.width = wc->native_copy_width, .height = wc->native_copy_height,
		.address = wc->native_copy_address, .enabled = 1,
		.env_mode = WC3C_TEXENV_REPLACE,
		.prev_enabled = 1, .prev_wrap = ~0u, .prev_texgen_codes = ~0u,
	};
	struct wc3c_polygon_offset_state offset = {.prev_armed = 1};
	struct wc3c_polygon_stipple_state stipple = {.prev_enabled = 1};
	struct wc3c_lighting_state lighting = {.prev_enabled = 1};
	struct wc3c_fragment_state frag = {
		.depth_func = 7, .alpha_func = 7, .texture = 1,
		.destination_alpha = 1, .alpha_buffer = 1, .color_write_mask = 0xffffff,
		.prev_logicop = 1, .light_function_emit = 1,
	};
	struct drm_wildcat_submit req = {0};
	BoxRec box = {dx, dy, dx + width, dy + height};
	RegionRec region;
	float vertices[48];
	float left, right, top, bottom, sl, sr, tt, tb;
	unsigned i;
	static const unsigned corners[6][2] = {{0,0},{1,0},{1,1},{0,0},{1,1},{0,1}};

	if (width <= 0 || height <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0 ||
	    (unsigned)(sx + width) > wc->native_copy_source->drawable.width ||
	    (unsigned)(sy + height) > wc->native_copy_source->drawable.height ||
	    (unsigned)(dx + width) > wc->front.width ||
	    (unsigned)(dy + height) > wc->front.height)
		return FALSE;
	if (wc->native_copy_exclusive) {
		RegionInit(&region, &box, 1);
		RegionUnion(&wc->hardware_valid, &wc->hardware_valid, &region);
		RegionUninit(&region);
		wc->present_scanout_claims++;
		return TRUE;
	}
	if (!wildcat_flush_damage(screen))
		return FALSE;
	left = 2.f * dx / wc->front.width - 1.f;
	right = 2.f * (dx + width) / wc->front.width - 1.f;
	top = 1.f - 2.f * dy / wc->front.height;
	bottom = 1.f - 2.f * (dy + height) / wc->front.height;
	sl = (float)sx / tex.width;
	sr = (float)(sx + width) / tex.width;
	tt = (float)(wc->native_copy_source->drawable.height - sy) / tex.height;
	tb = (float)(wc->native_copy_source->drawable.height - sy - height) / tex.height;
	for (i = 0; i < 6; i++) {
		float *v = vertices + i * 8;

		v[0] = corners[i][0] ? sr : sl;
		v[1] = corners[i][1] ? tt : tb;
		v[2] = v[3] = v[4] = 1.f;
		v[5] = corners[i][0] ? right : left;
		v[6] = corners[i][1] ? top : bottom;
		v[7] = 0.f;
	}
	if (wc3c_emit_state_block(&stream, wc->front.width, wc->front.height))
		return FALSE;
	wc3c_emit_texture_state(&stream, &tex, &frag);
	/* These registers survive the client that last drew with them. Claim
	 * the copy's defaults on every submission, just as shared Mesa batches do. */
	wc3c_emit_polygon_offset_state(&stream, &offset, 1);
	wc3c_emit_polygon_stipple_state(&stream, &stipple, &offset);
	wc3c_emit_fragment_state(&stream, &frag);
	wc3c_emit_lighting_state(&stream, &lighting, 0, 1, 1);
	wc3c_emit_triangles_st(&stream, vertices, 6);
	wc3c_emit_flush_trailer(&stream);
	if (stream.failed)
		return FALSE;
	for (i = 0; i < stream.count; i++)
		wire[i] = htole32(words[i]);
	req.size = sizeof(req);
	req.op = DRM_WILDCAT_SUBMIT_DRAW;
	req.flags = DRM_WILDCAT_SUBMIT_X11_FRONT;
	req.commands = (uintptr_t)wire;
	req.command_words = stream.count;
	req.entries = (uintptr_t)entries;
	req.num_entries = stream.entry_count;
	if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_SUBMIT, &req))
		return FALSE;
	memset(&req, 0, sizeof(req));
	req.size = sizeof(req);
	req.op = DRM_WILDCAT_SUBMIT_FINISH;
	if (drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_SUBMIT, &req))
		return FALSE;
	RegionInit(&region, &box, 1);
	RegionUnion(&wc->native_valid, &wc->native_valid, &region);
	RegionUnion(&wc->hardware_valid, &wc->hardware_valid, &region);
	RegionUninit(&region);
	wc->copy_hw_calls++;
	wc->present_copied_pixels += (uint64_t)width * height;
	return TRUE;
}

/* A cache entry describes a preserved destination region for one imported
 * backing, serial and translation. Damage is meaningful only along that exact
 * lineage. Clip boxes still come exclusively from miDoCopy/EXA. */
Bool wildcat_x11_copy(PixmapPtr destination, int sx, int sy, int dx, int dy,
                      int width, int height)
{
	ScreenPtr screen = destination->drawable.pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	struct wildcat_bo *bo = wildcat_pixmap_get_bo(wc->native_copy_source);
	BoxRec box = {dx, dy, dx + width, dy + height};
	RegionRec requested, copy;
	BoxPtr boxes;
	int count, i;
	Bool ok = TRUE;
	uint64_t copied = 0;

	if (!wildcat_flush_damage(screen))
		return FALSE;
	if (wc->native_copy_exclusive || !wc->snapshot_damage_supported ||
	    !wc->native_copy_serial || !bo) {
		RegionEmpty(&wc->present_valid);
		return wildcat_x11_copy_rect(destination, sx, sy, dx, dy, width, height);
	}
	if (width <= 0 || height <= 0)
		return FALSE;
	if (wc->present_address != wc->native_copy_address ||
	    wc->present_handle != bo->handle ||
	    wc->present_dx != dx - sx || wc->present_dy != dy - sy ||
	    (wc->present_serial != wc->native_copy_serial &&
	     wc->present_serial != wc->native_copy_previous)) {
		RegionEmpty(&wc->present_valid);
	} else if (wc->present_serial != wc->native_copy_serial) {
		const uint32_t *b = wc->native_copy_damage;
		BoxRec dirty = {b[0] + dx - sx, b[1] + dy - sy,
			       b[0] + b[2] + dx - sx, b[1] + b[3] + dy - sy};
		RegionRec damage;

		RegionInit(&damage, &dirty, 1);
		RegionSubtract(&wc->present_valid, &wc->present_valid, &damage);
		RegionUninit(&damage);
	}
	wc->present_address = wc->native_copy_address;
	wc->present_handle = bo->handle;
	wc->present_serial = wc->native_copy_serial;
	wc->present_dx = dx - sx;
	wc->present_dy = dy - sy;
	RegionInit(&requested, &box, 1);
	RegionInit(&copy, NullBox, 0);
	if (!RegionSubtract(&copy, &requested, &wc->present_valid) ||
	    RegionNumRects(&copy) > 8) {
		/* Bound fragmentation without crossing the caller's clip box. */
		RegionEmpty(&wc->present_valid);
		if (!RegionCopy(&copy, &requested)) {
			RegionUninit(&copy);
			RegionUninit(&requested);
			return wildcat_x11_copy_rect(destination, sx, sy, dx, dy,
						    width, height);
		}
	}
	boxes = RegionRects(&copy);
	count = RegionNumRects(&copy);
	for (i = 0; i < count; i++) {
		int w = boxes[i].x2 - boxes[i].x1, h = boxes[i].y2 - boxes[i].y1;
		if (!wildcat_x11_copy_rect(destination,
			boxes[i].x1 + sx - dx, boxes[i].y1 + sy - dy,
			boxes[i].x1, boxes[i].y1, w, h)) {
			ok = FALSE;
			break;
		}
		copied += (uint64_t)w * h;
	}
	if (ok) {
		if (!RegionUnion(&wc->present_valid, &wc->present_valid, &requested))
			RegionEmpty(&wc->present_valid);
		RegionUnion(&wc->native_valid, &wc->native_valid, &requested);
		RegionUnion(&wc->hardware_valid, &wc->hardware_valid, &requested);
		wc->present_requested_pixels += (uint64_t)width * height;
		wc->present_skipped_pixels += (uint64_t)width * height - copied;
		if (RegionNumRects(&wc->present_valid) > 64)
			RegionEmpty(&wc->present_valid);
	} else {
		RegionEmpty(&wc->present_valid);
	}
	RegionUninit(&copy);
	RegionUninit(&requested);
	return ok;
}

/* The root is pinned system memory in EXA's mixed-pixmap policy. EXA never
 * offers its CopyArea to PrepareCopy. Intercept only the native snapshot copy
 * here, retaining miDoCopy's ordinary source bounds, GC clip and exposures. */
static void copy_boxes(DrawablePtr src, DrawablePtr dst, GCPtr gc,
		       BoxPtr boxes, int count, int dx, int dy,
		       Bool reverse, Bool upsidedown, Pixel bitplane, void *closure)
{
	ScreenPtr screen = dst->pScreen;
	PixmapPtr root = screen->GetScreenPixmap(screen);
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));

	(void)gc; (void)reverse; (void)upsidedown; (void)bitplane; (void)closure;
	while (count--) {
		if (!wildcat_x11_copy(root, boxes->x1 + dx - src->x,
				      boxes->y1 + dy - src->y,
				      boxes->x1, boxes->y1,
				      boxes->x2 - boxes->x1, boxes->y2 - boxes->y1))
			xf86DrvMsg(wc->scrn->scrnIndex, X_ERROR,
				   "native snapshot CopyArea failed: %s\n", strerror(errno));
		boxes++;
	}
}

static void gc_wrap(GCPtr gc);

static struct wildcat_gc *gc_unwrap(GCPtr gc)
{
	struct wildcat_gc *priv = dixLookupPrivate(&gc->devPrivates, &wildcat_gc_key);

	gc->funcs = priv->funcs;
	gc->ops = priv->ops;
	return priv;
}

static void native_access_begin(DrawablePtr drawable, Bool write)
{
	ScreenPtr screen = drawable->pScreen;
	PixmapPtr pixmap = drawable->type == DRAWABLE_WINDOW ?
		screen->GetWindowPixmap((WindowPtr)drawable) : (PixmapPtr)drawable;

	if (pixmap == screen->GetScreenPixmap(screen))
		(void)wildcat_x11_materialize(screen, write);
}

static void native_write_begin(DrawablePtr drawable)
{
	native_access_begin(drawable, TRUE);
}

/* Each ordinary X writer first makes native IMAGE pixels CPU-authoritative.
 * Keeping this at the operation boundary also covers EXA's pinned root, whose
 * PrepareAccess hook is deliberately bypassed by Xorg. */
static void x11_FillSpans(DrawablePtr dst, GCPtr gc, int n, DDXPointPtr points, int *widths, int sorted)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->FillSpans(dst, gc, n, points, widths, sorted);
	gc_wrap(gc);
}

static void x11_SetSpans(DrawablePtr dst, GCPtr gc, char *src, DDXPointPtr points, int *widths, int n, int sorted)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->SetSpans(dst, gc, src, points, widths, n, sorted);
	gc_wrap(gc);
}

static void x11_PutImage(DrawablePtr dst, GCPtr gc, int depth, int x, int y, int w, int h, int pad, int format, char *bits)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PutImage(dst, gc, depth, x, y, w, h, pad, format, bits);
	gc_wrap(gc);
}

static void x11_PolyPoint(DrawablePtr dst, GCPtr gc, int mode, int n, DDXPointPtr points)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyPoint(dst, gc, mode, n, points);
	gc_wrap(gc);
}

static void x11_Polylines(DrawablePtr dst, GCPtr gc, int mode, int n, DDXPointPtr points)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->Polylines(dst, gc, mode, n, points);
	gc_wrap(gc);
}

static void x11_PolySegment(DrawablePtr dst, GCPtr gc, int n, xSegment *segments)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolySegment(dst, gc, n, segments);
	gc_wrap(gc);
}

static void x11_PolyRectangle(DrawablePtr dst, GCPtr gc, int n, xRectangle *rects)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyRectangle(dst, gc, n, rects);
	gc_wrap(gc);
}

static void x11_PolyArc(DrawablePtr dst, GCPtr gc, int n, xArc *arcs)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyArc(dst, gc, n, arcs);
	gc_wrap(gc);
}

static void x11_FillPolygon(DrawablePtr dst, GCPtr gc, int shape, int mode, int n, DDXPointPtr points)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->FillPolygon(dst, gc, shape, mode, n, points);
	gc_wrap(gc);
}

static void x11_PolyFillRect(DrawablePtr dst, GCPtr gc, int n, xRectangle *rects)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyFillRect(dst, gc, n, rects);
	gc_wrap(gc);
}

static void x11_PolyFillArc(DrawablePtr dst, GCPtr gc, int n, xArc *arcs)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyFillArc(dst, gc, n, arcs);
	gc_wrap(gc);
}

static void x11_ImageText8(DrawablePtr dst, GCPtr gc, int x, int y, int n, char *chars)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->ImageText8(dst, gc, x, y, n, chars);
	gc_wrap(gc);
}

static void x11_ImageText16(DrawablePtr dst, GCPtr gc, int x, int y, int n, unsigned short *chars)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->ImageText16(dst, gc, x, y, n, chars);
	gc_wrap(gc);
}

static void x11_ImageGlyphBlt(DrawablePtr dst, GCPtr gc, int x, int y, unsigned n, CharInfoPtr *info, void *base)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->ImageGlyphBlt(dst, gc, x, y, n, info, base);
	gc_wrap(gc);
}

static void x11_PolyGlyphBlt(DrawablePtr dst, GCPtr gc, int x, int y, unsigned n, CharInfoPtr *info, void *base)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PolyGlyphBlt(dst, gc, x, y, n, info, base);
	gc_wrap(gc);
}

static void x11_PushPixels(GCPtr gc, PixmapPtr bits, DrawablePtr dst, int w, int h, int x, int y)
{
	native_write_begin(dst);
	gc_unwrap(gc);
	gc->ops->PushPixels(gc, bits, dst, w, h, x, y);
	gc_wrap(gc);
}

static int x11_PolyText8(DrawablePtr dst, GCPtr gc, int x, int y, int n, char *chars)
{
	int result;

	native_write_begin(dst);
	gc_unwrap(gc);
	result = gc->ops->PolyText8(dst, gc, x, y, n, chars);
	gc_wrap(gc);
	return result;
}

static int x11_PolyText16(DrawablePtr dst, GCPtr gc, int x, int y, int n, unsigned short *chars)
{
	int result;

	native_write_begin(dst);
	gc_unwrap(gc);
	result = gc->ops->PolyText16(dst, gc, x, y, n, chars);
	gc_wrap(gc);
	return result;
}

static RegionPtr x11_CopyPlane(DrawablePtr src, DrawablePtr dst, GCPtr gc,
	int sx, int sy, int w, int h, int dx, int dy, unsigned long plane)
{
	RegionPtr result;

	native_access_begin(src, FALSE);
	native_write_begin(dst);
	gc_unwrap(gc);
	result = gc->ops->CopyPlane(src, dst, gc, sx, sy, w, h, dx, dy, plane);
	gc_wrap(gc);
	return result;
}


static RegionPtr copy_area(DrawablePtr src, DrawablePtr dst, GCPtr gc,
			   int sx, int sy, int width, int height, int dx, int dy)
{
	ScreenPtr screen = dst->pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	PixmapPtr target = dst->type == DRAWABLE_WINDOW ?
		screen->GetWindowPixmap((WindowPtr)dst) : (PixmapPtr)dst;
	RegionPtr exposed;

	if (src->pScreen == screen && src->type == DRAWABLE_PIXMAP &&
	    wildcat_x11_prepare_copy((PixmapPtr)src, target, gc->alu, gc->planemask)) {
		exposed = miDoCopy(src, dst, gc, sx, sy, width, height, dx, dy,
				   copy_boxes, 0, NULL);
		wc->native_copy_source = NULL;
		return exposed;
	}
	native_access_begin(src, FALSE);
	native_write_begin(dst);
	gc_unwrap(gc);
	exposed = gc->ops->CopyArea(src, dst, gc, sx, sy, width, height, dx, dy);
	gc_wrap(gc);
	return exposed;
}

static void validate_gc(GCPtr gc, unsigned long changes, DrawablePtr drawable)
{
	gc_unwrap(gc);
	gc->funcs->ValidateGC(gc, changes, drawable);
	gc_wrap(gc);
}

static void change_gc(GCPtr gc, unsigned long changes)
{
	gc_unwrap(gc);
	gc->funcs->ChangeGC(gc, changes);
	gc_wrap(gc);
}

static void copy_gc(GCPtr src, unsigned long changes, GCPtr dst)
{
	gc_unwrap(dst);
	dst->funcs->CopyGC(src, changes, dst);
	gc_wrap(dst);
}

static void destroy_gc(GCPtr gc)
{
	gc_unwrap(gc);
	gc->funcs->DestroyGC(gc);
}

static void change_clip(GCPtr gc, int type, void *value, int count)
{
	gc_unwrap(gc);
	gc->funcs->ChangeClip(gc, type, value, count);
	gc_wrap(gc);
}

static void destroy_clip(GCPtr gc)
{
	gc_unwrap(gc);
	gc->funcs->DestroyClip(gc);
	gc_wrap(gc);
}

static void copy_clip(GCPtr dst, GCPtr src)
{
	gc_unwrap(dst);
	dst->funcs->CopyClip(dst, src);
	gc_wrap(dst);
}

static const GCFuncs gc_funcs = {
	validate_gc, change_gc, copy_gc, destroy_gc,
	change_clip, destroy_clip, copy_clip,
};

static void gc_wrap(GCPtr gc)
{
	struct wildcat_gc *priv = dixLookupPrivate(&gc->devPrivates, &wildcat_gc_key);

	priv->funcs = gc->funcs;
	priv->ops = gc->ops;
	priv->wrapped_ops = *gc->ops;
	priv->wrapped_ops.CopyArea = copy_area;
	priv->wrapped_ops.FillSpans = x11_FillSpans;
	priv->wrapped_ops.SetSpans = x11_SetSpans;
	priv->wrapped_ops.PutImage = x11_PutImage;
	priv->wrapped_ops.PolyPoint = x11_PolyPoint;
	priv->wrapped_ops.Polylines = x11_Polylines;
	priv->wrapped_ops.PolySegment = x11_PolySegment;
	priv->wrapped_ops.PolyRectangle = x11_PolyRectangle;
	priv->wrapped_ops.PolyArc = x11_PolyArc;
	priv->wrapped_ops.FillPolygon = x11_FillPolygon;
	priv->wrapped_ops.PolyFillRect = x11_PolyFillRect;
	priv->wrapped_ops.PolyFillArc = x11_PolyFillArc;
	priv->wrapped_ops.ImageText8 = x11_ImageText8;
	priv->wrapped_ops.ImageText16 = x11_ImageText16;
	priv->wrapped_ops.ImageGlyphBlt = x11_ImageGlyphBlt;
	priv->wrapped_ops.PolyGlyphBlt = x11_PolyGlyphBlt;
	priv->wrapped_ops.PushPixels = x11_PushPixels;
	priv->wrapped_ops.PolyText8 = x11_PolyText8;
	priv->wrapped_ops.PolyText16 = x11_PolyText16;
	priv->wrapped_ops.CopyPlane = x11_CopyPlane;
	gc->funcs = &gc_funcs;
	gc->ops = &priv->wrapped_ops;
}

static Bool create_gc(GCPtr gc)
{
	ScreenPtr screen = gc->pScreen;
	struct wildcat_screen *wc = WILDCATPTR(xf86ScreenToScrn(screen));
	Bool ok;

	screen->CreateGC = wc->create_gc;
	ok = screen->CreateGC(gc);
	wc->create_gc = screen->CreateGC;
	screen->CreateGC = create_gc;
	if (ok)
		gc_wrap(gc);
	return ok;
}
