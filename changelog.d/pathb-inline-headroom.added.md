- Path B: `scripts/pathb-inline-sweep.rb` measures the code size of the inliner's caps over the IR corpus, and
  `docs/notes/pathb-inline-headroom.md` records the first run (the default inlining is 111.7% of the raw IR's size; no setting of
  the caps beats not inlining by more than about 3%; 12 of 53 units are refused by the SSA route after inlining).
