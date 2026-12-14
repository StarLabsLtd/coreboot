/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_HANDOFF_H
#define ASS_HANDOFF_H

#include <stdbool.h>
#include <stdint.h>

#define ASS_HANDOFF_SIGNATURE 0x41535348

/* What ramstage hands to SMM in the first page of the ASS SMRAM. It survives S3. */
struct ass_handoff {
	uint32_t signature;		/* ASS_HANDOFF_SIGNATURE */
	uint32_t mailbox;		/* Physical address of the mailbox */
	uint32_t spi_bar;		/* Physical address of SPI BAR0 at finalization */
	uint32_t store_offset;		/* Offset of the store in the boot device */
	uint32_t store_size;		/* Size of the store in bytes */
	uint32_t store_block_size;	/* Erase block size the store was written with */
	uint32_t capsule_ram_end;	/* Top of the RAM a capsule may lie in, or 0 */
	uint8_t capsule_guid[16];	/* Image GUID a capsule must carry */
	bool owner_started;		/* A cold boot opened the store; resume needs it */
};

#endif
