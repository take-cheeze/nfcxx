# usc-splice (work in progress)

A host tool to list, assemble and splice PowerVR Rogue USC instruction groups with yakogl's encoder and
decoder. It's for putting yakogl- or Mesa-compiled code into the closed driver's OpenCL binaries, as
`../usc_patch.py` does by hand (docs/notes/pvr-probe.md D8).

```bash
tools/pvr-probe/usc-splice/fetch-yakogl.sh      # yakogl d4db2509 into build/yakogl
cargo build --manifest-path tools/pvr-probe/usc-splice/Cargo.toml --target-dir build/usc-splice-target
```

- `usc-splice list FILE --at OFF [--len N]` decodes and lists a program.
- `usc-splice asm SRC.s` assembles and lists. The syntax is at the top of `src/asm.rs`.
- `usc-splice splice FILE --at OFF --from A --to B SRC.s -o OUT` replaces a run of groups. When the
  size changes, it pads with nops, or moves the rest of the program and fixes its relative branches.
- `usc-splice compile frag|vert SHADER.glsl` prints yakogl-compiled groups as `.hex` lines.

**Not finished:**
- yakogl's decoder can't read `int8_16` groups, so the assembler's read-back check rejects them.
  usc-splice needs a decoder of its own for that one instruction.
- There are no tests yet.
- `list` has decoded Mesa's compute programs (`../pco-cs`). Nothing else has been run.
