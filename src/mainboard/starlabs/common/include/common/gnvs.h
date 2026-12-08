/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef STARLABS_GNVS_H
#define STARLABS_GNVS_H

#include <starlabs/efi_option_smi.h>

struct starlabs_touchpad_force_nvs {
	uint16_t press;
	uint16_t release;
	uint8_t valid;
};

struct starlabs_device_nvs {
	struct starlabs_dnvs_efiopt efi_option;
	struct starlabs_touchpad_force_nvs touchpad;
};

#endif
