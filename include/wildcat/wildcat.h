/* SPDX-License-Identifier: MIT */
#ifndef WILDCAT_H
#define WILDCAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wildcat_device {
	int fd;
	bool owns_fd;
	char node[128];
};

struct wildcat_bo {
	uint32_t handle;
	uint32_t fb_id;
	uint32_t width;
	uint32_t height;
	uint32_t bpp;
	uint32_t format;
	uint32_t pitch;
	uint64_t size;
	void *map;
	int prime_fd;
	bool has_prime_fd;
	bool imported;
};

struct wildcat_rect {
	uint32_t x1;
	uint32_t y1;
	uint32_t x2;
	uint32_t y2;
};

int wildcat_device_open(struct wildcat_device *dev, const char *node);
int wildcat_device_adopt(struct wildcat_device *dev, int fd, bool take_ownership,
			 const char *node_hint);
bool wildcat_device_is_wildcat(const struct wildcat_device *dev);
void wildcat_device_close(struct wildcat_device *dev);

int wildcat_bo_create_dumb(struct wildcat_device *dev, struct wildcat_bo *bo,
			   uint32_t width, uint32_t height, uint32_t bpp);
int wildcat_bo_map(struct wildcat_device *dev, struct wildcat_bo *bo);
int wildcat_bo_add_fb(struct wildcat_device *dev, struct wildcat_bo *bo,
			      uint32_t depth);
int wildcat_bo_export_prime(struct wildcat_device *dev, struct wildcat_bo *bo,
			    int *prime_fd);
int wildcat_bo_import_prime(struct wildcat_device *dev, struct wildcat_bo *bo,
			    int prime_fd, uint32_t width, uint32_t height,
			    uint32_t bpp, uint32_t format, uint32_t pitch,
			    uint64_t minimum_size);
int wildcat_bo_cpu_begin(struct wildcat_bo *bo, bool write);
int wildcat_bo_cpu_end(struct wildcat_bo *bo, bool write);
void wildcat_bo_rm_fb(struct wildcat_device *dev, struct wildcat_bo *bo);
void wildcat_bo_destroy(struct wildcat_device *dev, struct wildcat_bo *bo);

int wildcat_dirty_submit(struct wildcat_device *dev,
			 const struct wildcat_bo *bo,
			 const struct wildcat_rect *rects,
			 size_t rect_count);

int wildcat_2d_fill(struct wildcat_device *dev, const struct wildcat_bo *bo,
		    const struct wildcat_rect *rect, uint32_t color);
int wildcat_2d_copy(struct wildcat_device *dev, const struct wildcat_bo *bo,
		    const struct wildcat_rect *destination,
		    uint32_t source_x, uint32_t source_y);
int wildcat_2d_upload(struct wildcat_device *dev, const struct wildcat_bo *bo,
		      const struct wildcat_rect *destination,
		      const void *pixels, uint32_t source_pitch);

uint32_t wildcat_format_host_xrgb8888(void);
uint32_t wildcat_format_host_argb8888(void);
const char *wildcat_fourcc_name(uint32_t format, char name[5]);
const char *wildcat_host_endian_name(void);

#endif
