- Path B assembles its x86-64, i386 and arm64 Linux objects with `tools/qbe-as` by default; what it does not take still goes to `cc -c`.
  `NFCXX_PATHB_AS=gas` keeps GNU as.
- `tools/qbe-as/x86-encode.h` is the assembler's x86 encoder for code generators, without text; nfcast's loop JIT uses it instead of
  bytes by hand, and its code is about 12% smaller.
- `tools/qbe-as` no longer takes a negative byte immediate where GNU as refuses it (`roundss`, `shld`, `int`, ...).
