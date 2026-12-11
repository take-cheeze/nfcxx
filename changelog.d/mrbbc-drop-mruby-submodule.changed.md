- The `3rd/mruby` submodule (the mruby fork) is gone. Its remaining users here now build on mrbbc:
  - `run_marshal_link.sh` compiles `3rd/mruby-marshal` against the `mruby_compat` headers alone and links the mrbbc
    runtime. `mrb_cv_get` on a module reads its constants, as mruby does.
  - The gem-layer table (`tools/mrbbc/mrbbc_gem_layers.inc`) and `mrbbc_builtin_names.inc` are mrbbc's own data,
    stamped with the fork commit they came from (13a9bc9). `gen_gem_layers.rb` takes the tree as an argument, and
    `tests/bc2cpp/mrbbc_gem_layers.rb` checks the table against a tree only when `MRBBC_GEM_LAYERS_MRUBY` names one.
  - The cpython and phpfe workflows no longer fetch the fork.
