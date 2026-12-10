`tests/mrbbc/lower/run.sh` runs the native mrbbc build of `scripts/pathb-qbe-emit.rb` when one is built and fresh,
resolved once (new `scripts/mrb.rb --which SCRIPT`), not through `scripts/mrb.rb` per program. It also starts `mrbc_rb`
with the fast Ruby start that the script worlds' reference uses. One pass of the suite under `bundle exec` takes 82 s
locally instead of 190 s, with the same results. The mrbbc CI job restores or builds the native emitter.
