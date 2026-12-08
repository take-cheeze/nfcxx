- `tools/pvr-probe` (`make -C tools/pvr-probe`): `gles_probe` (OpenGL ES 3.0) and `vk_probe` (Vulkan compute) measure on a PowerVR board
  what `docs/notes/pvr-probe.md` predicts from yakogl's, Mesa's and Linux's sources: the per-element cost of fp32, unorm8, uint32 and
  packed-uint8 dot products, whether texture updates, `glReadPixels` into a pack buffer, unsynchronized maps, 8-bit vertex attributes and
  fence waits stall the CPU, and whether `vkQueueSubmit` waits for the previous submit. `make peak` adds `vk_peak` and `gles_peak`, and `make cl` adds `cl_peak` (OpenCL), which
  measure peak fp32, fp16 (mediump), integer and 8-bit dot throughput and memory bandwidth. Results from an Allwinner A733 (PowerVR
  BXM-4-64, closed driver) are in section D of the note.
