# SPDX-License-Identifier: CC0-1.0
#
# The NDS client, built with BlocksDS (see README.md). The map and sprite
# packs are made from your own game files and go into NitroFS:
#
#   make NITROFSDIR=/d/work/nds-maps/pack

NAME		:= xinds
GAME_TITLE	:= XI DS
GAME_SUBTITLE	:= FINAL FANTASY XI viewer
GAME_AUTHOR	:= xi-on-anything

ifeq ($(strip $(NITROFSDIR)),)
$(error set NITROFSDIR to the folder tools/mappack_nds.py wrote)
endif

ARM7ELF		:= $(BLOCKSDS)/sys/arm7/main_core/arm7_minimal.elf
DEFINES		:= -std=gnu11

include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile
