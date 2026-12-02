/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_CAPSULE_REGIONS_H
#define EFI_CAPSULE_REGIONS_H

#include <commonlib/coreboot_tables.h>
#include <stddef.h>
#include <string.h>

#define EFI_CAPSULE_MAX_REGIONS 32
/* An FMAP name can fill its whole field, so keep room for the terminator. */
#define EFI_CAPSULE_REGION_NAME_SIZE (LB_CAPSULE_SMMSTORE_REGION_NAME_SIZE + 1)

static inline size_t efi_capsule_parse_regions(const char *input,
	char names[EFI_CAPSULE_MAX_REGIONS][EFI_CAPSULE_REGION_NAME_SIZE])
{
	size_t count = 0;

	while (*input) {
		while (*input == ' ' || *input == '\t')
			input++;
		if (!*input)
			break;
		if (count == EFI_CAPSULE_MAX_REGIONS)
			return 0;

		char *name = names[count];
		size_t length = 0;

		memset(name, 0, sizeof(names[0]));
		while (*input && *input != ' ' && *input != '\t') {
			if (length == sizeof(names[0]) - 1 || *input <= ' ' || *input > '~')
				return 0;
			name[length++] = *input++;
		}
		for (size_t i = 0; i < count; i++)
			if (!strcmp(names[i], name))
				return 0;
		count++;
	}
	return count;
}

#endif
