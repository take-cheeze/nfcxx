- nfcxx: the early-exit checks (`scripts/nfcxx-early-exit.rb pre|post`) and the link steps (`scripts/nfcxx-link.rb
  records-rm|compile-clean|cleanup`) also build as native helpers (`ruby scripts/setup-mrbbc-scripts.rb --script=nfcxx-early-exit`,
  `--script=nfcxx-link`), which the driver runs in place of the Ruby scripts when they are built and fresh (about 1 ms per call
  instead of a Ruby start; four to five calls per compile). `NFCXX_EARLY_EXIT_BACKEND` and `NFCXX_LINK_BACKEND` pick
  `auto`, `ruby` or `mrbbc`. The link steps moved to `scripts/nfcxx-link-core.rb`; the script's behaviour is unchanged. The
  mrbbc worlds `nfcxx_early_exit_mrbbc` and `nfcxx_link` check each helper against its Ruby script.
