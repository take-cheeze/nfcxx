- Path B: the front end takes less memory for a large unit (Highway's `bit_pack_test.cc` 8.1 GB → 5.9 GB, the largest part of eigen's
  `eigensolver_selfadjoint.cpp` 6.9 GB → 6.0 GB and a fifth less time). When the machine is short of memory, it moves the
  program's data to a temporary file that the kernel can page, instead of being killed (`NFCXX_IL_FILE_MB`, `docs/notes/pathb-memory.md`).
