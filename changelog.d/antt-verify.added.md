- antt: `scripts/antt-verify.rb SRC.cpp` runs the whole chain from the original source: the `//@ proof FILE.antt` lines name the proof
  modules, the unit is lowered with its contracts, the IR of each contracted function becomes an AnTT term and statement, the proofs
  are checked and rechecked by the slow kernel. A contract bound to no function, or without a theorem `NAME_proved : NAME_spec`, is
  refused by name. The Path B lowering skips contract lines of another file (one list serves several units). `tests/antt/run.sh` step 8.
