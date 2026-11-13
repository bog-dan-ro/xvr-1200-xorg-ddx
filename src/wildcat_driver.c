/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE

#include "wildcat_driver.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xf86Priv.h"
#include "xf86Pci.h"
#ifdef XSERVER_PLATFORM_BUS
#include "xf86platformBus.h"
#endif
#ifdef XSERVER_LIBPCIACCESS
#include <pciaccess.h>
#endif

#include <xf86drm.h>
#include <xf86drmMode.h>
#include <wildcat_drm.h>

static void wildcat_identify(int flags);
static Bool wildcat_probe(DriverPtr driver, int flags);
static Bool wildcat_pre_init(ScrnInfoPtr scrn, int flags);
static void wildcat_free_screen(ScrnInfoPtr scrn);
static ModeStatus wildcat_valid_mode(ScrnInfoPtr scrn, DisplayModePtr mode,
				     Bool verbose, int flags);
static Bool wildcat_driver_func(ScrnInfoPtr scrn, xorgDriverFuncOp op,
				void *data);

#ifdef XSERVER_LIBPCIACCESS
static Bool wildcat_pci_probe(DriverPtr driver, int entity_num,
			      struct pci_device *pci, intptr_t match_data);
static const struct pci_id_match wildcat_device_match[] = {
	{
		PCI_MATCH_ANY, PCI_MATCH_ANY, PCI_MATCH_ANY, PCI_MATCH_ANY,
		(PCI_CLASS_DISPLAY << (PCI_CLASS_SHIFT - 8)), (PCI_CLASS_MASK >> 8), 0,
	},
	{ 0 },
};
#endif

#ifdef XSERVER_PLATFORM_BUS
static Bool wildcat_platform_probe(DriverPtr driver, int entity_num, int flags,
				   struct xf86_platform_device *device,
				   intptr_t match_data);
#endif

_X_EXPORT DriverRec wildcat = {
	1,
	"wildcat",
	wildcat_identify,
	wildcat_probe,
	wildcat_available_options,
	NULL,
	0,
	wildcat_driver_func,
#ifdef XSERVER_LIBPCIACCESS
	wildcat_device_match,
	wildcat_pci_probe,
#else
	NULL,
	NULL,
#endif
#ifdef XSERVER_PLATFORM_BUS
	wildcat_platform_probe,
#endif
};

static SymTabRec wildcat_chipsets[] = {
	{ 0, "3Dlabs Wildcat 4 / Sun XVR-1200" },
	{ -1, NULL },
};

static MODULESETUPPROTO(wildcat_setup);

static XF86ModuleVersionInfo wildcat_version = {
	"wildcat",
	MODULEVENDORSTRING,
	MODINFOSTRING1,
	MODINFOSTRING2,
	XORG_VERSION_CURRENT,
	0,
	1,
	0,
	ABI_CLASS_VIDEODRV,
	ABI_VIDEODRV_VERSION,
	MOD_CLASS_VIDEODRV,
	{ 0, 0, 0, 0 },
};

_X_EXPORT XF86ModuleData wildcatModuleData = {
	&wildcat_version,
	wildcat_setup,
	NULL,
};

static void *wildcat_setup(void *module, void *opts, int *errmaj, int *errmin)
{
	static Bool initialized;

	(void)opts;
	(void)errmin;
	if (initialized) {
		if (errmaj)
			*errmaj = LDR_ONCEONLY;
		return NULL;
	}

	initialized = TRUE;
	xf86AddDriver(&wildcat, module, HaveDriverFuncs);
	return (void *)1;
}

static void wildcat_identify(int flags)
{
	(void)flags;
	xf86PrintChipsets("wildcat", "Wildcat DRM/KMS driver", wildcat_chipsets);
}

static Bool wildcat_driver_func(ScrnInfoPtr scrn, xorgDriverFuncOp op,
				void *data)
{
	(void)scrn;
	switch (op) {
	case GET_REQUIRED_HW_INTERFACES:
		*(xorgHWFlags *)data = 0;
		return TRUE;
	case SUPPORTS_SERVER_FDS:
		return TRUE;
	default:
		return FALSE;
	}
}

static Bool wildcat_fd_has_outputs(int fd)
{
	drmModeResPtr resources;
	Bool result;

	resources = drmModeGetResources(fd);
	if (!resources)
		return FALSE;
	result = resources->count_connectors > 0 && resources->count_crtcs > 0;
	drmModeFreeResources(resources);
	return result;
}

