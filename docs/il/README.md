# The IL that Path B's code generator reads

`tools/pathb-cg` ([pathb-cg.md](../notes/pathb-cg.md)) and, with it, `tools/pathb-jit` ([pathb-jit.md](../notes/pathb-jit.md)) read the intermediate language of
[QBE](https://c9x.me/compile/). These are QBE's own documents, under its `LICENSE`, as the fork `take-cheeze/qbe` has them:

- `il.txt`: the language; `abi.txt`: calls and aggregates.
- `i386.txt`, `csky.txt`: the fork's 32-bit x86 and C-SKY targets.

What the documents say of the `qbe` program is true of `build/pathb-cg/pathb-cg` as far as its options go (`pathb-cg -h`).
