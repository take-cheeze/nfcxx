- nfcxx: a compile with `-MD` or `-MMD` (CMake, ninja and make builds) now takes Path B by default instead of the gcc
  backend, so it gets Path B's zero-cost exception handling rather than EDG's setjmp/longjmp lowering. The driver writes the
  dependency file after the Path B compile with the host preprocessor, as the gcc route does. Path B compiles also take
  `-isystem DIR` and `-idirafter DIR`, and `-include FILE` is searched along the include path when it is not in the working
  directory (as gcc does), so `tests/cxx-driver` under `NFCXX_BACKEND=pathb` goes from 16 failed checks to 3.
- nfcxx: `-shared` builds take Path B by default too (position-independent code, its zero-cost exceptions across the
  library boundary); before, the default gave them to the gcc backend.
