- Path B: a large unit's code is generated in parts, side by side, in an ordinary compile too (from 1 MiB of IR after the
  passes; `NFCXX_PARTS_MIN_IR`): SQLite's two units compile in 95 s instead of 175 s on 4 processors. A `-flto` link runs the
  merged module's IR passes as the native helper while its memory fits a quarter of what is free (SQLite's link: 99 s to
  65 s). `--strip-leaf-eh` and `--hoist-pure` skip the functions they cannot change (C modules: a tenth less in the passes).
