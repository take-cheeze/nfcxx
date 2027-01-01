- mrbbc: host builds no longer go through a C compiler: `MRBBC_BACKEND=c` is an error and `scripts/pathb-c-split.rb` is gone
  (`scripts/pathb-qbe-split.rb` and `tools/pathb-cg` build a large program). The C emitter stays for Thumb-2 and WebAssembly.
