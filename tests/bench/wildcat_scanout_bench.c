/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "wildcat/wildcat.h"

#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

#define SAMPLES 7
#define DRM_WILDCAT_2D_FILL 1
#define DRM_WILDCAT_2D_COPY 2
#define DRM_WILDCAT_2D 0x01

struct drm_wildcat_2d {
	uint32_t op;
	uint32_t handle;
	uint32_t flags;
	uint32_t color;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t w;
	uint32_t h;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t pad;
};

#define DRM_IOCTL_WILDCAT_2D \
	DRM_IOW(DRM_COMMAND_BASE + DRM_WILDCAT_2D, struct drm_wildcat_2d)

struct bench_screen {
	struct wildcat_device dev;
	struct wildcat_bo bo;
	drmModeRes *resources;
	drmModeConnector *connector;
	drmModeCrtc *old_crtc;
	drmModeModeInfo mode;
	uint32_t crtc_id;
};

static uint64_t ns_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
	return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + ts.tv_nsec;
}

static void pin_cpu_zero(void)
{
	cpu_set_t set;

	CPU_ZERO(&set);
	CPU_SET(0, &set);
	if (sched_setaffinity(0, sizeof(set), &set))
		fprintf(stderr, "warning: sched_setaffinity: %s\n", strerror(errno));
}

static unsigned cpu_iterations_for(uint64_t pixels)
{
	unsigned iterations = (64u * 1024u * 1024u) / pixels;

	if (iterations < 8)
		iterations = 8;
	if (iterations > 128)
		iterations = 128;
	return iterations;
}

static int find_output(struct bench_screen *screen)
{
	int i;

	screen->resources = drmModeGetResources(screen->dev.fd);
	if (!screen->resources)
		return -errno;
	for (i = 0; i < screen->resources->count_connectors; ++i) {
		drmModeConnector *connector;

		connector = drmModeGetConnector(screen->dev.fd,
				screen->resources->connectors[i]);
		if (connector && connector->connection == DRM_MODE_CONNECTED &&
		    connector->count_modes) {
			screen->connector = connector;
			break;
		}
		drmModeFreeConnector(connector);
	}
	if (!screen->connector || !screen->resources->count_crtcs)
		return -ENODEV;

	screen->mode = screen->connector->modes[0];
	for (i = 0; i < screen->connector->count_modes; ++i) {
		if (screen->connector->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
			screen->mode = screen->connector->modes[i];
			break;
		}
	}
	screen->crtc_id = screen->resources->crtcs[0];
	screen->old_crtc = drmModeGetCrtc(screen->dev.fd, screen->crtc_id);
	return screen->old_crtc ? 0 : -errno;
}

static int screen_open(struct bench_screen *screen, const char *card)
{
	int ret;

	memset(screen, 0, sizeof(*screen));
	screen->dev.fd = -1;
	ret = wildcat_device_open(&screen->dev, card);
	if (ret)
		return ret;
	if (drmSetMaster(screen->dev.fd))
		return -errno;
	ret = find_output(screen);
	if (ret)
		return ret;
	ret = wildcat_bo_create_dumb(&screen->dev, &screen->bo,
			screen->mode.hdisplay, screen->mode.vdisplay, 32);
	if (!ret)
		ret = wildcat_bo_map(&screen->dev, &screen->bo);
	if (!ret)
		ret = wildcat_bo_add_fb(&screen->dev, &screen->bo, 24);
	if (ret)
		return ret;
	memset(screen->bo.map, 0x18, screen->bo.size);
	if (drmModeSetCrtc(screen->dev.fd, screen->crtc_id, screen->bo.fb_id,
			   0, 0, &screen->connector->connector_id, 1,
			   &screen->mode))
		return -errno;
	return 0;
}

static void screen_close(struct bench_screen *screen)
{
	if (screen->old_crtc && screen->old_crtc->mode_valid)
		drmModeSetCrtc(screen->dev.fd, screen->old_crtc->crtc_id,
			       screen->old_crtc->buffer_id, screen->old_crtc->x,
			       screen->old_crtc->y,
			       &screen->connector->connector_id, 1,
			       &screen->old_crtc->mode);
	wildcat_bo_destroy(&screen->dev, &screen->bo);
	drmModeFreeCrtc(screen->old_crtc);
	drmModeFreeConnector(screen->connector);
	drmModeFreeResources(screen->resources);
	if (screen->dev.fd >= 0)
		drmDropMaster(screen->dev.fd);
	wildcat_device_close(&screen->dev);
}

static void cpu_fill(struct wildcat_bo *bo, const struct wildcat_rect *rect,
		     uint32_t color)
{
	uint8_t *base = bo->map;
	uint32_t y;

	for (y = rect->y1; y < rect->y2; ++y) {
		uint32_t *row = (uint32_t *)(base + (size_t)y * bo->pitch);
		uint32_t x;

		for (x = rect->x1; x < rect->x2; ++x)
			row[x] = color;
	}
	__asm__ __volatile__("" : : : "memory");
}

