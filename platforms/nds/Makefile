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
ARM7ELF		:= build/arm7.elf
LIBS		:= -ldswifi9 -lmm9 -lnds9 -lmbedtls -lmbedx509 -lmbedcrypto -lm
LIBDIRS		:= $(BLOCKSDS)/libs/dswifi $(BLOCKSDS)/libs/maxmod \
		   $(BLOCKSDS)/libs/libnds \
		   $(BLOCKSDSEXT)/mbedtls
# 0x9FF is the highest entity index a server sends: the DS's 4 MB need the
# rest
# a dropped link is joined again (source/net.c), which takes some seconds
# WALKERS and HIST_TABS shrink the 3DS's shared tables to what the DS shows.
# FAR_CACHED holds a page of names so the card is not read again each frame.
DEFINES		:= -std=gnu11 -DXI_ENTITIES=2560 -DXI_SILENCE_MS=45000 \
		   -DWALKERS=128 -DHIST_TABS=1 -DFAR_CACHED=18
INCLUDEDIRS	:= shim

# mbedTLS comes built with a server and every cipher: see source/tlstrim.c
TLS_UNUSED	:= mbedtls_ssl_handshake_server_step \
		   mbedtls_ssl_tls13_handshake_server_step \
		   $(addprefix mbedtls_des_,crypt_cbc crypt_ecb free init \
		     setkey_dec setkey_enc) \
		   $(addprefix mbedtls_des3_,crypt_cbc crypt_ecb free init \
		     set2key_dec set2key_enc set3key_dec set3key_enc) \
		   $(foreach c,aria camellia,$(addprefix mbedtls_$(c)_,\
		     crypt_cbc crypt_cfb128 crypt_ctr crypt_ecb free init \
		     setkey_dec setkey_enc)) \
		   $(addprefix mbedtls_ripemd160_,clone finish free init \
		     starts update) \
		   $(addprefix mbedtls_sha3_,clone finish free init starts \
		     update) \
		   $(addprefix mbedtls_ecjpake_,check derive_secret free \
		     init read_round_one read_round_two set_point_format \
		     setup write_round_one write_round_two write_shared_key)
LDFLAGS		:= -Wl,--undefined=tls_absent $(foreach f,$(TLS_UNUSED),\
		   -Wl,--wrap=$(f) -Wl,--defsym=__wrap_$(f)=tls_absent)

# make HEAPGUARD=1: xinds-debug.nds, a ROM that guards each heap block
# (source/heapguard.h), built apart from the normal one
ifeq ($(HEAPGUARD),1)
NAME		:= xinds-debug
GAME_TITLE	:= XI DS HEAP DEBUG
GAME_SUBTITLE	:= slower: checks memory each frame
DEFINES		+= -DHEAPGUARD
LDFLAGS		+= $(foreach f,malloc calloc realloc free,-Wl,--wrap=$(f))
endif

include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile

ARM7FLAGS	:= -mthumb -mcpu=arm7tdmi -O2 -Wall -D__NDS__ -D__BLOCKSDS__ \
		   -DARM7 -ffunction-sections -fdata-sections \
		   -specs=$(BLOCKSDS)/sys/crts/ds_arm7.specs

$(ARM7ELF): arm7/main.c
	@echo "  CC.7    $<"
	$(V)$(MKDIR) -p $(@D)
	$(V)$(CC) $(ARM7FLAGS) \
		$(foreach d,libnds dswifi maxmod,-I$(BLOCKSDS)/libs/$(d)/include \
		  -L$(BLOCKSDS)/libs/$(d)/lib) -o $@ $< \
		-Wl,--defsym=vfprintf=__l_vfprintf \
		-Wl,--start-group -lnds7 -ldswifi7 -lmm7 -lc -Wl,--end-group

$(ROM): $(ARM7ELF)
