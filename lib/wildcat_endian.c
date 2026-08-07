/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <drm_fourcc.h>

uint32_t wildcat_format_host_xrgb8888(void)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return DRM_FORMAT_BGRX8888;
#else
	return DRM_FORMAT_XRGB8888;
#endif
}

uint32_t wildcat_format_host_argb8888(void)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return DRM_FORMAT_BGRA8888;
#else
	return DRM_FORMAT_ARGB8888;
#endif
}

const char *wildcat_fourcc_name(uint32_t format, char name[5])
{
	name[0] = format & 0xff;
	name[1] = (format >> 8) & 0xff;
	name[2] = (format >> 16) & 0xff;
	name[3] = (format >> 24) & 0x7f;
	name[4] = '\0';
	return name;
}

const char *wildcat_host_endian_name(void)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return "big-endian";
#else
	return "little-endian";
#endif
}