static void cpu_copy(struct wildcat_bo *bo, uint32_t width, uint32_t height,
		     bool overlap)
{
	uint8_t *base = bo->map;
	uint32_t y;

	for (y = 0; y < height; ++y) {
		uint8_t *row = base + (size_t)y * bo->pitch;

		if (overlap)
			memmove(row + 4, row, (size_t)width * 4);
		else
			memcpy(row + (size_t)width * 4, row, (size_t)width * 4);
	}
	__asm__ __volatile__("" : : : "memory");
}

static void emit(const char *operation, const char *pattern,
		 uint32_t width, uint32_t height, unsigned count,
		 unsigned sample, unsigned iterations, uint64_t elapsed,
		 uint64_t submitted_pixels, uint64_t bbox_pixels,
		 unsigned failures)
{
	double ns_per_op = (double)elapsed / iterations;
	double mpixels_per_s = ((double)width * height * count * iterations) /
		((double)elapsed / 1000.0);
	double inflation = submitted_pixels ?
		(double)bbox_pixels / submitted_pixels : 1.0;

	printf("scanout\t%s\t%s\t%u\t%u\t%u\t%u\t%u\t%.3f\t%.6f\t"
	       "%" PRIu64 "\t%" PRIu64 "\t%.6f\t%u\n",
	       operation, pattern, width, height, count, sample, iterations,
	       ns_per_op, mpixels_per_s, submitted_pixels, bbox_pixels,
	       inflation, failures);
}

static void bench_rect(struct bench_screen *screen, uint32_t width,
		       uint32_t height)
{
	struct wildcat_rect rect = { 0, 0, width, height };
	unsigned cpu_iterations =
		cpu_iterations_for((uint64_t)width * height);
	const unsigned hw_iterations = 1;
	unsigned sample;

	for (sample = 0; sample < SAMPLES; ++sample) {
		uint64_t start;
		unsigned i;
		unsigned failures = 0;

		start = ns_now();
		for (i = 0; i < cpu_iterations; ++i)
			cpu_fill(&screen->bo, &rect, 0x00301020u + i);
		emit("cpu_mirror_fill", "rect", width, height, 1, sample,
		     cpu_iterations, ns_now() - start, (uint64_t)width * height,
		     (uint64_t)width * height, 0);

		start = ns_now();
		for (i = 0; i < hw_iterations; ++i) {
			cpu_fill(&screen->bo, &rect, 0x00401020u + i);
			if (wildcat_dirty_submit(&screen->dev, &screen->bo,
						 &rect, 1))
				++failures;
		}
		emit("cpu_write_dirty", "immediate", width, height, 1, sample,
		     hw_iterations, ns_now() - start, (uint64_t)width * height,
		     (uint64_t)width * height, failures);

		failures = 0;
		start = ns_now();
		for (i = 0; i < hw_iterations; ++i) {
			if (wildcat_dirty_submit(&screen->dev, &screen->bo,
						 &rect, 1))
				++failures;
		}
		emit("dirty_only", "immediate", width, height, 1, sample,
		     hw_iterations, ns_now() - start, (uint64_t)width * height,
		     (uint64_t)width * height, failures);

		failures = 0;
		start = ns_now();
		for (i = 0; i < hw_iterations; ++i) {
			struct drm_wildcat_2d op = {
				.op = DRM_WILDCAT_2D_FILL,
				.handle = screen->bo.handle,
				.color = 0x00602040u + i,
				.w = width,
				.h = height,
			};

			if (drmIoctl(screen->dev.fd, DRM_IOCTL_WILDCAT_2D, &op))
				++failures;
		}
		emit("ioctl_2d_fill", "rect", width, height, 1, sample,
		     hw_iterations, ns_now() - start, (uint64_t)width * height,
		     (uint64_t)width * height, failures);
	}
}

static void bench_copy(struct bench_screen *screen, uint32_t width,
		       uint32_t height, bool overlap)
{
	unsigned cpu_iterations =
		cpu_iterations_for((uint64_t)width * height);
	const unsigned hw_iterations = 1;
	unsigned sample;

	for (sample = 0; sample < SAMPLES; ++sample) {
		uint64_t start;
		unsigned i;
		unsigned failures = 0;

		start = ns_now();
		for (i = 0; i < cpu_iterations; ++i)
			cpu_copy(&screen->bo, width, height, overlap);
		emit("cpu_mirror_copy", overlap ? "overlap" : "nonoverlap",
		     width, height, 1, sample, cpu_iterations, ns_now() - start,
		     (uint64_t)width * height, (uint64_t)width * height, 0);

		start = ns_now();
		for (i = 0; i < hw_iterations; ++i) {
			struct drm_wildcat_2d op = {
				.op = DRM_WILDCAT_2D_COPY,
				.handle = screen->bo.handle,
				.dst_x = overlap ? 1 : width,
				.w = width,
				.h = height,
			};

			if (drmIoctl(screen->dev.fd, DRM_IOCTL_WILDCAT_2D, &op))
				++failures;
		}
		emit("ioctl_2d_copy", overlap ? "overlap" : "nonoverlap",
		     width, height, 1, sample, hw_iterations, ns_now() - start,
		     (uint64_t)width * height, (uint64_t)width * height,
		     failures);
	}
}

