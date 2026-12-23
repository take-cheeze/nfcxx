- riscv64 Linux objects are assembled with `tools/qbe-as` by default, too: it makes the compressed instructions and the relocations for
  linker relaxation of `cc -c`.
- The PHP front end assembles with `tools/qbe-as` instead of `cc -c`, and nfcast-rb's compiled tier uses it and `ld` on arm64 Linux.
