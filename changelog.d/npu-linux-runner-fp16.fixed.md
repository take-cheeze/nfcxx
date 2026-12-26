- `tools/npu-linux-runner`: vectors of `__fp16` in a SHAVE kernel are computed as fp16. The compiler silently took them for int16.
  `examples/roialign.c` is a kernel that needs it: RoiAlign on two SHAVEs, more than 100 times as fast as the driver's (kernel time).
