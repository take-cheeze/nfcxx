# usc-splice (work in progress)

A host tool to list, assemble and splice PowerVR Rogue USC instruction groups with yakogl's encoder and
decoder. It's for putting yakogl- or Mesa-compiled code into the closed driver's OpenCL binaries, as
`../usc_patch.py` does by hand (docs/notes/pvr-probe.md D8).

```bash
tools/pvr-probe/usc-splice/fetch-yakogl.sh      # yakogl d4db2509 into build/yakogl
cargo build --manifest-path tools/pvr-probe/usc-splice/Cargo.toml --target-dir build/usc-splice-target
```

- `usc-splice scan FILE` finds where programs are in a binary: the runs of groups that decode up to an
  end-of-program alignment block, longest first. A program with a group yakogl can't decode shows up
  only from after that group.
- `usc-splice list FILE --at OFF [--len N]` decodes and lists a program.
- `usc-splice asm SRC.s` assembles and lists. The syntax is at the top of `src/asm.rs`. `.hex ... map=`
  renames registers in raw groups and `smap=` renames sources only. When a new register doesn't fit the
  group's source or destination form, the group is rebuilt in a wider one and grows.
- `usc-splice splice FILE --at OFF --from A --to B SRC.s -o OUT` replaces a run of groups. When the
  size changes, it pads with nops, or moves the rest of the program and fixes its relative branches.
- `usc-splice compile frag|vert SHADER.glsl` prints yakogl-compiled groups as `.hex` lines.

**Not finished:**
- yakogl's decoder can't read `int8_16` groups, so the assembler's read-back check rejects them.
  usc-splice needs a decoder of its own for that one instruction.
- There are no tests yet.
- yakogl has no encoding for `add64` (int32_64 op 1); `../gemm_fuse64.py` reads those groups as
  `madd64` (op 3), which has the same layout (D11).
- yakogl's decoder also can't read some of the closed compiler's bitwise groups: shifts with bit 7 of
  their phase-2 byte set (no field in Mesa's `pco_isa.py`), and some integer ones (D10).
- `asm` with `.hex ... map=` renamed Mesa's GEMM (1038 groups) for `../gemm_splice.py`, which ran on the
  A733 (D10), and `smap=` fused the u64 GEMM's multiply-adds for `../gemm_fuse64.py` (D11). `splice` itself hasn't been used there: it needs a program it can decode throughout.
