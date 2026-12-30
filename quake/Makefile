# TyrQuake for the P1i: Quake with ../gles (OpenGL ES 1.1 on the PowerVR MBX Lite) and the VFP.
#
#   ./fetch.sh      once: TyrQuake's source into build/tyrquake
#   make            for the phone: build/quake (dynamic, for Debian armel)
#   make host       for the PC: $(H)/quake, pictures into files (see README.md)
TYR     ?= build/tyrquake
GLES     = ../gles
CROSS   ?= arm-linux-gnueabi-
OPT     ?= -O2 -mfloat-abi=softfp -mfpu=vfp
VERSION  = 0.71-p1i

COMMON = alias_model buildinfo cd_common cd_null cl_input cmd common console crc cvar developer drawhulls \
	 gl_draw gl_extensions gl_fog gl_mesh gl_model gl_rmain gl_rmisc gl_rsurf gl_sky gl_textures gl_warp \
	 keys mathlib menu model pcx pr_cmds pr_edict pr_exec qpic rb_tree r_efrag r_lerp r_light r_model r_part \
	 screen shell snd_dma snd_mem snd_mix snd_music sprite_model sv_move sv_phys sys_unix tga vid_mode wad \
	 world zone
NQ     = chase cl_demo cl_main cl_parse cl_tent host host_cmd net_bsd net_common net_dgrm net_loop net_main \
	 net_udp sbar sv_main sv_user view
P1I    = gl_compat vid_p1i in_p1i snd_alsa warp_p1i
OBJS   = $(COMMON:%=common/%.o) $(NQ:%=NQ/%.o) $(P1I:%=p1i/%.o)

DEFS   = -DTYR_VERSION=$(VERSION) -DTYR_VERSION_TIME=1798000000LL -DQBASEDIR="." -DNDEBUG -DELF -DNQ_HACK -DGLQUAKE \
	 -D_GNU_SOURCE
INC    = -Icompat -I$(GLES)/include -Isrc -iquote $(TYR)/include -iquote $(TYR)/external -iquote $(TYR)/NQ
FLAGS  = -std=gnu11 -Wall -Wno-trigraphs -fno-strict-aliasing -fno-math-errno -ffinite-math-only -fno-signaling-nans
ARM    = $(OPT) -fno-pie -marm -march=armv5te -mtune=arm926ej-s
HOST   = -O1 -g
Q      ?= build/quake
H      ?= build/host

ifeq ($(wildcard $(TYR)/common/gl_warp.c),)
ifneq ($(MAKECMDGOALS),clean)
$(error $(TYR) is missing: run ./fetch.sh first)
endif
endif

all: $(Q)

# the P1i has its own way for the waves (src/warp_p1i.c)
build/arm/common/gl_warp.o $(H)/common/gl_warp.o: DEFS += -DR_UpdateWarpTextures=R_UpdateWarpTextures_desktop

build/arm/common/%.o: $(TYR)/common/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARM) $(FLAGS) $(DEFS) $(INC) -MMD -MP -c $< -o $@
build/arm/NQ/%.o: $(TYR)/NQ/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARM) $(FLAGS) $(DEFS) $(INC) -MMD -MP -c $< -o $@
build/arm/p1i/%.o: src/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARM) $(FLAGS) -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers $(DEFS) $(INC) -MMD -MP -c $< -o $@

GLB = build/gles
$(GLB)/libp1igles.a: FORCE
	$(MAKE) -C $(GLES) B=$(CURDIR)/$(GLB) CROSS=$(CROSS) OPT="$(OPT)" $(CURDIR)/$@
$(GLES)/build/host/unit: FORCE
	$(MAKE) -C $(GLES) build/host/unit

$(Q): $(OBJS:%=build/arm/%) $(GLB)/libp1igles.a $(EXTRA)
	$(CROSS)gcc $(OPT) -no-pie -o $@ $^ -lm -lpthread -ldl
	$(CROSS)strip -o $@.stripped $@

host: $(H)/quake
SAN = -fsanitize=address,undefined
$(H)/common/%.o: $(TYR)/common/%.c
	@mkdir -p $(@D)
	$(CC) $(HOST) $(FLAGS) $(DEFS) $(INC) -MMD -MP -c $< -o $@
$(H)/NQ/%.o: $(TYR)/NQ/%.c
	@mkdir -p $(@D)
	$(CC) $(HOST) $(FLAGS) $(DEFS) $(INC) -MMD -MP -c $< -o $@
$(H)/p1i/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(HOST) $(FLAGS) -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers $(DEFS) $(INC) -MMD -MP -c $< -o $@
$(H)/quake: $(OBJS:%=$(H)/%) $(GLES)/build/host/unit
	$(CC) $(HOST) $(SAN) -o $@ $(OBJS:%=$(H)/%) $(filter-out %/unit.o,$(wildcard $(GLES)/build/host/*.o)) -lm -lpthread -ldl

clean:
	rm -rf build/arm build/host build/gles build/quake build/quake.stripped

FORCE:
.PHONY: all host clean FORCE
.SECONDARY:
-include $(wildcard build/arm/*/*.d $(H)/*/*.d)
