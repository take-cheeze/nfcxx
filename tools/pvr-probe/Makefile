# Builds the PowerVR probes of docs/notes/pvr-probe.md into $(OUT).
#   make                       native build (needs EGL/GLES and Vulkan headers and libraries)
#   make CC=aarch64-linux-gnu-gcc SYSROOT=/path/to/board/rootfs   cross build
#   make gles / make vk        one of the two
#   make peak                  vk_peak and gles_peak (vk_peak's SPIR-V is generated: needs glslangValidator)
#   make cl                    cl_peak, cl_sem and cl_gemm (OpenCL, loaded with dlopen; needs the Khronos CL headers: CL_INC=-I/path)
#   make spv                   regenerate shaders/*.spv.h (needs glslangValidator)
#   Android: make CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android34-clang GLES_LIBS="-lEGL -lGLESv3"
OUT ?= ../../build/pvr-probe
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
GLES_LIBS ?= -lEGL -lGLESv2
ifdef SYSROOT
SYSFLAGS = --sysroot=$(SYSROOT)
endif

all: gles vk
peak: $(OUT)/vk_peak $(OUT)/gles_peak
cl: $(OUT)/cl_peak $(OUT)/cl_sem $(OUT)/cl_gemm
gles: $(OUT)/gles_probe
vk: $(OUT)/vk_probe

$(OUT)/gles_probe: gles_probe.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -o $@ $< $(GLES_LIBS)

$(OUT)/gles_peak: gles_peak.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -o $@ $< $(GLES_LIBS)

$(OUT)/peak-gen/peak_spv.h: shaders/peak.comp gen_peak.sh
	./gen_peak.sh $(OUT)/peak-gen

$(OUT)/vk_peak: vk_peak.c $(OUT)/peak-gen/peak_spv.h
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -I$(OUT)/peak-gen -o $@ $< -lvulkan

$(OUT)/cl_peak: cl_peak.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(subst c11,gnu11,$(CFLAGS)) $(CL_INC) -o $@ $< -ldl

$(OUT)/cl_sem: cl_sem.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(subst c11,gnu11,$(CFLAGS)) $(CL_INC) -o $@ $< -ldl

$(OUT)/cl_gemm: cl_gemm.c
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(subst c11,gnu11,$(CFLAGS)) $(CL_INC) -o $@ $< -ldl

$(OUT)/vk_probe: vk_probe.c shaders/busy.spv.h shaders/dot_fp32.spv.h shaders/dot_u8.spv.h
	@mkdir -p $(OUT)
	$(CC) $(SYSFLAGS) $(CFLAGS) -o $@ $< -lvulkan

spv:
	for s in busy dot_fp32 dot_u8; do \
		glslangValidator -V --target-env vulkan1.0 --vn spv_$$s -o shaders/$$s.spv.h shaders/$$s.comp || exit 1; \
	done

.PHONY: all gles vk peak cl spv
