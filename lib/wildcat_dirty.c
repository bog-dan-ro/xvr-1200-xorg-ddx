/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#include <xf86drmMode.h>

static bool wildcat_rect_valid(const struct wildcat_bo *bo,
			       const struct wildcat_rect *rect)
{
	return rect->x1 < rect->x2 && rect->y1 < rect->y2 &&
		rect->x2 <= bo->width && rect->y2 <= bo->height &&
		rect->x2 <= UINT16_MAX && rect->y2 <= UINT16_MAX;
}

int wildcat_dirty_submit(struct wildcat_device *dev,
			 const struct wildcat_bo *bo,
			 const struct wildcat_rect *rects,
			 size_t rect_count)
{
	drmModeClip *clips;
	int ret;
	size_t i;

	if (!dev || dev->fd < 0 || !bo || !bo->fb_id ||
	    (!rects && rect_count) || rect_count > INT_MAX)
		return -EINVAL;
	if (!rect_count)
		return 0;

	clips = calloc(rect_count, sizeof(*clips));
	if (!clips)
		return -ENOMEM;

	for (i = 0; i < rect_count; i++) {
		if (!wildcat_rect_valid(bo, &rects[i])) {
			free(clips);
			return -ERANGE;
		}
		clips[i].x1 = rects[i].x1;
		clips[i].y1 = rects[i].y1;
		clips[i].x2 = rects[i].x2;
		clips[i].y2 = rects[i].y2;
	}

	ret = drmModeDirtyFB(dev->fd, bo->fb_id, clips, rect_count);
	if (ret == -EINVAL && rect_count > 1) {
		for (i = 0; i < rect_count; i++) {
			ret = drmModeDirtyFB(dev->fd, bo->fb_id, &clips[i], 1);
			if (ret)
				break;
		}
	}
	free(clips);
	return ret;
}