static Bool wildcat_fd_is_device(int fd)
{
	struct wildcat_device dev;

	if (wildcat_device_adopt(&dev, fd, false, NULL))
		return FALSE;
	return wildcat_fd_has_outputs(fd);
}

static Bool wildcat_pci_matches_fd(struct pci_device *pci, int fd)
{
#ifdef XSERVER_LIBPCIACCESS
	char *actual;
	char *expected = NULL;
	Bool match = FALSE;

	if (!pci)
		return TRUE;
	actual = drmGetBusid(fd);
	if (asprintf(&expected, "pci:%04x:%02x:%02x.%d", pci->domain,
		     pci->bus, pci->dev, pci->func) < 0)
		expected = NULL;
	if (actual && expected && !strcasecmp(actual, expected))
		match = TRUE;
	free(actual);
	free(expected);
	return match;
#else
	(void)pci;
	(void)fd;
	return TRUE;
#endif
}

static Bool wildcat_probe_path(const char *path, int borrowed_fd,
			       struct pci_device *pci)
{
	int fd = borrowed_fd;
	Bool close_fd = FALSE;
	Bool match;

	if (fd < 0) {
		if (!path || !path[0])
			return FALSE;
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			return FALSE;
		close_fd = TRUE;
	}

	match = wildcat_fd_is_device(fd) && wildcat_pci_matches_fd(pci, fd);
	if (close_fd)
		close(fd);
	return match;
}

static void wildcat_setup_scrn_hooks(ScrnInfoPtr scrn)
{
	scrn->driverVersion = 1;
	scrn->driverName = "wildcat";
	scrn->name = "wildcat";
	scrn->Probe = NULL;
	scrn->PreInit = wildcat_pre_init;
	scrn->ScreenInit = wildcat_screen_init;
	scrn->SwitchMode = wildcat_switch_mode;
	scrn->AdjustFrame = wildcat_adjust_frame;
	scrn->EnterVT = wildcat_enter_vt;
	scrn->LeaveVT = wildcat_leave_vt;
	scrn->FreeScreen = wildcat_free_screen;
	scrn->ValidMode = wildcat_valid_mode;
}

static void wildcat_setup_entity(ScrnInfoPtr scrn, int entity_num)
{
	/* Platform allocation does not attach the matching Device section until
	 * the screen has an entity instance.  xf86CollectOptions relies on it. */
	xf86SetEntitySharable(entity_num);
	xf86SetEntityInstanceForScreen(scrn, entity_num,
				       xf86GetNumEntityInstances(entity_num) - 1);
}

#ifdef XSERVER_PLATFORM_BUS
static Bool wildcat_platform_probe(DriverPtr driver, int entity_num, int flags,
				   struct xf86_platform_device *device,
				   intptr_t match_data)
{
	struct OdevAttributes *attrs =
		xf86_platform_device_odev_attributes(device);
	ScrnInfoPtr scrn;
	int fd = -1;
	int scrn_flags = 0;

	(void)match_data;
	if (!attrs || !attrs->path || !attrs->driver ||
	    strcmp(attrs->driver, "wildcat"))
		return FALSE;
#ifdef XF86_PDEV_SERVER_FD
	if (device->flags & XF86_PDEV_SERVER_FD)
		fd = attrs->fd;
#endif
	if (!wildcat_probe_path(attrs->path, fd, NULL))
		return FALSE;
	if (flags & PLATFORM_PROBE_GPU_SCREEN)
		scrn_flags = XF86_ALLOCATE_GPU_SCREEN;

	scrn = xf86AllocateScreen(driver, scrn_flags);
	if (!scrn)
		return FALSE;
	xf86AddEntityToScreen(scrn, entity_num);
	wildcat_setup_scrn_hooks(scrn);
	wildcat_setup_entity(scrn, entity_num);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "claimed Wildcat platform device %s (PCI parent %s)\n",
		   attrs->path, attrs->busid ? attrs->busid : "unknown");
	return TRUE;
}
#endif

#ifdef XSERVER_LIBPCIACCESS
static Bool wildcat_pci_probe(DriverPtr driver, int entity_num,
			      struct pci_device *pci, intptr_t match_data)
{
	ScrnInfoPtr scrn;
	GDevPtr device_section;
	const char *path;

