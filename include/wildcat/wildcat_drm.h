/* SPDX-License-Identifier: MIT */
#ifndef WILDCAT_DRM_H
#define WILDCAT_DRM_H

#include <drm.h>

/*
 * Userspace subset of drm-wildcat/wildcat_drm.h.  The ABI test compares this
 * structure and every constant below with the canonical kernel UAPI.
 */
#define DRM_WILDCAT_2D_FILL	1
#define DRM_WILDCAT_2D_COPY	2

struct drm_wildcat_2d {
	__u32 op;
	__u32 handle;
	__u32 flags;
	__u32 color;
	__u32 dst_x;
	__u32 dst_y;
	__u32 w;
	__u32 h;
	__u32 src_x;
	__u32 src_y;
	__u32 pad;
};

#define DRM_WILDCAT_2D		0x01
#define DRM_IOCTL_WILDCAT_2D \
	DRM_IOW(DRM_COMMAND_BASE + DRM_WILDCAT_2D, struct drm_wildcat_2d)

struct drm_wildcat_2d_upload {
	__u32 handle;
	__u32 flags;
	__u32 dst_x;
	__u32 dst_y;
	__u32 w;
	__u32 h;
	__u32 src_pitch;
	__u32 pad;
	__u64 pixels;
};

#define DRM_WILDCAT_2D_UPLOAD	0x09
#define DRM_IOCTL_WILDCAT_2D_UPLOAD \
	DRM_IOW(DRM_COMMAND_BASE + DRM_WILDCAT_2D_UPLOAD, \
		struct drm_wildcat_2d_upload)

#endif
