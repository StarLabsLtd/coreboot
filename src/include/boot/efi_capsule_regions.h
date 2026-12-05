/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_CAPSULE_REGIONS_H
#define EFI_CAPSULE_REGIONS_H

#include <stddef.h>
#include <string.h>

/* Native ASS selects regions using a 32-bit mask. */
#define ASS_CAPSULE_MAX_RANGES 32

static inline size_t efi_capsule_parse_regions(const char *input,
	char names[ASS_CAPSULE_MAX_RANGES][16])
{
	size_t count = 0;

	while (*input) {
		while (*input == ' ' || *input == '\t')
			input++;
		if (!*input)
			break;
		if (count == ASS_CAPSULE_MAX_RANGES)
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
