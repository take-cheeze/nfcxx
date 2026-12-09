- x86 instruction sets per function and per build (dn2cpp's `System.Runtime.Intrinsics` helpers, and any code that
  dispatches on CPU features): `__attribute__((target("lzcnt")))` and every other x86 name GCC accepts is accepted (EDG
  knew the names up to `avx512f`); the gcc backend keeps the attribute in the generated C and EDG no longer inlines such
  a function into a caller without it, so the `<immintrin.h>` intrinsics in it expand; `-mavx2`, `-mlzcnt` and the other
  `-m` options define gcc's macros (`__AVX2__`, ...) on both backends and reach the C compile (the driver dropped them).
  Path B expands `_lzcnt_u32/u64` and `_tzcnt_u32/u64` inline and emits the `<immintrin.h>` bodies a unit calls (a call
  of one was an undefined symbol). `tests/cases/x86_target_lzcnt_tzcnt.cpp`, `tests/cxx-driver/run.sh`.
