/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <pixman.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_WIDTH 1024
#define MAX_HEIGHT 768
#define SAMPLES 7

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

static unsigned iterations_for(uint64_t pixels)
{
	unsigned iterations = (16u * 1024u * 1024u) / pixels;

	if (iterations < 8)
		iterations = 8;
	if (iterations > 4096)
		iterations = 4096;
	return iterations;
}

static void emit(const char *operation, const char *size_class,
		 unsigned width, unsigned height, unsigned sample,
		 unsigned iterations, uint64_t elapsed, uint32_t checksum,
		 unsigned failures)
{
	double ns_per_op = (double)elapsed / iterations;
	double mpixels_per_s = ((double)width * height * iterations) /
		((double)elapsed / 1000.0);

	printf("pixman\t%s\t%s\t%u\t%u\t%u\t%u\t%.3f\t%.6f\t"
	       "%08" PRIx32 "\t%u\n",
	       operation, size_class, width, height, sample, iterations,
	       ns_per_op, mpixels_per_s, checksum, failures);
}

static void initialize(uint32_t *src, uint32_t *dst, uint8_t *mask)
{
	size_t i;

	for (i = 0; i < (size_t)MAX_WIDTH * MAX_HEIGHT; ++i) {
		src[i] = 0x80402010u + (uint32_t)(i * 0x00010101u);
		dst[i] = 0xff102040u ^ (uint32_t)(i * 0x00010001u);
		mask[i] = (uint8_t)(i * 37u + 19u);
	}
}

static void bench_size(const char *size_class, unsigned width, unsigned height,
		       uint32_t *src_bits, uint32_t *dst_bits,
		       uint8_t *mask_bits)
{
	pixman_image_t *src;
	pixman_image_t *dst;
	pixman_image_t *mask;
	pixman_color_t fill_color = {
		.red = 0x8080, .green = 0x4040, .blue = 0x2020, .alpha = 0xffff,
	};
	pixman_box32_t boxes[256];
	unsigned box_count = 0;
	unsigned iterations = iterations_for((uint64_t)width * height);
	unsigned sample;
	unsigned columns = (width + 7) / 8;
	unsigned rows = (height + 7) / 8;
	unsigned cell_width;
	unsigned cell_height;
	unsigned x;
	unsigned y;

	src = pixman_image_create_bits(PIXMAN_a8r8g8b8, MAX_WIDTH, MAX_HEIGHT,
				       src_bits, MAX_WIDTH * 4);
	dst = pixman_image_create_bits(PIXMAN_a8r8g8b8, MAX_WIDTH, MAX_HEIGHT,
				       dst_bits, MAX_WIDTH * 4);
	mask = pixman_image_create_bits(PIXMAN_a8, MAX_WIDTH, MAX_HEIGHT,
					(uint32_t *)mask_bits, MAX_WIDTH);
	if (!src || !dst || !mask) {
		fprintf(stderr, "pixman_image_create_bits failed\n");
		exit(1);
	}
	if (columns > 16)
		columns = 16;
	if (rows > 16)
		rows = 16;
	cell_width = (width + columns - 1) / columns;
	cell_height = (height + rows - 1) / rows;
	for (y = 0; y < height && box_count < 256; y += cell_height) {
		for (x = 0; x < width && box_count < 256; x += cell_width) {
			unsigned box_width = cell_width * 3 / 4;
			unsigned box_height = cell_height * 3 / 4;

			if (!box_width)
				box_width = 1;
			if (!box_height)
				box_height = 1;
			if (box_width > width - x)
				box_width = width - x;
			if (box_height > height - y)
				box_height = height - y;
			boxes[box_count++] = (pixman_box32_t){
				.x1 = x, .y1 = y, .x2 = x + box_width,
				.y2 = y + box_height,
			};
		}
	}

	for (sample = 0; sample < SAMPLES; ++sample) {
		uint64_t start;
		unsigned i;

		start = ns_now();
		for (i = 0; i < iterations; ++i) {
			if (!pixman_fill(dst_bits, MAX_WIDTH, 32, 0, 0,
					 width, height, 0xff203040u + i)) {
				fprintf(stderr, "pixman_fill failed\n");
				exit(1);
			}
		}
		emit("solid_fill", size_class, width, height, sample, iterations,
		     ns_now() - start, dst_bits[(height - 1) * MAX_WIDTH +
					       width - 1], 0);

		start = ns_now();
		for (i = 0; i < iterations; ++i)
			pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst,
						 0, 0, 0, 0, 0, 0,
						 width, height);
		emit("src_copy", size_class, width, height, sample,
		     iterations, ns_now() - start,
		     dst_bits[(height - 1) * MAX_WIDTH + width - 1], 0);

		start = ns_now();
		for (i = 0; i < iterations; ++i)
			pixman_image_composite32(PIXMAN_OP_OVER, src, NULL, dst,
						 0, 0, 0, 0, 0, 0,
						 width, height);
		emit("over_8888_8888", size_class, width, height, sample,
		     iterations, ns_now() - start,
		     dst_bits[(height - 1) * MAX_WIDTH + width - 1], 0);

		start = ns_now();
		for (i = 0; i < iterations; ++i)
			pixman_image_composite32(PIXMAN_OP_OVER, src, mask, dst,
						 0, 0, 0, 0, 0, 0,
						 width, height);
		emit("argb_a8_over_argb", size_class, width, height, sample,
		     iterations, ns_now() - start,
		     dst_bits[(height - 1) * MAX_WIDTH + width - 1], 0);

		start = ns_now();
		for (i = 0; i < iterations; ++i) {
			if (!pixman_image_fill_boxes(PIXMAN_OP_SRC, mask,
						     &fill_color, box_count,
						     boxes)) {
				fprintf(stderr, "pixman_image_fill_boxes failed\n");
				exit(1);
			}
		}
		emit("a8_glyph_mask_generate", size_class, width, height,
		     sample, iterations, ns_now() - start,
		     mask_bits[(height - 1) * MAX_WIDTH + width - 1], 0);
	}

	pixman_image_unref(mask);
	pixman_image_unref(dst);
	pixman_image_unref(src);
}

int main(void)
{
	static const struct {
		const char *name;
		unsigned width;
		unsigned height;
	} sizes[] = {
		{ "glyph", 16, 16 },
		{ "widget", 128, 64 },
		{ "window", 800, 600 },
		{ "large", 1024, 768 },
	};
	uint32_t *src;
	uint32_t *dst;
	uint8_t *mask;
	unsigned i;

	pin_cpu_zero();
	src = aligned_alloc(64, (size_t)MAX_WIDTH * MAX_HEIGHT * 4);
	dst = aligned_alloc(64, (size_t)MAX_WIDTH * MAX_HEIGHT * 4);
	mask = aligned_alloc(64, (size_t)MAX_WIDTH * MAX_HEIGHT);
	if (!src || !dst || !mask) {
		perror("aligned_alloc");
		return 1;
	}
	initialize(src, dst, mask);
	fprintf(stderr, "pixman_version=%s PIXMAN_DISABLE=%s\n",
		pixman_version_string(),
		getenv("PIXMAN_DISABLE") ? getenv("PIXMAN_DISABLE") : "<unset>");
	printf("path\toperation\tsize_class\twidth\theight\tsample\t"
	       "iterations\tns_per_op\tmpixels_per_s\tchecksum\tfailures\n");
	for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
		bench_size(sizes[i].name, sizes[i].width, sizes[i].height,
			   src, dst, mask);
	free(mask);
	free(dst);
	free(src);
	return 0;
}
