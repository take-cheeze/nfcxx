- mrbc_rb as a native executable built through mrbbc (`bc2cpp/tools/mrbc_rb/native/build.rb`): compiling Ruby to mruby
  bytecode no longer needs CRuby at run time. Prism's C parser from the pinned gem is linked in, and the gem's pure-Ruby
  node and serializer files are trimmed into the program. Its `.mrb` output is byte-identical to CRuby's mrbc_rb on the
  repository's 3091 Ruby files (`tests/mrbc-rb-native/run.sh`; docs/notes/mrbc-rb-native.md). mrbbc now lowers more for
  it: `any?`/`none?`/`all?` with a pattern, `div`, `pop(n)`, `Encoding.find`, `byteslice(range)`, `index(regexp)`, `/n`
  regexps, `sum` with a block, Enumerator uses of `times`, `each_byte` and `each_char.with_index`, and CRuby's encoding
  rules for `join` and `<<`. It also fixes `EXT2` Struct members, `compare_by_identity` String keys, and builtins that
  share a name with a program method.
