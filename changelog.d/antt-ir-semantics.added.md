- antt: the IR of a C++ function and its contract as a statement and a proof. `antt/src/Ir.antt` is a subset of the Path B IR
  (unsigned integers, registers, slots, `if`, `loop`/`break`/`continue`) with an executable semantics; `scripts/antt-ir.rb` reads the
  IR with its `(contract ...)` forms and writes the function as a term, the clauses and `NAME_spec`, taking the parameter types from
  the IR (a function outside the subset is refused with its form). `tests/antt/contracts` proves `clamp` (`lo <= hi` gives
  `lo <= result`, for every 32-bit argument) and `twice` against it, with a recheck by the slow kernel `antt-core`; a false contract
  is refused. `tests/antt/run.sh` step 7, `docs/notes/antt-contracts.md`.
