/* SPDX-License-Identifier: GPL-2.0-only */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "fw_version.h"

int main(void)
{
	uint32_t version, lowest;

	efi_resolve_fw_versions(&version, &lowest);
	if (!version || lowest > version) {
		fprintf(stderr, "edIIe disk updates require a nonzero firmware version and "
			"LSV at or below it (version 0x%08" PRIx32 ", LSV 0x%08" PRIx32 ")\n",
			version, lowest);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
