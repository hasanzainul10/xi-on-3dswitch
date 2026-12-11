# SPDX-License-Identifier: CC0-1.0
#
# The NDS client, built with BlocksDS and its blocksds-mbedtls package.
# NitroFS holds the map and sprite packs of tools/mappack_nds.py and
# tools/npcpack_nds.py, made from your own game files, the collision
# meshes of tools/collision3ds.py in zones/, and compress.dat (a
# LandSandBoat install's res/compress.dat). A login.txt there, or in
# sd:/xinds/, plays on a server (see source/net.h).
#
#   make NITROFSDIR=/d/work/nds-maps/pack

NAME		:= xinds
GAME_TITLE	:= XI DS
GAME_SUBTITLE	:= FINAL FANTASY XI viewer
GAME_AUTHOR	:= xi-on-anything

ifeq ($(strip $(NITROFSDIR)),)
$(error set NITROFSDIR to the folder tools/mappack_nds.py wrote)
endif

BLOCKSDSEXT	?= /opt/blocksds/external
ARM7ELF		:= $(BLOCKSDS)/sys/arm7/main_core/arm7_dswifi_maxmod.elf
LIBS		:= -ldswifi9 -lmm9 -lnds9 -lmbedtls -lmbedx509 -lmbedcrypto -lm
LIBDIRS		:= $(BLOCKSDS)/libs/dswifi $(BLOCKSDS)/libs/maxmod \
		   $(BLOCKSDS)/libs/libnds \
		   $(BLOCKSDSEXT)/mbedtls
# 0x9FF is the highest entity index a server sends: the DS's 4 MB need the
# rest
# a dropped link is joined again (source/net.c), which takes some seconds
DEFINES		:= -std=gnu11 -DXI_ENTITIES=2560 -DXI_SILENCE_MS=45000
INCLUDEDIRS	:= shim

include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile
