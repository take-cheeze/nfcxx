- Path B borrow checker: very large modules take a third of the memory and half of the time, with the same output. `tools/mrbbc/mrb_lower.cpp`
  (219 MB of IR) went from 6.5 to 2.0 GB (`docs/notes/pathb-borrowck.md`, "Speed"). The driver counts 16 times the IR's size for each
  process of a check, not 30, so a large file gets more of them.
- mrbbc runtime: a frozen object that refers only to frozen objects is traced once, not in every collection, and empty pool chunks
  are used again for objects of any size (`docs/notes/mrbbc-pathb.md`, "Tenured objects").
