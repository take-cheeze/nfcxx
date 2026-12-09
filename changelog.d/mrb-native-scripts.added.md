- `scripts/mrb.rb` can run a script as an mrbbc-built native executable instead of on the C mruby interpreter. This covers
  16 scripts: the Path B emitters, `pathb-borrowck`, `pathb-ssa`, `pathb-ir-opt`, `llvm-to-pathb`, `sycl-rewrite` and the
  others whose world passes natively (`scripts/nfcxx-mrbbc.rb`, `SCRIPTS`).
  - `ruby scripts/setup-mrbbc-scripts.rb --all` builds them into `build/mrbbc-scripts`, and `mrb.rb` uses a build while
    it is fresh.
  - `NFCXX_MRB_BACKEND` chooses: `auto`, `mruby` or `mrbbc`. `MRB` still names an interpreter.
  - On the 98 files of `tests/pathb-ir`, `pathb-qbe-emit`, `pathb-wasm-emit`, `pathb-wgsl-emit` and `pathb-borrowck`
    produce the interpreter's output byte for byte. They are 2.3x and 3.6x faster for `pathb-qbe-emit` and
    `pathb-borrowck` on the largest file.
  - `tests/mrb-mrbbc/run.sh` checks the table, the backend choice, and each built script against CRuby.
