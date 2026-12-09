- `scripts/mrb.rb` can run a script as an mrbbc-built native executable instead of on the C mruby interpreter. This covers
  15 scripts: the Path B emitters, `pathb-borrowck`, `pathb-ir-opt`, `llvm-to-pathb`, `sycl-rewrite` and the others
  whose world passes natively (`scripts/nfcxx-mrbbc.rb`, `MRB_SCRIPT_LIST` and the driver's `pathb-qbe-emit` and
  `pathb-ir-opt`).
  - `bundle exec ruby scripts/setup-mrbbc-scripts.rb --mrb-scripts` builds them into `build/mrbbc-scripts`, and `mrb.rb`
    uses a build while its stamp says it is fresh.
  - `NFCXX_MRB_BACKEND` chooses: `auto`, `mruby` or `mrbbc`. `MRB` still names an interpreter.
  - On the 98 files of `tests/pathb-ir`, `pathb-qbe-emit`, `pathb-wasm-emit`, `pathb-wgsl-emit` and `pathb-borrowck`
    produce the interpreter's output byte for byte. They are 2.3x and 3.6x faster for `pathb-qbe-emit` and
    `pathb-borrowck` on the largest file.
  - `tests/mrb-mrbbc/run.sh` checks the table, the backend choice, and each built script against CRuby.
