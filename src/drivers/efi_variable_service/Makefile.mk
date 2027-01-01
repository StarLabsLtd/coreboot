## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_ASS),y)
bootblock-y += banks.c
romstage-y += banks.c

# Ramstage prepares the store.
ramstage-y += banks.c
ramstage-y += handoff.c
ramstage-y += names.c
ramstage-y += store.c
ramstage-y += store_prepare.c
ramstage-$(CONFIG_ASS_CONVERT_EDK2_VS) += convert.c

# With locked ranges, ramstage also replays what the last boot could not store.
ramstage-$(CONFIG_ASS_FLASH_RANGES) += keys.c owner.c policy.c replay.c signature.c
ramstage-$(CONFIG_ASS_FLASH_RANGES) += variables.c window.c

# SMM serves it.
smm-y += banks.c
smm-y += keys.c
smm-y += names.c
smm-y += owner.c
smm-y += policy.c
smm-y += signature.c
smm-y += smi.c
smm-y += store.c
smm-y += variables.c
smm-$(CONFIG_ASS_FLASH_RANGES) += window.c
ifneq ($(CONFIG_SOC_INTEL_COMMON_BLOCK_SMM),y)
smm-y += plain_flash.c
endif
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule_platform.c

ifeq ($(CONFIG_ASS_SECURE_BOOT_KEYS),y)
SECURE_BOOT_KEYS := $(obj)/secureboot
SECURE_BOOT_PK := $(call strip_quotes,$(CONFIG_ASS_SECURE_BOOT_PK))
SECURE_BOOT_KEK := $(call strip_quotes,$(CONFIG_ASS_SECURE_BOOT_KEK))
SECURE_BOOT_DB := $(call strip_quotes,$(CONFIG_ASS_SECURE_BOOT_DB))
SECURE_BOOT_DBX := $(call strip_quotes,$(CONFIG_ASS_SECURE_BOOT_DBX))

SECURE_BOOT_PATHS := $(SECURE_BOOT_PK) $(SECURE_BOOT_KEK) $(SECURE_BOOT_DB) $(SECURE_BOOT_DBX)

# The directories and the files in them. Microsoft's file names have spaces.
SECURE_BOOT_INPUTS := $(shell find -L $(SECURE_BOOT_PATHS) | sed 's/ /\\ /g')

# With .SECONDARY, make can reuse the keys when an input disappears.
SECURE_BOOT_MISSING = $(shell for path in $(SECURE_BOOT_PATHS); do \
	test -e "$$path" || printf '%s\n' "$$path"; done)
.PHONY: check-secure-boot-inputs
check-secure-boot-inputs:
	$(if $(SECURE_BOOT_MISSING),$(error Missing Secure Boot input: $(SECURE_BOOT_MISSING)))

$(addprefix $(SECURE_BOOT_KEYS)/,PK KEK db dbx) &: util/secureboot/make_keys.py $(DOTCONFIG) \
		$(SECURE_BOOT_INPUTS) | check-secure-boot-inputs
	python3 util/secureboot/make_keys.py $(SECURE_BOOT_KEYS) --pk $(SECURE_BOOT_PK) \
		--kek $(SECURE_BOOT_KEK) --db $(SECURE_BOOT_DB) --dbx $(SECURE_BOOT_DBX)
	# ASS_KEYS_SIZE holds all four; SMM would go without the keys that do not fit.
	if [ $$(cat $(addprefix $(SECURE_BOOT_KEYS)/,PK KEK db dbx) | wc -c) -gt 65536 ]; then \
		echo "The Secure Boot keys do not fit in 64 KiB" >&2; rm -f $@; exit 1; \
	fi

$(foreach key,PK KEK db dbx, \
	$(eval cbfs-files-y += secureboot/$(key)) \
	$(eval secureboot/$(key)-file := $(SECURE_BOOT_KEYS)/$(key)) \
	$(eval secureboot/$(key)-type := raw))
endif
endif
