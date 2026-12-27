- Path B borrow checker: very large modules take a third of the memory and less time, with the same output. `tools/mrbbc/mrb_lower.cpp`
  (219 MB of IR) went from 6.0 GB to @MM@ (`docs/notes/pathb-borrowck.md`, "Speed").
- mrbbc runtime: a frozen object that refers only to frozen objects is traced once, not in every collection, and empty pool chunks
  are used again for objects of any size (`docs/notes/mrbbc-pathb.md`, "Tenured objects").
