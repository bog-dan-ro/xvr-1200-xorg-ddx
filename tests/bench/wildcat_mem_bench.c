/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "wildcat/wildcat.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAX_BYTES (4u * 1024u * 1024u)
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

static unsigned iterations_for(size_t bytes)
{
	unsigned iterations = (32u * 1024u * 1024u) / bytes;

	if (iterations < 8)
		iterations = 8;
	if (iterations > 131072)
		iterations = 131072;
	return iterations;
}

static uint64_t seq_write(volatile uint64_t *map, size_t bytes,
			  unsigned iterations)
{
	const size_t words = bytes / sizeof(*map);
	uint64_t start = ns_now();

	for (unsigned iteration = 0; iteration < iterations; ++iteration)
		for (size_t i = 0; i < words; ++i)
			map[i] = UINT64_C(0x1020304050607080) + i + iteration;
	return ns_now() - start;
}

static uint64_t seq_read(volatile const uint64_t *map, size_t bytes,
			 unsigned iterations, uint64_t *checksum)
{
	const size_t words = bytes / sizeof(*map);
	uint64_t sum = 0;
	uint64_t start = ns_now();

	for (unsigned iteration = 0; iteration < iterations; ++iteration)
		for (size_t i = 0; i < words; ++i)
			sum += map[i];
	*checksum ^= sum;
	return ns_now() - start;
}

static uint64_t copy_to(void *map, const void *source, size_t bytes,
			unsigned iterations)
{
	uint64_t start = ns_now();

	for (unsigned i = 0; i < iterations; ++i) {
		memcpy(map, source, bytes);
		__asm__ __volatile__("" : : : "memory");
	}
	return ns_now() - start;
}

static uint64_t copy_from(void *destination, const void *map, size_t bytes,
			  unsigned iterations, uint64_t *checksum)
{
	uint64_t start = ns_now();

	for (unsigned i = 0; i < iterations; ++i) {
		memcpy(destination, map, bytes);
		__asm__ __volatile__("" : : : "memory");
	}
	*checksum ^= ((const uint64_t *)destination)[bytes / sizeof(uint64_t) - 1];
	return ns_now() - start;
}

static uint64_t fill(void *map, size_t bytes, unsigned iterations)
{
	uint64_t start = ns_now();

	for (unsigned i = 0; i < iterations; ++i) {
		memset(map, 0x31 + (i & 31), bytes);
		__asm__ __volatile__("" : : : "memory");
	}
	return ns_now() - start;
}

static uint64_t overlap(void *map, size_t bytes, unsigned iterations)
{
	const size_t shift = 64;
	uint64_t start = ns_now();

	for (unsigned i = 0; i < iterations; ++i) {
		memmove((char *)map + shift, map, bytes - shift);
		memmove(map, (char *)map + shift, bytes - shift);
		__asm__ __volatile__("" : : : "memory");
	}
	return ns_now() - start;
}

static void emit(const char *path, const char *operation, size_t bytes,
		 unsigned sample, unsigned iterations, unsigned byte_factor,
		 uint64_t elapsed, uint64_t checksum)
{
	double ns_per_op = (double)elapsed / iterations;
	double gib_per_s = ((double)bytes * iterations * byte_factor) /
		((double)elapsed * (double)(UINT64_C(1) << 30) / 1e9);

	printf("%s\t%s\t%zu\t%u\t%u\t%.3f\t%.9f\t%016" PRIx64
	       "\t0\n", path, operation, bytes, sample, iterations,
	       ns_per_op, gib_per_s, checksum);
}

