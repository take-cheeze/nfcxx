- mrbbc typed natives: `NFCX_TYPED_NATIVE_IN(name, "Owner", "method", (int64_t a)) { ... }` also names the Ruby owner and method.
  `tests/mrbbc/runtime/mruby_compat/gen_typed_natives.rb` writes the table of these declarations (`typed_natives.tsv`), and the
  lowerer reads it with `--typed-natives=FILE`. The C name comes first in the macro because a string literal cannot name a symbol.
