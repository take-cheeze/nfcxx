- antt: loop invariants in the verification conditions. `antt/src/Hoare.antt` has `wpc invs m p N B C Q s` (a normal end, `break`, `continue` and
  `return` each get a post; `invs n` is the invariant of loop `n`, loops are numbered in source order, `loopS` carries the number) and its
  soundness for any fuel (`wp_sound`, `run_sound_inv`); `wp` and `run_sound` are the loop-free case. `tests/antt/contracts/mul3.cpp`: a loop that
  adds 3 n times returns 3 * n for every n up to 1000, verified from its C++ source and rechecked by the slow kernel; a wrong invariant and a false
  contract are refused. The invariant is a magic comment above the loop, `//@ invariant { (i ≤ n) × (s ≡ 3 * i) }`, over the names of the source: `antt-ir.rb` generates `NAME_invs` with the slots of the state (a local the clause does not name is a cell). `sum5.cpp`: two accumulators and such a local. `tests/antt/run.sh` steps 10 and 11.
