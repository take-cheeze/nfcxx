# Builds the PowerVR probes of docs/notes/pvr-probe.md into $(OUT).
#   make                       native build (needs EGL/GLES and Vulkan headers and libraries)
#   make CC=aarch64-linux-gnu-gcc SYSROOT=/path/to/board/rootfs   cross build
#   make gles / make vk        one of the two
#   make spv                   regenerate shaders/*.spv.h (needs glslangValidator)
OUT ?= ../../build/pvr-probe
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
ifdef SYSROOT
SYSFLAGS = --sysroot=$(SYSROOT)
endif

all: gles vk
gles: $(OUT)/gles_probe
vk: $(OUT)/vk_probe

$(OUT)/gles_probe: gles_probe.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -o $@ $< -lEGL -lGLESv2

$(OUT)/vk_probe: vk_probe.c shaders/busy.spv.h shaders/dot_fp32.spv.h shaders/dot_u8.spv.h
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -o $@ $< -lvulkan

spv:
	for s in busy dot_fp32 dot_u8; do \
		glslangValidator -V --target-env vulkan1.0 --vn spv_$$s -o shaders/$$s.spv.h shaders/$$s.comp || exit 1; \
	done

.PHONY: all gles vk spv