static void make_damage(struct wildcat_rect *rects, unsigned count,
			uint32_t width, uint32_t height, bool sparse,
			struct wildcat_rect *bbox)
{
	unsigned i;

	bbox->x1 = width;
	bbox->y1 = height;
	bbox->x2 = 0;
	bbox->y2 = 0;
	for (i = 0; i < count; ++i) {
		uint32_t x;
		uint32_t y;

		if (sparse) {
			x = (uint64_t)i * (width - 16) / (count > 1 ? count - 1 : 1);
			y = (uint64_t)((i * 73u) % count) * (height - 16) /
				(count > 1 ? count - 1 : 1);
		} else {
			x = (i % 16) * 18;
			y = (i / 16) * 18;
		}
		rects[i] = (struct wildcat_rect){ x, y, x + 16, y + 16 };
		if (x < bbox->x1)
			bbox->x1 = x;
		if (y < bbox->y1)
			bbox->y1 = y;
		if (x + 16 > bbox->x2)
			bbox->x2 = x + 16;
		if (y + 16 > bbox->y2)
			bbox->y2 = y + 16;
	}
}

static void bench_damage(struct bench_screen *screen, unsigned count,
			 bool sparse)
{
	struct wildcat_rect rects[256];
	struct wildcat_rect bbox;
	uint64_t submitted_pixels = (uint64_t)count * 16 * 16;
	uint64_t bbox_pixels;
	unsigned sample;
	const char *pattern = sparse ? "sparse" : "nearby";

	make_damage(rects, count, screen->bo.width, screen->bo.height, sparse,
		    &bbox);
	bbox_pixels = (uint64_t)(bbox.x2 - bbox.x1) * (bbox.y2 - bbox.y1);
	for (sample = 0; sample < SAMPLES; ++sample) {
		uint64_t start;
		unsigned i;
		unsigned failures = 0;

		for (i = 0; i < count; ++i)
			cpu_fill(&screen->bo, &rects[i], 0x00010203u + sample);
		start = ns_now();
		if (wildcat_dirty_submit(&screen->dev, &screen->bo, rects, count))
			++failures;
		emit("dirty_coalesced", pattern, 16, 16, count, sample, 1,
		     ns_now() - start, submitted_pixels, bbox_pixels, failures);

		failures = 0;
		start = ns_now();
		for (i = 0; i < count; ++i) {
			if (wildcat_dirty_submit(&screen->dev, &screen->bo,
						 &rects[i], 1))
				++failures;
		}
		emit("dirty_individual", pattern, 16, 16, count, sample, 1,
		     ns_now() - start, submitted_pixels, submitted_pixels,
		     failures);
	}
}

int main(int argc, char **argv)
{
	static const uint32_t dimensions[][2] = {
		{ 4, 4 }, { 16, 16 }, { 32, 32 }, { 64, 64 },
		{ 128, 128 }, { 256, 256 }, { 512, 512 },
		{ 1024, 768 }, { 1920, 1080 },
	};
	static const unsigned damage_counts[] = { 1, 4, 16, 64, 256 };
	const char *card = argc > 1 ? argv[1] : "/dev/dri/card0";
	struct bench_screen screen;
	unsigned i;
	int ret;

	pin_cpu_zero();
	ret = screen_open(&screen, card);
	if (ret) {
		fprintf(stderr, "scanout setup failed: %d (%s)\n", ret,
			strerror(-ret));
		return 1;
	}
	printf("path\toperation\tpattern\twidth\theight\tcount\tsample\t"
	       "iterations\tns_per_op\tmpixels_per_s\tsubmitted_pixels\t"
	       "bbox_pixels\tbbox_inflation\tfailures\n");
	for (i = 0; i < sizeof(dimensions) / sizeof(dimensions[0]); ++i) {
		uint32_t width = dimensions[i][0];
		uint32_t height = dimensions[i][1];

		if (width <= screen.bo.width && height <= screen.bo.height)
			bench_rect(&screen, width, height);
		if (width * 2 <= screen.bo.width && height <= screen.bo.height) {
			bench_copy(&screen, width, height, false);
			bench_copy(&screen, width, height, true);
		}
	}
	for (i = 0; i < sizeof(damage_counts) / sizeof(damage_counts[0]); ++i) {
		bench_damage(&screen, damage_counts[i], false);
		bench_damage(&screen, damage_counts[i], true);
	}
	fflush(stdout);
	screen_close(&screen);
	return 0;
}
