/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <drm_fourcc.h>

#define TEST_WIDTH 257
#define TEST_HEIGHT 129

static uint32_t pattern(uint32_t x, uint32_t y, uint32_t salt)
{
	return 0x5a000000U ^ (x * 0x00010101U) ^ (y * 0x0003070bU) ^ salt;
}

static int fill_bo(struct wildcat_bo *bo, uint32_t salt)
{
	uint32_t x;
	uint32_t y;
	int ret;

	ret = wildcat_bo_cpu_begin(bo, true);
	if (ret)
		return ret;
	for (y = 0; y < bo->height; ++y) {
		uint32_t *row = (uint32_t *)((uint8_t *)bo->map +
					    (size_t)y * bo->pitch);

		for (x = 0; x < bo->width; ++x)
			row[x] = pattern(x, y, salt);
	}
	return wildcat_bo_cpu_end(bo, true);
}

static int check_bo(struct wildcat_bo *bo, uint32_t salt)
{
	uint32_t x;
	uint32_t y;
	int ret;

	ret = wildcat_bo_cpu_begin(bo, false);
	if (ret)
		return ret;
	for (y = 0; y < bo->height; ++y) {
		const uint32_t *row = (const uint32_t *)((const uint8_t *)bo->map +
							  (size_t)y * bo->pitch);

		for (x = 0; x < bo->width; ++x) {
			if (row[x] != pattern(x, y, salt)) {
				wildcat_bo_cpu_end(bo, false);
				return -EIO;
			}
		}
	}
	return wildcat_bo_cpu_end(bo, false);
}

static int import_bo(struct wildcat_device *dev, struct wildcat_bo *bo,
		     int prime_fd, const struct wildcat_bo *source)
{
	int ret;

	ret = wildcat_bo_import_prime(dev, bo, prime_fd, source->width,
				      source->height, source->bpp, source->format,
				      source->pitch, source->size);
	if (ret)
		return ret;
	return wildcat_bo_map(dev, bo);
}

static int same_process_test(const char *node)
{
	struct wildcat_device exporter = { .fd = -1 };
	struct wildcat_device importer = { .fd = -1 };
	struct wildcat_bo original = { 0 };
	struct wildcat_bo imported = { 0 };
	int prime_fd = -1;
	int ret;

	ret = wildcat_device_open(&exporter, node);
	if (ret)
		goto out;
	ret = wildcat_device_open(&importer, node);
	if (ret)
		goto out;
	ret = wildcat_bo_create_dumb(&exporter, &original, TEST_WIDTH,
				      TEST_HEIGHT, 32);
	if (ret)
		goto out;
	ret = wildcat_bo_map(&exporter, &original);
	if (ret)
		goto out;
	ret = fill_bo(&original, 0x10203040U);
	if (ret)
		goto out;
	ret = wildcat_bo_export_prime(&exporter, &original, &prime_fd);
	if (ret)
		goto out;
	ret = import_bo(&importer, &imported, prime_fd, &original);
	if (ret)
		goto out;
	close(prime_fd);
	prime_fd = -1;
	ret = check_bo(&imported, 0x10203040U);
	if (ret)
		goto out;
	ret = fill_bo(&imported, 0x50607080U);
	if (ret)
		goto out;
	ret = check_bo(&original, 0x50607080U);
	if (ret)
		goto out;

	/* The imported GEM handle and mapping keep the storage alive. */
	wildcat_bo_destroy(&exporter, &original);
	ret = check_bo(&imported, 0x50607080U);
	if (ret)
		goto out;

out:
	if (prime_fd >= 0)
		close(prime_fd);
	wildcat_bo_destroy(&importer, &imported);
	wildcat_bo_destroy(&exporter, &original);
	wildcat_device_close(&importer);
	wildcat_device_close(&exporter);
	return ret;
}

