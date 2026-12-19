## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_ASS),y)
bootblock-y += banks.c
romstage-y += banks.c

# Ramstage prepares the store.
ramstage-y += banks.c

# SMM serves it.
smm-y += banks.c
endif
