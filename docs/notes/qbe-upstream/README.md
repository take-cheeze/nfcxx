# Patches for take-cheeze/qbe (3rd/qbe)

`3rd/qbe` is a submodule of another repository, so a change to it is kept here as a patch (`git am`) as well as a commit there.
0001 is applied: take-cheeze/qbe branch `claude/amd64-zero-cvt-dest` (cbd9348, on top of the pinned 973c56f), and `3rd/qbe` points at it.

| patch | what | measured in |
|---|---|---|
| `0001-amd64-zero-the-destination-of-cvtsi2ss-sd-cvtss2sd-a.patch` | `xorps dst, dst` before the conversions that merge into their destination | `docs/notes/probes.md`, "The fix" |
