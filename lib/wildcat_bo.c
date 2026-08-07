/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <linux/dma-buf.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static void wildcat_bo_reset(struct wildcat_bo *bo)
{
	memset(bo, 0, sizeof(*bo));
	bo->prime_fd = -1;
}

static int wildcat_bo_sync_ioctl(struct wildcat_bo *bo, bool write,
				 unsigned int phase)
{
	struct dma_buf_sync sync = {
		.flags = (write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ) | phase,
	};
	int ret;

	if (!bo || !bo->has_prime_fd || bo->prime_fd < 0)
		return 0;
	do {
		ret = ioctl(bo->prime_fd, DMA_BUF_IOCTL_SYNC, &sync);
	} while (ret && (errno == EINTR || errno == EAGAIN));
	return ret ? -errno : 0;
}

int wildcat_bo_create_dumb(struct wildcat_device *dev, struct wildcat_bo *bo,
			   uint32_t width, uint32_t height, uint32_t bpp)
{
	struct drm_mode_create_dumb create = { 0 };

	if (!dev || dev->fd < 0 || !bo || !width || !height || !bpp)
		return -EINVAL;

	wildcat_bo_reset(bo);
	create.width = width;
	create.height = height;
	create.bpp = bpp;
	if (drmIoctl(dev->fd, DRM_IOCTL_MODE_CREATE_DUMB, &create))
		return -errno;

	bo->handle = create.handle;
	bo->width = width;
	bo->height = height;
	bo->bpp = bpp;
	bo->format = wildcat_format_host_xrgb8888();
	bo->pitch = create.pitch;
	bo->size = create.size;
	return 0;
}

int wildcat_bo_map(struct wildcat_device *dev, struct wildcat_bo *bo)
{
	struct drm_mode_map_dumb map = { 0 };
	void *ptr;

	if (!dev || dev->fd < 0 || !bo || !bo->handle)
		return -EINVAL;
	if (bo->map)
		return 0;

	if (bo->has_prime_fd) {
		ptr = mmap(NULL, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED,
			   bo->prime_fd, 0);
	} else {
		map.handle = bo->handle;
		if (drmIoctl(dev->fd, DRM_IOCTL_MODE_MAP_DUMB, &map))
			return -errno;
		ptr = mmap(NULL, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED,
			   dev->fd, map.offset);
	}
	if (ptr == MAP_FAILED)
		return -errno;

	bo->map = ptr;
	return 0;
}

int wildcat_bo_add_fb(struct wildcat_device *dev, struct wildcat_bo *bo,
			      uint32_t depth)
{
	uint32_t handles[4] = { bo->handle, 0, 0, 0 };
	uint32_t pitches[4] = { bo->pitch, 0, 0, 0 };
	uint32_t offsets[4] = { 0, 0, 0, 0 };
	int ret;

	if (!dev || dev->fd < 0 || !bo || !bo->handle || bo->fb_id)
		return -EINVAL;

	ret = drmModeAddFB2(dev->fd, bo->width, bo->height, bo->format,
			    handles, pitches, offsets, &bo->fb_id, 0);
	if (!ret)
		return 0;

	/* The kernel quirk makes legacy AddFB select the same host-order format. */
	ret = drmModeAddFB(dev->fd, bo->width, bo->height, depth, bo->bpp,
			   bo->pitch, bo->handle, &bo->fb_id);
	return ret ? -errno : 0;
}

int wildcat_bo_export_prime(struct wildcat_device *dev, struct wildcat_bo *bo,
			    int *prime_fd)
{
	int fd;
	int retained;

	if (!dev || dev->fd < 0 || !bo || !bo->handle || !prime_fd)
		return -EINVAL;
	if (drmPrimeHandleToFD(dev->fd, bo->handle,
			       DRM_CLOEXEC | DRM_RDWR, &fd))
		return -errno;

	if (!bo->has_prime_fd) {
		retained = fcntl(fd, F_DUPFD_CLOEXEC, 3);
		if (retained < 0) {
			int saved_errno = errno;

			close(fd);
			return -saved_errno;
		}
		bo->prime_fd = retained;
		bo->has_prime_fd = true;
	}
	*prime_fd = fd;
	return 0;
}

int wildcat_bo_import_prime(struct wildcat_device *dev, struct wildcat_bo *bo,
			    int prime_fd, uint32_t width, uint32_t height,
			    uint32_t bpp, uint32_t format, uint32_t pitch,
			    uint64_t minimum_size)
{
	off_t dma_size;
	uint64_t image_size;
	uint32_t handle;
	int retained;
	int ret;

	if (!dev || dev->fd < 0 || !bo || prime_fd < 0 || !width || !height ||
	    !bpp || !format || !pitch || !minimum_size)
		return -EINVAL;
	if ((uint64_t)width * bpp > (uint64_t)pitch * 8)
		return -EINVAL;
	if (height > UINT64_MAX / pitch)
		return -EOVERFLOW;
	image_size = (uint64_t)pitch * height;
	if (minimum_size < image_size)
		return -EINVAL;

	dma_size = lseek(prime_fd, 0, SEEK_END);
	if (dma_size < 0)
		return -errno;
	if ((uint64_t)dma_size < minimum_size)
		return -EINVAL;

	retained = fcntl(prime_fd, F_DUPFD_CLOEXEC, 3);
	if (retained < 0)
		return -errno;
	if (drmPrimeFDToHandle(dev->fd, retained, &handle)) {
		ret = -errno;
		close(retained);
		return ret;
	}

	wildcat_bo_reset(bo);
	bo->handle = handle;
	bo->width = width;
	bo->height = height;
	bo->bpp = bpp;
	bo->format = format;
	bo->pitch = pitch;
	bo->size = dma_size;
	bo->prime_fd = retained;
	bo->has_prime_fd = true;
	bo->imported = true;
	return 0;
}

int wildcat_bo_cpu_begin(struct wildcat_bo *bo, bool write)
{
	return wildcat_bo_sync_ioctl(bo, write, DMA_BUF_SYNC_START);
}

int wildcat_bo_cpu_end(struct wildcat_bo *bo, bool write)
{
	return wildcat_bo_sync_ioctl(bo, write, DMA_BUF_SYNC_END);
}

void wildcat_bo_rm_fb(struct wildcat_device *dev, struct wildcat_bo *bo)
{
	if (!dev || dev->fd < 0 || !bo || !bo->fb_id)
		return;
	drmModeRmFB(dev->fd, bo->fb_id);
	bo->fb_id = 0;
}

void wildcat_bo_destroy(struct wildcat_device *dev, struct wildcat_bo *bo)
{
	struct drm_mode_destroy_dumb destroy = { 0 };

	if (!dev || dev->fd < 0 || !bo)
		return;

	wildcat_bo_rm_fb(dev, bo);
	if (bo->map)
		munmap(bo->map, bo->size);
	if (bo->has_prime_fd && bo->prime_fd >= 0)
		close(bo->prime_fd);
	if (bo->handle) {
		destroy.handle = bo->handle;
		drmIoctl(dev->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
	}
	wildcat_bo_reset(bo);
}