	(void)driver;
	(void)match_data;
	scrn = xf86ConfigPciEntity(NULL, 0, entity_num, NULL,
				  NULL, NULL, NULL, NULL, NULL);
	if (!scrn)
		return FALSE;
	device_section = xf86GetDevFromEntity(scrn->entityList[0],
					     scrn->entityInstanceList[0]);
	path = xf86FindOptionValue(device_section->options, "kmsdev");
	if (!path || !wildcat_probe_path(path, -1, pci))
		return FALSE;

	wildcat_setup_scrn_hooks(scrn);
	wildcat_setup_entity(scrn, entity_num);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "claimed Wildcat PCI device %04x:%02x:%02x.%d at %s\n",
		   pci->domain, pci->bus, pci->dev, pci->func, path);
	return TRUE;
}
#endif

static Bool wildcat_probe(DriverPtr driver, int flags)
{
	GDevPtr *sections = NULL;
	int count;
	int i;
	Bool found = FALSE;

	if (flags & PROBE_DETECT)
		return FALSE;
	count = xf86MatchDevice("wildcat", &sections);
	for (i = 0; i < count; i++) {
		const char *path =
			xf86FindOptionValue(sections[i]->options, "kmsdev");
		ScrnInfoPtr scrn;
		int entity_num;

		/* Legacy probing has no trustworthy card enumeration: require a node. */
		if (!path || !wildcat_probe_path(path, -1, NULL))
			continue;
		entity_num = xf86ClaimFbSlot(driver, 0, sections[i], TRUE);
		scrn = xf86ConfigFbEntity(NULL, 0, entity_num, NULL,
					  NULL, NULL, NULL);
		if (!scrn)
			continue;
		wildcat_setup_scrn_hooks(scrn);
		scrn->Probe = wildcat_probe;
		found = TRUE;
	}
	free(sections);
	return found;
}

static int wildcat_open_for_screen(ScrnInfoPtr scrn,
				   struct wildcat_screen *wc)
{
	const char *option_path =
		xf86GetOptValString(wc->options, OPTION_KMSDEV);
	const char *path = option_path;
	int source_fd = -1;
	int fd;

#ifdef XSERVER_PLATFORM_BUS
	if (wc->entity->location.type == BUS_PLATFORM) {
		struct xf86_platform_device *platform =
			wc->entity->location.id.plat;
		struct OdevAttributes *attrs =
			xf86_platform_device_odev_attributes(platform);
		if (!path)
			path = attrs->path;
#ifdef XF86_PDEV_SERVER_FD
		if (platform->flags & XF86_PDEV_SERVER_FD)
			source_fd = attrs->fd;
#endif
	}
#endif
	if (source_fd < 0 && xf86DRMMasterFd >= 0)
		source_fd = xf86DRMMasterFd;
	if (source_fd >= 0) {
		fd = fcntl(source_fd, F_DUPFD_CLOEXEC, 3);
		if (fd < 0)
			return -errno;
		if (wildcat_device_adopt(&wc->dev, fd, true,
					  path ? path : "server-fd"))
			return -ENODEV;
		wc->server_fd = TRUE;
	} else {
		if (!path)
			return -ENODEV;
		if (wildcat_device_open(&wc->dev, path))
			return -ENODEV;
	}

#ifdef XSERVER_LIBPCIACCESS
	if (wc->entity->location.type == BUS_PCI &&
	    !wildcat_pci_matches_fd(wc->entity->location.id.pci, wc->dev.fd)) {
		wildcat_device_close(&wc->dev);
		return -ENODEV;
	}
#endif
	return 0;
}

