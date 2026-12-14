## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_ASS),y)
smm-y += ftw.c
smm-y += names.c
smm-y += store.c
smm-y += view.c
endif
