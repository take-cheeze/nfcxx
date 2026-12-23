- Path B: the inliner of `scripts/pathb-ir-opt.rb` walks less. `rewrite` does not look inside the statements that hold no
  statement, and a rewritten function's node count, cost and references are kept from the pieces that changed instead of
  three walks of the function per round. The IR and the report are unchanged; the passes take a fifth less CPU on a
  link-time module (24.9 s to 19.9 s). `PATHB_IR_OPT_CHECK=1` compares the kept facts with walks.
