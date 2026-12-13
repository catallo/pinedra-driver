# The Pinedra driver: the GL library and the call-stream replayer.
#
#   make                    host build (build/host/): the emulated device, for checks
#   make arm                MiSTer build (build/arm/), in the pinedra-arm docker image
#                           (driver/docker/Dockerfile); run it where docker is
#
# -ffp-contract=off: no fused multiply-adds, the arithmetic of the Python model.

SRC := src/dev.c src/gl_state.c src/gl_draw.c src/gl_order.c src/gl_tex.c src/gl_fast.c src/gl_query.c src/gl_list.c src/thread.c src/entry.c src/gl_entry.c src/procs.c src/shadow.c src/buffer.c src/front.c src/hud.c src/prof.c src/gl_pixel.c
HDR := src/dev.h src/gl_int.h src/gl_rename.h src/thread.h src/prof.h include/pinedra_gl.h
CFLAGS_COMMON := -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off -fno-fast-math \
                 -DPND_VERSION='"$(shell cat $(dir $(lastword $(MAKEFILE_LIST)))VERSION)"'

host: build/host/pndreplay build/host/texseq build/host/texnpot build/host/fbotest build/host/sametest build/host/zltest build/host/vptest build/host/t16test build/host/gaptest build/host/listtest build/host/vbtest build/host/naobench build/host/ordbench build/host/mattest build/host/enabletest build/host/pvtest build/host/rdtest build/host/scantest build/host/portest build/host/saytest build/host/fogtabtest

build/host/pndreplay: replay/pndreplay.c replay/funcs.h $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ replay/pndreplay.c $(SRC) -lm -ldl

build/host/texseq: tools/texseq.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/texseq.c $(SRC) -lm -ldl

build/host/texnpot: tools/texnpot.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/texnpot.c $(SRC) -lm -ldl

build/host/pvtest: tools/pvtest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/pvtest.c $(SRC) -lm -ldl

build/host/rdtest: tools/rdtest.c $(SRC) $(HDR)
	@mkdir -p build/host
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/rdtest.c $(SRC) -lm -ldl

build/host/fbotest: tools/fbotest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/fbotest.c $(SRC) -lm -ldl

build/host/sametest: tools/sametest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/sametest.c $(SRC) -lm -ldl

build/host/zltest: tools/zltest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/zltest.c $(SRC) -lm -ldl

build/host/vptest: tools/vptest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/vptest.c $(SRC) -lm -ldl

build/host/portest: tools/portest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/portest.c $(SRC) -lm -ldl

build/host/t16test: tools/t16test.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/t16test.c $(SRC) -lm -ldl

build/host/gaptest: tools/gaptest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/gaptest.c $(SRC) -lm -ldl

build/host/listtest: tools/listtest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/listtest.c $(SRC) -lm -ldl

build/host/vbtest: tools/vbtest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/vbtest.c $(SRC) -lm -ldl

build/host/fogtabtest: tools/fogtabtest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/fogtabtest.c $(SRC) -lm -ldl

build/host/enabletest: tools/enabletest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/enabletest.c $(SRC) -lm -ldl

build/host/mattest: tools/mattest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/mattest.c $(SRC) -lm -ldl

build/host/naobench: tools/naobench.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/naobench.c $(SRC) -lm -ldl

build/host/scantest: tools/scantest.c src/scan.c src/scan.h
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -o $@ tools/scantest.c src/scan.c -lm

# src/say.c alone, and as a shared library that the check loads and unloads
build/host/saytest: tools/saytest.c src/say.c src/say.h
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -pthread -o $@ tools/saytest.c src/say.c -ldl
	$(CC) -std=gnu11 -O2 -Wall -Wextra -pthread -shared -fPIC -o build/host/libsaytest.so src/say.c

build/host/ordbench: tools/ordbench.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_COMMON) -pthread -o $@ tools/ordbench.c $(SRC) -lm -ldl

ARM_CC := arm-linux-gnueabihf-gcc
ARM_FLAGS := -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -static

arm-native: build/arm/pndreplay build/arm/membw build/arm/rambw build/arm/corebench build/arm/framepace build/arm/inputlag \
            build/arm/wcpack build/arm/texbench build/arm/cpuclock build/arm/gaptest build/arm/naobench build/arm/ordbench build/arm/mattest

build/arm/pndreplay: replay/pndreplay.c replay/funcs.h $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ replay/pndreplay.c $(SRC) -lm -ldl

build/arm/membw: tools/membw.c
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(ARM_FLAGS) -o $@ tools/membw.c

build/arm/rambw: tools/rambw.c
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(ARM_FLAGS) -o $@ tools/rambw.c

build/arm/corebench: tools/corebench.c
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(ARM_FLAGS) -o $@ tools/corebench.c

build/arm/framepace: tools/framepace.c
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(ARM_FLAGS) -o $@ tools/framepace.c

build/arm/inputlag: tools/inputlag.c src/dev.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 -Wall -Wextra $(ARM_FLAGS) -o $@ tools/inputlag.c

build/arm/wcpack: tools/wcpack.c src/dev.c src/dev.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 -std=gnu11 -Wall -Wextra $(ARM_FLAGS) -pthread -o $@ tools/wcpack.c src/dev.c

build/arm/cpuclock: tools/cpuclock.c src/cpu.c src/cpu.h src/cpu_clock.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 -std=gnu11 -Wall -Wextra $(ARM_FLAGS) -o $@ tools/cpuclock.c src/cpu.c

build/arm/gaptest: tools/gaptest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ tools/gaptest.c $(SRC) -lm -ldl

build/arm/texbench: tools/texbench.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ tools/texbench.c $(SRC) -lm -ldl

build/arm/mattest: tools/mattest.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ tools/mattest.c $(SRC) -lm -ldl

build/arm/naobench: tools/naobench.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ tools/naobench.c $(SRC) -lm -ldl

build/arm/ordbench: tools/ordbench.c $(SRC) $(HDR)
	@mkdir -p $(@D)
	$(ARM_CC) $(CFLAGS_COMMON) $(ARM_FLAGS) -pthread -o $@ tools/ordbench.c $(SRC) -lm -ldl

arm:
	docker run --rm -u $$(id -u):$$(id -g) -v $(CURDIR):/work -w /work pinedra-arm make arm-native

clean:
	rm -rf build

.PHONY: host arm arm-native clean
