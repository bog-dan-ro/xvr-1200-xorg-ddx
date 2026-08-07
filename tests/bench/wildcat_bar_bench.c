/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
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
	unsigned iterations = (2u * 1024u * 1024u) / bytes;

	if (!iterations)
		iterations = 1;
	if (iterations > 8192)
		iterations = 8192;
	return iterations;
}

static void mapping_flags(const void *map)
{
	uintptr_t address = (uintptr_t)map;
	char line[512];
	FILE *smaps;
	int found = 0;

	smaps = fopen("/proc/self/smaps", "r");
	if (!smaps)
		return;
	while (fgets(line, sizeof(line), smaps)) {
		uintptr_t start;
		uintptr_t end;

		if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR, &start, &end) == 2)
			found = address >= start && address < end;
		if (found && (!strncmp(line, "VmFlags:", 8) ||
			      strstr(line, "/resource0")))
			fprintf(stderr, "mapping: %s", line);
		if (found && !strncmp(line, "VmFlags:", 8))
			break;
	}
	fclose(smaps);
}

static uint64_t sequential_write(volatile uint64_t *map, size_t bytes,
				 unsigned iterations)
{
	size_t words = bytes / sizeof(*map);
	uint64_t start = ns_now();
	unsigned iteration;

	for (iteration = 0; iteration < iterations; ++iteration) {
		size_t i;

		for (i = 0; i < words; ++i)
			map[i] = UINT64_C(0x1020304050607080) + i + iteration;
	}
	return ns_now() - start;
}

static uint64_t sequential_read(volatile const uint64_t *map, size_t bytes,
				unsigned iterations, uint64_t *checksum)
{
	size_t words = bytes / sizeof(*map);
	uint64_t sum = 0;
	uint64_t start = ns_now();
	unsigned iteration;

	for (iteration = 0; iteration < iterations; ++iteration) {
		size_t i;

		for (i = 0; i < words; ++i)
			sum += map[i];
	}
	*checksum ^= sum;
	return ns_now() - start;
}

static void emit(const char *operation, size_t bytes, unsigned sample,
		 unsigned iterations, uint64_t elapsed, uint64_t checksum)
{
	double ns_per_op = (double)elapsed / iterations;
	double gib_per_s = ((double)bytes * iterations) /
		((double)elapsed * (double)(UINT64_C(1) << 30) / 1e9);

	printf("pci-bar0\t%s\t%zu\t%u\t%u\t%.3f\t%.9f\t%016" PRIx64
	       "\t0\n",
	       operation, bytes, sample, iterations, ns_per_op, gib_per_s,
	       checksum);
}

int main(int argc, char **argv)
{
	static const size_t sizes[] = {
		256, 1024, 4096, 16384, 65536, 262144, 1048576, MAX_BYTES,
	};
	const char *resource = argc > 1 ? argv[1] :
		"/sys/bus/pci/devices/0003:00:02.0/resource0";
	volatile uint64_t *map;
	uint64_t *saved;
	unsigned size_index;
	int fd;

	pin_cpu_zero();
	fd = open(resource, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(resource);
		return 1;
	}
	map = mmap(NULL, MAX_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		perror("mmap resource0");
		close(fd);
		return 1;
	}
	mapping_flags((const void *)map);
	saved = aligned_alloc(64, MAX_BYTES);
	if (!saved) {
		perror("aligned_alloc");
		return 1;
	}
	for (size_t i = 0; i < MAX_BYTES / sizeof(*map); ++i)
		saved[i] = map[i];

	printf("path\toperation\tbytes\tsample\titerations\tns_per_op\t"
	       "gib_per_s\tchecksum\tfailures\n");
	for (size_index = 0;
	     size_index < sizeof(sizes) / sizeof(sizes[0]); ++size_index) {
		size_t bytes = sizes[size_index];
		unsigned iterations = iterations_for(bytes);
		unsigned sample;

		for (sample = 0; sample < SAMPLES; ++sample) {
			uint64_t checksum = 0;
			uint64_t elapsed;

			elapsed = sequential_write(map, bytes, iterations);
			emit("sequential_write", bytes, sample, iterations,
			     elapsed, checksum);
			/* Drain posted writes before timing reads or advancing. */
			checksum ^= map[bytes / sizeof(*map) - 1];
			elapsed = sequential_read(map, bytes, iterations,
						  &checksum);
			emit("sequential_read", bytes, sample, iterations,
			     elapsed, checksum);
		}
	}

	for (size_t i = 0; i < MAX_BYTES / sizeof(*map); ++i)
		map[i] = saved[i];
	(void)map[MAX_BYTES / sizeof(*map) - 1];
	free(saved);
	munmap((void *)map, MAX_BYTES);
	close(fd);
	return 0;
}
