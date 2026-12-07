/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <acpi/acpigen.h>
#include <acpi/acpi_device.h>
#include <commonlib/helpers.h>
#include <stdio.h>

#include "chip.h"

static const char *usb_hub_acpi_name(const struct device *dev)
{
	/* Keep names stable while ACPI path construction walks parent hubs. */
	static char names[2][99][ACPI_NAME_BUFFER_SIZE];
	unsigned int type, port;
	char *name;

	if (dev->path.type != DEVICE_PATH_USB)
		return NULL;

	type = dev->path.usb.port_type;
	port = dev->path.usb.port_id;

	if (type == 0)
		return "EHUB";

	if ((type != 2 && type != 3) || port >= ARRAY_SIZE(names[0]))
		return NULL;

	name = names[type - 2][port];
	snprintf(name, ACPI_NAME_BUFFER_SIZE, "%s%02u", type == 2 ? "HS" : "SS", port + 1);
	return name;
}

static void usb_hub_add_ports(const struct device *dev)
{
	const struct drivers_usb_hub_config *config = config_of(dev);
	struct device *port = NULL;
	unsigned int child_count = 0;

	while ((port = dev_bus_each_child(dev->downstream, port)) != NULL) {
		const char *name;

		if (!port->enabled)
			continue;

		name = usb_hub_acpi_name(port);
		if (!name)
			continue;

		if (child_count >= config->port_count) {
			printk(BIOS_WARNING, "%s cannot be added. Port Count limit reached.\n",
			       dev_name(port));
			continue;
		}
		child_count++;
		acpigen_write_device(name);
		acpigen_write_name_byte("_ADR", port->path.usb.port_id + 1);
		acpigen_write_device_end();
	}
}

static void usb_hub_acpi_fill_ssdt(const struct device *dev)
{
	const struct drivers_usb_hub_config *config = config_of(dev);
	const char *scope = acpi_device_scope(dev);
	const char *name = acpi_device_name(dev);

	if (!scope || !name)
		return;

	acpigen_write_scope(scope);
	acpigen_write_device(name);
	acpigen_write_ADR(0);
	if (config->name)
		acpigen_write_name_string("_DDN", config->name);
	if (config->desc)
		acpigen_write_name_unicode("_STR", config->desc);
	usb_hub_add_ports(dev);
	acpigen_write_device_end();
	acpigen_write_scope_end();
}

static struct device_operations usb_hub_ops = {
	.read_resources	= noop_read_resources,
	.set_resources	= noop_set_resources,
	.scan_bus	= scan_static_bus,
	.acpi_fill_ssdt	= usb_hub_acpi_fill_ssdt,
	.acpi_name	= usb_hub_acpi_name
};

static void usb_hub_acpi_enable(struct device *dev)
{
	dev->ops = &usb_hub_ops;
}

struct chip_operations drivers_usb_hub_ops = {
	 .name = "USB Hub",
	.enable_dev = usb_hub_acpi_enable
};
