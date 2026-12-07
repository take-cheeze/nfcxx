- `uopgen.rb --overlap=dma` writes the vector loads and stores it proves 128-byte aligned as aligned ones (`nfc_vlda` / `nfc_vsta`),
  places the arena at 128 bytes, and starts each copy where its loads align. The int32 matmul with copies takes 36,003 packets under
  qemu-hexagon instead of 50,971 (35,550 without copies), the numpy layer's 36,268 instead of 49,460. The slowdown came from the
  unaligned `B` loads once `nfcuop_run` was no longer inlined into the harness. `docs/notes/uop-kernel-script.md` ("Alignment"),
  `docs/notes/uop-hexagon-measure.md`.
