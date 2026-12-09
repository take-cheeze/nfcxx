- The helper scripts no longer run on the C mruby interpreter. CRuby is the bootstrap dependency: `scripts/mrb.rb` runs a
  script's fresh native mrbbc build, else the script under CRuby (`docs/notes/mruby-scripting.md`, stage 8).
  - `NFCXX_MRB_BACKEND` is `auto`, `ruby` or `mrbbc`; `MRB=<exe>` still runs a script on an mruby interpreter.
  - `scripts/php-build.sh` takes its emitter from the same choice, and no CI job builds the interpreter to run scripts.
  - `scripts/setup-mruby.sh` builds the pinned mruby 4.0.0 only as a test reference (`tests/mrbbc/reader`,
    `tests/mrbbc/lower`, `tests/nfcast-rb`, `tests/mruby-ninja`); CI builds it in the mrbbc job only.
