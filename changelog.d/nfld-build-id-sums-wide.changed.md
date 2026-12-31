- nfld: the build ID's checksums use 512-bit registers where the processor has AVX-512 and VPCLMULQDQ, and the mapped output is
  copied, relocated and summed a run of sections at a time, while its bytes are in the cache. The IDs and the outputs are the
  same; a debug link's checksums take less than half the processor time (`docs/notes/nfld.md`).
