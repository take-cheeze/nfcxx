- `NFCXX_LD=nfld` (`-fuse-ld=nfld`) links with nfld, and with the system's linker what nfld does not do (`scripts/nfld-or-ld`).
- nfld finds a library's functions at their first call unless `-z now`, merges equal constants and wide strings, reports what a shared library
  needs and nothing has, and takes `-Ttext`, `-Tdata`, `-Tbss`, `--section-start`, `-Ttext-segment`, `-z max-page-size`, `-z notext` and
  `-z cet-report` (docs/notes/nfld.md).
