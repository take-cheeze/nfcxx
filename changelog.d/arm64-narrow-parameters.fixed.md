- arm64 Linux: Path B's functions extend their `char`, `short` and `bool` parameters themselves, as AAPCS64 asks. They relied on the caller, so a call
  from gcc's or clang's code with other bits above such an argument (`void f(int i) { g(i); }` with `g(signed char)`) gave a wrong value.
