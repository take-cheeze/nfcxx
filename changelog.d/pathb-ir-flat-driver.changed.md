- Path B: the IR passes of every compile (pruning, the inliner, pure calls in loops, the EH frame passes) run on flat arrays
  (`scripts/pathb-ir-flat.rb`), with the same output. On a unit with 34 MB of IR they take 3.7 s and 268 MB, where they took 23 s and
  723 MB. Modules with dynamic exception specifications, and options for other passes, still go to `scripts/pathb-ir-opt.rb`.
  `NFCXX_PATHB_IR_OPT_BACKEND=ruby` turns the flat passes off.
