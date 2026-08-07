/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "%s:%d: check failed: %s\n", \
			__FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void)
{
	char fourcc[5];
	uint32_t format = wildcat_format_host_xrgb8888();
	struct wildcat_device dev = { .fd = 0 };
	struct wildcat_bo bo = {
		.handle = 1,
		.fb_id = 1,
		.width = 1920,
		.height = 1080,
	};
	struct wildcat_rect valid = { 0, 0, 16, 16 };
	struct wildcat_rect empty = { 0, 0, 0, 16 };
	struct wildcat_rect outside = { 1910, 0, 1930, 16 };

	CHECK(strlen(wildcat_fourcc_name(format, fourcc)) == 4);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	CHECK(!strcmp(fourcc, "BX24"));
	CHECK(!strcmp(wildcat_host_endian_name(), "big-endian"));
#else
	CHECK(!strcmp(fourcc, "XR24"));
	CHECK(!strcmp(wildcat_host_endian_name(), "little-endian"));
#endif
	CHECK(wildcat_2d_fill(&dev, &bo, &empty, 0) == -ERANGE);
	CHECK(wildcat_2d_fill(&dev, &bo, &outside, 0) == -ERANGE);
	CHECK(wildcat_2d_copy(&dev, &bo, &valid, 1920, 0) == -ERANGE);
	CHECK(wildcat_dirty_submit(&dev, &bo, &empty, 1) == -ERANGE);
	CHECK(wildcat_dirty_submit(&dev, &bo, &outside, 1) == -ERANGE);
	CHECK(wildcat_dirty_submit(&dev, &bo, NULL, 1) == -EINVAL);
	return 0;
}
