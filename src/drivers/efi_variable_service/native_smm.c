/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_policy.h>
#include <boot/payload_mm_authvar_service.h>
#include <commonlib/helpers.h>
#include <efi_variable_service.h>
#include <string.h>

#include "native_media.h"
#include "native_smm.h"
#include "native_variables.h"
#include "wire.h"
#include "payload_mm_authvar_ranges.h"

struct ass_smm_owner {
	struct ass_native_store store;
	struct ass_variable_rules rules;
	struct authvar_owner *owner;
	enum ass_mm_phase phase;
	struct ass_capsule_transaction capsule;
	_Alignas(16) uint8_t message[EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY];
};

#if ENV_SMM && CONFIG(ASS)
#include <commonlib/payload_mm_authvar_fv.h>
#include <fmap_config.h>

#define STORE_BLOCKS(block) (FMAP_SECTION_SMMSTORE_SIZE / (block))
#define STORE_SIZE(block) \
	((STORE_BLOCKS(block) - STORE_BLOCKS(block) / 2 - 1) * (block) - \
	 PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE)
#define ARENA_SIZE(block) \
	(EFI_VARIABLE_SERVICE_STATE_AREA_SIZE + ALIGN_UP(sizeof(struct ass_smm_owner), 16) + \
	 ALIGN_UP(sizeof(struct authvar_owner), 16) + \
	 AUTHVAR_OWNER_WORKSPACE_SIZE(STORE_SIZE(block), AUTHVAR_OWNER_RECORDS(STORE_SIZE(block))) + \
	 2 * FMAP_SECTION_SMMSTORE_SIZE + 3 * (block))

_Static_assert(ARENA_SIZE(CONFIG_SMMSTORE_BLOCK_SIZE) <= EFI_VARIABLE_SERVICE_SMRAM_SIZE,
	       "SMMSTORE does not fit in the native ASS arena");

/* A valid retained store may already use 64 KiB blocks. */
_Static_assert(CONFIG_SMMSTORE_BLOCK_SIZE != 0x1000 ||
	       FMAP_SECTION_SMMSTORE_SIZE % 0x10000 ||
	       STORE_BLOCKS(0x10000) < PAYLOAD_MM_AUTHVAR_FV_MIN_BLOCKS ||
	       ARENA_SIZE(0x10000) <= EFI_VARIABLE_SERVICE_SMRAM_SIZE,
	       "Legacy SMMSTORE does not fit in the native ASS arena");
#endif

uint64_t ass_native_smm_start(void *arena, size_t arena_size,
	const struct region_device *region, uint32_t block_size, size_t maximum_data_size,
	bool (*write_enabled)(void), bool secure_boot, bool resume, bool *restart_required)
{
	struct ass_smm_owner *service = arena;
	const size_t header_size = ALIGN_UP(sizeof(*service), 16);
	struct ass_native_store layout;
	struct ass_native_store_memory memory;

	if (!restart_required)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	*restart_required = false;
	if (!arena || (uintptr_t)arena % 16 || !region || arena_size < header_size ||
	    arena_size > UINTPTR_MAX - (uintptr_t)arena)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (!resume)
		memset(service, 0, sizeof(*service));
	if (!ass_native_store_layout(resume ? &layout : &service->store, &memory,
	    (uint8_t *)arena + header_size, arena_size - header_size,
	    region_device_sz(region), block_size))
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;

	if (resume) {
		const struct authvar_media *media = &service->store.media;
		struct authvar_owner *owner = service->owner;

		if (owner != memory.owner || owner->failed || owner->restart_required ||
		    media->failed || media->block_size != block_size ||
		    media->image_size != layout.media.image_size ||
		    media->image != layout.media.image || media->candidate != layout.media.candidate ||
		    media->verify != layout.media.verify || media->workspace != layout.media.workspace)
			return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		/* Keep the retained store and close boot access on resume. */
		authvar_owner_enter_runtime(owner);
		service->rules.policy.locked = true;
		service->phase = ASS_MM_RUNTIME;
		return ass_native_store_resume(&service->store, owner, region, memory.scratch,
			write_enabled) ? 0 : PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}

	const uint64_t status = ass_native_store_open(&service->store, memory.owner, region,
		memory.scratch, write_enabled, memory.workspace, memory.workspace_size,
		maximum_data_size, secure_boot);
	if (status)
		return status;
	*restart_required = memory.owner->restart_required;
	if (!*restart_required)
		service->owner = memory.owner;
	return 0;
}

