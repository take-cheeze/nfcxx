- `nfcxx` and `nfcc` honour gcc's options for what a call stack shows. The gcc backend now gets `-fno-omit-frame-pointer` and
  `-fomit-frame-pointer` (dropped before without `-fsanitize=address`). `-fno-optimize-sibling-calls` works on both backends:
  it had no effect on Path B, `nfcc` refused it on gcc, and a gcc-backend `nfcxx` build failed on it. A program that falls
  back from Path B to gcc keeps its frame pointers.
