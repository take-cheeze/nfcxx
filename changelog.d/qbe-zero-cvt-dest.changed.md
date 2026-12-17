- `3rd/qbe` bumped to `cbd9348` (take-cheeze/qbe `claude/amd64-zero-cvt-dest`, on top of the previous pin): the amd64 emitter zeroes the
  destination of `cvtsi2ss/sd`, `cvtss2sd`, `cvtsd2ss` first, breaking a false dependence (a hot int-to-float loop 0.95 s to 0.46 s;
  `docs/notes/probes.md`).
