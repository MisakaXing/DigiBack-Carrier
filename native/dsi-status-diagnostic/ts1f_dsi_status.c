// SPDX-License-Identifier: GPL-2.0-only
/* One-shot standard DCS read. No driver binding, direct MMIO writes, or GPIO use. */
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm_runtime.h>
#include <drm/drm_mipi_dsi.h>

static int read_result = -EAGAIN;
static int return_size_result = -EAGAIN;
static unsigned int power_mode = 0x100; /* sentinel: no valid byte */
module_param(read_result, int, 0444);
module_param(return_size_result, int, 0444);
module_param(power_mode, uint, 0444);
MODULE_PARM_DESC(read_result, "DCS read return count or negative errno");
MODULE_PARM_DESC(return_size_result, "Standard maximum-return-size setup result");
MODULE_PARM_DESC(power_mode, "Raw GET_POWER_MODE byte; 256 means unavailable");

static int __init ts1f_dsi_status_init(void)
{
	struct device_node *node;
	struct mipi_dsi_device *dsi;
	const u8 *sequence;
	int length, active;
	u8 value = 0;

	if (!of_machine_is_compatible("rockchip,rk3566"))
		return -ENODEV;
	node = of_find_node_by_path("/dsi@fe070000/panel@0");
	if (!node)
		return -ENODEV;
	sequence = of_get_property(node, "panel-init-sequence", &length);
	if (!of_device_is_compatible(node, "simple-panel-dsi") ||
	    !sequence || length != 351 || sequence[3] != 0xb9 ||
	    sequence[4] != 0xff || sequence[5] != 0x83 || sequence[6] != 0x99) {
		of_node_put(node);
		return -ENODEV;
	}
	dsi = of_find_mipi_dsi_device_by_node(node);
	of_node_put(node);
	if (!dsi)
		return -ENODEV;
	if (!dsi->dev.driver || !dsi->host || !dsi->host->dev ||
	    dsi->lanes != 4 || dsi->channel != 0 ||
	    dsi->format != MIPI_DSI_FMT_RGB888 ||
	    !(dsi->mode_flags & MIPI_DSI_MODE_VIDEO)) {
		put_device(&dsi->dev);
		return -ENODEV;
	}
	/* Never wake a powered-down host or change the current DSI flags. */
	active = pm_runtime_get_if_in_use(dsi->host->dev);
	if (active <= 0) {
		put_device(&dsi->dev);
		return active < 0 ? active : -EHOSTDOWN;
	}
	/* Standard protocol read setup; no vendor register or panel mode write. */
	return_size_result = mipi_dsi_set_maximum_return_packet_size(dsi, sizeof(value));
	if (return_size_result >= 0)
		read_result = mipi_dsi_dcs_read(dsi, 0x0a, &value, sizeof(value));
	else
		read_result = return_size_result;
	if (read_result == sizeof(value))
		power_mode = value;
	pr_info("ts1f_dsi_status: max_return=%d GET_POWER_MODE count=%d value=0x%x flags=0x%lx\n",
		return_size_result, read_result, power_mode, dsi->mode_flags);
	pm_runtime_put(dsi->host->dev);
	put_device(&dsi->dev);
	return 0;
}

static void __exit ts1f_dsi_status_exit(void)
{
}

module_init(ts1f_dsi_status_init);
module_exit(ts1f_dsi_status_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TS1F one-shot MIPI DCS GET_POWER_MODE diagnostic");