int main(int argc, char **argv)
{
	static const size_t sizes[] = {
		256, 1024, 4096, 16384, 65536, 262144, 1048576, MAX_BYTES,
	};
	const char *fbdev_path = NULL;
	const char *card = "/dev/dri/card0";
	struct wildcat_device dev = { .fd = -1 };
	struct wildcat_bo bo = { 0 };
	unsigned char *source;
	unsigned char *destination;
	unsigned char *saved = NULL;
	void *map;
	int fbdev_fd = -1;
	int ret = 0;

	for (int i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "--fbdev") && i + 1 < argc)
			fbdev_path = argv[++i];
		else if (!strcmp(argv[i], "--card") && i + 1 < argc)
			card = argv[++i];
		else {
			fprintf(stderr, "usage: %s [--card node | --fbdev node]\n",
				argv[0]);
			return 64;
		}
	}

	pin_cpu_zero();
	source = aligned_alloc(64, MAX_BYTES);
	destination = aligned_alloc(64, MAX_BYTES);
	if (!source || !destination) {
		perror("aligned_alloc");
		return 1;
	}
	for (size_t i = 0; i < MAX_BYTES; ++i)
		source[i] = (unsigned char)(i * 131u + 17u);

	if (fbdev_path) {
		fbdev_fd = open(fbdev_path, O_RDWR | O_CLOEXEC);
		if (fbdev_fd < 0) {
			perror(fbdev_path);
			return 1;
		}
		map = mmap(NULL, MAX_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED,
			   fbdev_fd, 0);
		if (map == MAP_FAILED) {
			perror("mmap fbdev");
			return 1;
		}
		saved = malloc(MAX_BYTES);
		if (!saved) {
			perror("malloc saved");
			return 1;
		}
		memcpy(saved, map, MAX_BYTES);
	} else {
		ret = wildcat_device_open(&dev, card);
		if (ret || !wildcat_device_is_wildcat(&dev)) {
			fprintf(stderr, "open/identify %s failed: %d\n", card, ret);
			return 1;
		}
		ret = wildcat_bo_create_dumb(&dev, &bo, 1024, 1024, 32);
		if (!ret)
			ret = wildcat_bo_map(&dev, &bo);
		if (ret || bo.size < MAX_BYTES) {
			fprintf(stderr, "create/map dumb failed: %d size=%" PRIu64 "\n",
				ret, bo.size);
			return 1;
		}
		map = bo.map;
	}

	printf("path\toperation\tbytes\tsample\titerations\tns_per_op\t"
	       "gib_per_s\tchecksum\tfailures\n");
	for (size_t size_index = 0;
	     size_index < sizeof(sizes) / sizeof(sizes[0]); ++size_index) {
		size_t bytes = sizes[size_index];
		unsigned iterations = iterations_for(bytes);

		memcpy(map, source, bytes);
		(void)seq_write(map, bytes, 1);
		for (unsigned sample = 0; sample < SAMPLES; ++sample) {
			uint64_t checksum = 0;
			uint64_t elapsed;
			const char *path = fbdev_path ? "fbdev-shmem" : "dumb-shmem";

			elapsed = seq_write(map, bytes, iterations);
			emit(path, "sequential_write", bytes, sample, iterations, 1,
			     elapsed, checksum);
			elapsed = seq_read(map, bytes, iterations, &checksum);
			emit(path, "sequential_read", bytes, sample, iterations, 1,
			     elapsed, checksum);
			elapsed = copy_to(map, source, bytes, iterations);
			emit(path, "memcpy_to_map", bytes, sample, iterations, 1,
			     elapsed, checksum);
			elapsed = copy_from(destination, map, bytes, iterations,
					    &checksum);
			emit(path, "memcpy_from_map", bytes, sample, iterations, 1,
			     elapsed, checksum);
			elapsed = fill(map, bytes, iterations);
			emit(path, "fill", bytes, sample, iterations, 1, elapsed,
			     checksum);
			elapsed = overlap(map, bytes, iterations);
			emit(path, "overlap_memmove", bytes, sample, iterations, 2,
			     elapsed, checksum);
		}
	}

	if (saved) {
		memcpy(map, saved, MAX_BYTES);
		msync(map, MAX_BYTES, MS_SYNC);
		munmap(map, MAX_BYTES);
		close(fbdev_fd);
		free(saved);
	} else {
		wildcat_bo_destroy(&dev, &bo);
		wildcat_device_close(&dev);
	}
	free(destination);
	free(source);
	return 0;
}