static Bool wildcat_pre_init(ScrnInfoPtr scrn, int flags)
{
	struct wildcat_screen *wc;
	struct drm_wildcat_get_info info = { .size = sizeof(info) };
	rgb weight = { 0, 0, 0 };
	char fourcc[5];

	if ((flags & PROBE_DETECT) || scrn->numEntities != 1)
		return FALSE;
	wc = calloc(1, sizeof(*wc));
	if (!wc)
		return FALSE;
	wc->dev.fd = -1;
	wc->scrn = scrn;
	scrn->driverPrivate = wc;
	wc->entity = xf86GetEntityInfo(scrn->entityList[0]);
	if (!wc->entity)
		goto fail;

	scrn->monitor = scrn->confScreen->monitor;
	scrn->progClock = TRUE;
	scrn->rgbBits = 8;
	if (!xf86SetDepthBpp(scrn, 24, 24, 32,
			     PreferConvert24to32 | SupportConvert24to32 |
			     Support32bppFb))
		goto fail;
	if (scrn->depth != 24 || scrn->bitsPerPixel != 32) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "only depth 24, 32bpp is supported\n");
		goto fail;
	}
	xf86PrintDepthBpp(scrn);
	if (!xf86SetWeight(scrn, weight, weight) ||
	    !xf86SetDefaultVisual(scrn, -1))
		goto fail;
	/* xf86SetDepthBpp selects pScrn->display; option collection requires it. */
	if (!wildcat_options_init(scrn, wc))
		goto fail;
	if (wildcat_open_for_screen(scrn, wc)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "no Wildcat DRM node matched the configured PCI entity\n");
		goto fail;
	}
	if (!drmIoctl(wc->dev.fd, DRM_IOCTL_WILDCAT_GET_INFO, &info) &&
	    (info.features2 & DRM_WILDCAT_FEATURE2_DUAL_HEAD)) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR,
			   "dual_head=1 requires Driver \"modesetting\" with "
			   "Option \"AccelMethod\" \"none\"; the wildcat DDX "
			   "requires the single-head engine ABI\n");
		goto fail;
	}

	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "selected DRM node %s, driver wildcat, fd %d\n",
		   wc->dev.node, wc->dev.fd);
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "host %s, scanout fourcc %s (0x%08x), cached GEM-shmem mmap\n",
		   wildcat_host_endian_name(),
		   wildcat_fourcc_name(wildcat_format_host_xrgb8888(), fourcc),
		   wildcat_format_host_xrgb8888());
	xf86DrvMsg(scrn->scrnIndex, X_CONFIG, "NoAccel: %s\n",
		   wc->no_accel ? "enabled" : "disabled");
	xf86DrvMsg(scrn->scrnIndex, X_CONFIG, "HWCursor: %s\n",
		   wc->hw_cursor ? "enabled" : "disabled");
	if (!wc->no_accel) {
		void *exa_module = xf86LoadSubModule(scrn, "exa");

		if (!exa_module || !wildcat_exa_load(scrn, exa_module))
			goto fail;
		xf86DrvMsg(scrn->scrnIndex, X_CONFIG,
			   "EXA policy: Upload=%s Solid=%s Copy=%s DriverPixmaps=%s "
			   "DRI3Pixmaps=%s Present=%s, "
			   "minimum hardware rectangles Solid=%d Copy=%d pixels\n",
			   wc->accel_upload ? "on" : "off",
			   wc->accel_solid ? "on" : "off",
			   wc->accel_copy ? "on" : "off",
			   wc->driver_pixmaps ? "on" : "off",
			   wc->dri3_pixmaps ? "on" : "off",
			   wc->present ? "on" : "off",
			   wc->min_solid_pixels, wc->min_copy_pixels);
	}
	xf86DrvMsg(scrn->scrnIndex, X_INFO,
		   "unavailable hooks: Composite, Xv, RandR transforms, leases, "
		   "hotplug events\n");

	if (!wildcat_kms_preinit(scrn))
		goto fail;
	if (!xf86SetGamma(scrn, (Gamma){ 0.0, 0.0, 0.0 }))
		goto fail;
	if (!scrn->modes) {
		xf86DrvMsg(scrn->scrnIndex, X_ERROR, "no connected display modes\n");
		goto fail;
	}
	scrn->currentMode = scrn->modes;
	xf86SetDpi(scrn, 0, 0);
	if (!xf86LoadSubModule(scrn, "fb"))
		goto fail;
	return TRUE;

fail:
	wildcat_free_screen(scrn);
	return FALSE;
}

static void wildcat_free_screen(ScrnInfoPtr scrn)
{
	struct wildcat_screen *wc;

	if (!scrn)
		return;
	wc = WILDCATPTR(scrn);
	if (!wc)
		return;
	wildcat_device_close(&wc->dev);
	free(wc->options);
	free(wc);
	scrn->driverPrivate = NULL;
}

static ModeStatus wildcat_valid_mode(ScrnInfoPtr scrn, DisplayModePtr mode,
				     Bool verbose, int flags)
{
	(void)scrn;
	(void)mode;
	(void)verbose;
	(void)flags;
	return MODE_OK;
}
