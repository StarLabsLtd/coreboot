## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_ASS),y)
smm-y += format.c
smm-y += route.c ftw.c store.c view.c

# The MOR lock and capsule pinning need only constant_time and sha256.

endif
