/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>
#include <wildcat/wildcat_drm.h>

#include <errno.h>

#include <xf86drm.h>

static int wildcat_2d_validate(const struct wildcat_device *dev,
			       const struct wildcat_bo *bo,
			       const struct wildcat_rect *rect)
{
	if (!dev || dev->fd < 0 || !bo || !bo->handle || !rect)
		return -EINVAL;
	if (rect->x1 >= rect->x2 || rect->y1 >= rect->y2 ||
	    rect->x2 > bo->width || rect->y2 > bo->height)
		return -ERANGE;
	return 0;
}

int wildcat_2d_fill(struct wildcat_device *dev, const struct wildcat_bo *bo,
		    const struct wildcat_rect *rect, uint32_t color)
{
	struct drm_wildcat_2d request;
	int ret;

	ret = wildcat_2d_validate(dev, bo, rect);
	if (ret)
		return ret;
	request = (struct drm_wildcat_2d){
		.op = DRM_WILDCAT_2D_FILL,
		.handle = bo->handle,
		.color = color,
		.dst_x = rect->x1,
		.dst_y = rect->y1,
		.w = rect->x2 - rect->x1,
		.h = rect->y2 - rect->y1,
	};
	return drmIoctl(dev->fd, DRM_IOCTL_WILDCAT_2D, &request) ? -errno : 0;
}

int wildcat_2d_copy(struct wildcat_device *dev, const struct wildcat_bo *bo,
		    const struct wildcat_rect *destination,
		    uint32_t source_x, uint32_t source_y)
{
	struct drm_wildcat_2d request;
	uint32_t width;
	uint32_t height;
	int ret;

	ret = wildcat_2d_validate(dev, bo, destination);
	if (ret)
		return ret;
	width = destination->x2 - destination->x1;
	height = destination->y2 - destination->y1;
	if (source_x > bo->width - width || source_y > bo->height - height)
		return -ERANGE;
	request = (struct drm_wildcat_2d){
		.op = DRM_WILDCAT_2D_COPY,
		.handle = bo->handle,
		.dst_x = destination->x1,
		.dst_y = destination->y1,
		.w = width,
		.h = height,
		.src_x = source_x,
		.src_y = source_y,
	};
	return drmIoctl(dev->fd, DRM_IOCTL_WILDCAT_2D, &request) ? -errno : 0;
}

int wildcat_2d_upload(struct wildcat_device *dev, const struct wildcat_bo *bo,
		      const struct wildcat_rect *destination,
		      const void *pixels, uint32_t source_pitch)
{
	struct drm_wildcat_2d_upload request;
	uint32_t width;
	int ret;

	ret = wildcat_2d_validate(dev, bo, destination);
	if (ret)
		return ret;
	width = destination->x2 - destination->x1;
	if (!pixels || width > UINT32_MAX / 4 || source_pitch < width * 4)
		return -EINVAL;
	request = (struct drm_wildcat_2d_upload){
		.handle = bo->handle,
		.dst_x = destination->x1,
		.dst_y = destination->y1,
		.w = width,
		.h = destination->y2 - destination->y1,
		.src_pitch = source_pitch,
		.pixels = (uintptr_t)pixels,
	};
	return drmIoctl(dev->fd, DRM_IOCTL_WILDCAT_2D_UPLOAD, &request) ?
		-errno : 0;
}
