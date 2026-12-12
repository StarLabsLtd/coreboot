## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_BOARD_STARLABS_STARBOOK_RPL_U),y)
SPD_GEN_MEM_TECH := lp5

SPD_SOURCES = 32gb-5500
SPD_SOURCES += 32gb-6400
SPD_SOURCES += 32gb-7500
else ifeq ($(CONFIG_BOARD_STARLABS_LABTOP_KBL),y)
# The schematic fits 8Gb x16 devices: Samsung K4A8G165WB-BCRC or Micron
# MT40A512M16HA. Both have the same geometry and nothing reads a memory
# ID, so one SPD covers the board.
SPD_SOURCES = samsung-K4A8G165WB-BCRC
else
SPD_SOURCES = micron-MT40A1G16KD-062E-E	# 0b0000
endif