static bool request_pending(const struct efi_variable_service_buffer *buffer, uint32_t id)
{
	return __atomic_load_n(&buffer->transaction, __ATOMIC_RELAXED) == id && __atomic_load_n(&buffer->state, __ATOMIC_ACQUIRE) ==
		EFI_VARIABLE_SERVICE_BUFFER_REQUEST;
}

uint32_t ass_native_smm_communicate(void *arena, void *mailbox, size_t mailbox_size,
	const struct ass_mm_capsule *capsule)
{
	struct ass_smm_owner *service = arena;
	struct efi_variable_service_buffer *buffer = mailbox;
	uint32_t result = EFI_VARIABLE_SERVICE_RET_FAILURE;

	if (!service || !service->owner || !buffer ||
	    (uintptr_t)buffer % _Alignof(struct efi_variable_service_buffer) ||
	    mailbox_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE ||
	    authvar_ranges_overlap(buffer, mailbox_size, service->message, sizeof(service->message)) ||
	    __atomic_load_n(&buffer->state, __ATOMIC_ACQUIRE) != EFI_VARIABLE_SERVICE_BUFFER_REQUEST)
		return result;

	struct mm_communication_header32 *wire = (void *)service->message;
	const uint32_t id = __atomic_load_n(&buffer->transaction, __ATOMIC_RELAXED);
	const uint32_t size = buffer->message_size;

	if (buffer->signature != EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE ||
	    buffer->revision != EFI_VARIABLE_SERVICE_REVISION ||
	    buffer->header_size != EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE ||
	    size < sizeof(*wire) || size > sizeof(service->message))
		return result;

	void *message = (uint8_t *)mailbox + EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE;
	/* Dispatch only from SMRAM and publish only while the original request is pending. */
	memcpy(wire, message, size);
	if (request_pending(buffer, id)) {
		const size_t length = wire->message_length;
		const uint32_t status = ass_native_mm_dispatch(service->owner, &service->rules,
			&service->phase, capsule, wire, size - sizeof(*wire));

		if (request_pending(buffer, id)) {
			const size_t response = !status && wire->message_length < length ?
				sizeof(*wire) + wire->message_length : size;

			memcpy(message, wire, response);
			buffer->status = status;
			buffer->response_size = response;
			__atomic_store_n(&buffer->state, EFI_VARIABLE_SERVICE_BUFFER_RESPONSE,
				__ATOMIC_RELEASE);
			result = EFI_VARIABLE_SERVICE_RET_SUCCESS;
		}
	}
	for (volatile uint8_t *p = service->message; p < service->message + size; p++)
		*p = 0;
	return result;
}

bool ass_native_smm_boot_access(void *arena, bool *allowed)
{
	struct ass_smm_owner *service = arena;
	struct payload_mm_authvar_view view;

	if (!service || !service->owner || !allowed || authvar_owner_view(service->owner, &view))
		return false;
	*allowed = service->phase <= ASS_MM_WAIT_READY_TO_BOOT && !service->owner->ready &&
		!service->owner->runtime;
	return true;
}

enum cb_err ass_native_smm_option(void *arena, const char *name, uint32_t *value, bool write)
{
	struct ass_smm_owner *service = arena;

	return ass_native_option(service->owner, &service->rules, name, value, write);
}

bool ass_native_smm_bind_capsule(void *arena, struct ass_mm_capsule *capsule, bool resume)
{
	struct ass_smm_owner *service = arena;
	const struct ass_capsule_geometry *geometry = &capsule->platform->geometry;

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
	if (!resume && !payload_mm_capsule_anchor_valid(&service->owner->crypto,
	    capsule->platform->root))
		return false;
#endif
	if (resume ? service->capsule.active :
	    ass_native_capsule_boot_floor(service->owner, geometry->image_guid,
		geometry->compiled_floor, &service->capsule.floor, true))
		return false;
	capsule->transaction = &service->capsule;
	return true;
}
