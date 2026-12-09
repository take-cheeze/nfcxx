# yakogl patches from the PowerVR study

Patches for yakogl (github.com/signal-slot/yakogl) that came out of [pvr-probe.md](../pvr-probe.md). They are kept here
until they can be sent upstream: we only have read access to that repository. No yakogl source is kept in this repository.

Base: yakogl `d4db25090b88cb3ab7d48faefbe3c992e5f80fc7` (2026-12-08). The patches are `git format-patch` output; apply them
in order with `git am` on a checkout of the base. Applying them gives the same tree as the original commit (checked).

| Patch | Upstream | What it does | Checked by |
| --- | --- | --- | --- |
| `0001-powervr-fuse-integer-mul-add-and-shift-mask-list-int.patch` | not sent | Adds `int_fusions` to the PowerVR back end (`src/shaderc/online/powervr/prepare.rs`). An integer product read only by a sum becomes one `imadd32(a, b, c)`. `(x >> c) & (2^n - 1)`, with the shift read only by the mask, becomes one `ubfe` group. One packed byte dot (the `fs_u8packed` shader of `tools/pvr-probe/gles_probe.c`) adds 41 operations instead of 48: `imadd32` 8 → 5, `bbyp0bm` 12 → 4, plus 4 `msk_bbyp0s1`; `logical` 6, `shift` 6 and `mbyp` 11 are unchanged. Also lists `int8_16` (`umad8`/`imad8`, 1-byte and 3-byte `ext_sel` forms) in `isa.rs`, with the semantics measured in pvr-probe.md D8. Nothing selects it, because it isn't a dot product and is no faster than `imadd32`. | Lib tests (`cargo test --lib --features gpu-powervr,host-test,shaderc-online`): 3318 passed, 0 failed, 1 ignored, including the new `u8packed_dot_cost` (the op counts above) and an encoding test (`umad8` 1-byte = `0xa8`, the byte the A733 ran in D8). Integration (`--tests`): 5040 passed, 1 failed, 24 ignored before the patch re-pinned `pvr_fragment_bytes_pin`'s R32UI hash (`v * 3u + 1u` is now one `imadd32`); that test then passes alone, but the full integration run wasn't repeated. `gpu-mali` and `gpu-vivante` builds compile. **Not run on a PowerVR board**: the only board available here (A733) runs the closed driver. |

Left for later:
- Extracting bytes with `unpck` U8888. Most of what remains of the packed dot is `logical` and `shift`.
- The per-draw CPU conversion of 8-bit vertex attributes (pvr-probe.md B1, item 4).
