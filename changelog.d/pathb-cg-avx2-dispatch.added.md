- pathb-cg: `-V -Yd` vectorizes with AVX2 where the processor has it. A loop that gains from vectors of 32 bytes tests
  `__pathb_avx2` when it is entered, and has the vectors of 16 bytes behind the wide ones, which run where the flag is 0
  and take what the wide loop leaves; the other loops are as with `-V`. The object has a weak definition of the flag (0);
  mrbbc's runtime sets it before `main` (`cpuid`, `xgetbv`; `MRBBC_NO_AVX2` leaves it 0). x86-64 ELF.
  `scripts/mrbbc-codegen` passes `-V -Yd` by default: `c[i] = a[i] + b[i]` over Arrays and the loops over a String's bytes
  run as fast as with `-Y` on a processor with AVX2, and as with `-V` on one without.
