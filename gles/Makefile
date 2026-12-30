# p1i-gles: OpenGL ES 1.1 and EGL for the PowerVR MBX Lite of the Sony Ericsson P1i (PNX4008).
#
#   make            for the phone: build/libp1igles.so.1 (= libEGL.so.1 = libGLESv1_CM.so.1),
#                   build/libp1igles.a, the demos and tests in build/bin
#   make host       for the PC: software renderer, or a simulated core with P1I_HOST_MBX=1
#   make test       the tests on the PC, with both
#   make install DESTDIR=dir PREFIX=/usr/local
CROSS    ?= arm-linux-gnueabi-
OPT      ?= -O2
B        ?= build
SOVER     = 1
PREFIX   ?= /usr/local
WARN      = -Wall -Wextra -Wno-unused-parameter
ARMFLAGS  = $(OPT) -marm -march=armv5te -mtune=arm926ej-s -fno-math-errno -ffunction-sections -fdata-sections \
            $(WARN) -std=gnu11 -Iinclude -Isrc
HOSTFLAGS = -O2 -g -ffp-contract=off -fsanitize=address,undefined -fsanitize-recover=address $(WARN) -std=gnu11 -Iinclude -Isrc -Ihost -DP1I_HOST

GL   = gl_state gl_matrix gl_light gl_array gl_draw gl_vgp gl_tnl gl_texture gl_fbo egl be_p1i
ARM  = $(GL) p1imem egl_plat_p1i present_fb
HOST = $(GL) be_sw egl_plat_host present_mem

all: $(B)/libp1igles.so.$(SOVER) $(B)/libp1igles.a $(B)/bin/es1gears $(B)/bin/es1cube $(B)/bin/scenes $(B)/bin/speed

$(B)/arm/%.o: src/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARMFLAGS) -fPIC -MMD -MP -c $< -o $@

$(B)/libp1igles.a: $(ARM:%=$(B)/arm/%.o)
	rm -f $@
	$(CROSS)ar rcs $@ $^

$(B)/libp1igles.so.$(SOVER): $(ARM:%=$(B)/arm/%.o) src/exports.map
	$(CROSS)gcc -shared -Wl,-soname,libp1igles.so.$(SOVER) -Wl,--version-script=src/exports.map \
		-Wl,-Bsymbolic-functions -Wl,--gc-sections -o $@ $(ARM:%=$(B)/arm/%.o) -lm -lpthread
	$(CROSS)strip --strip-unneeded $@

$(B)/bin/%: demos/%.c $(B)/libp1igles.a
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARMFLAGS) -static -Wl,--gc-sections -o $@ $< $(B)/libp1igles.a -lm -lpthread
	$(CROSS)strip $@

$(B)/bin/%: tests/%.c $(B)/libp1igles.a
	@mkdir -p $(@D)
	$(CROSS)gcc $(ARMFLAGS) -static -Wl,--gc-sections -o $@ $< $(B)/libp1igles.a -lm -lpthread
	$(CROSS)strip $@

install: $(B)/libp1igles.so.$(SOVER)
	install -d $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/include
	cp -R include/EGL include/GLES include/KHR include/p1iegl.h $(DESTDIR)$(PREFIX)/include/
	install -m 0755 $(B)/libp1igles.so.$(SOVER) $(DESTDIR)$(PREFIX)/lib/
	for n in libEGL libGLESv1_CM; do \
		ln -sf libp1igles.so.$(SOVER) $(DESTDIR)$(PREFIX)/lib/$$n.so.$(SOVER); \
		ln -sf $$n.so.$(SOVER) $(DESTDIR)$(PREFIX)/lib/$$n.so; \
	done

HOBJ = $(HOST:%=$(B)/host/%.o) $(B)/host/p1imem_host.o

host: $(B)/host/unit $(B)/host/scenes $(B)/host/es1gears $(B)/host/speed

$(B)/host/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(HOSTFLAGS) -MMD -MP -c $< -o $@

$(B)/host/%.o: host/%.c
	@mkdir -p $(@D)
	$(CC) $(HOSTFLAGS) -MMD -MP -c $< -o $@

$(B)/host/unit: tests/unit.c $(HOBJ)
	$(CC) $(HOSTFLAGS) -o $@ $^ -lm -lpthread

$(B)/host/%: tests/%.c $(HOBJ)
	$(CC) $(HOSTFLAGS) -o $@ $^ -lm -lpthread

$(B)/host/%: demos/%.c $(HOBJ)
	$(CC) $(HOSTFLAGS) -o $@ $^ -lm -lpthread

test: host
	$(B)/host/unit
	P1I_HOST_MBX=1 $(B)/host/unit
	tests/compare.sh $(B)/host

clean:
	rm -rf $(B)

.PHONY: all host test install clean
.SECONDARY:
-include $(wildcard $(B)/arm/*.d $(B)/host/*.d)
