# mrbc_rb as a native program (mrbbc)

`bc2cpp/tools/mrbc_rb` (the Ruby-to-mruby-bytecode compiler on Prism, byte-identical to the fork's `mrbc`) normally runs
under CRuby with the prism gem. `bc2cpp/tools/mrbc_rb/native` builds the same Ruby code as one native executable through
mrbbc, so compiling Ruby to a RITE image needs no CRuby at run time. It is the step before compiling Ruby strings in-process
(for example nfcpoly on nfcast-rb).

```
bundle exec ruby bc2cpp/tools/mrbc_rb/native/build.rb [-o OUTPUT] [--keep DIR] [--main FILE]
build/mrbc-rb-native/mrbc_rb -o out.mrb file.rb          # the same command line as bin/mrbc_rb
tests/mrbc-rb-native/run.sh [FILE.rb ...]                # builds it and compares with CRuby's mrbc_rb
```

The build needs what the compiled helpers need (CRuby with the bundle, `scripts/setup-mrbbc.sh`, `scripts/setup-qbe.sh`,
libuv's development files, a C compiler). The executable needs none of them. The one exception is `-g -S` with the
default presym set: `file_syms.rb` reads `presym_fork.txt` next to itself, at the path the build was made from
(`MRBC_RB_PRESYM=<file>` names another).

## How it is put together

The program is one closed mrbbc world, in this load order:

1. Prism's pure-Ruby files from the installed gem (`node.rb`, `node_ext.rb`, `parse_result.rb`, `serialize.rb`),
   trimmed by `native/prism_ruby.rb`. It removes the methods mrbc_rb does not use (visitors, printers, `pretty_print`,
   `to_dot`, relocation, tree search, the deprecated readers) and makes a few changes that keep the results the same:
   `Serialize::Loader#load_node` (one `case` of 151 constructor branches) becomes one method per node type, so that no
   single function is too big for QBE, and the `FastStringIO` and `case` forms are chosen where the gem picks by
   `RUBY_ENGINE`. Each rule names its method, so a new gem version that renames one fails the build.
2. `native/prism_shim.rb`, which stands in for `require 'prism'`. `Prism.parse` and `Prism.lex` work like the FFI backend
   (`lib/prism/ffi.rb`): the native methods `PrismNative.prism_serialize_parse` and `prism_serialize_lex`
   (`native/prism_native.c`, which calls Prism's C `pm_serialize_parse` and `pm_serialize_lex`) return the serialized bytes,
   and the gem's `Serialize` loads them. It also has the few methods the runtime does not lower, in a form it does:
   `ObjectSpace::WeakMap` (a `compare_by_identity` Hash), a node's singleton methods (`depth` of the `for` variables),
   `Source#find_line` without `bsearch_index`, and `ConstantPool#get` without `unpack1(offset:)`.
3. `native/digest_sha256.rb`: `Digest::SHA256.hexdigest` in plain Ruby (Annotations' fingerprints).
4. mrbc_rb's own files (`rite_dump annotations mrbc_rb cdump file_syms codedump cli`), with two rewrites (`SUBST` in
   `native/build.rb`) that give the same results in CRuby. `when '0'..'7'` becomes a list of the eight Strings, because
   the runtime's Ranges have only Integer or nil bounds. `slice[0, 60]` of a source text becomes `slice[/\A.{0,60}/m]`,
   because a String's positions are bytes in the runtime and it refuses `[start, length]` of a non-ASCII String. The build
   fails when a rewritten text is no longer in its file.
5. `native/main.rb` (`MrbcRb::Cli.run(ARGV)`, whose value is the exit status), or the file given by `--main`.

`bc2cpp.rb --backend=mrbbc` lowers the program (with `--mrbbc-native` for the two Prism methods) to Path B IR, and
`scripts/pathb-qbe-emit.rb` turns it into QBE IL. The IL is about 200 MB. QBE keeps every function of a file in memory until
the end and would need more than 8 GB for one file, so `build.rb` splits the IL into parts of about 24 MB (the types in each
part, the data definitions exported from a part of their own) and runs QBE on them in parallel (`QBE_JOBS`). The link adds
the mrbbc runtime (`MrbbcRuntimeCache`, `mrbrt_uv.c`, Onigmo, libuv), Prism's C sources and `prism_native.c`, and
`native/native_main.c` (uv_driver.c's `main`, which installs the Prism methods before the top level runs).

Prism's C parser comes from the installed gem (`Gem.loaded_specs['prism']`, pinned to 1.9.0 by `Gemfile.lock`): its
`src/**/*.c` and `include/` are compiled with `-std=c99` (`PRISM_CFLAGS`, default `-O2`). Nothing is vendored or
downloaded. Prism is MIT-licensed (Copyright Shopify Inc.). Only this build compiles Prism: other mrbbc programs link none
of it.

## Results

`tests/mrbc-rb-native/run.sh` compiles each file with both compilers (`MRBC_FALLBACK=/bin/false`, so a crash in either is
seen and does not become a real mrbc's output). The `.mrb` files must be byte-identical, and a file that CRuby's mrbc_rb
refuses must be refused with the same status and reason:

| corpus | files | identical | refused by both |
| --- | --- | --- | --- |
| `tests/mrbbc/lower/*.rb`, `scripts/*.rb` (the default) | 915 | 914 | 1 (an endless def with locals, `Unsupported` in both) |
| `bc2cpp/tools/*/*.rb`, `tests/bc2cpp/*.rb` | 551 | 551 | 0 |
| every other `.rb` file in the repository | 1625 | 1624 | 1 |

`-g`, `-B`, `-S`, `--remove-lv`, `-c`, `-v`, `-o -`, `--version`, several input files, and the mrbc_rb sources themselves
give the same bytes too. The only difference in output is the program name in `-h` and `-c` (the executable's path).

The executable is about 22 MB (QBE output, not stripped). The build takes about 3 minutes on 4 cores. Compile speed:

| input | native | CRuby (`bundle exec bin/mrbc_rb`) |
| --- | --- | --- |
| `cli.rb` (400 lines) | 0.16 s | 0.35 s (mostly start-up) |
| `mrbc_rb.rb` (6900 lines) | 4.9 s | 1.3 s |
| default corpus, one process per file | 60 s | about 320 s (0.35 s a file); 14 s in one warm process |

The native program starts at once but runs the compiler about 3 to 4 times slower than CRuby. The profile is dominated by
the runtime's method lookup by name (`strcmp`, `find_full`, `find_ic_from`), `getconst_lex`, and the pure-Ruby
deserialization of Prism's nodes.

## The mrbbc gaps it found

Fixed in the lowering (`tools/mrbbc/mrb_lower.cpp`) and the runtime (`tests/mrbbc/runtime/mrbrt.c`), with
`tests/mrbbc/lower/mrbc_rb_builtins.rb` (and its `.want`: the pinned mruby has no `pop(n)`, Encoding or `/n`):

- `Struct.new` and `Data.define` members loaded with an `EXT2` prefix (symbol number past 255) were not seen as literal
  members.
- `any?`, `none?` and `all?` with a pattern; `Integer#div` and `Float#div`; `Array#pop(n)` (which `err/array_pop_count`
  refused, and is now a value test); and `Encoding.find`.
- A blockless `times` or `each_byte` whose Enumerator is used by a block method (`3.times.map { }`), and
  `each_char.with_index` and `each_with_index` followed by a block method.
- `sum` with a block (it was lowered as the blockless `sum`).
- `String#byteslice(range)`, `String#index(regexp[, offset])` (it sets `$~`), and `/.../n` and `Regexp.new`'s encoding
  argument `"n"` (the pattern is compiled for bytes).
- A `compare_by_identity` Hash keeps a String key as it is (it was copied and frozen, so the same object did not find it).
- `Array#join` takes its result's encoding as CRuby does (the first String's, then each non-ASCII piece's, and
  `Encoding::CompatibilityError` for two non-ASCII encodings), and `String#<<` of a non-ASCII String in another encoding
  gives an ASCII-only receiver that encoding (or raises). Before, `join` always made UTF-8, and binary RITE sections
  joined from `pack` results failed later.
- `File.join` (and the other host class methods) next to a program method of the same name (Prism's `Location#join`) went
  to the program's dispatch and failed. The class's own method now wins, as in Ruby. The same goes for the one-argument
  builtins of `mrbbc_send1_more` (`String#count` next to Prism's `CodeUnitsCache#count`).
- `respond_to?` on nil, true and false of a builtin name that is not Object's (`nil.respond_to?(:name)`) is answered
  (NilClass's, TrueClass's and FalseClass's methods) instead of refused.

Worked around in the shim or by a rewrite, rather than fixed in mrbbc: `ObjectSpace::WeakMap`, singleton methods on
objects, `Array#bsearch_index`, `String#unpack1(offset:)`, the `Digest` extension, a Range of Strings, and the character
positions of `String#[start, length]` on non-ASCII text.

## Using it in-process

`MrbcRb.compile(source, filename)` returns the RITE image as a binary String (the bytes `-o` writes). The other entries are
`MrbcRb.compile_files([[source, filename], ...])` and `MrbcRb::Cli.run(argv)`, which gives the exit status.
`MrbcRb.with_options(...) { }` sets the options the CLI flags set. The `--main FILE` option of `build.rb` replaces
`main.rb`. A main that calls `MrbcRb.compile` directly works: the debugging builds used one that compiled a string and
printed the image. From C, an embedder:

- calls `prism_native_install()` inside `mrbbc_run`, before `mrb_irep_0`. The runtime has one native hook
  (`mrbbc_set_native_hook`), so a host with native methods of its own (or `mruby_compat`) has to chain the hooks.
  Prism's ids are `MRBBC_NATIVE_ID_BASE` and the next one.
- runs `mrb_irep_0` once with a main that defines the program and does not exit, then calls
  `MrbcRb.compile` through the runtime (`mrbbc_getconst`, `mrbbc_find_send`, `mrbbc_user_call`) for each string. This
  C-level route is not tested yet. Errors are Ruby exceptions: `MrbcRb::Error` for a parse error, `MrbcRb::Unsupported`
  where the CLI would hand the file to the real mrbc.
- should know that `ObjectSpace::WeakMap` is a strong map here: `NIL_HEREDOCS` keeps the nodes of every compile alive. A
  long-running host would need to clear it between compiles.
