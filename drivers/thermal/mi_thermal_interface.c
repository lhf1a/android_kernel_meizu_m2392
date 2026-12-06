// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lightweight Xiaomi thermal_message sysfs bridge for m2392 (Meizu 20 INFINITY)
 * Exposes /sys/class/thermal/thermal_message/board_sensor_temp mapped to the
 * platform skin thermal zone (skin-msm-therm) so HyperOS thermal monitors can
 * read board/skin temperature without ENOENT exception storms.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/kdev_t.h>
#include <linux/module.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>

#include "thermal_core.h"

#define MI_BOARD_SENSOR_NAME	"skin-msm-therm"
#define MI_AMBIENT_SENSOR_NAME	"xo-therm"

static struct device *mi_thermal_dev;
static struct thermal_zone_device *board_tz;
static struct thermal_zone_device *ambient_tz;

static struct thermal_zone_device *
mi_resolve_tz(struct thermal_zone_device **cache, const char *primary,
	      const char *fallback)
{
	struct thermal_zone_device *tz = READ_ONCE(*cache);

	if (tz)
		return tz;

	tz = thermal_zone_get_zone_by_name(primary);
	if (IS_ERR(tz) && fallback)
		tz = thermal_zone_get_zone_by_name(fallback);
	if (IS_ERR(tz))
		return NULL;

	WRITE_ONCE(*cache, tz);
	return tz;
}

static ssize_t board_sensor_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", MI_BOARD_SENSOR_NAME);
}
static DEVICE_ATTR_RO(board_sensor);

static ssize_t board_sensor_temp_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct thermal_zone_device *tz;
	int temp = 0;
	int ret;

	tz = mi_resolve_tz(&board_tz, MI_BOARD_SENSOR_NAME,
			   MI_AMBIENT_SENSOR_NAME);
	if (!tz)
		return -ENODEV;

	ret = thermal_zone_get_temp(tz, &temp);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%d\n", temp);
}
static DEVICE_ATTR_RO(board_sensor_temp);

static ssize_t ambient_sensor_temp_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct thermal_zone_device *tz;
	int temp = 0;
	int ret;

	tz = mi_resolve_tz(&ambient_tz, MI_AMBIENT_SENSOR_NAME,
			   MI_BOARD_SENSOR_NAME);
	if (!tz)
		return -ENODEV;

	ret = thermal_zone_get_temp(tz, &temp);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%d\n", temp);
}
static DEVICE_ATTR_RO(ambient_sensor_temp);

static struct attribute *mi_thermal_attrs[] = {
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_ambient_sensor_temp.attr,
	NULL,
};

static const struct attribute_group mi_thermal_attr_group = {
	.attrs = mi_thermal_attrs,
};

static const struct attribute_group *mi_thermal_groups[] = {
	&mi_thermal_attr_group,
	NULL,
};

static int __init mi_thermal_interface_init(void)
{
	struct class *cls = thermal_get_class();

	if (!cls) {
		pr_err("mi_thermal_interface: thermal class unavailable\n");
		return -ENODEV;
	}

	mi_thermal_dev = device_create_with_groups(cls, NULL, MKDEV(0, 0), NULL,
						   mi_thermal_groups,
						   "thermal_message");
	if (IS_ERR(mi_thermal_dev)) {
		int err = PTR_ERR(mi_thermal_dev);

		mi_thermal_dev = NULL;
		pr_err("mi_thermal_interface: failed to create thermal_message (%d)\n",
		       err);
		return err;
	}

	pr_info("mi_thermal_interface: registered /sys/class/thermal/thermal_message -> %s\n",
		MI_BOARD_SENSOR_NAME);
	return 0;
}
late_initcall(mi_thermal_interface_init);
