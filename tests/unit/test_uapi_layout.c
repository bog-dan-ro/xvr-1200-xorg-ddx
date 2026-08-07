/* SPDX-License-Identifier: MIT */
#include <stddef.h>

#include <wildcat/wildcat_drm.h>

_Static_assert(DRM_WILDCAT_2D_FILL == 1, "2D FILL ABI changed");
_Static_assert(DRM_WILDCAT_2D_COPY == 2, "2D COPY ABI changed");
_Static_assert(DRM_WILDCAT_2D == 0x01, "2D ioctl command changed");
_Static_assert(sizeof(struct drm_wildcat_2d) == 44,
	       "drm_wildcat_2d layout changed");
_Static_assert(offsetof(struct drm_wildcat_2d, handle) == 4,
	       "drm_wildcat_2d.handle offset changed");
_Static_assert(offsetof(struct drm_wildcat_2d, dst_x) == 16,
	       "drm_wildcat_2d.dst_x offset changed");
_Static_assert(offsetof(struct drm_wildcat_2d, src_x) == 32,
	       "drm_wildcat_2d.src_x offset changed");
_Static_assert(offsetof(struct drm_wildcat_2d, pad) == 40,
	       "drm_wildcat_2d.pad offset changed");

int main(void)
{
	return 0;
}
