/* SPDX-License-Identifier: MIT */
#include <wildcat/wildcat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <xf86drm.h>

static void wildcat_device_reset(struct wildcat_device *dev)
{
	memset(dev, 0, sizeof(*dev));
	dev->fd = -1;
}

int wildcat_device_adopt(struct wildcat_device *dev, int fd, bool take_ownership,
			 const char *node_hint)
{
	if (!dev || fd < 0)
		return -EINVAL;

	wildcat_device_reset(dev);
	dev->fd = fd;
	dev->owns_fd = take_ownership;
	if (node_hint)
		snprintf(dev->node, sizeof(dev->node), "%s", node_hint);
	else
		snprintf(dev->node, sizeof(dev->node), "fd:%d", fd);

	if (!wildcat_device_is_wildcat(dev)) {
		wildcat_device_close(dev);
		return -ENODEV;
	}

	return 0;
}

int wildcat_device_open(struct wildcat_device *dev, const char *node)
{
	int fd;

	if (!dev || !node || !node[0])
		return -EINVAL;

	fd = open(node, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -errno;

	return wildcat_device_adopt(dev, fd, true, node);
}

bool wildcat_device_is_wildcat(const struct wildcat_device *dev)
{
	drmVersionPtr version;
	bool match;

	if (!dev || dev->fd < 0)
		return false;

	version = drmGetVersion(dev->fd);
	if (!version)
		return false;

	match = version->name && version->name_len == strlen("wildcat") &&
		!memcmp(version->name, "wildcat", version->name_len);
	drmFreeVersion(version);
	return match;
}

void wildcat_device_close(struct wildcat_device *dev)
{
	if (!dev)
		return;
	if (dev->owns_fd && dev->fd >= 0)
		close(dev->fd);
	wildcat_device_reset(dev);
}