static int importer_first_test(const char *node)
{
	struct wildcat_device exporter = { .fd = -1 };
	struct wildcat_device importer = { .fd = -1 };
	struct wildcat_bo original = { 0 };
	struct wildcat_bo imported = { 0 };
	int prime_fd = -1;
	int ret;

	ret = wildcat_device_open(&exporter, node);
	if (ret)
		goto out;
	ret = wildcat_device_open(&importer, node);
	if (ret)
		goto out;
	ret = wildcat_bo_create_dumb(&exporter, &original, TEST_WIDTH,
				      TEST_HEIGHT, 32);
	if (ret)
		goto out;
	ret = wildcat_bo_map(&exporter, &original);
	if (ret)
		goto out;
	ret = fill_bo(&original, 0x13579bdfU);
	if (ret)
		goto out;
	ret = wildcat_bo_export_prime(&exporter, &original, &prime_fd);
	if (ret)
		goto out;
	ret = import_bo(&importer, &imported, prime_fd, &original);
	if (ret)
		goto out;
	close(prime_fd);
	prime_fd = -1;
	wildcat_bo_destroy(&importer, &imported);
	ret = check_bo(&original, 0x13579bdfU);

out:
	if (prime_fd >= 0)
		close(prime_fd);
	wildcat_bo_destroy(&importer, &imported);
	wildcat_bo_destroy(&exporter, &original);
	wildcat_device_close(&importer);
	wildcat_device_close(&exporter);
	return ret;
}

static int cross_process_test(const char *node)
{
	struct wildcat_device dev = { .fd = -1 };
	struct wildcat_bo bo = { 0 };
	int prime_fd = -1;
	pid_t child;
	int status;
	int ret;

	ret = wildcat_device_open(&dev, node);
	if (ret)
		goto out;
	ret = wildcat_bo_create_dumb(&dev, &bo, TEST_WIDTH, TEST_HEIGHT, 32);
	if (ret)
		goto out;
	ret = wildcat_bo_map(&dev, &bo);
	if (ret)
		goto out;
	ret = fill_bo(&bo, 0x89abcdefU);
	if (ret)
		goto out;
	ret = wildcat_bo_export_prime(&dev, &bo, &prime_fd);
	if (ret)
		goto out;

	child = fork();
	if (child < 0) {
		ret = -errno;
		goto out;
	}
	if (!child) {
		struct wildcat_device child_dev = { .fd = -1 };
		struct wildcat_bo child_bo = { 0 };
		int child_ret;

		child_ret = wildcat_device_open(&child_dev, node);
		if (!child_ret)
			child_ret = import_bo(&child_dev, &child_bo, prime_fd, &bo);
		close(prime_fd);
		if (!child_ret)
			child_ret = check_bo(&child_bo, 0x89abcdefU);
		if (!child_ret)
			child_ret = fill_bo(&child_bo, 0x76543210U);
		/* Deliberately rely on process exit for mappings, handles, and fds. */
		_exit(child_ret ? 1 : 0);
	}

	close(prime_fd);
	prime_fd = -1;
	if (waitpid(child, &status, 0) != child) {
		ret = -errno;
		goto out;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status)) {
		ret = -ECHILD;
		goto out;
	}
	ret = check_bo(&bo, 0x76543210U);

out:
	if (prime_fd >= 0)
		close(prime_fd);
	wildcat_bo_destroy(&dev, &bo);
	wildcat_device_close(&dev);
	return ret;
}

int main(int argc, char **argv)
{
	const char *node = argc > 1 ? argv[1] : "/dev/dri/card0";
	int ret;

	ret = same_process_test(node);
	if (ret) {
		fprintf(stderr, "same-process PRIME test failed: %s (%d)\n",
			strerror(-ret), ret);
		return EXIT_FAILURE;
	}
	ret = cross_process_test(node);
	if (ret) {
		fprintf(stderr, "cross-process PRIME test failed: %s (%d)\n",
			strerror(-ret), ret);
		return EXIT_FAILURE;
	}
	ret = importer_first_test(node);
	if (ret) {
		fprintf(stderr, "importer-first close test failed: %s (%d)\n",
			strerror(-ret), ret);
		return EXIT_FAILURE;
	}
	puts("PASS: PRIME export/import, CPU coherence, close order, and process lifetime");
	return EXIT_SUCCESS;
}
