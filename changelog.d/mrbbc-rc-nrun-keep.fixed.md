- mrbbc runtime: under `MRBBC_RC`, a native method table's run (`GC_NRUN`) is never freed by count, as the method lists'
  other runs are; it was freed at count zero and a native call then read a freed record.
