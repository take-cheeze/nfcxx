# Patches for take-cheeze/qbe (3rd/qbe)

`3rd/qbe` is a submodule of another repository, so a change to it is kept here as a patch (`git am`) until it is applied there and
the submodule pointer is bumped.

| patch | what | measured in |
|---|---|---|
| `0001-amd64-zero-the-destination-of-cvtsi2ss-sd-cvtss2sd-a.patch` | `xorps dst, dst` before the conversions that merge into their destination | `docs/notes/probes.md`, "The fix" |
