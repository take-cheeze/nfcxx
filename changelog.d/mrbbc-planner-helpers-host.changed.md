- The driver runs five more of its planner scripts as compiled helpers (mrbbc -> Path B -> QBE) when
  `ruby scripts/setup-mrbbc-scripts.rb --all` has built them and they are fresh: `host-sys` (also for the host probes of the setup),
  `nfcxx-depmode`, `nfcxx-ensure-tool`, `ecp-arg` and `nfcxx-preprocess`. Each starts in a few milliseconds instead of a CRuby
  start; `NFCXX_<NAME>_BACKEND=ruby` keeps the Ruby script. `scripts/nfcxx-preprocess.rb` and `ecp-arg.rb`'s command line read
  their input as bytes, so a path that is not valid in the locale's encoding no longer stops them with an encoding error.
- The mrbbc runtime has `ENV` (a frozen snapshot of the environment), `File.realpath`, the `Errno` module (`rescue Errno::EEXIST`)
  and the `out:` / `err:` redirections of `spawn` and `system` to the process's own stdout or stderr.
