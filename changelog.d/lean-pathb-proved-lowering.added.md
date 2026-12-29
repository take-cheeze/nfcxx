- Lean front end: a proved lowering for the first-order `Nat`/`Bool` fragment (`lean/PathBProved`). `compileProg_correct`
  says the dump of a module of the fragment computes what its compiled Lean code (LCNF) does, with no axioms beyond
  Lean's own. The exporter writes these functions with the proved function and fails if its own text differs, so no
  existing dump changes (`LEANPATHB_PROVED=off`, `LEANPATHB_PROVED_REPORT=FILE`). `pathb_proved_prog ENTRY as NAME` gives
  the exported functions as data; `tests/lean-pathb/proved` proves for nine functions that the dump computes the Lean
  definition itself and checks the dump against it. `lean_lower`, the code generator and the runtime stay trusted:
  docs/notes/lean-pathb.md, "A proved lowering".
