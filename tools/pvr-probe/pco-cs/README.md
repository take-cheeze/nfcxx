# pco-cs: compute shaders with Mesa's PowerVR compiler

`pco_cs` compiles a SPIR-V compute shader with Mesa's PowerVR compiler (pco), following the steps of the
Mesa Vulkan driver's `pvr_compute_pipeline_compile()`, and prints the USC code and the registers the code
expects its inputs in. It targets the BXM-4-64 of the Allwinner A733 (BVNC 36.56.104.183, in Mesa's
device list since 26.2) or the BXS-4-64 of the TI AM62P (36.53.104.796). See
[docs/notes/pvr-probe.md](../../../docs/notes/pvr-probe.md), section D9.

yakogl's own compiler has no compute stage, and Mesa 25.2 had none either (`pvr_compute_pipeline_compile`
stopped at `unreachable("finishme: compute support")`). Mesa 26.2 compiles compute shaders: the local
invocation index comes in a vertex-input register, the workgroup ID and count in coefficient registers, and
shared memory in coefficient registers, or in memory when it's too large.

## Build

```bash
tools/pvr-probe/pco-cs/build.sh mesa_26.2.4.orig.tar.xz
```

This extracts the tarball into `build/pco-cs/`, copies `pco_cs.c` next to Mesa's Vulkan driver, appends
`meson-pco-cs.snippet` to that directory's `meson.build`, configures only the PowerVR Vulkan driver and
builds `pco_cs`. The script's header lists the packages it needs. Mesa's own release tarballs weren't
reachable from where this was written; Ubuntu 26.04's copy of the 26.2.4 one was
(`http://archive.ubuntu.com/ubuntu/pool/main/m/mesa/mesa_26.2.4.orig.tar.xz`, md5
`d8ee81c058acce4f7ce7e5be1917ed2e`).

Mesa 26.3.x builds too. Without root, nix supplies the dependencies and nixpkgs' prebuilt `mesa_clc` and
`pco_clc` replace Mesa's own LLVM-based ones (the header of `build.sh` has the commands; the prebuilt tools
must be the tarball's version). That is how D10's GEMM was compiled, with Mesa 26.3.1, whose output for the
three examples below differs a little from 26.2.4's (saxpy 376 bytes and 7 temporaries, u8dot 576 and 8,
reduce 4184 and 6).

## Use

```bash
glslangValidator -V --target-env vulkan1.2 -o saxpy.spv tools/pvr-probe/pco-cs/examples/saxpy.comp
build/pco-cs/mesa-26.2.4/build/src/imagination/vulkan/pco_cs saxpy.spv -o saxpy.bin
```

```text
# pco_cs: saxpy.spv, BVNC 36.56.104.183, Mesa pco
usc_bytes                    376
workgroup_size               64 1 1
temps                        6
vtxins                       1
coeffs                       3
shareds                      13
entry_offset                 0
local_invocation_index       vi0..vi0 (1 dwords)
workgroup_id                 cf0..cf2 (3 dwords)
set 0 binding 0              sh0..sh3 (4 dwords)
set 0 binding 1              sh4..sh7 (4 dwords)
push_constants               sh8..sh9 (2 dwords)
spill_info                   sh10..sh12 (3 dwords)
dwords 13409286 00000040 ...
```

Options: `-d bxm` (the default) or `-d bxs` picks the core; `-o FILE` writes the USC code; `-p` prints
pco's IR. `PCO_DEBUG_PRINT=cs` (Mesa's own variable) prints it after every pass.

What the harness stands in for, because it has no Vulkan pipeline to read:

- **The pipeline layout.** One descriptor set layout per set the shader names, with bindings in binding
  order and the driver's descriptor sizes: a uniform or storage buffer takes 4 dwords (address low,
  address high, size, offset). Images, samplers and dynamic buffers are refused.
- **The push-constant range.** The block the shader declares.
- **Optional device features.** None are on (no robustBufferAccess, no nullDescriptor).
- **The kernel's runtime info.** Computed from the device info the way Mesa's `drm-shim` does. It sets
  how much shared memory stays in coefficient registers.

The descriptors and push constants sit in shared registers, which a PDS program loads before the USC
program runs. The output says where each one goes, but `pco_cs` doesn't produce the PDS program.

## Examples

| Shader | USC bytes | temps | Inputs |
| --- | --- | --- | --- |
| `examples/saxpy.comp` (two storage buffers, push constants) | 376 | 6 | vi0, cf0..2, sh0..9 |
| `examples/u8dot.comp` (`unpack8` and a 4-lane byte dot) | 608 | 7 | vi0, cf0..2, sh0..11 |
| `examples/reduce.comp` (shared memory, `barrier()`) | 3528 | 6 | vi0, cf0..2, shared memory at cf3.., sh0..7 |
| `examples/gemm_i8.comp` (int8 GEMM, 4 × 4 block; Mesa 26.3.1) | 12936 | 89 | vi0, sh0..15 |

`gemm_i8.comp` is written to be spliced into `cl_gemm`'s closed-driver kernel (`../gemm_splice.py`,
docs/notes/pvr-probe.md D10), where it ran on the A733.

All three come out byte-identical for `-d bxm` and `-d bxs`. yakogl's USC decoder (the one
`usc_patch.py`'s offsets were found with) reads every group of all three.
