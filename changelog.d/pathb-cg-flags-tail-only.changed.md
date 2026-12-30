- pathb-cg: a branch on a value that an earlier branch has decided goes straight to its target (`thread_known`, `forward_joins`: a
  comparison's value kept in a flag, a flag that several tests clear), a branch on a comparison with a number made elsewhere compares
  again, the IL's test of a signed sum's or difference's overflow is `add; jo` on x86-64, and a function whose calls are all tail
  calls has no frame. optcarrot's frame with mrbbc is 43.0 million instructions where it was 44.1 million, against 42.3 million with
  the C backend. `docs/notes/pathb-cg.md`, `tests/pathb-cg/flags/`.
