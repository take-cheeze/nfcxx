- Path B: `pathb-ir-opt.rb --inline-policy=always|never|FILE` puts each call that the size caps would decide to a policy (a small
  network in plain arithmetic), with `--inline-trace` (the decisions and what the policy saw, also for the default caps),
  `--inline-decisions` (replace single answers) and `--policy-max-growth` (a hard limit); `scripts/uopgen/decide_pathb.rb` writes a
  trained network for it (`docs/notes/pathb-ir-passes.md`, "A policy per call"). The default output is unchanged.
