# mruby bytecode producer for Path B (tools/mrbbc)

Status: first implementation. A RITE reader for mruby 4.0.0 files, a dump tool, and a lowering of an integer subset of the
root irep to the Path B IR. The IR is the contract of `docs/notes/pathb-stage2.md`; this producer follows section 1 (a
bytecode producer decodes an image and emits the IR; runtime concerns stay with the producer; a language runtime is
reached through `(call ...)` into a C file). It is the mruby counterpart of the Lua 5.4 producer (`tools/lua54bc`,
`docs/notes/lua54-pathb.md`) and the MicroPython one (`tools/mpy`).

Pin: mruby 4.0.0 (`831da26b`, `scripts/setup-mruby.sh`). The reference interpreter is `build/mruby-tool/bin/mruby`. The
compiler is `build/mruby-tool/out/host/mrbc/bin/mrbc`, built by the same ninja run (the setup script installs only
`bin/mruby`). The sources are in `build/mruby-tool/src`.

## Files

| File | What it is |
| --- | --- |
| `tools/mrbbc/mrb_opcodes.inc` | The opcode table: `OPCODE(name, format)` for the 119 opcodes of `include/mruby/ops.h`, in enum order. |
| `tools/mrbbc/mrb_rite.hpp`, `mrb_rite.cpp` | The RITE 04.00 reader (`read_module`) and the instruction decoder (`decode_iseq`). The ireps are one array in the file's order (`Module::ireps`; an irep's `reps` is a run of it), so the lowering's containers keyed by an irep's address iterate in program order whatever the allocator: `tests/mrbbc/lower/run.sh` lowers each program again under `alloc_reverse.c` and compares. |
| `tools/mrbbc/mrbbc_dump.cpp` | Prints the ireps, pools, symbols, locals and instructions of a RITE file. |
| `tools/mrbbc/mrb_lower.hpp`, `mrb_lower.cpp` | The lowering of the root irep to IR text. `mrb_lower.cpp` is one translation unit that includes its parts in place: `mrb_lower_passes.hpp` (the whole-program passes), `mrb_lower_send.hpp` (the lowering of a send), `mrb_lower_plans.hpp` (the facts and plans of one function), `mrb_lower_vec.hpp` (VEC_LOOPS) and `mrb_lower_insn.hpp` (`lower_insn` and `lower_irep`). The IR does not depend on the compiler that built the lowerer (`EVAL_ORDER`): C++ leaves the order of a call's arguments and of the operands of `+` to the compiler, and gcc and clang take opposite ones, so two calls of the helpers that number things (`symbol_data`, `sym_cstr`, `sym_ns_arg`, `send_ic`, `Ctx::fresh` through `truthy`, `done_label`, `fast_body`'s `let`, ...) are never operands of one expression: each is made into a local first, in the order gcc had. `tests/mrbbc/lower/eval_order.sh` builds the lowerer with clang++ as well and compares the IR of programs that reach those expressions. |
| `tools/common/pathb_text.hpp` | The string escape of IR text (`ir_escape`), shared with the other producers. |
| `tools/mrbbc/mrbbc_lower_main.cpp` | `mrbbc_lower program.rite > program.ir`. |
| `tests/mrbbc/runtime/mrbrt.{h,c}`, `driver.c` | The runtime: the tagged value, heap strings, arrays and symbols, the operators, indexing, the SEND0 methods, the classes and objects of the program, the blocks and breaks, the inspect printer, error exits, the program's entry point. |
| `tests/mrbbc/corpus/*.rb` | Programs for the reader suite. |
| `tests/mrbbc/runtime/onigmo.sh` | Builds the static Onigmo library that the runtime's Regexp links (see "Regexp and String patterns"). |
| `tests/mrbbc/reader/run.sh` | The reader suite. |
| `tests/mrbbc/lower/*.rb`, `lower/rterr/`, `lower/err/`, `lower/run.sh` | The end-to-end suite. |
| `scripts/pathb-c-emit.rb` | The C backend: the lowering's IR as C99 (see "The C backend and the Wio Terminal"). |
| `tests/mrbbc/cortex-m4/startup.c`, `cortex-m4.ld`, `qemu.sh` | A test ELF for a Cortex-M4F (the Wio Terminal's part) on qemu-system-arm. |

Run both suites from the repository root (they need `build/`, see docs/notes/mruby-scripting.md):

```
tests/mrbbc/reader/run.sh
tests/mrbbc/lower/run.sh
```

Both exit 77 when mrbc, the mruby interpreter or a code generator is missing; `MRBC` and `MRUBY` override the paths.

`mrbbc_lower --report-all program.rite` writes no IR and lists every refusal of the program, one per line
(`<function> (<method>): refused: ...`), instead of stopping at the first, and on stderr how many functions have one; it
exits 3 when there is any. It is the census of what a larger program still needs.

## Compiling Ruby with bc2cpp

`scripts/bc2cpp` sends Ruby source through `mrbc_rb` and lowers the resulting RITE bytecode with mrbbc.
The same command also accepts existing `.mrb` files and [bytecode from other frontends](#other-bytecode-inputs).

```sh
scripts/setup-mrbbc.sh
mkdir -p build/ruby-app
OUT_DIR=build/ruby-app OUT_SYMBOL=app \
  bundle exec scripts/bc2cpp app.rb > build/ruby-app/app.ir
bundle exec ruby scripts/pathb-qbe-emit.rb build/ruby-app/app.ir > build/ruby-app/app.ssa
scripts/mrbbc-codegen build/ruby-app/app.ssa > build/ruby-app/app.s
cc -std=c99 -DMRBBC_VALUE=8 build/ruby-app/app.s \
  tests/mrbbc/runtime/mrbrt.c tests/mrbbc/runtime/driver.c -o build/ruby-app/app
build/ruby-app/app
```

`scripts/mrbbc-codegen` makes the assembly of every native build of mrbbc. It runs
Path B's own code generator, `tools/pathb-cg` ([pathb-cg.md](pathb-cg.md)), which it builds when a source changed; `QBE=PATH` is another one with its
command line. A program that it does not compile is an error. Against QBE, which it replaced, the
compiled `pathb-ssa`, `pathb-c-emit` and `pathb-qbe-emit` execute 2 to 4% more instructions and take up to 2.5% longer, and
their code is made in about 60% of the time.

The command writes Path B IR to stdout and keeps `app.mrb` in `OUT_DIR`. With no `OUT_DIR` or `OUT_SYMBOL`, these
default to the first input's directory and its sanitized basename. Pass multiple Ruby files in load order to compile
one complete program. The runtime driver prints the program's final value. `--emit=c` emits C99 for Ruby source or
RITE input.

`--mrbbc-value=8|4|16` selects the value layout (default 8); compile `mrbrt.c` and `driver.c` with the matching
`MRBBC_VALUE`. `BC2CPP_MRBBC_LOWER` selects a lowerer executable path instead of `build/mrbbc/mrbbc_lower`.
`scripts/setup-mrbbc.sh` builds that executable with `CXX` (default `c++`) and replaces it only after a successful
build. The usual `MRBC`, `BC2CPP_NO_MRBC` and `BC2CPP_MRBC_RB` controls still select bytecode compilation and
verification.

This backend uses mrbbc's standalone runtime and supported subset, described below. C++ gem metadata, native/outside
source lists, owner filtering, type-check-only mode and self-registration are rejected: supply the complete Ruby
program as source arguments. It accepts neither C++ output switches such as `--annotated` nor shared-unit plans.
The fork's `FSTRING` opcode (frozen string literals) lowers to a frozen string: mutating it (`<<`) raises FrozenError. The reference mruby (pin 13a9bc9) compiles the same literals as plain strings, so a program that mutates one differs from the reference only in that error.
Other unsupported constructs retain mrbbc's `refused:` diagnostic and status 3. A failed lowering writes no IR to
stdout, even if an alternate lowerer printed partial output; option errors exit 2 and missing tools or I/O errors
exit 1. The bytecode artifact may remain after a refusal.

`bundle exec ruby tests/bc2cpp/mrbbc_backend.rb` checks this route, including runtime execution in all
three layouts, multi-file classes and blocks under GC stress, frontend controls and atomic refusal. It requires the
two setup commands above (or a `BC2CPP_MRBBC_LOWER` path); it uses no C mrbc or reference interpreter.

### Other bytecode inputs

Run `scripts/setup-slot-bytecode.sh` to build all three lowerers, or pass the format name to build just one.
Supply a bytecode file generated by the matching language toolchain. Use `--input=FORMAT` when a file has a
different extension.

| Bytecode | Extension | Format | Lowerer override |
| --- | --- | --- | --- |
| Lua 5.4 | `.luac` | `lua54` | `BC2CPP_LUA54_LOWER` |
| Squirrel 3.2 | `.cnut` | `squirrel` | `BC2CPP_SQ_LOWER` |
| MicroPython format 6 | `.mpy` | `mpy` | `BC2CPP_MPY_LOWER` |

```sh
scripts/setup-slot-bytecode.sh lua54
scripts/bc2cpp app.luac > app.ir
```

Each language lowerer defines the bytecode revisions and instructions it supports. The resulting Path B IR uses
the runtime ABI of that lowerer. See the matching lowerer suite under `tests/` for its reference compiler and
runtime link steps.

### Compiling the nfcxx state driver

The unmodified `scripts/nfcxx-state.rb` can be compiled with a separate entry harness:

```sh
mkdir -p build/driver-state
OUT_DIR=build/driver-state OUT_SYMBOL=state \
  bundle exec ruby bc2cpp/tools/bc2cpp/bc2cpp.rb \
  scripts/nfcxx-state.rb tests/mrbbc/nfcxx/state_entry.rb > build/driver-state/state.ir
```

Emit and link this IR with the same QBE/runtime commands above. The harness exercises `names`, first-match and missing
`get`, shared value arrays, and NUL-delimited `records`; CI compares these with Ruby in all three layouts under GC stress.
The full nfcxx command-line driver still needs modules, general constants, requires, and further host APIs.

Ruby sources may define the core `Enumerable` module and include its methods in program
classes. The runtime does not load Enumerable automatically or change builtin collection
ancestry. `Array#__svalue` supports its rest-yield conversion, and String reflection
recognizes the implemented `force_encoding` method. Hash reflection also recognizes
that `string` and `parameters` are absent unless the program defines them; other
builtin-method reflection keeps its existing refusals.

### Native mrbgem methods (mruby_compat)

A C++ gem written against mruby's C API can run on this runtime through `tests/mrbbc/runtime/mruby_compat`. It defines
its classes, modules, constants and methods with `mrb_define_class`, `mrb_define_module`, `mrb_define_const`,
`mrb_define_method`, `mrb_define_class_method` and `mrb_define_module_function`; reads arguments with `mrb_get_args`
(`o S A H i b n z s & *`, optional arguments after `|`); yields to a block with `mrb_yield`; and keeps C data in an object
with `mrb_data_object_alloc` and `DATA_PTR`. A native method is a runtime method with an id from
`MRBBC_NATIVE_ID_BASE` (16384), so a program has fewer methods than that.

C11 gems can include the same headers and link `mruby_compat/mruby_c.cpp` (C++17) alongside the runtime.
The C subset covers native ROM methods, arguments, ivars, data and String operations used by StringIO;
`mrb_funcall` accepts up to 16 arguments. Native gems can supply `IO` constants; Ruby host I/O and
`SystemCallError._sys_fail` remain unsupported.

A gem that names symbols with the fork's macros (`MRB_SYM`, `MRB_IVSYM`, ...) brings the program's presym table:
`mruby_compat/gen_presym.rb OUT/nfcx_presym.h SOURCE_DIR...` over its native sources, with `OUT` on the include path of
every unit. Without one every symbol is interned at run time and a macro use does not compile.

A lowered program calls such a method when its name is listed as a native name: `BC2CPP_MRBBC_NATIVE=initialize,add,value`
for bc2cpp, or `--native-method=NAME` for `build/mrbbc/mrbbc_lower`. A `new` of the class calls native `initialize` only
when `initialize` is listed. Listed names also work in implicit self calls, including calls with blocks and forwarded
block parameters; `print` and `puts` are the exception: listed, a call without a receiver stays `Kernel#print` or `puts`
unless the program defines the name. Ruby `print`/`puts` definitions dispatch on the receiver;
an unrelated class defining them does not disable implicit Kernel output. Forwarding also works through loops and splatted positional arguments.
Native methods can read their original arguments with `mrb_get_argc` and `mrb_get_argv`.
A send of a listed name with keyword arguments passes them as mruby's C API passes them to a function whose
`mrb_get_args` format has no `:`: their Hash is one more, last, argument (an `H` or `o`), counted by the arity check as
mruby counts it; an empty `**h` gives none. A Ruby `initialize` behind a listed `new` (no native `new` for the class)
still takes them as keywords. `tests/bc2cpp/mrbbc_native_kwargs.rb` checks both. The embedding defines the class
before the program's top level runs. `tests/mrbbc/runtime/mruby_compat/test/run_native_program.sh` is an example: a Ruby
program calls a native class, and its output is checked.

Not supported yet, and refused or raised as NotImplementedError: methods of core classes other than Object (some work via
`mrb_define_method`). C-function `Proc` methods are supported via `mrb_proc_new_cfunc`, `mrb_proc_new_cfunc_with_env`,
`mrb_proc_cfunc_env_get`, and `mrb_define_method_raw` (`mruby_host.h`). The native methods are not reached by the dynamic
`send` of a name the program does not list. `mrb_data_object_alloc` keeps its pointer in an instance variable named
`__nfcx_data`. `mrb_get_args` supports `:`, floats, post-rest arguments (`*` followed by trailing specifiers), and tracks
any `malloc`'d String copy made for `z` on the native call frame so it is freed when the call returns or raises.

Checks: `tests/mrbbc/runtime/mruby_compat/test/run_native_gem.sh` (21 checks, value layouts 8, 4 and 16, and with
`NATIVE_GC_STRESS=1`, which collects at every allocation) runs in `tests/mrbbc/runtime/run.sh`.

The compatibility headers stand in for mruby's own: a gem compiles against `mruby_compat` alone, with no mruby tree.
`tests/mrbbc/runtime/mruby_compat/test/run_marshal_link.sh` builds `3rd/mruby-marshal`'s `marshal.cpp` that way and links it
with the runtime (28 dump/load cases).
`mrb_cv_get` on a class or module reads that module's constants first, as mruby (one table for both) does: mruby-marshal
reads `Marshal::MAJOR_VERSION`, which it defines with `mrb_define_const`, through it.

### CRuby C extensions (cruby_compat)

A CRuby C extension compiles unmodified against `tests/mrbbc/runtime/cruby_compat` (`ruby.h`, `ruby/encoding.h`,
`ruby/thread.h`) and runs in a lowered program. Its README has the details; in short:

- A `VALUE` is the runtime's word, so extensions need the 8-byte layout and the conservative collector.
- The runtime's special words are CRuby's: false 0, nil 4, true 0x14. A zero-filled VALUE is false, as an extension
  expects.
- `gen_names.rb` lists the extension's method names for `--native-method`.
- `gen_send.rb` writes the dispatcher through which `rb_funcall` reaches builtins by name. It probes the argument counts
  the lowerer takes, using `--report-all`.
- A `break` out of a block that a C function yields to ends that C function, as under CRuby.
- Blocks made of C functions (`rb_block_call`, `rb_iterate`, `rb_proc_new`) are runtime blocks whose body is a C
  function (`mrbbc_cblock`); `rb_iter_break`, `rb_catch` and `rb_throw` use the runtime's catch and throw.
- `rb_singleton_class` and `CLASS_OF` of a class are a proxy of the layer's (the runtime has no singleton class value), and
  `rb_struct_define` makes a class of the layer's.

`tests/mrbbc/runtime/cruby_compat/test/run.sh` builds each test extension with CRuby's mkmf and against the layer, and
compares the two programs' output: a test extension of the API, erb's `escape.c` (erb 6.0.2, unmodified), and the C
extensions of released gems, fetched at pinned versions (`test/gems.txt`): fast_blank, cgi/escape, puma's HTTP parser,
redcarpet and msgpack.
The layer replaces the source converter `tools/cext2mrbgem`, which rewrote an extension to mruby's C API. The converter
is removed: the layer covers its corpus. Released gems that run unmodified on it (and match CRuby): fast_blank,
cgi/escape, puma's HTTP parser, redcarpet, msgpack, ffi, unf_ext, json's parser and generator, yajl-ruby, oj, cbor and
bigdecimal.
Still open: strscan and date (`re_registers`), racc (its Ruby part), bcrypt (`crypt_r`), raindrops (`atomic_ops.h`, the st
table functions), nio4r (`rb_io_t`), and `rb_call_super`.
Two gaps of the runtime that bigdecimal's test leaves out: Integer `+`/`-` with an object that has `coerce` (`1 + BigDecimal`
raises TypeError, where CRuby calls `coerce`), and the NoMethodError text of an extension's class ("for BigDecimal", where
CRuby says "for an instance of BigDecimal"). And one divergence not yet explained: `BigDecimal#sqrt` (`VpSqrt`'s double-seeded
iteration) gives different digits on the two sides for any precision (sqrt(2, 10) also differs); the arithmetic under it
(bignum multiply, divide, shift) matches. A program loads an extension with its own `require` (`CX_FEATURES`); see the README.

#### Native extensions of a closed program (`scripts/mrbbc-cx-ext.rb`)

A closed program's source list leaves a `.so` out (`scripts/mrbbc-gem-sources.rb`; `--report` says, for each, whether an extension
of the layer provides it, and `--cx-exts FILE` writes their names). `scripts/mrbbc-cx-ext.rb` is the build option that links those
extensions: `--build date,bigdecimal,digest,etc,zlib,strscan PROGRAM.rb -o OUT` fetches the pinned gems (`cruby_compat/test/gems.txt`),
compiles their C sources unmodified against the layer, puts the dispatcher of their calls (`gen_send.rb`) and the gems' Ruby parts
before the program (date's `lib/date.rb`, bigdecimal's `lib/bigdecimal.rb` and `util.rb`, digest's `digest.rb`, `sha2.rb`), lowers it
with the extensions' method names as natives, and links the driver whose feature table loads each Init at the program's `require` of
its feature (`require 'date_core'`, `'bigdecimal.so'`, `'digest/md5'` -> `Init_md5`; `CX_FEATURE_MAP` names a feature that is not the
Init's name). `tests/bc2cpp/mrbbc_cx_ext.rb` builds one program with all six and compares it with CRuby. The layer's own tests
(`date_rb`, `bigdecimal_rb`, `digest`, `etc`, `zlib` of `test/run.sh`) take the same route one extension at a time; a test directory may hold
`inline` (the gem's Ruby files to put before the app, relative to the gem root), `natives` (more dynamic-send names: a gem's Ruby part
calls `to_java` in a JRuby-only branch), `features` (`FEATURE INIT` lines for the extension's other features) and `system` (the CRuby
side runs the system's own copy: digest's Init functions are several extensions).
What the layer adds for these: `rb_cIO`'s methods and `rb_obj_is_kind_of(x, rb_cIO)` are no-ops (the host classes are nil), hidden
instance variables of an extension (`rb_ivar_defined(klass, "metadata")`, digest's), `rb_time_new`, mutexes that never contend, stubs of
the transcoding API (`rb_econv_*`, which raise NotImplementedError), and `rb_uid_t`/`rb_gid_t`. Not done: Psych and OpenSSL (the audit
note classifies them); `BigMath.log` and `exp` (they call `Math.lgamma`, which the runtime does not have).

### mrbgem layers

The runtime implements the builtins of every mrbgem of mruby it covers, but a real mruby build has only the gems of its
build config. The lowering can take gems out, so a program sees the builtin methods and classes of its own build:

```sh
build/mrbbc/mrbbc_lower --without-gem=string-ext --without-gem=math program.rite > program.ir   # remove gems
build/mrbbc/mrbbc_lower --gems=print,sprintf program.rite > program.ir                         # only these gems
build/mrbbc/mrbbc_lower --gems=enumerator --list-gems                                         # what a build keeps
```

`--gems=GEM,...` is the build's gem list: those gems and their dependencies (an empty list leaves only the core).
`--without-gem=GEM` takes a gem out, and with it every gem that depends on it (`--without-gem=fiber` also removes
mruby-enumerator, mruby-enum-lazy, mruby-enum-chain and mruby-stringio). Both may be given; the `mruby-` prefix is
optional; an unknown gem is a usage error (exit 2). `--list-gems` prints the gems, a removed one with a leading `-`. With
neither option, or when nothing is removed, the output is the same as before. For bc2cpp,
`BC2CPP_MRBBC_GEMS=gem,...` (set, even empty) and `BC2CPP_MRBBC_WITHOUT_GEMS=gem,...` pass them on.

A removed gem's builtins and classes are gone for the program, as in mruby built without it:

- A call of a method that only removed gems define is NoMethodError ("undefined method 'each_char' for String"). This
  covers a send with a receiver, a self call (`format(...)` without mruby-sprintf, in a method or at the top level), a
  `send`/`public_send` of a literal or dynamic name, and `respond_to?`, which answers false.
- A class that only removed gems define is NameError ("uninitialized constant Math").
- A method that a kept gem or the core also provides along the receiver's ancestors stays (Kernel#puts is both mruby-print's
  and mruby-io's). A program's own definition always wins: reopening `String` to define `swapcase` works without
  mruby-string-ext. Without mruby-math, a program's `module Math` is its own module (with the gem, reopening the core
  module is refused as before); the same holds for the other classes of a removed gem.

The world dump ([mrbbc-world-dump.md](mrbbc-world-dump.md)) stacks a program's world on these layers:
`mrbbc_lower --dump-layer=core|GEM` prints one layer of the table as JSON.

The table of which gem defines what is `tools/mrbbc/mrbbc_gem_layers.inc`. It is mrbbc's own data: this repository
has no mruby submodule, and neither the lowering nor the runtime reads an mruby tree. It was generated by
`tools/mrbbc/gen_gem_layers.rb` from the mruby fork (take-cheeze/mruby at 13a9bc9, the commit its header records; the
fork `mrbbc_builtin_names.inc` also comes from). To follow a newer fork, regenerate it from a checkout, for example the
pinned bc2cpp world's (`tests/bc2cpp/fetch.sh`):

```sh
ruby tools/mrbbc/gen_gem_layers.rb build/bc2cpp/rpg-maker-clone/3rd/mruby > tools/mrbbc/mrbbc_gem_layers.inc
```

It reads each gem's C registrations (`mrb_define_method`, `_class_method`, `_module_function`, `_singleton_method`,
`_method_raw`, `_method_id`, `mrb_define_alias`, with the class each receiver variable was assigned), its mrblib defs, aliases
and attr_* (read with Prism), the classes it defines at the top level, and its mrbgem.rake dependencies. The core (`src/`,
`mrblib/`) is never removed. The builtin classes' ancestors (Integer: Integral, Numeric, Comparable; Array, Hash and Range:
Enumerable; and so on) are listed in the generator. A registration whose receiver it cannot resolve (a function parameter,
`mrb->top_self`) is reported on stderr and left out: such a method is never hidden.

How it works (`tools/mrbbc/mrb_gems.hpp`): for each method name, the lowering resolves every builtin class's lookup (its
instances', and for a class its own singleton chain then Class's or Module's) against the providers that remain. The
receivers that lose the name become a token list (`" String Array Hash. "`: instances of String, the class Hash itself). Each
SEND and SSEND of such a name, and each literal `send`, calls `mrbbc_gem_guard(recv, name, tokens)` first. The guard
returns when the program defines the method for the receiver (its singleton, its class chain, a reopened builtin);
otherwise it walks the receiver's program classes up to the first builtin class (checking builtin modules they include) and
raises NoMethodError when that class is a token. Sites of names no removed gem defines get no guard.

The rest of the layering is static data. The lowering writes two tables into the program's constant data, each a sorted
array of string addresses:
- the removed gems' classes, which `mrbbc_getconst` checks after the program's own classes;
- the program's symbols that have tokens, beside an array of those tokens, which `mrbbc_find_dyn` and `respond_to?` read.

The top-level prologue hands both tables to the runtime in one call, `mrbbc_gem_tables`. The runtime keeps the pointers
and searches the tables by binary search. Nothing is copied, allocated or registered name by name at start. A build that
removes nothing makes no call.

Limits: only builtins listed in the table are layered (a runtime builtin of a name no gem registers stays), the per-gem
membership is the fork's (send is mruby-metaprog's there), and a blockless Enumerator chain that the lowering fuses
(`xs.map.with_index`) is checked by its first call's name only. Checks: `tests/bc2cpp/mrbbc_gem_layers.rb` (fixture
`tests/mrbbc/gem_layers`: a build with every gem, one without mruby-string-ext, mruby-sprintf, mruby-math, mruby-pack, mruby-encoding and
mruby-array-ext (and so mruby-hash-ext), one with
mruby-print only, and a program with its own Math in place of mruby-math's, in the three value layouts under GC stress; the dependency closure of `--list-gems`; and, when
`MRBBC_GEM_LAYERS_MRUBY` names an mruby tree, that the table is what the generator makes of it).

#### The runtime's gem parts

The builtins of some gems are files of their own next to `mrbrt.c`, one file per gem. The file for mruby-NAME is
`mrbrt_gem_NAME.c`, with dashes as underscores:

| part | gem | builtins |
| --- | --- | --- |
| `mrbrt_gem_time.c` | mruby-time | Time |
| `mrbrt_gem_complex.c` | mruby-complex | Complex, Kernel#Complex |
| `mrbrt_gem_sprintf.c` | mruby-sprintf | Kernel#format and sprintf, String#% |
| `mrbrt_gem_random.c` | mruby-random | Random, Kernel#rand and srand, Array#shuffle and sample |
| `mrbrt_gem_pack.c` | mruby-pack | Array#pack, String#unpack and unpack1 |
| `mrbrt_gem_enum_lazy.c` | mruby-enum-lazy | Enumerator::Lazy |
| `mrbrt_gem_string_ext.c` | mruby-string-ext | squeeze(!), codepoints, blockless each_char, tr(!) and tr_s(!) |
| `mrbrt_gem_encoding.c` | mruby-encoding | String#encode and encode! |
| `mrbrt_gem_array_ext.c` | mruby-array-ext | Array#fill |
| `mrbrt_gem_math.c` | mruby-math | Math's one-argument functions |
| `mrbrt_gem_hash_ext.c` | mruby-hash-ext | Hash#transform_values, transform_keys and invert |

A gem gets a part only for code that serves the gem's methods alone. Its other builtins stay in `mrbrt.c` because they
share a dispatcher or a helper with core methods or with another gem: for example `mrbbc_str_one`'s cases,
`mrbbc_send_more`'s, and slice!, which serves both Array (mruby-array-ext) and String (mruby-string-ext). The same holds
for gems that share the runtime's state, like mruby-fiber (the collector traces the fibers' contexts), and for gems
whose code is small or spread across many places, like mruby-struct, which shares its accessors with Data. Those gems
always link in full.

What the parts share (the object types, the value accessors and the prototypes of the functions one part calls in
another) is `mrbrt_internal.h`. There are two ways to build them:

- By default `mrbrt.c` `#include`s each part at one place among the sections its code came from (a part made of several
  places goes in at the last one). The runtime is one object with every function static: every build command
  that compiles `mrbrt.c` alone works.
- With `-DMRBBC_SEPARATE_GEMS=1`, `mrbrt.c` and each part are compiled apart and linked together. A function the parts share
  is `RT_SHARED` (static in one unit; external with hidden visibility when they are apart) and a shared variable
  `RT_STATE`. `mrbrt.c` has weak stand-ins for the functions it calls in a part, and for the entries the lowered code
  calls in one (`mrbbc_format_argv`, `mrbbc_pack`, `mrbbc_math1`, ...), so a build may leave out the part of a gem it
  removes. A predicate answers no (nothing is a Time class or a Lazy). A stand-in whose builtin checks its receiver
  raises the same NoMethodError that check would (`mrbbc_pack` of a value that is not an Array, `str_tr` of one that is
  not a String). `mrbbc_math1` of a receiver that is neither Math nor an object raises its NotImplementedError. The
  others raise NotImplementedError naming the gem. Without the gem, nothing else reaches them: no value of the gem
  exists, its classes are hidden (`mrbbc_gem_tables`), and the guard of each send site of its methods raises
  NoMethodError first. One case differs from the full runtime: a program's own `Math` (the gem's is hidden) without
  `sqrt` gets NoMethodError for `Math.sqrt`, as mruby built without the gem does; the full runtime computed it. eql?,
  Process.clock_gettime and File::Stat#ctime, which reach the runtime through `mrbbc_time_send`, are `mrbrt.c`'s and
  work without mruby-time.

The object cache (`bc2cpp/tools/script_world/mrbbc_runtime_cache.rb`) keys an object by its source and the files that
source `#include`s with quotes, transitively, not by the whole runtime directory. Its `GEM_PARTS` comes from the file
names, so adding a part needs no list entry. `MrbbcRuntimeCache.runtime_objects(cc, flags, removed:)` gives the separate
objects without the parts of the removed gems, and `removed_gems(lower, args)` reads them from `mrbbc_lower --list-gems`.
The script-world builder (`mrbbc_build.rb`) passes `BC2CPP_MRBBC_GEMS` and `BC2CPP_MRBBC_WITHOUT_GEMS` on to the lowering
and links that way. As a result, an edit to one part recompiles that part's object only, and a build without the gem
never compiles or links its part. An edit to `mrbrt.c` or a shared header still recompiles everything. nfcast-rb and the
world dump run any program, so they link every part.

`tests/bc2cpp/mrbbc_gem_layers.rb` links its builds that remove gems from the separate objects and checks each one with
`nm`. The program must have every function of a kept gem's part, and none of a removed gem's: the build without
mruby-string-ext, mruby-sprintf, mruby-math, mruby-pack, mruby-encoding and mruby-array-ext (with it, mruby-hash-ext)
links only the parts of mruby-complex, mruby-random, mruby-enum-lazy and mruby-time, and the build with mruby-print only
links no part. It also checks that each part is named after a gem that `--list-gems` lists.

#### The gems a program can leave out: `--unused-gems`

```sh
build/mrbbc/mrbbc_lower --unused-gems program.rite                          # the gems it can leave out, one per line
build/mrbbc/mrbbc_lower --without-unused-gems program.rite > program.ir     # lowered without them
build/mrbbc/mrbbc_lower --without-unused-gems --list-gems program.rite      # the build that leaves
```

`mrbbc_lower` can work out from the program which gems it never uses (`unused_gems` in `mrb_lower.cpp`). A gem is used
when a name the program can call is one of its methods on a builtin receiver (the same test that decides a send
site's guard), or when the program can name one of its classes. The names it can call are:

- the module's symbols. A dynamic `send` or `respond_to?` already names one of them, since the gem tables of a dynamic
  send take the program's symbols;
- the identifier-like strings of its pools (`send("name")`);
- the operators of its operator instructions (`ADD` is a send of `+`, `GETIDX` of `[]`). These names are not symbols of
  the irep.

The names `mrbrt.c` calls by name itself (`to_s`, `to_str`, `hash`, `eql?`, `===`, `to_proc`, `<=>`, ...) count too, but
only on a core receiver. A gem's own class (Time, Complex, Random) has no instance unless the program names the gem's
class or one of its methods.

Taking those gems out (with the gems that depend on them) hides nothing the program can name. So its lowering emits no
guard, and it runs as it does with every gem. The gems are tried one at a time against what is already out, because two
gems may both provide a name that the program then needs from one of them.

Two cases keep every gem, and `mrbbc_lower` says which on stderr:
- a program that can make a Symbol at run time (an `INTERN`, `to_sym`, `intern`, Marshal) and call a method by one
  (`send`, `method`, `respond_to?`, `const_get`, ...) may name any method;
- an open-world module (`--module`) is one of several loaded into one runtime, and the others may name any gem's
  methods.

For bc2cpp and the script-world builder, `BC2CPP_MRBBC_UNUSED_GEMS=1` turns this on. The lowering
gets `--without-unused-gems`, and `mrbbc_build.rb` links without the parts of the gems it left out: it reads them from
`--without-unused-gems --list-gems` of the program's RITE file.
`tests/bc2cpp/mrbbc_gem_layers.rb` builds its program this way in every layout: the output must be the full build's, the
IR must have no guard, and nm must find none of a removed gem's part. It also checks that a program keeps the gems it
names, and every gem when it sends a Symbol made at run time.

### rpg-maker-clone census

rpg-maker-clone's `ruby scripts/bc2cpp-rpg/mrbbc_rpg_census.rb [--max-refusals N] [--natives] [--refusals] [--require-world]`
lowers its whole closed world with
`mrbbc_lower --report-all` and prints the summary and the refusals grouped by reason; `--max-refusals N` fails above N.
rpg-maker-clone's `bc2cpp-build` job runs it with `--require-world --max-refusals 0`, so a lowering gap its
Ruby reaches fails there.

`to_enum(name = :each, *args)` and `enum_for` of self, without a block and in a program that defines neither, are the
Array of the values the program method yields (`mrbbc_to_enum`: the method is called at once with a collector block, a
Proc whose yield appends its argument, or an Array of several; the Enumerator's `to_a`, as a blockless `each_slice` is
lowered). A builtin method's name raises NotImplementedError. `to_enum(:m, args).each { ... }` and `enum_for` of self, where the
Enumerator is only the receiver of a literal-block or block-value `each` right after it (`enum_each_site`), are the call of `m`
with that block (`mrbbc_enum_each`, the to_enum's arguments kept in a slot of the function): the each yields what `m` yields
and its value is `m`'s return value, as CRuby's Enumerator#each. `to_enum_each.rb` (CRuby's
run) covers it.
`to_enum` and `enum_for` construct the linked Ruby Enumerator when available. Without it, they eagerly collect
the values yielded by a program method into an Array. Calls to the fallback support up to 14 fixed positional
arguments and no block or keywords.

### File, Dir and FileUtils

A send on the constant `File`, `Dir` or `FileUtils` itself (a GETCONST of the name, which the program does not define, or
`::File`'s OCLASS and GETMCNST, right before the call: `host_const_name`) of one of the class methods below is the host's
call `mrbbc_host_const_send` (`host_class_method` lists the names and argument counts; a splat of arguments too). Their
values and errors are CRuby 4.0's:

- no host needed: `File.dirname(path[, level])`, `File.basename(path, suffix)` (`".*"` drops the extension),
  `File.join(*parts)` (separators merged as CRuby's `rb_file_join`, nested Arrays flattened, a recursive one ArgumentError,
  no `to_str`/`to_path` conversion), `File.split`, `File.absolute_path?`, and `File.expand_path` / `File.absolute_path` of
  an absolute path or with an absolute directory (`.`, `..` and repeated separators resolved, a leading `//` kept,
  `~` and `~/` the `HOME` of expand_path; `~user` raises NotImplementedError);
- the libuv runtime (`MRBBC_LIBUV=1`; without it NotImplementedError): a relative `expand_path` (the working directory),
  `File.size`, `size?`, `zero?`, `empty?`, `symlink?`, `delete` and `unlink` (any count; the count), `rename`,
  `symlink(old, new)` (its Errno as CRuby's: `rb_file_s_symlink - (old, new)`, `syserr_fail2_in - new` when new exists), `File::NULL`,
  `chmod(mode, *paths)`, `readlines(path)`; `Dir.pwd`/`getwd`, `entries`, `children` (the directory's order, as CRuby's: sort
  them to compare), `empty?`, `mkdir(path[, mode])`, `rmdir`/`delete`/`unlink`, `mktmpdir(prefix)` without a block (a new
  directory, mode 0700, `PREFIXYYYYMMDD-PID-XXXXXX` in the first writable directory of `TMPDIR`, `TMP`, `TEMP`, `/tmp` and
  `.`, as CRuby's `Dir.tmpdir`; the block form is not lowered), `glob(pattern | patterns)` and
  `Dir[...]` (a GETIDX too); `FileUtils.mkdir_p`/`makedirs`/`mkpath`, `rm_rf`/`rmtree`, `rm_r`, `rm_f`, `rm`/`remove`,
  `touch`, `mkdir` (a path or an Array of them; the list is the value), `mv`/`move` and `cp`/`copy` of one source (into a
  directory destination too; across file systems and of a directory: NotImplementedError), `pwd`.
  `File.stat(path)` and `File.lstat(path)` are a File::Stat (an object of the runtime's class `File::Stat` whose ivars
  `stat_size`, `stat_kind`, `stat_atime`, `stat_mtime` and `stat_ctime` hold what libuv's stat read, `file_stat_of`):
  its `size` (String#size's call), `mtime`, `atime`, `ctime` (Time#ctime's call), `file?`, `directory?` and `symlink?`
  (`mrbbc_stat_send`, lowered for a name the program does not define; another receiver is NoMethodError, a File's
  `mtime` NotImplementedError). The times are local Times with the file system's nanoseconds, so `File.mtime(p) ==
  File.stat(p).mtime`. `File.mtime(path)` and `File.atime(path)` are those Times. `File.utime(atime, mtime, *paths)` (each
  a Time, an Integer, a Float or nil for now; anything else CRuby's `can't convert C into time`, a TypeError) sets them
  through libuv's doubles (whole seconds and the fractions a double holds exactly are CRuby's; a Time's nanoseconds past
  a double's precision are not) and is the count of paths.
  `Dir.glob` is the runtime's own (`glob_walk`, on libuv's scandir and fnmatch(3)): braces expanded first, each component
  matched against the directory's names sorted byte-wise as CRuby 3's sorted glob, a leading dot only by a dot (`.*`
  matches `.` but not `..`), `**/` every visible directory under it without following links, a trailing `/` directories
  only, separators kept as written. No flags or `base:` (keyword arguments stay refused).

An Errno error names CRuby's C function and the path, as CRuby's messages do (`No such file or directory @ rb_file_s_size -
m (Errno::ENOENT)`, `@ apply2files`, `@ dir_s_mkdir`, `@ dir_initialize`, `@ rb_file_s_rename - (a, b)`, ...). A name
CRuby's class does not have either is NoMethodError in CRuby's wording (`File.exists?`, removed in Ruby 3.2: "undefined
method 'exists?' for class File"); one CRuby has and the runtime does not (`Dir.chdir`, `FileUtils.cp_r`, ...)
stays a run-time NotImplementedError. `FileUtils` is a host constant (a module) like `Dir`, with libuv only; `require
"fileutils"` is the closed world's no-op. `File::SEPARATOR`, `ALT_SEPARATOR` (nil) and `PATH_SEPARATOR` need no host;
`File::RDONLY`, `WRONLY`, `RDWR`, `CREAT`, `EXCL`, `TRUNC`, `APPEND`, `NONBLOCK` and `LOCK_SH`/`EX`/`NB`/`UN` are the
host's values (libuv runtime).

A File open on its descriptor (`fd_file_open`: a mode other than `"r"`/`"rb"`, open(2) flags, or permission bits) keeps the
descriptor (ivar `file_fd`, with `file_access` and `file_closed`): `write` (Strings; the byte count), `print`, `puts` go
straight to the file, `read([length])` reads from the descriptor's position (`"r+"`), `flock(op)` (0, or false when
`LOCK_NB` finds the lock held), `fsync` (0), `fileno`, `chmod(mode)` (0), `flush`, `close`, `closed?` and `path`. With a
block, the file is closed when the block returns, breaks or raises (`mrbbc_protect` around the yield; the error is
re-raised), and the block's value is the call's; without a block the File is the value, open until `close` (there is no
finalizer: an unclosed File keeps its descriptor). The writing mode opens the file
(created or truncated) before the block, as CRuby's. `fileno` of a standard stream is its
descriptor; `flock`, `fsync`, `chmod` and `readline` of one raise NotImplementedError. Not lowered: `reopen` (redirecting the process's own streams,
with `File.new` and `IO#dup`), File::Stat's `mode`, `ino`, `dev`, `gid` and `nlink` and a File's own `mtime`/`stat`, and the sockets' `read_nonblock` and `write_nonblock`; UNIXServer is no host constant.
Pipes and line reads of a descriptor are in "Pipes, ENV and system calls" below.
`tests/mrbbc/lower/file_path_methods.rb` and `rterr/file_*` (CRuby's values and errors, without the host) and
`tests/bc2cpp/mrbbc_uv.rb` (`host_fs`, run in a fresh working directory for CRuby and for each layout, which must be empty
afterwards, and the `fs_errors`, CRuby's message and class: `rb_file_s_stat`, `rb_file_s_lstat`, `rb_file_s_mtime`,
`rb_file_s_atime` and utime's `apply2files`) cover them; `rterr/file_stat_unhosted.rb` is File.stat without the host.

### Child processes

The libuv runtime starts child processes (`mrbbc_process_send`, on `mrbbc_uv_child_*` in `mrbrt_uv.c`: `uv_spawn` on libuv's
default loop, which the runtime runs one turn at a time until the child has exited and its pipes are closed). The calls,
with CRuby 4.0's values and errors:

- Kernel's `` ` `` (backticks and `%x()`: the child's stdout as a String), `system` (true for exit 0, false for another exit
  or a signal, nil when the command could not be run; output inherits the host's stdout and stderr) and `spawn` (the pid),
  self calls in a program that defines none of them (`SSEND`, lowered by name; a splat of arguments and keywords too).
  One String with a shell metacharacter, a `=` in its first word, or a first word that is a shell reserved word or special
  built-in (`exit 5`) runs through `/bin/sh -c`, as CRuby's `rb_exec_fillarg` decides; another one is split at spaces and
  tabs and exec'd, and so are several arguments (argv) and `[program, argv0]`. A leading Hash is the child's environment
  (String values set, nil removes), and the keywords `chdir:`, `unsetenv_others:` and system's `exception:` (a command
  that fails or cannot be run raises: RuntimeError "Command failed with exit 1: false", or the Errno). `out:` and `err:`
  take the own stdout or stderr, an IO or any descriptor, a file (a path, `[path]` or `[path, mode]` with mode `"w"`, `"a"` or `"r"`; opened 0644
  before the child starts, and a file that cannot be opened is its Errno, `"No such file or directory - path"`, for system
  too, as CRuby's) and `err: [:child, :out]`; Open3's `capture2` takes `err:` the same way. `in:` takes a file or an IO, and
  `[:out, :err] =>` one target for both. Other options raise NotImplementedError. `exec` (a self call too) takes the same command forms and
  options: the streams are flushed (CRuby drops what `$stdout` still buffers: flush first to have the same output),
  `chdir:` and the redirections are applied and the process becomes the command; the
  at_exit blocks do not run, as CRuby's do not, and a command that cannot be run raises its Errno. A command that cannot be run (no such program) is Errno::ENOENT
  for backticks and spawn ("No such file or directory - nosuchcmd") and nil for system; `$?` is then an exit 127 as
  CRuby's, with pid 0 (libuv reaps the child of a failed exec itself and does not report its pid). stdout and stderr are
  flushed before a child starts.
- `Process.pid`, `Process.wait`/`waitpid` (the pid; `-1` or none: any child spawn started) and `wait2` (`[pid, status]`),
  with flags 0 or `Process::WNOHANG` (nil while the child runs), Errno::ECHILD when there is no such child (a process group
  is NotImplementedError), and `Process.last_status` (`$?`). A child that ends while the loop runs for another keeps its
  status until a wait takes it.
- `Open3.capture2` (`[stdout, status]`), `capture2e` (stdout and stderr through one pipe) and `capture3` (`[stdout, stderr,
  status]`) with `stdin_data:` (the child's input; without it an empty one, as Open3's), `binmode:` and `chdir:`. Open3 is a
  host constant (a module) with libuv only; `require "open3"` is the closed world's no-op. They do not set `$?`, as CRuby's
  (whose Open3 waits in a thread of its own).
- A Process::Status (an instance of `Process::Status`, the class `Process::Status` names, holding the pid and the wait
  status) answers `success?`, `exitstatus`, `exited?`, `signaled?`, `termsig`, `stopped?` (false), `stopsig` (nil),
  `coredump?` (false: libuv does not report it), `pid`, `to_i` (the wait status: the exit code in bits 8..15, or the
  signal), `==` (`other == to_i`, so `$? == 0` after a success), and `inspect`/`to_s` as CRuby's (`pid 12 exit 3`,
  `pid 12 SIGKILL (signal 9)`, inside `#<Process::Status: ...>`). Its queries lower by name on any receiver, as Time's do
  (a NoMethodError at run time for another one); `wait`, `spawn` and `capture*` only on the constants `Process` and `Open3`
  (`host_const_name`), so a Queue's `wait` stays refused.

Without the host each of these raises NotImplementedError and `$?` is nil (`rterr/process_unhosted`,
`rterr/process_status_nil`, `rterr/process_status_other`). Not lowered: `Open3.popen3`/`popen2` and
`Process.detach` (a thread), `Process.kill`, and redirections other than the ones above. `tests/bc2cpp/mrbbc_uv.rb`'s
`children` compares backticks, system, spawn, the waits, `$?` and Open3 with CRuby (deterministic commands: `echo`,
`true`, `false`, `sh -c 'exit 3'`, `kill -9 $$`, a missing command; pids masked), and its `cases` the errors.

**Several processes.** A program can split its work over processes of its own, with the libuv host on a Unix: `fork`, `IO.pipe`
(both below) and Marshal.

- No `rescue` or `ensure` of the parent sees what the block of a `fork` raises in the child. The child runs the `at_exit` blocks
  unless it ends by `exit!`. The waits take a forked child as they take a spawned one; `Process.respond_to?(:fork)` says whether
  the host has it.
- `Marshal.dump(value[, io])` and `Marshal.load(string or io)`: format 4.8, byte for byte CRuby's, of nil, true, false,
  Integers, Floats, Symbols, Strings, Arrays and Hashes (with a default value). An object met twice is one again. They
  need no host. A closed program keeps no table of classes by name, so an object, a Struct, a class, a Regexp or a
  subclass of a core class is NotImplementedError, in a dump and in a load; damaged data is CRuby's ArgumentError or
  TypeError, and data nested deeper than 10,000 is an ArgumentError. A Symbol that a load makes counts as one made at run
  time (the gem rule above). An IO's data comes after what
  `gets` read ahead of it, and goes to an `IO.popen`'s child.

`Marshal`'s calls are lowered on the core's constant (`host_const_name`); a program's own `fork` or `Marshal` wins
(`tests/mrbbc/lower/fork_program_defined.rb`). The receiver is followed back over an argument that branches
(`Marshal.dump([a, b && c])`), as long as no jump from outside lands between. `mrbbc_uv.rb`'s `processes` and `marshal` compare
with CRuby. `scripts/monomir-parallel.rb`, compiled into the translator, is a user of all of it.

`Digest::SHA256.hexdigest(string)` and `.digest(string)` are the runtime's own (`digest_send` in `mrbrt.c`), with no host.
Only these two calls on `Digest::SHA256` as written are lowered (`host_const_name`), and only while the program defines no
`Digest`; a program's own one wins (`tests/mrbbc/lower/digest_program_defined.rb`). There is no `new`, `<<` or `file`.

### Pipes, ENV and system calls

The hosted runtime (libuv and posix) has, with CRuby's values and errors:

- `IO.popen(command[, mode])` with modes `"r"`, `"w"` and `"r+"`, a String, an Array or an environment first, spawn's options,
  and with or without a block; `IO.pipe` and `IO.for_fd(fd[, mode])` (the block may be `&:read`). `pid`, `close_write`,
  `close_read` and `close` (which waits for the child and sets `$?`) work on what they return. Not covered:
  `IO.popen("-")` and the encodings of `IO.pipe`.
- On an IO open on its descriptor: `gets`, `readline`, `each_line`, `eof?`, `getbyte`, `readbyte`, `readpartial` and `<<`.
  Lines are read ahead (ivars `file_buf` and `file_skip`); a write to a File after such a read raises NotImplementedError,
  as the descriptor is then past the line. `$stdin.gets`, `readline` and `eof?` read ahead the same way. Not covered:
  `gets(chomp: true)` and Kernel's `gets`.
- `ENV` is a writable Hash: `ENV[k] = v`, `delete` and the rest change the process's environment, so a child sees them.
  A name or value that is no String is a TypeError.
- `File.readlink`, `fork` and `Process.fork` (with and without a block), and `syscall` (Linux: Integers and Strings; the kernel
  writes into an unfrozen String).

`Interrupt` and `SignalException` can be named in a `rescue`, but nothing raises them: a signal ends a compiled program.

A program that defines one of these names, or a class `IO`, `File` or `Process` of its own, gets its own: the receiver
decides at run time, and a self call binds to the host only when the program has no such method
(`tests/mrbbc/host_io/own_methods.rb`, `reopened.rb`).

### JSON

A program that says `require "json"`, uses it and defines no `JSON` of its own is compiled with
`tests/mrbbc/runtime/json_prelude.rb` before it (`ScriptWorldMrbbcBuild.json?`). The parser and the string quoting are
nfcpoly's (`lib/poly/nfcpoly_json.hpp`), linked as `mrbrt_json.cpp`, which makes the link need the C++ library; the C runtime
reaches it through `mrbrt_json.h`, and a program linked without it raises NotImplementedError. The nfcast-rb host links it too.

`JSON.parse` (`symbolize_names:`, `max_nesting:`), `generate`, `pretty_generate`, `dump`, `load_file`, `to_json` and the error
classes behave as CRuby's; a class's own `to_json` is used. Differences: ParserError's messages are nfcpoly's; a Float is written
as `to_s` writes it (`1.0e+20`) and an empty container as `[]` or `{}`, where CRuby's json changed both between versions;
comments, NaN and Infinity are not parsed, and any other option raises NotImplementedError.

`bundle exec ruby tests/bc2cpp/mrbbc_host_io.rb [NAME...]` compares `tests/mrbbc/host_io/*.rb` with CRuby for both value
layouts on libuv, and on the posix layer with a collection at every allocation.

### Discourse census

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_census.rb [--max-refusals N] [--max-own N] [--refusals] [--require-checkout]
[--only GLOB] [--jobs N] [--names N]` lowers every `lib/**/*.rb` of the pinned Discourse (`worlds/discourse/PIN`) one file at
a time with `mrbbc_lower --report-all`. The checkout is a shallow fetch of the pin, as `scripts/discourse-discover.sh` makes
it, kept in `build/discourse-census/upstream` and reused (no overlay); `DISCOURSE_CHECKOUT` points at another one (such as
the discovery's `source`). Without a checkout and without the network it skips (exit 0), or fails with
`--require-checkout`. Each file is compiled alone by the Ruby emitter (bc2cpp/tools/mrbc_rb, in process, as the other
Discourse tests compile, with `--it-param`: a block's `it` is CRuby 3.4's implicit parameter; `MRBC` names a C mrbc
instead); a file the compiler does not take counts as "not compiled", not as a refusal. There is no native method list (Discourse has no native gems in the closed world), so every call of a method the
file does not define is refused, and the report sorts those by the method's name, first match wins: `mruby core` (a name in
`tests/mrbbc/runtime/mrbbc_builtin_names.inc`, the pinned mruby's methods: a builtin mrbbc lacks, or lacks in that form),
`CRuby core` (a name only `ruby --disable-gems` has, and, with `MRBC`, the `it` block parameter, which mruby's parser makes a
call),
`Discourse` (a `def`, attr_*, alias, `alias_method`, `define_method` or `delegate` of the name somewhere in `lib/` or
`app/`) and `external` (Rails, ActiveSupport and the other gems). mrbbc's own refusals are those that name no method
(opcodes and forms) and the mruby core ones; `--max-own N` fails above N of them, `--max-refusals N` above N in all. A
name is only a name: `name` on a record counts as Module#name, `errors.add` as a CRuby Set's `add`. It is not in CI.

Builtins lowered for the census that no other section lists:

- `dig`, `Array#at`, `Hash#except` and `slice` (and an Array's or a String's `slice` as `[]`), `values_at`
  (these four of a splat too), `!~`, `has_key?` and `member?`, `flatten!` and `compact!`, `intersect?`, `one?` and `all?`
  without a block, `to_hash`, `String#lines`, `ceil`, `Kernel#Array` and `Kernel#sleep` (mrbbc_send_more, mrbbc_kernel_array,
  mrbbc_kernel_sleep), `detect`, `find_all` (an Array of pairs for a Hash) and `transform_keys` with a block (mrbbc_iter), and
  `partition`, `sort_by!`, `max_by`, `min_by` and `each_pair` with a block (mrbbc_blk_misc), and `call` of a splat of
  arguments.
- `drop_while` (with a block, and as an `Enumerator::Lazy` stage), blockless `each_cons(n)`, `slice_when`, `chunk` and
  Kernel `warn` (`enum_discourse_more.rb`, `rterr/each_cons_zero.rb` and `rterr/each_cons_neg.rb`, matching CRuby 4.0).
- `Base64` (`encode64`, `strict_encode64`, `urlsafe_encode64` with optional `padding:`, `decode64`,
  `strict_decode64`, `urlsafe_decode64`) and `SecureRandom` (`random_bytes`, `hex`, `base64`,
  `urlsafe_base64`, `alphanumeric` with optional `chars:`, `uuid`, `random_number`),
  verified by `base64.rb`, `securerandom.rb`, `rterr/base64_invalid.rb` and `rterr/securerandom_negative.rb`.
- `String#grapheme_clusters` (`grapheme_clusters.rb`, via Onigmo `\X` on UTF-8 and single bytes on BINARY/US-ASCII) and
  `Kernel#__dir__` (`kernel_dir.rb`, from the RITE `DBG` file table).

### Discourse boot discovery

`scripts/discourse-discover.sh [--prepare-only|--prepared] [OUTPUT_DIR]` fetches `worlds/discourse/PIN` into an upstream git
object store, exports it with the overlay patches, and runs `config/environment.rb` with CRuby. The default output is
`build/discourse-discovery`; the export at `OUTPUT_DIR/source` is recreated on each invocation. Dependencies live outside
that export. `--prepared` reuses the export and its installed JavaScript assets/bundles; it checks the preparation
recipe stamp against the current pin and overlays. It does not prove the absence of local source edits. The selected interpreter (`RUBY`, default `ruby`) must satisfy the pinned Gemfile (currently `~> 4.0.0`).
For a production discovery run:

```sh
scripts/discourse-discover.sh --prepare-only
# Use the matching Ruby's bundle executable. Keep installation local and the upstream lockfile unchanged.
BUNDLE_GEMFILE="$PWD/build/discourse-discovery/source/Gemfile" \
  BUNDLE_PATH="$PWD/build/discourse-discovery/gems" BUNDLE_FROZEN=true \
  BUNDLE_WITHOUT=development:test /path/to/ruby4/bin/bundle install
RUBY=/path/to/ruby4/bin/ruby scripts/discourse-discover.sh --prepared
```

The wrapper sets production mode, frozen Bundler resolution, an output-local gem directory, and excludes development/test
groups by default; the caller can select these explicitly. Bootsnap is disabled so the compilation trace sees Ruby sources.
`LOAD_PLUGINS` selects the upstream plugin policy. The harness does not provision PostgreSQL, Redis, database contents or
credentials; supply the normal Discourse configuration for a real boot.

`manifest.json` records the pin, overlay hashes, interpreter, selected environment flags, configuration/lockfile/schema-file
hashes, activated gem versions and plugins, compilation order with caller locations, resolved loaded features (including
native libraries), and generated eval source hashes. Recorder dependencies are listed separately. CRuby's `script_compiled`
trace observes require, require_relative, load, autoload and eval without changing require_relative's caller semantics.
Repeated load events remain distinct; repeated requires do not recompile. World, gem and Ruby paths receive logical prefixes.
The root path and external paths remain machine-specific. Manifests are replaced atomically, including on a failed boot,
and the original exception/exit status is preserved. A worker preserves discovery configuration across Bundler re-exec
without exposing harness arguments to the application. `entry_returned` means the entry file returned successfully; it does
not validate subsequent shutdown hooks or worker startup.

This is discovery evidence, not closure: every manifest has `closed_world: false`. Unvisited autoloads, request-dependent
requires, later generated methods, external configuration and the live database schema still need an explicit audit.
A file compilation event does not imply that execution of that file completed. Environment capture is an allowlist,
not a complete configuration snapshot; arbitrary environment values and generated eval source text are not exported.
`ruby tests/mrbbc/discovery/run.rb` checks load order, require-once, autoload, eval, input hashes, repeatability, Bundler-style re-exec and failures
without Discourse dependencies. The generic recorder is also available as `scripts/world-discover.rb --root DIR --output FILE`.
A string evaluated in a class without a name has `receiver_scope`: the names of the class's ancestors and the constants of those
that have none, by which `mrbbc-eval-units.rb manifest` decides what a constant in the string is. Action View names a compiled
template's method after the run (`_app_views_..._erb__HASH_ID`), so its unit (kind `view`) is found without the digits, and an
`alias_method` gives it the run's name; a computed send may call a method that a run-time `alias_method` made, as it may one that
`define_method` made.
A boot alone does not run the code that a request writes as a string (a serializer's attributes) or autoloads, so
`--probe FILE` runs FILE after the entry and records that too; `discourse-discover.sh` passes `worlds/discourse/probe.rb`
(`WORLD_PROBE=` for another one, or empty for none). A generated text that no recorded run made has no compiled unit.

Method-level native coverage is available with `bundle exec ruby tests/bc2cpp/mrbbc_discourse.rb`: 36 cases compare
Git URL normalization, tracking-query filtering and normalized paths from hash-checked snapshots of the pinned
Discourse source against the original files under CRuby. All cases run in three layouts with default/stress GC.
The native route adds block-form `Array#reject`, including receiver mutation, break/return and program overrides;
blockless enumeration and argument forms remain refused. The test supplies explicit query/Set/URI dependency
facades and immutable constant aliases; it does not establish Rails or Discourse boot coverage. The precise
adapter boundaries and provenance are documented in `tests/mrbbc/discourse/README.md`.

`tests/bc2cpp/mrbbc_discourse_email.rb` adds 420 comparisons for the pinned email type guard, ASCII-address
obfuscation, guarded downcasing and alias cleanup. Downcasing checks frozen inputs, non-String guards, controlled
validation rejection and preservation of the original input; Unicode case mappings remain outside its coverage.
Address validity is an explicit test input; MIME parsing, mail delivery and Rails boot are not exercised. The additional primitives are String `rpartition` with a String separator, block-form
Array `map!`, and the `String` class constant for `===`/`is_a?` checks. Core String construction still raises
NotImplementedError. `map!` uses the pinned mruby's cached initial length (including its empty/frozen behavior),
so mutation cases use a pinned-interpreter oracle rather than MRI. Non-ASCII address obfuscation remains outside
the coverage because the runtime indexes String bytes; UTF-8 alias cleanup is covered.

`tests/bc2cpp/mrbbc_discourse_parts.rb` adds 324 comparisons of the pinned email part-selection method with
explicit Mail/decoded-part fixtures. It checks multipart/single-part branches, safe navigation, typed output and
decoding call order. String-pattern `String#[]` supports the method's content-type check and returns a fresh,
unfrozen matched string or nil. MIME parsing, charset decoding and actual mail delivery are outside this test.

`tests/bc2cpp/mrbbc_discourse_auth.rb` covers the pinned AuthenticationResults header parser, service-ID filtering,
results memoization, DMARC severity verdicts and accept/enqueue actions. It compares every field through a
length-prefixed serializer, including nil/empty
distinctions, and adds block-form `Array#filter`, `flat_map` and `filter_map`, argument-form `Array#index`,
and blockless `Array#max` support. Verdict/action memoization is checked after a conflicting parsed result is appended.
It uses explicit Array/configuration facades and reference-expanded regex constants; native regex interpolation and general lexical constant lookup are not
established. Mail handling and Discourse boot remain outside this fixture's scope.

`tests/bc2cpp/mrbbc_rescue.rb` covers method-level rescue (mrb_lower.cpp, the protected region). A method whose catch table is
one `rescue` handler runs its protected range as a function run by `mrbbc_protect`, sharing the frame. A return inside
the region, a fall-through and a jump out are status words the outer function dispatches on. EXCEPT, RESCUE and RAISEIF
use the runtime's recorded error. The test compares four shapes with CRuby (24 cases, 144 checks). An `ensure` and several
handlers take the other modes ("Ensure jumps", "Ensure with rescues", "Several ensures", "Nested rescue"); a jump into the
region other than to its first instruction is refused.

`tests/bc2cpp/mrbbc_discourse_host.rb` compiles the pinned `normalize_host` and `parse_uri`, which rescue Addressable's
`InvalidURIError`, against a deterministic Addressable fixture (19 cases, 114 checks). With it the URL helpers are all
covered, except the overlay's class-variable guard.

`tests/bc2cpp/mrbbc_classvars.rb` covers class variables (GETCV, SETCV, `@@x ||=` and `defined?(@@x)`). A
class variable is a node on the class's list under its `@@` name, and its scope is the class or module the code is written in (`mrbbc_cvar_scope`), whatever `self`
is; the lookup goes up its ancestors, modules included (tests/mrbbc/lower/cvar_lexical.rb). `@@x ||= v`
compiles, as in mruby, to a handler that takes every error around GETCV. `EXCEPT` gives nil for an error class the
runtime has no object for, so that handler works. 6 cases, 36 comparisons. `Hash#to_a` is lowered with run-time dispatch: an Array is its own `to_a`, a Hash gives its `[key, value]` pairs, and any
other receiver raises `NotImplementedError` when reached. So `(1..3).to_a` compiles and fails at run time, not at build time
(tests/bc2cpp/mrbbc_range_slices.rb).

`tests/bc2cpp/mrbbc_lexical_consts.rb` covers unqualified constants read in a class method. The lowerer records each body's
lexical scope ("Outer::Inner") in its walk of the irep tree: a class body runs under its own name, and its methods and blocks
under their creator's. GETCONST then reads the scopes innermost first (`mrbbc_getconst_lex`) and falls back to the top level.
4 cases, 24 comparisons.

`tests/bc2cpp/mrbbc_hash_map.rb` covers `Hash#map` with a block: the runtime maps the `[key, value]` pairs `Hash#each` makes,
then the Array map loop, so the result is an Array of the block's values. 4 cases, 24 comparisons.

The production overlay's class-variable guard (`0002`) compiles: `mrbbc_discourse_production.rb` compiles the whole
patched file, guard included, and its `build_cache_key` matches CRuby's (48 comparisons).

The other production overlay (`0001`, the method profiler off) compiles whole too: `tests/bc2cpp/mrbbc_discourse_profiler.rb`
applies it to the pinned `lib/method_profiler.rb` (vendored in `tests/mrbbc/discourse/upstream`, in `manifest.json`) and
compiles every method of the patched file. The request path it runs (`start`, `stop`, `transfer`, `clear`, the guard the
overlay turns off, the callback registry, and the debugging-only SQL logger, whose `Rails` is a NameError in both) matches
CRuby in three layouts with default/stress GC. It needed of the closed world:
- `Thread.current`: the one thread, whose `[]` and `[]=` are its fiber-locals (Symbol keys; a String is interned).
- `Process.clock_gettime` with `Process::CLOCK_REALTIME`, `CLOCK_MONOTONIC` and `CLOCK_PROCESS_CPUTIME_ID` (a Float of seconds).
- `GC.stat`: a Hash of `count`, `heap_live_slots` and `total_allocated_objects` (the collector's own counts).
  These three are the classes only when the program defines no class of the name.
- Block-form `instance_eval` runs the block with the receiver as self and as its
  argument. Captured locals and nonlocal exits retain their original scope. `instance_exec` does the same with the call's
  arguments (see "class_eval blocks").
- `class_eval`, `module_eval` and `instance_eval` of a String lower to a run-time NotImplementedError (a closed world has no
  eval): the SQL, Redis and HTTP patches a production build never installs compile, and a call stops the program. The test
  checks that natively; the runtime's NotImplementedError is never rescued.
- A send whose receiver is a constant the program never defines, directly or through a chain of sends (`Rails.logger.warn`),
  is lowered as a run-time refusal instead of a compile-time one: the constant's NameError comes first. A constant the
  runtime has (a core class) then refuses with NotImplementedError rather than running a method the lowering lacks.

`tests/bc2cpp/mrbbc_encoding.rb` covers limited encodings: a String carries an encoding tag (`MStr.enc`: UTF-8, ASCII-8BIT or
US-ASCII; every constructor makes UTF-8, since the allocator zeroes the tag). `force_encoding` retags the receiver's bytes
(BINARY and ASCII are aliases, names are case-insensitive, an unknown name is an ArgumentError), and `valid_encoding?` checks
the bytes under the tag. Derived Strings take their receiver's tag (see the derived-string notes below).

`tests/bc2cpp/mrbbc_encoding_objects.rb` adds the `Encoding` class: `String#encoding` gives the object of the string's tag, and the
constants `Encoding::UTF_8`, `ASCII_8BIT`, `BINARY` and `US_ASCII` are those objects (identity comparison). `name` and `to_s` of an Encoding object give its name (`tests/bc2cpp/mrbbc_encoding_names.rb`, 6 probes, 6 comparisons).
`inspect` of an Encoding object is `#<Encoding:NAME>` (BINARY prints as `BINARY (ASCII-8BIT)`, as Ruby 4.0 does). `String#encode` and `encode!`
(one encoding argument, a name or an Encoding object) retag without transcoding, which is exact only when the bytes are valid in
the target: any bytes to the same encoding, ASCII bytes to any of the three. A non-ASCII byte into US-ASCII or BINARY, or a
high byte into UTF-8, raises `Encoding::UndefinedConversionError` (CRuby 4.0.6's text for the cases listed under "Encoding error messages" below), and a non-ASCII byte tagged
US-ASCII raises `Encoding::InvalidByteSequenceError`. These two and `Encoding::CompatibilityError` (below) are builtin classes
with CRuby 4.0.6's hierarchy: each is a subclass of `EncodingError`, which is a `StandardError`. `rescue` matches them by their
own name (`rescue Encoding::UndefinedConversionError`), by `EncodingError` and by `StandardError`, a clause for another class
passes them on, and `rescue Encoding::X => e` with `e.message` works. The scoped names resolve
through `mrbbc_getmcnst`; the runtime still raises them by name (`mrbbc_raise`), and `mrbbc_rescue_class` maps the name to the class
(`tests/bc2cpp/mrbbc_encoding_errors.rb`, 19 probes, 3 layouts, default/stress GC; the probes compare the exact messages below). `String#b` tags its copy BINARY, as CRuby does. `tests/bc2cpp/mrbbc_encoding_encode.rb` compares stdout and exit status
(one program, 6 comparisons). `encode` and `encode!` take the `invalid:` and `undef:` options with `:replace` (nil or absent raises; any other value is an ArgumentError; unknown keys are ignored): an invalid UTF-8 subpart, or a US-ASCII high byte, becomes U+FFFD into UTF-8 and `?` otherwise; an undefined character or byte becomes U+FFFD into UTF-8 and `?` otherwise. `scrub!` is lowered in place. Both are checked by `tests/bc2cpp/mrbbc_encoding_options.rb` (6 comparisons), which runs Discourse's `HttpUserAgentEncoder.ensure_utf8` and compares it with CRuby. The no-option `encode` still raises for a non-ASCII conversion that has no replacement. Derived strings: `dup` and `clone` keep the receiver's tag, and `+` takes the common encoding, or the non-ASCII operand's, and raises `Encoding::CompatibilityError` for two different non-ASCII encodings (`tests/bc2cpp/mrbbc_encoding_derived.rb`, 6 comparisons). Slices (`byteslice`, `[]`), the case mappings, the MatchData substrings and a Hash key snapshot keep the receiver's tag; `reverse`, `center`, `ljust` and `rjust` are lowered and take it too (`tests/bc2cpp/mrbbc_string_builders.rb`). `center`, `ljust` and `rjust` count characters in a UTF-8 result and bytes otherwise, and the pad is cycled by its characters. A non-ASCII pad with an ASCII-only receiver takes the pad's tag, and two different non-ASCII tags raise `Encoding::CompatibilityError`, as CRuby does. A pad with a `to_str` coercion is refused at run time (NotImplementedError); a non-String pad is a TypeError. Symbols keep an encoding as CRuby does: an ASCII-only name is US-ASCII, a non-ASCII name keeps its string's encoding, and a BINARY symbol is a different symbol from the UTF-8 symbol of the same bytes (equality, Hash key and `hash` all tell them apart). `to_sym` of invalid UTF-8, or of a US-ASCII string with a high byte, raises `EncodingError`. Symbol inspect still follows mruby's (the lowering tests compare with it). `Array#join` starts US-ASCII unless the first element is a String (`tests/bc2cpp/mrbbc_symbol_encoding.rb`, 6 comparisons). Symbol's String-like methods take the name's String and give CRuby's result: `name` (frozen, a new String each time where CRuby gives the same one) and `id2name`; the case mappings, interned again; `[]` and `slice`; `<=>`, the Comparable operators and `clamp`; `succ` and `next`; `casecmp` and `casecmp?`, nil against a non-Symbol; and `encoding`. `String#<=>` is CRuby's `rb_str_cmp`, and `String#succ` carries over ASCII alphanumerics only (a non-ASCII letter is a byte here). `Symbol#to_proc` as a value and `Symbol.all_symbols` are still run-time refusals (`tests/bc2cpp/mrbbc_symbol_methods.rb`, 6 comparisons).
10 probes, 6 comparisons over the layouts and GC modes.

`tests/bc2cpp/mrbbc_discourse_site.rb` compiles `normalize_site_path` (with `parse_uri` as a fixture and ActiveSupport
predicates replaced by named helpers) and `Email.site_title` against the complete pinned CRuby snapshots: 34 cases,
204 comparisons. The references pin UTF-8, since the locale changes how CRuby reads ARGV; see
`tests/mrbbc/discourse/README.md`.

`tests/bc2cpp/mrbbc_discourse_numeric.rb` and `tests/bc2cpp/mrbbc_discourse_text.rb` compile four more pinned files whole and
unchanged, with no method extracted or adapted: `lib/color_math.rb`, `lib/base62.rb` and `lib/gaps.rb` (129 cases, 774
comparisons) and `lib/text_cleaner.rb` (112 cases, 672 comparisons, with a `SiteSetting` configuration fixture, plus 3
native checks of the case-mapping boundary). Both compare typed, length-prefixed output with CRuby on the same files in three
layouts with default/stress GC. They needed:
- Blockless `Array#minmax`: `[min, max]` by the blockless `min`'s and `max`'s comparisons (`tests/mrbbc/lower/ary_minmax.rb`).
- `s.each_char.with_index.to_h` (and `each_char.each_with_index.to_h`): the blockless `each_char` is accepted when the next two
  instructions are that blockless `with_index`/`each_with_index` and `to_h` on its register, with no jump landing between;
  the three give the Hash of each character and its index (`char_index_sites`; `each_char_with_index_to_h.rb`). Any other
  use of a blockless `with_index` or `each_char` is still refused.
- `Regexp::IGNORECASE`, `EXTENDED` and `MULTILINE` (1, 2, 4), the option bits `Regexp.new` reads (`regexp_option_consts.rb`).
  The other Onigmo option constants are not provided.
- The case mappings with CRuby's options (`downcase(:turkic)`, `upcase(:ascii)`, `downcase(:fold)`, `capitalize(:turkic,
  :lithuanian)`, the bang forms; `mrbbc_str_case_opts`). Options are checked with CRuby's messages before a bang form's
  FrozenError. `:ascii`, or a receiver that is not UTF-8, maps ASCII letters only. Otherwise the receiver must be valid UTF-8
  ("input string invalid"), ASCII letters map with `:turkic`'s dotted/dotless I, U+0130 and U+0131 map as CRuby maps them,
  characters of caseless blocks (checked against CRuby 4.0.6 for every option) are unchanged, and any other non-ASCII
  character raises NotImplementedError rather than being left unmapped (`str_case_options.rb`, `rterr/str_case_option_*`).
  The case mappings without an option stay ASCII-only, as the pinned mruby's are, so TextCleaner's inputs change case only
  in ASCII letters and in U+0130/U+0131.
Unicode case mapping in general and Enumerators remain outside. Of the Rails-dependent files, `ImageSizer`, `Slug`,
`Enum` (a subclass of Hash), `NotificationLevels` and `TrustLevel` are compiled whole by `tests/bc2cpp/mrbbc_discourse_rails.rb`
with an ActiveSupport stand-in (see `tests/mrbbc/discourse/README.md`). An instance of a program's subclass of Hash is a Hash
value carrying its class (`MHash.cls`), so Hash's builtins apply and the subclass's methods take precedence.
30 of the site-setting validators (`lib/validators`), two of them with `it` blocks, are compiled whole by `tests/bc2cpp/mrbbc_discourse_validators.rb`.
`TopMenu`, `ThemeMetadata`, `Acl::Permissions`, `Onebox::DomainChecker`, `MarkdownEndpoint::EmojiConverter` and
`TruncateLogsFormatter` are compiled whole by `tests/bc2cpp/mrbbc_discourse_services.rb`, and 26 files of `JsonApiKit`
(the `Name` kinds and the `VersionChange` declarations and converters) by `tests/bc2cpp/mrbbc_discourse_json_api_kit.rb`.
`Wizard::Field`, `NavigationDestination`, `DiscourseEvent` and seven more small files are compiled whole by
`tests/bc2cpp/mrbbc_discourse_app.rb`, and `ThemeSettingsManager` with eight of its setting types by
`tests/bc2cpp/mrbbc_discourse_theme_settings.rb`. 20 more `JsonApiKit` files (the error classes, request parameter names and
fieldsets, anchoring and URLs) are compiled whole by `tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb`, and twelve more small files (`DiskSpace`, two
middlewares, `EnsureMagic` and others) by `tests/bc2cpp/mrbbc_discourse_app_more.rb`. 26 more (the `JsonApiKit` request
contracts and inputs, `VaryMiddleware`, `DiscourseLograge` and other small files) are compiled whole by
`tests/bc2cpp/mrbbc_discourse_site_more.rb`; for them a Symbol block (`reject(&:blank?)`) finds the program's methods on
core values. Four more (the rate-limiter `Stack`, `EmailAddressValidator`, `DependencyGraph` and `ApiVersion`, which includes
`Comparable`) are compiled whole by `tests/bc2cpp/mrbbc_discourse_rt.rb`, against the real `tsort` and `date` in the reference.

`tests/bc2cpp/mrbbc_discourse_production.rb` compiles the anonymous cache key builder with `worlds/discourse/overlay/0002`
applied, the form a production discovery build runs. It compares the extracted static builder with CRuby's eval-generated
upstream builder: 8 cases, 48 comparisons. The patched class-variable guard is compiled too (see above); see `tests/mrbbc/discourse/README.md`.

`tests/bc2cpp/mrbbc_discourse_referrer.rb` adds 234 comparisons of referrer assembly/query filtering and the
2,000-byte UTF-8 boundary. Parsed URIs and normalized hosts are explicit fixtures; Addressable, punycode and host
normalization are outside this test. Native `String#scrub` removes incomplete UTF-8 suffixes after byte slicing.
`tests/bc2cpp/mrbbc_scrub.rb` compares default/nil and String replacement forms with CRuby across all layouts and
GC modes, including malformed sequences and validation/error paths. Strings are interpreted as UTF-8 bytes;
encoding tags, block/bang forms and `to_str` coercion are not implemented.

### Optional libuv host runtime

For language-independent boxed argument frames and explicit typed integer exports, see
[`pathb-call.md`](pathb-call.md). That interface does not depend on the hosted adapter below.

The standalone runtime also has an optional hosted build, enabled with `MRBBC_LIBUV=1`. It lowers `ARGV`, `$0`/
`$PROGRAM_NAME`, `$stdin`/`$stdout`/`$stderr` (and `STDIN`/`STDOUT`/`STDERR`), standard-stream `read` without a length,
standard-stream `write(string)`, `File.read(path)`, `File.write(path, string)`, `File.exist?`, `File.file?`,
`File.directory?`, `File.executable?` and `Dir.exist?`, and the File, Dir and FileUtils calls of "File, Dir and
FileUtils" above. Reads and writes preserve binary bytes. `ARGV` is one shared,
mutable, rooted array; custom embedding drivers supply the borrowed process arguments with `mrbbc_set_args` before
`mrbbc_run`. `ARGV` and the program-name globals do not require libuv.

The standard streams do not require it either for output: `$stdout`/`$stderr` (and `STDOUT`/`STDERR`) are IO objects
whose `puts` (Kernel#puts's lines, any count of arguments), `print` and `write` (each argument's `to_s`; `write` gives the
byte count), `<<` (gives the stream) and `flush` (gives the stream) go through stdio, or through libuv in the hosted build;
a splat of the arguments (`@io.write(*args)`) is lowered too (`mrbbc_host_send`, whose argument vector holds the receiver
first). Only `$stdin.read` needs the host. The program may assign `$stdin`, `$stdout` and `$stderr` (`SETGV`): the global
then reads as the value it set, any value, while `STDOUT` and `STDERR` stay the streams. rpg-maker-clone's
`RGSS::ErrorReport.install` does `$stderr = Tee.new($stderr)`, a class of its own with `write`, `print`, `puts`, `<<` and
`flush` that records the lines and forwards them; `$stderr.puts` is then the Tee's (a program method found first, the
stream's builtin otherwise). Kernel#puts and print write `$stdout`, as mruby's do: once the program has set `$stdout` to
another value, they call its `puts` or `print` (`stdout_redirect`; a program method, so the unwind check follows them).
A self call of `puts` or `print` in a program that defines the name on some class (the Tee's) finds self's method of the
name when it has one (`mrbbc_find_any`) and is Kernel's otherwise. `stdio_tee.rb` covers these.

For example, compile the unchanged state library with an entry that consumes process arguments and binary stdin,
writes records to the file named by its first argument, copies them to stdout, and reports checks on stderr:

```sh
# Install libuv's development files and pkg-config (Ubuntu: libuv1-dev pkg-config).
mkdir -p build/driver-state-io
OUT_DIR=build/driver-state-io OUT_SYMBOL=state \
  bundle exec ruby bc2cpp/tools/bc2cpp/bc2cpp.rb \
  scripts/nfcxx-state.rb tests/mrbbc/nfcxx/state_io_entry.rb > build/driver-state-io/state.ir
bundle exec ruby scripts/pathb-qbe-emit.rb build/driver-state-io/state.ir > build/driver-state-io/state.ssa
scripts/mrbbc-codegen build/driver-state-io/state.ssa > build/driver-state-io/state.s
cc -std=c99 -DMRBBC_VALUE=8 -DMRBBC_LIBUV=1 build/driver-state-io/state.s \
  tests/mrbbc/runtime/mrbrt.c tests/mrbbc/runtime/mrbrt_uv.c tests/mrbbc/runtime/uv_driver.c \
  $(pkg-config --cflags --libs libuv) -o build/driver-state-io/state
printf 'input\000bytes' | build/driver-state-io/state build/driver-state-io/records . example
```

`uv_driver.c` lets the program own stdout; the test driver `driver.c` instead prints its final expression. The adapter uses
libuv's synchronous filesystem API (NULL callbacks), cleans every request, handles partial writes and closes files it
opens on success or I/O failure. Standard descriptors are borrowed and never closed by the adapter. No callback or
event loop retains a Ruby value. OS failures raise an `Errno::NAME` error with libuv's platform message; messages need
not match mruby's libc formatting. The existing runtime error path still terminates the process rather than rescuing.

libuv is one backend of the host layer, and can be replaced. `MRBBC_HOST_IO=1` (older name `MRBBC_LIBUV=1`) sends the
calls above to the `mrbbc_uv_*` functions of `mrbrt_uv.h`; link `mrbrt_uv.c`, `mrbrt_posix.c`, or your own C file together
with `mrbrt_host_default.c`, whose weak definitions fail with `ENOSYS` for whatever yours leaves out. The build scripts
take `MRBBC_HOST_BACKEND=libuv|posix|path/to/backend.c`. A backend still needs `<fcntl.h>`'s `O_*` constants and
negative `errno` codes.

The libuv dependency is optional: ordinary runtime builds and embedded targets need neither its headers nor its library;
host calls there fail explicitly with `NotImplementedError`. Length/offset/keyword forms, File/IO handle construction,
custom String/path coercion, environment access, process spawning, dynamic requires, and the special globals remain
unsupported (the program's own globals are lowered). This is a host I/O foundation, not full CLI compilation or asynchronous Ruby I/O.

`bundle exec ruby tests/bc2cpp/mrbbc_uv.rb` compares the actual state-library scenario and stream operations against Ruby
in byte mode, for all three layouts with GC stress; it also checks I/O errors and refusal without the optional adapter.

### Native driver tokenizer method world

`bundle exec ruby tests/bc2cpp/run_worlds.rb nfcxx_driver_tokens` runs the unchanged
`split_response_text` from `scripts/response-file.rb` and `split_wp_fields` from `scripts/driver-options.rb` as
native methods. Prism extracts the exact definitions and response-tokenizer constants from this checkout; the
same generated source is the CRuby oracle. The complete response fixture-file contents plus quoting, comma,
whitespace, UTF-8, NUL and all-byte inputs give 33 cases and 198 comparisons across layouts 8/4/16 with
normal/stress GC. The native world is mandatory in `worlds-mrbbc.list`; failures cannot become skips.

This adds `String#b` as a fresh unfrozen byte copy and block-form `String#each_byte`, including live receiver
mutation, symbol blocks, original-receiver return, break and nonlocal return. The byte primitive suite also checks
copy identity/freeze state, invalid blocks/receivers, and refused arities/blockless enumeration. Native strings
have encoding tags (see the limited encodings above); `b` supplies byte-copy semantics for these tokenizers, not general encoding support.
This is method-level migration; recursive response-file expansion, file I/O/rescue behavior, Struct-based option
state and the complete driver CLIs remain outside this world. The existing C++ response/option worlds remain.

### Compiled driver state-record CLI

The state-record writer has a standalone executable build. The Ruby loader (`scripts/nfcxx-state-records.rb`)
and the compiled build share `scripts/nfcxx-state-records-main.rb`; its dependency, `nfcxx-state.rb`, is supplied
explicitly at compile time. No dynamic require or source rewriting is needed.

```sh
scripts/setup-mrbbc.sh
bundle exec ruby scripts/setup-mrbbc-scripts.rb
scripts/nfcxx-state-records inputs a.cpp b.cpp $'\x1e' > state.bin
NFCXX_STATE_RECORDS_BACKEND=mrbbc bash tests/driver-state-records/run.sh
bundle exec ruby tests/bc2cpp/mrbbc_scripts.rb
```

This needs the same Onigmo submodule and libuv development package as the hosted runtime above. The setup command
prints the installed executable, defaults to `build/mrbbc-scripts`, and accepts another output directory as its sole
argument. `MRBBC_VALUE=8|4|16`, `QBE`, `BC2CPP_MRBBC_LOWER`, `CC` and `RT_CFLAGS` select build settings. It installs by
rename only after a successful build, preserving an existing executable if any stage fails.

The launcher `scripts/nfcxx-state-records` prefers the installed executable when fresh and otherwise runs the Ruby
loader. `NFCXX_STATE_RECORDS_BACKEND=ruby` forces Ruby; `mrbbc` requires a fresh compiled executable and fails with
a rebuild instruction if it is absent or stale (its stamp; see "Staleness: the stamp" below). The `.rb` entry continues to run directly under Ruby.
This migrates the state-record helper; the full driver and IR optimizer still run through their existing routes.

For a reproducible C++ backend comparison, use a prebuilt full mruby fork runtime and its world:

```sh
BC2CPP_WORLD_ROOT=/path/to/rpg-maker-clone \
BC2CPP_MRUBY_FULL=/path/to/mruby/build/host \
MRBC=/path/to/mruby/build/host/bin/mrbc \
  bundle exec ruby tests/bc2cpp/mrbbc_scripts.rb --compare-cpp
```

The check compares stdout bytes, stderr and status with CRuby for empty/repeated groups, omitted final separators,
empty values, newlines, non-UTF-8 bytes and a larger argument list. All three mrbbc layouts run under GC stress;
the default layout also runs with the release runtime. The C++ comparison requires all five `NfcxxState` methods
to translate successfully and registers them over the same class bytecode. Its CLI entry remains mruby bytecode,
while mrbbc lowers both the class and CLI entry to native code. C++ therefore retains libmruby and dynamic builtin
dispatch; it is not a VM-free executable comparison.

The command reports generation/link time (with prerequisite runtimes/tools already built), executable size and
mean process runtime across 20 invocations. These small CLI timings include process startup and should not be
read as optimizer throughput measurements. The CRuby size column is its entry source size, not interpreter size.

### Compiled HIP option filter

The `-I`/`-D`/`-U` filter used by the HIP emission helper has a second native CLI target:

```sh
bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfcxx-emit-hip
scripts/nfcxx-emit-hip plan -O2 '-I/include path' -DVALUE=1 -UOLD > hip-options.bin
NFCXX_EMIT_HIP_BACKEND=mrbbc bash tests/driver-emithip/run.sh
bundle exec ruby tests/bc2cpp/mrbbc_hip.rb
```

`nfcxx-emit-hip-core.rb` holds the shared byte-based filter; the original `NfcxxEmitHip.hip_options` API delegates
to it and still returns binary strings under Ruby. The native entry supplies the same class and runs its CLI method.
It writes each selected argument followed by NUL, preserves order, and reports usage errors on stderr with status 2.
The native entry uses `uv_driver.c` with `MRBBC_RETURN_STATUS` to return the script's final Integer as its process
status; the default driver behavior used by existing programs still ignores the final expression.

`scripts/nfcxx-emit-hip` uses the installed executable when fresh, with the same freshness checks and Ruby fallback
as the state-record launcher. `NFCXX_EMIT_HIP_BACKEND=auto|mrbbc|ruby` selects the route. The test checks stdout,
stderr and status against Ruby for valid and invalid calls, binary/newline arguments, empty options and larger lists,
in all three value layouts with and without GC stress. It also reports build time, executable size and CLI runtime.

### Byte-oriented String character iteration

String#each_char with an explicit block yields fresh one-byte Strings and returns the receiver, matching the
pinned mruby build without UTF-8 mode (`"aéb".each_char { }` runs its block four times, CRuby three). It supports
binary bytes, frozen receivers, live receiver growth/shrinkage, block next/break/method return, and user-method
overrides. Extra arguments are refused, and so is `chars` with a block.
The iterator roots its receiver, closure and yielded String while the block allocates.

A blockless `each_char` is an Enumerator. Its `to_a`, `first` and `with_index` give whole UTF-8 characters, as `chars`
does (`"aéb".each_char.to_a.size` and `"aéb".chars.size` are 3, the `é` one two-byte String); a block run through it
still gets bytes (`each_char.map { }` runs four times), and its `size` is nil (CRuby: 3). `reverse` keeps a
character's bytes together too. The per-byte block is the chained call's only (`s.each_char.map { }`, `select`, `all?`):
an Enumerator kept in a local (`e = s.each_char`) stays one, its blocks get whole characters and `next`, `peek` and `rewind`
run on it (enum_kept_then_block.rb). `each_byte` and `bytes` are CRuby's. `size`, `length` and `[]` count bytes (see
"Deviations": "Strings are bytes"). On ASCII and on binary (non-UTF-8) input an unmutated receiver gives CRuby's results.

`tests/bc2cpp/mrbbc_each_char.rb` compares 90 unchanged binary inputs and the SSA `all_digits?` method with CRuby
(ASCII-8BIT input) in all layouts with normal/stress GC, plus wrong-block/receiver and refusal cases. Mutation
semantics use the pinned interpreter's `iter_each_char.want`: pinned mruby reads live length, whereas CRuby snapshots
length during iteration. The backend fixture checks this difference under GC stress in all layouts. The mandatory
SSA parser world also calls the unchanged digit predicate for every flattened atom.

### Native SSA block queries and Array drop/select

The mandatory `pathb_ssa_blocks` world compiles the unchanged `SsaFn#phis_of` and `#terminator` methods from
`scripts/pathb-ssa-structurize.rb`. A small synthetic constructor supplies block storage; this is method coverage,
not native compilation of `SsaFn#initialize`. The 73 inputs include empty blocks, phi/let mixtures, nested non-phi
forms, branch/return/switch terminators and 64 generated statement sequences (438 comparisons across all layouts
with normal/stress GC). It also checks Array#drop on the parsed statement lists.

Array#drop with one Integer/Float count returns a fresh shallow array, including frozen receivers, zero/past-end
counts and large positive bounds. Negative counts raise ArgumentError; the minimum signed-64 count raises
RangeError as pinned mruby does. Custom to_int coercion and block/other arity forms remain refused.
Array#select with an explicit block uses the existing filter iterator, preserving truthy/nil/false decisions,
block control flow and user-method overrides. Backend fixtures cover copy identity, frozen state, float counts,
empty selections, overrides and block next/break under GC stress in all layouts. Runtime-error fixtures check
negative/minimum/wrong-type drop counts, unsupported coercion and invalid select blocks.

### Uncaught exception class raises

`Exception`, `StandardError` and `RuntimeError` are available for class inheritance/reflection. Uncaught
`raise`/`fail` of these classes or user subclasses supports the default protocol with a String/nil message or no
message, preserving nested class names and empty-message output. The collector roots builtin exception classes
and traces user superclass chains. `tests/bc2cpp/mrbbc_exceptions.rb` checks class messages, nested/inherited classes
and refusal cases in all layouts with normal/stress GC; its nine positive message expectations were verified
against the pinned interpreter.

Exceptions with the default initializer can be constructed with no message, a
String, or nil. Specialized NameError and SystemCallError initializers and
non-String message conversions remain unsupported. Class raises still refuse
custom construction and formatting hooks.

### Native SSA type-zero helpers

The mandatory `pathb_ssa_types` world compiles the unchanged `strip_const` and `zero_of` helpers with the
SSA tokenizer/parser and `INT_TYPES` source declaration from `scripts/pathb-ssa-structurize.rb`. It compares
stripped types, emitted zero forms, stdout before an error, exit status and uncaught `Refused` messages with
CRuby: 74 cases / 444 comparisons across layouts 4/8/16 with normal and stress GC.

Coverage includes every source-listed scalar with zero, one and two const wrappers, pointers to scalar/const/
aggregate/pointer types, 64-level const recursion, unsupported void/aggregate/array/function/vector/unknown
forms and malformed type shapes. Batched inputs check repeated calls and partial output before refusal. This
extends native coverage of the actual type helpers without changing their type rules or runtime behavior.
`SsaFn` construction, graph algorithms, structuring passes and the full CLI remain future work; the function
constructor still needs Array uniq/concat support.

### Native SSA parser and malformed-input errors

The mandatory `pathb_ssa_parser` world compiles the unchanged `parse_tokens`, `head`, `show`, `atoms`,
`value_name?` and `all_digits?` methods together with the tokenizer from `scripts/pathb-ssa-structurize.rb`. It compares tree
serialization, flattened atoms, value-name predicates and form heads for 158 binary inputs (138 valid and 20 malformed), including three
real IR files and 64 generated nested trees. All three value layouts run with normal and stress GC (948 comparisons).
Length-prefixed head/atom output avoids differences in CRuby and mruby binary-string inspection.

The native world defines `BadSSA < StandardError` and compares unbalanced-parenthesis exit status and exception
message with CRuby, without filtering malformed input.

### Native SSA tokenizer and integer Range slices

`bundle exec ruby tests/bc2cpp/run_worlds.rb pathb_ssa_tokenizer` compiles the unchanged
`space_char?`, `quoted_end` and `tokenize` bodies from `scripts/pathb-ssa-structurize.rb`. Its 84 binary-input cases
include three real IR files, sigil/quoted names, whitespace, malformed quotes, UTF-8/NUL/all-byte data and seeded
random bytes (504 comparisons across layouts 8/4/16 with normal/stress GC). Token boundaries and token bytes are
compared with CRuby through length-prefixed output. This establishes the full tokenizer method, not the SSA parser,
structuring passes or complete command-line tool.

Integer/nil Range literals have traced endpoints in all value layouts. String/Array `[]` supports inclusive,
exclusive, negative, beginless and endless ranges, returning fresh slices or nil past the start boundary. Strings
use byte offsets. The dedicated Range suite checks 4,638 slice/metadata/error/refusal cases, copy/frozen state,
shallow Array copies, hash-key equality, integer membership and boxed endpoint lifetime after the factory returns.
`begin`, `end`, `exclude_end?`, structural equality, inspection and Range type reflection are supported.

`range_values.want` records pinned-mruby behavior where CRuby differs: literal frozen state, unbounded inspection
and integer-limit slicing/membership. Oversized positive bounds clamp before inclusive-end arithmetic; the
minimum signed-64 slice endpoint raises RangeError, matching the pinned conversion. Non-integer bounds,
Range.new/subclassing, enumeration and the broader Range API remain outside this increment.

### Native SSA quoted-string scanner

`bundle exec ruby tests/bc2cpp/run_worlds.rb pathb_quote_scan` compiles the unchanged `quoted_end`
method extracted from `scripts/pathb-ssa-structurize.rb`. The 336 cases give 2,016 comparisons across all value
layouts with normal/stress GC: empty/unterminated strings, escaped quotes/backslashes, escaped newline rejection,
sigil prefixes, offsets, NUL/all-byte inputs and deterministic malformed byte strings. Inputs are binary, as the
SSA file reader's byte-string contract requires. This is scanner-method coverage; the complete structurizer,
Range indexing, SSA parsing and structuring passes remain outside this native world.

mrbc emits `RETURN_BLK` for an explicit method return inside a loop. The pinned VM's
[`OP_RETURN_BLK`](https://github.com/mruby/mruby/blob/831da26b9021de0369d17b71b5667e2941a1a32d/src/vm.c#L2761)
uses normal return for strict method procs. Native method ireps do the same, without setting the pending
nonlocal-block-return flag. `method_loop_return.rb` checks while/until/nested loops, recursive methods, instance
and singleton methods, nil/false/zero returns, and continued execution in callers/blocks. Block ireps retain their
existing home-return behavior; class/main `RETURN_BLK` contexts remain refused.
### Native SSA dominators

`bundle exec ruby tests/bc2cpp/run_worlds.rb pathb_ssa_dominators` compiles the unchanged `dominators` and
`dominates?` methods from `scripts/pathb-ssa-structurize.rb` (Cooper, Harvey and Kennedy's iteration, with the
`Hash.new { |h, k| h[k] = [] }` predecessor table). A driver reads a graph from stdin as comma-separated directives (`root`,
`edge`, `query`), gives `dominators` a callable object as its successor function, and prints the immediate dominators and
the `dominates?` answers. The 79 cases are 19 hand-written graphs (an empty graph, a chain, a diamond, natural and
irreducible loops, self loops, duplicate edges, negative and large node ids, unreachable nodes and predecessors, a root
missing from the edges, blank input, and three malformed inputs) plus 60 seeded random graphs of 1 to 9 nodes. Each case
runs on all three value layouts with normal and stress GC and must match CRuby's stdout and exit status (474 comparisons).
Uncaught errors are compared by their message and status; the receiver of a NoMethodError is not compared, since CRuby
says "for nil" and the pinned mruby "for NilClass".

The world needed five primitives, each added narrowly:

- `Array#reverse` (a new Array). `String#reverse` is lowered too (see the derived-string notes).
- `Array#reverse_each` and `Array#each_with_index` with a block. Each yields the elements live and returns the receiver,
  as mruby's versions do (the pinned mruby's reverse_each reads the same Array, so an index past a shrunk end is nil).
- `Hash#key?`.
- `Hash.new { }`, and a missing key of such a Hash yields the hash and the key to the block, whose value is the `[]`
  result. The default proc is stored in the hash and marked with it. `Hash` is a core constant; `Hash.new` without a
  block (a default value or capacity) remains refused at run time.

A default proc outlives the call that makes it, but a block is a closure of the frame that made it: a block that reads or
writes its creator's locals makes that frame a heap frame (mrbbc_block), so the default proc keeps reading and writing
them after the call returns. `Hash.new` takes any block the lowering can make a closure of (`lower/hash_default_upvar.rb`).
A block that is not a Hash default is reported as `refused: SENDB of method 'new' with a block is not lowered yet`.

The value programs `lower/array_reverse*.rb`, `lower/array_each_with_index.rb`, `lower/hash_key.rb` and
`lower/hash_default*.rb` check the primitives against the pinned mruby, and `rterr/hash_default_raise.rb` and
`rterr/array_key.rb` check the errors.

### Installed sanitizer CLI

`ruby scripts/setup-mrbbc-scripts.rb --script=nfcxx-sanitize` builds
`build/mrbbc-scripts/nfcxx-sanitize` from the shared `nfcxx-sanitize-core.rb` validator and its native CLI entry.
`scripts/nfcxx-sanitize` selects a fresh installed executable and otherwise runs the Ruby entry during bootstrap.
`NFCXX_SANITIZE_BACKEND=auto|ruby|mrbbc` selects the backend; forced mrbbc reports an error for a missing or stale
binary. A change to any input of its build (validator, entry, the compiler files the build loads, emitter, runtime, QBE)
invalidates the installed executable.

The Ruby library/CLI API remains in `nfcxx-sanitize.rb`, which requires the unchanged validator body from its core
file. The native CLI preserves stdout/stderr and statuses 0 (accepted), 2 (unsupported sanitizer/host combination),
and 1 (usage error). `tests/driver-sanitize/run.sh` compares both backend modes with the original Bash validation;
`tests/bc2cpp/mrbbc_sanitize_launcher.rb` checks installed status/diagnostic parity and isolated bootstrap,
selection and freshness behavior. The 43-case sanitizer world compares the shared native entry with the Ruby CLI.
Sanitizer option tokens are text; the native world's existing malformed-UTF-8 boundary remains unchanged.

### The driver runs the compiled helpers

`./nfcxx` uses the three executables above when they are built and fresh, through `scripts/nfcxx-mrbbc.rb`:

- `-fsanitize=` validation (`NfcxxSetup.sanitize_message` in `scripts/nfcxx-setup.rb`) runs `nfcxx-sanitize check`;
- the `--emit-hip` route's option filter (`NfcxxBody.hip_options`) runs `nfcxx-emit-hip plan`;
- the state records the body hands to the modules planner and the eccp planner (`NfcxxBody.state_records`) come from
  `nfcxx-state-records`.

Planner subprocesses the body would start as `ruby scripts/X.rb` run the registered helper instead (`NfcxxBody#script_cmd`,
same argv, stdin, output and status):

- `nfcxx-early-exit` (`NFCXX_EARLY_EXIT_BACKEND`): `scripts/nfcxx-early-exit.rb` compiled unchanged, the `pre` and `post`
  checks of `early_pre`/`post_early` (world `nfcxx_early_exit_mrbbc`);
- `nfcxx-link` (`NFCXX_LINK_BACKEND`): `nfcxx-link-core.rb` + `nfcxx-link-main.rb`, the `records-rm` and `compile-clean`
  steps (world `nfcxx_link`, `tests/bc2cpp/mrbbc_fixture_world.rb`: each case in a fresh directory, the files left compared
  too). Its rm -rf step is not named `rm_rf`: a program method of that name takes `FileUtils.rm_rf` from the host (the
  host-constant send is lowered only for names the program does not define).
- `scripts/nfcxx-cache-check.rb` stays Ruby: it needs `ENV` (no host object), `Digest::SHA256`, `Find`, `File.realpath`,
  `Regexp.last_match`, `StringIO#string`, `STDOUT.dup`/`reopen` and Open3's `err:` option, none of which the runtime has.

Otherwise the driver does the same work in-process, so a checkout that never built them is unchanged. It does
not go through the bash launchers, whose fallback would start a second Ruby. Freshness is decided by each helper's stamp
(below); the launchers apply the same rule through `scripts/nfcxx-mrbbc-fresh.sh`. `NFCXX_SANITIZE_BACKEND`, `NFCXX_EMIT_HIP_BACKEND` and
`NFCXX_STATE_RECORDS_BACKEND` apply to the driver as to the launchers: `ruby` keeps the in-process code, and `mrbbc` refuses
(status 1) when the executable is missing or stale. If the state records cannot go through argv (a value is the separator
byte 0x1e, or the list is too long to exec), the driver writes them itself, except in forced `mrbbc` mode, where it refuses.

This moves the work into a separate process; it does not make the driver faster. `tests/driver-mrbbc/run.rb` checks each hook's answers through the executable against the
in-process Ruby; in CI's mrbbc step and in the `test` entries that restore the helpers, it also requires them to be built.

#### The processes of every compile

Each compile also runs pieces of the driver as processes of their own. Those are compiled helpers too (`HELPER_LIST`), and the driver, the planners and the body run the executable
in place of `ruby script` or the script's `#!` line when it is built and fresh (the same arguments, output, messages, status
and files; `NFCXX_<NAME>_BACKEND=ruby` keeps the Ruby):

| helper | started by | per compile |
|---|---|---|
| `nfcxx-gcc-plan` (`NFCXX_GCC_PLAN_BACKEND`) | `scripts/nfcxx.rb` (`gcc_plan`), every command line | 1 |
| `nfcxx-pathb` (`NFCXX_PATHB_PLAN_BACKEND`) | `scripts/nfcxx.rb` (`pathb_plan`), the default and `--backend=pathb` routes | 1 |
| `nfcxx-run` (`NFCXX_RUN_BACKEND`) | `scripts/nfcxx.rb` (`run_plan_text`: a Path B plan; the loop's `--` form stays Ruby) | 1 |
| `pathb-cc` (`NFCXX_PATHB_CC_BACKEND`) | a Path B plan's `RUN ROOT/scripts/pathb-cc.rb` (rewritten by `pathb_plan_text`), the body | 1 per unit |
| `pathb-dump` (`NFCXX_PATHB_DUMP_BACKEND`) | `scripts/pathb-cc.rb` (`dump_cmd`) | 1 per unit |
| `gcc-cc` (`NFCXX_GCC_CC_BACKEND`) | eccp, through `NFCXX_CC` (the body sets it to the executable), and host-sys's C probes | 1 per C unit, and probes |
| `pathb-ldrt` (`NFCXX_PATHB_LDRT_BACKEND`) | the Path B planner's facts (`LiveFacts#program_cmd`), the body's links | 1 per link |
| `ehshim` (`NFCXX_EHSHIM_BACKEND`) | the gcc planner's facts, the body's C++ links | 1 to 2 per link |

`nfcxx-modules-plan` makes the module scans of `scripts/nfcxx-modscan.rb` in its own process (`NfcxxModscan`,
`scripts/nfcxx-modscan-core.rb`); a source the scans cannot read still runs the script, so its message and status are the script's. gcc-cc
runs `build/weak-symbols` itself when it is built, and the Ruby wrapper `scripts/weak-symbols.rb` otherwise.

The scripts are compiled as they are, after small rewrites into the subset mrbbc lowers (each marked where it is made): the
script's directory from `__FILE__` (the source's path in a compiled build, `$0` in CRuby); `Open3.capture2` for
`IO.popen(..., &:read)`; a command's `chdir:` for a `Dir.chdir` block; the front end's settings as `system`'s environment
Hash rather than writes to `ENV` (which the runtime keeps frozen); a block for `&:chomp`; `File.open` with `each_line` for an
Enumerator over `File.foreach`; a plain class for a `keyword_init` Struct (`NfcxxMrbbc::Helper`); a counter for
`each_line.with_index`; `Dir.mktmpdir` and an `ensure` for its block form; `exec` for `Kernel.exec`; `File.binread` for
`IO.copy_stream`; and a local for an argument with a branch in it (`File.join(a ? b : c)`), so the host receiver stays
known. The planners take `main(ARGV)` from an entry file (`nfcxx-pathb-main.rb`, `nfcxx-gcc-plan-main.rb`), as their
`if $PROGRAM_NAME == __FILE__` does not run in a compiled build. The runtime has what these use: `out:`/`err:` to a
file and `err: [:child, :out]`, `exec`, `at_exit`, `Dir.mktmpdir(prefix)`, `File.symlink` and `File::NULL` (see "Child
processes" and the file system's calls); the lowering, `exec`, `at_exit`, `mktmpdir` and `symlink` by name, and the
builtin `File.basename`/`extname` and `String#lines` for a program that defines a method of that name on its own classes.

`tests/driver-mrbbc/run.rb` runs each against CRuby on the script (planner argument lists, plans of every kind the runner
takes, a C and a C++ unit, gcc-cc's filters, the archives), each in a fresh copy of the same directory, with stdout,
stderr, status and the files written compared.

#### Built by default

`scripts/setup-mrbbc-scripts.sh` builds every helper of `HELPER_LIST` when the prerequisites are there, and otherwise
prints one line saying which is missing and succeeds: a code generator (`scripts/mrbbc-codegen`), the Gemfile's gems (`bundle install`:
bc2cpp needs Prism 1.9.0), libuv's development files (`pkg-config libuv`), a C and a C++ compiler and the
`3rd/mruby-onig-regexp` submodule. It builds mrbbc_lower (when it is missing or older than `tools/mrbbc`), Onigmo and the code generator (`tools/pathb-cg`) itself.
It is a step of the README's setup; a build that fails is reported and the script still succeeds, because the helpers are
optional. `--require` (or `NFCXX_SETUP_MRBBC_SCRIPTS_REQUIRE=1`) makes a skip or a failure an error.

The driver does not build them itself. A compile would then block on a build that needs gems and tools a
compile does not, and parallel compiles (make -j) would race to build the same files; a build that failed would be retried by
every compile. Falling back to the Ruby costs nothing but the helper's speed, so a stale or missing helper is not worth
stopping a compile for: it is the setup's job, done once.

In CI the `test` entries that need them build them on a cache miss (`ruby scripts/setup-mrbbc-scripts.rb --cache-key`, a digest of every file a helper can be
built from, plus the QBE revision, keys `build/mrbbc-scripts` with the lowerer and Onigmo it names in the Actions cache), and
the `test` entries with `mrbbc: true` in `.github/ci-test-matrix.yml` (the cases and the driver-options entries, which run
`tests/run.sh`, `tests/cxx-driver` and `tests/nfcc`) restore them (building and saving them on a miss), check every stamp with `--check` and run
`tests/driver-mrbbc/run.sh`, so those jobs exercise the compiled path. The `mrbc-rb` job builds them from scratch.

#### Staleness: the stamp

Each helper has a stamp, `build/mrbbc-scripts/NAME.stamp`, written by `scripts/setup-mrbbc-scripts.rb` after the build:

```
nfcxx-mrbbc-stamp 1
digest 8953245a...          (SHA-256 of the build's settings and of every input's contents)
scripts/nfcxx-sanitize.rb   (then one input per line: repository-relative, or absolute outside the repository)
...
```

The inputs are what the build actually read: the helper's sources; every Ruby file the build's Ruby steps loaded (bc2cpp and
mrbc_rb as the mrbbc backend requires them, `pathb-qbe-emit.rb`, `mrbbc_build.rb`, `scripts/nfcxx-mrbbc.rb` and the setup
script; `record_features.rb`, loaded with `ruby -r`, lists them at exit); the runtime's C files and headers (`cc -MM`);
`scripts/mrbbc-codegen` and the sources of `tools/pathb-cg` (or the file that `QBE` names); the mrbbc_lower executable (wherever `QBE` and
`BC2CPP_MRBBC_LOWER` put them); mrbbc_lower's sources; the
Onigmo archive and header; `Gemfile.lock`. A helper is fresh when it has its stamp and no listed input is newer than it or
gone. So an edit to a bc2cpp file the build loads, or to `tools/pathb-cg`, a rebuilt lowerer, or a new `HELPER_LIST` entry (it edits
`nfcxx-mrbbc.rb`) makes the helpers stale; an edit to one of the bc2cpp files the mrbbc backend never loads
does not. The check reads the stamp and stats each listed file; `tests/driver-mrbbc/run.rb` prints the
cost and requires it under 1 ms.

The digest serves the setup. A helper whose stamp's digest equals the digest of its current settings (`MRBBC_VALUE`, `CC`
and its version, `RT_CFLAGS`, the code generator and lowerer paths, the helper's entry) and of the listed files' current contents is not
rebuilt: its time is refreshed, which makes it fresh again. That covers a checkout or a cache restore that leaves the inputs
newer than the executable with the same bytes, and a rebuild of the code generator that gives the same bytes. `--check` does only that and fails when a helper would have to be built (it needs no gems); `--force` rebuilds.

`scripts/nfcxx-mrbbc-fresh.sh` is the same rule in bash 3 for the launchers. `tests/driver-mrbbc/run.rb` checks that every
launcher uses it for its own executable and that it agrees with `NfcxxMrbbc.stamp_fresh?` on a set of cases (no stamp, a
newer source, compiler file, QBE or input outside the tree, an input newer by a fraction of a second, a missing input, a
malformed stamp); and, on a copy of each built helper's inputs, that touching a loaded bc2cpp file or the QBE executable makes
it stale while touching a bc2cpp file the build did not read does not.

Not inputs: the Ruby interpreter and the gems themselves (`Gemfile.lock` stands for their versions), libuv (linked
dynamically) and the system headers.

The planner scripts the body runs as `ruby scripts/NAME.rb` subprocesses can be helpers too: an entry with `script:` in
`HELPER_LIST` makes `NfcxxBody#script_cmd` run the executable in their place (same argv, stdin, output and status). Each script's
command line is a top-level `nfcxx_<name>_main(argv)` that the script runs and that a two-line `scripts/NAME-main.rb` runs as
the native entry (status mode). The compiled ones, each with its world (`tests/bc2cpp/run_<name>.sh`, every case against
`ruby scripts/NAME.rb`):

- `nfcxx-eccp-plan` (every C++ compile; built with `driver-state.rb`, `host-sys.rb`, `ecp-arg.rb`, `nfcxx-linkargs.rb`): the EDG
  command line;
- `nfcxx-eccp-run` (every C++ compile): runs that command (`Process.spawn`, `--cd`, `--env`, the trace span);
- `nfcxx-modules-plan` (every C++ compile): the module block;
- `nfcxx-second-pass` (a compile with one `.cu` input; built with `host-sys.rb` and `trace.rb`): `plan`, `found`, `host-symbols`,
  `rerun` and `run` (whose signal re-raise, `Signal.trap`/`Process.kill`, is not lowered: a second pass ended by a signal is a
  NotImplementedError there).

They need three runtime additions (libuv build): `ENV`, a Hash of the environment read at its first use (a
write is a FrozenError where CRuby's would change the environment; child processes get the real one), `File.realpath(path)`
(CRuby's Errno messages), and `Errno` as a module whose `Errno::ENOENT` and the other names libuv knows are the classes the
runtime raises, so `rescue Errno::ENOENT` works (`tests/bc2cpp/mrbbc_uv.rb` checks them). The scripts were changed where the
lowering has no form: `Regexp.last_match(1)` became `$1`, `Regexp.escape` in an interpolated pattern became a text search
(`NfcxxSecondPass.kernel_use?`), `IO.popen` became `Open3.capture3`, `map(&:chomp)` a block, and `RbConfig.ruby` is
`defined?(RbConfig) ? RbConfig.ruby : "ruby"`. `__dir__` is the source's directory at the build (the lowerer's DBG table).

Not compiled: `nfcxx-cu-records` (`.cu`/`.cpp2` inputs only) needs `nfcxx-loop.rb`, whose `LoopState` defines its accessors with
`define_method` over a constant list, so the lowering cannot see `state.ir_opt_set = ...` ("SEND of method 'ir_opt_set=' is not
lowered yet"); `nfcxx-cu-cpp2-prepare` needs `$stdout.reopen`/`dup` (not lowered) and the 880-line `nfcxx-cuda-device.rb`
(Digest, SecureRandom, ...). Both stay Ruby.

The planner scripts the body runs as `ruby scripts/NAME.rb` subprocesses go through `NfcxxBody#script_cmd`, which runs the
helper registered for NAME (`HELPER_LIST`, `script:`) when it is fresh. Each script keeps its command line in
a `main` of its module; the `.rb` entry runs `exit Module.main(ARGV)` and the helper's entry (`NAME-main.rb`) is
`Module.main(ARGV)`, with `status: true`. The worlds `tests/bc2cpp/run_nfcxx_<name>.sh` compare each helper with its Ruby script
(stdout, stderr, status, and side effects) through `tests/bc2cpp/mrbbc_planner_world.rb`, which builds the helper from its
registry entry and runs every case both ways with its own environment, stdin, working directory and setup:

- `host-sys` (`scripts/host-sys.rb`): the body's `host_dialect` and `abs_path`, and also the host probes of the setup
  (`nfcxx-setup-args.rb`, `nfcxx-freestanding-setup.rb`, `nfcxx-gnu-opts.rb`, through `NfcxxMrbbc.script_command`): seven
  CRuby starts per compile. It needed `ENV`, `File.realpath`, and `Open3.capture2` instead of `IO.popen` for `uname`;
- `nfcxx-depmode` (`-MD`/`-MMD`'s compiler command);
- `nfcxx-ensure-tool` (the cuda-rewrite build check, once per compile): `ENV`, `rescue Errno::EEXIST`, and `spawn`'s
  `err: $stderr, out: $stderr`. Its source filter matches names by extension instead of `File.fnmatch?` (the same names);
- `ecp-arg` (`--batch`, the `-isystem` answers of the eccp call; built with `host-sys.rb` and `driver-state.rb`);
- `nfcxx-preprocess` (the `-E` route's command).

They use the runtime's `ENV`, `File.realpath` and `Errno` (above), plus one addition: `spawn`/`system`'s `out:` and `err:`
may name the process's own stdout or stderr (`$stdout`, `$stderr`, `STDOUT`, `STDERR`, 1, 2, `:out`, `:err`); any other
redirection stays NotImplementedError.

### Rescue, exception objects, Struct and File.open

`begin`/`rescue` regions of a method or the main program lower (catch table entries of type 0). Each region's
instructions are a function of their own that `mrbbc_protect` runs, with a record in the outer function's frame (the status,
the frame, ret and argv) and the error `mrbbc_protect` records. `mrbbc_protect` returns 1 when the region completed and 0 when
it raised: the outer function then goes to the handler, or dispatches on the region's status (a fall-through, a jump out, a
return). EXCEPT, RESCUE and RAISEIF read the recorded error; the uncaught protocol is
unchanged when no handler is active. See "Nested rescue" for several handlers.

An exception object is an instance of its class with the message in a hidden ivar: `e.message` is the String, or the class
name when there is none. A message that is no String is kept as the object, as CRuby's: `message`, `to_s` and `inspect` are
of its `to_s` (the program's when it has one), made at each call, and `==` compares the objects
(tests/mrbbc/lower/exception_object_message.rb); the line of an uncaught one is of the `to_s` made at the raise. `Klass.new`, `Klass.new(nil)`, `Klass.exception` (the class
method, which is `new` of the same arguments) and `raise Klass` keep no message (nil), so `Klass.new == Klass.new("Klass")`
is false, as CRuby's. `==` of two exceptions is CRuby's: the same object, or the same class, message
and backtrace (nil for both until raised; a program's own `==` dispatches first); `eql?` and `hash` stay identity.
The core exception classes (StandardError, ArgumentError, NoMethodError, ...) are made on first use
and kept outside the class registry, so `class ArgumentError` still refuses. `raise` of an exception object re-raises it.
Re-raising preserves identity and instance variables through rescue and ensure, including under GC.
`Kernel#loop` catches `StopIteration` subclasses and returns the exception's `result`. The class is a builtin one (an IndexError); a program may define it itself, with its accessor.
An `ensure` alone in a method or the main program lowers a `break` or `next` out of its body past the clause (see "Ensure
jumps" below). A region may open the main program or a class body at its first pc (pc 0; a method's or a block's pc 0 is its
ENTER). A rescue in a class body is lowered too (one region, or several of nested mode; `defined?(Const)` is a
GETCONST under such a catch, which gives nil when the constant is missing: tests/mrbbc/lower/class_body_rescue.rb and
class_body_defined.rb). A region of a class body gets the address of the body's visibility slot in word 48 of its record, so
a `private` or a `def` in it acts on the body. Refused: an ensure in a class body (a block's is lowered, see
tests/bc2cpp/mrbbc_block_rescue.rb) and a jump into
a region from outside it other than to its first instruction. NotImplementedError at run time: a `raise` of an exception
class that defines `to_s` or `message` ("custom exception construction/formatting is not lowered yet"; on an instance from
`new` the method itself answers, and `message` does not go through a `to_s` of the program). `rescue Mod` of a module the raised error's class
includes is lowered. In a `while` loop, `next`
inside a begin/rescue returns from the method; that is the pinned fork's codegen, which the lowering follows (CRuby differs).

`Struct.new(:a, :b)` with literal symbol members lowers at its site: the class gets a reader and a writer per member (method
numbers fixed by the lowering, as attr_accessor's are), and `new` takes the members positionally (missing ones are nil; too
many is ArgumentError "struct size differs"). Not lowered: a keyword_init and computed member names (NotImplementedError
"Struct.new with member names the program computes is not lowered yet" at run time, when the lowering has not refused a
member's call first) and keyword arguments to `new` (NotImplementedError). A block, inspect, equality, `eql?`, `hash`, to_h
without a block, members, `deconstruct`, `deconstruct_keys`, `to_a` (and a splat, `a, b = *s`, which spreads the members), `dup`, subclassing and an `initialize` of the program that calls `super` (Struct#initialize: the arguments are the members, as `new`'s) are lowered; see "Class.new and Struct.new blocks". `File.open(path[, "r" | "rb"]) { |io| ... }` reads the file whole and yields a File whose
`read` returns the content once; after the block, `read` raises IOError.
`File#path` returns the original path before and after close; `::File` resolves the hosted class. Without a block,
`File.open(path[, "r" | "rb"])` is that File itself, open: `read` gives the rest of the content, and `read(length)` at most
length bytes (a binary String; nil at the end for a positive length), and `readline` the next line (EOFError at the end); a
write to it is IOError "not opened for writing". Any other mode (`"w"`, `"a"`, `"r+"`, `"w+"`, with `b` or `t`), open(2)'s
flags (`File::CREAT | File::RDWR`) or a third argument (the permission bits of a created file) opens the file on its
descriptor (`fd_file_open`; see "File, Dir and FileUtils" below). `close` closes a File read whole (a read, a write or a rewind after it is
IOError; a second close is nil), `closed?` tells, and `rewind` (0) makes a reading IO's whole content readable again (a
writing one's raises NotImplementedError); a standard stream's `closed?` is false, and its `close` and `rewind` raise
NotImplementedError. `tests/bc2cpp/mrbbc_uv.rb` compares them with CRuby.

`tests/bc2cpp/mrbbc_rescue_forms.rb` compares the rescue forms with CRuby 4.0.6 (tests/mrbbc/rescue_forms/program.rb, 3 layouts,
default/stress GC). Working: the bare `rescue => e` (e.message and e.class, for the encoding errors and for StandardError
subclasses; a bare `rescue` catches StandardError, and a clause for a subclass lets an unlisted error through), a bare
`rescue` in a block and in the main program, multi-class clauses (`rescue ArgumentError, TypeError`, also with `=> e`, and
`rescue Encoding::UndefinedConversionError, Encoding::InvalidByteSequenceError => e`), the rescue modifier (`x rescue y`),
`rescue Exception => e`, and `rescue XErr => e` with a custom message. A bare `raise` in a rescue clause re-raises the rescued
error (its class and message, through `mrbbc_reraise` of the region's `rerr`), and a `raise` outside any rescue clause is
RuntimeError with an empty message, as CRuby's. The clause's code is [rt, end) of a single rescue, where end is the target of
the body's exit jump. Nested rescue (a rescue in a rescue clause, in a body, or in a block) is lowered; see "Nested rescue"
below. A bare `raise` in a rescue clause of a rescue inside an ensure re-raises the rescued error too: the clause's region
clears rerr when it starts, and reads the error from rsave, whose address is word 8 of its record
(tests/mrbbc/lower/rescue_ensure_reraise.rb, CRuby's value: the pinned mruby makes it a RuntimeError). Still refused: such a
raise when another rescue is in that clause (mixed mode below, where rsave is that rescue's error record too).

`$!` (`tests/bc2cpp/mrbbc_rescue_gaps.rb`, tests/mrbbc/rescue_gaps/program.rb). A single rescue's clause pushes its exception
when EXCEPT matches it (`mrbbc_errinfo_push`) and pops on every edge that leaves it: the fall-through at its end, a jump to a pc
outside [rt, end), a return, a break and a block's return; mrbbc_protect restores the depth a raise leaves behind. So `$!` is
the rescued exception inside the clause, in the rescue modifier, and in any method or block the clause calls (a bare `raise`
there re-raises it, as CRuby does); it is nil after the clause and at the top level. Refused: `$!` in a rescue clause of a rescue inside an ensure, in a block's ensure clause, and in a single rescue whose clause end is
not known (no jump past the clause); assignment to `$!` stays refused ("refused: global '$!' is not lowered yet").

An ensure alone (a method or the main program; `tests/bc2cpp/mrbbc_ensure_errinfo.rb`, tests/mrbbc/ensure_errinfo/program.rb) is
the same kind of clause: [rt, the end of its RAISEIF). EXCEPT there calls `mrbbc_ensure_enter`, which pushes the pending error's
exception when the body raised (`mrbbc_rescue_class` makes it), or the current `$!` when it did not, so `$!` is the pending
exception during an exception, nil on a normal exit, and the enclosing rescue's exception when a rescue clause calls the method.
The push is popped on each edge that leaves the clause (a return, a break, a jump out, the fall-through past the RAISEIF); a
raise out of it is undone by mrbbc_protect. A block's ensure is still refused ("refused: $! in a rescue clause of a rescue
inside an ensure, or in a block's ensure clause, is not lowered yet"), because its pending exits (retpend) are held in the
block's frame. Still refused: `$!` in a rescue clause of a rescue inside an ensure (two regions).

`Class#name` (Module#name, frozen) returns the name of a class or module: builtin (`ArgumentError`), nested (`Outer::Inner`),
the encoding errors (`Encoding::UndefinedConversionError`) and the program's own; nil for a Struct class no constant has named yet.
A bare `raise` with no `$!` is RuntimeError with an empty message, as CRuby's.

Encoding error messages (CRuby 4.0.6's text, checked by tests/mrbbc/encoding_errors/program.rb, which compares the message
of each form exactly): `U+00E9 from UTF-8 to US-ASCII` (and `to ASCII-8BIT`) for a valid code point with no mapping in the
target (the code point has at least four hex digits); `"\xC3" on US-ASCII` for a high byte tagged US-ASCII (the first one);
`"\x80" on UTF-8` for a lone UTF-8 byte that no sequence starts with; `"\xC3" from ASCII-8BIT to UTF-8` for the first BINARY
byte converted to UTF-8, and `"\xC3" to UTF-8 in conversion from ASCII-8BIT to UTF-8 to US-ASCII` to US-ASCII;
`incompatible character encodings: UTF-8 and BINARY (ASCII-8BIT)` (in the operands' order) for `+` and the pad of
center/ljust/rjust. A UTF-8 lead byte whose sequence breaks is matched too: `incomplete "\xE3\x81" on UTF-8` when the string ends
inside the sequence, and `"\xE3\x81" followed by "A" on UTF-8` when the next byte breaks it (the subpart as the lead byte takes
it, then that one byte dumped as String#dump would: `"\n"`, `"\""`, `"\x01"`, `"\xE3"`). Both are checked exactly by
`tests/bc2cpp/mrbbc_encoding_errors.rb` (the probe's `invalid_text` forms in tests/mrbbc/encoding_errors/program.rb, US-ASCII
target). CRuby 4.0.6 gave the same text for the targets UTF-16LE, EUC-JP and US-ASCII (the source is always named UTF-8).

`tests/bc2cpp/mrbbc_rescue.rb` compares four methods of one rescue clause (a rescued error, a return inside the region, a
value from a local, an error no clause lists) with CRuby, in the three layouts with default/stress GC. The response-file and driver-options worlds run natively (their run scripts' `SCRIPT_WORLD_BACKEND=mrbbc`
branch, 16 and 54 cases), and both are in `worlds-mrbbc.list`. An `ensure` is lowered (see "Ensure jumps",
"Ensure with rescues" and "Several ensures"), and so is a `retry` inside a block. An exception's `inspect` is CRuby 3.3's:
`#<Foo: message>` of its `to_s`, `Foo` alone when that is empty, and `#<Foo:"a\nb">` when it has a newline (a program's
own `inspect` dispatches first). Not done:
backtraces beyond `Exception#backtrace`'s stand-in (see "Mruby core builtins of the Discourse census"), the `Exception` API
beyond `message`, `backtrace`, `exception`, `cause`, `set_backtrace`, `backtrace_locations` and `full_message`, and Struct
beyond the above: `[]`, `[]=`, `each`, `each_pair`, `size`, `values`, `values_at`, `dig`, `select` and `to_h` with a block
are NoMethodError.

## The RITE 04.00 format (as mruby 4.0.0 writes and reads it)

The layouts come from `src/dump.c` (writer) and `src/load.c` (reader):

- The file starts `RITE0400`: the binary format version is 04.00 and the IREP section's VM version is
  `0400`. The reader accepts only 04.00.
- Header (20 bytes): `RITE`, major `04`, minor `00`, `binary_size` at byte 8 (u32, the whole file), `MATZ`, `0000`.
- Sections: `IREP` (12-byte header with the VM version, then the irep tree), optional `DBG\0`, optional `LVAR`, then
  `END\0` with size 8, which must be the last bytes of the file. mrbc writes LVAR by default (`--remove-lv` omits it)
  and DBG with `-g`.
- Multi-byte integers are big-endian. A float constant is a little-endian double.
- An irep record: u32 record size, u16 nlocals, u16 nregs, u16 child count, u16 catch count, u32 ilen (iseq bytes),
  the iseq, the catch table (13 bytes each: u8 type, u32 begin, u32 end, u32 target), the pool, the symbols. The record
  size counts the record without its children; the children follow the record in order.
- Pool entries start with a type byte: 0 string (u16 length, bytes, NUL), 1 int32, 3 int64 (high word, low word),
  5 float, 7 bigint. A bigint is a length byte, a base byte and the digits in that base, as ASCII; a negative base byte
  means a negative number. mruby writes `-2147483648` this way (`new_litbint(s, "2147483648", -10)` in `codegen.c`).
- Symbols: u16 length (0xFFFF for a null symbol), the name, NUL. LVAR names have no NUL.
- Instructions: one opcode byte and its operands, with the formats of `ops.h` (B, BB, BBB, BS, BSS, S, W, Z; S is a
  signed 16-bit offset). An `EXT1`/`EXT2`/`EXT3` prefix is an instruction of its own; the instruction after it has its
  operands widened by the `FETCH_*_n` macros of `ops.h` (16-bit first operand for EXT1, a 16-bit second one for EXT2,
  and both 16-bit for EXT3). `mrbc` uses a prefix when a register, a symbol, a pool entry or a child is past 255. The
  lowering takes the widened instruction as it takes the narrow one.

`mrb::decode_iseq` throws on an opcode out of range, a prefix with no instruction after it, or an instruction that runs
past the iseq. The reader checks every section size and the record sizes, rejects bytes after END, and rejects a
DBG or LVAR section before IREP.

## The lowering

### Values and registers

A register R(i) is a slot `r<i>` of type `MV`, in one of three layouts (`mrbbc_lower --value=N`, and the runtime built
with `-DMRBBC_VALUE=N`; `tests/mrbbc/lower/run.sh` takes `MRBBC_VALUE`):

| Layout | Register | Encoding |
| --- | --- | --- |
| `8` (default) | a 64-bit word | an integer in -2^62..2^62-1 is `(i << 1) \| 1`; a symbol `(index << 3) \| 2` (`(index << 2) \| 2` without FLONUM); most Floats are words ending in `110` (FLONUM, below); false, nil, true are 0, 4, 20 (CRuby's words); any other word is the address of an object whose header gives its tag |
| `4` | a 32-bit word | the same, with small integers in -2^30..2^30-1; on a 64-bit host the objects come from an arena mapped below 2 GB (`MAP_32BIT`, x86-64 Linux) |
| `16` | tag byte + int64 | the tag at offset 0 (the runtime's tags, `mrbrt.h`), the int64 or the object's address at offset 8 |

Integers are exact in every layout: one outside the small range is a boxed integer, an object of the heap, and past 64 bits
it is a Bignum (a sign and 32-bit limbs, collected). Operators on a Bignum are exact (`+ - * / % << >> & | ^`, comparisons,
`to_s`), with mruby's floor semantics for `/`, `%` and `>>` (see "Integer shifts" below); `**` raises `NotImplementedError` (see the deviations). A Float is a flonum word or a boxed double
(an object of the heap) in layout 8, a boxed double in layout 4, and the double's bits in the int64 in layout 16. Mixed Integer and Float operators compare and compute as
mruby does (an Integer is converted to a double), and a Float prints with the shortest digits that read back as it (up to 17),
as CRuby's does (the pinned mruby's printf stops at 15). A symbol is the index of its interned name. The
objects (strings, arrays, hashes, instances, closures, boxed integers) are allocated by the runtime's collector (mark and
sweep, mrbrt.c, "the collector"), and freed when they are unreachable. The main program becomes one IR function
`mrb_irep_0(MV *ret)`. A `RETURN` copies R(a) into `*ret`, and the driver prints `*ret` the way `p` does. A copy of a
register is a load and a store of its word (two for the 16-byte layout), not the IR's `copy`, which the emitter makes a
`memmove` call.

**FLONUM** (layout 8 only, on by default). A Float whose exponent is -127 .. 128 (about 5.9e-39 to 6.8e38, either sign) is the
register's word itself: with `t` the double's bits less `896 << 52`, bits 60..62 of `t` are zero and the word is `t` rotated
left by four, `| 6`; the bits are the word rotated right by four, plus `0xd800000000000000`. No allocation, no object, and
equal values are the same word, so `equal?` and `object_id` agree for two of them as CRuby's flonums do. The other Floats
(0.0, -0.0, subnormals, larger and smaller ones, infinities, NaN) are boxed doubles as before, so every reader takes both.
The Symbol word moved to make room: `(index << 3) | 2`. The lowered code decodes a flonum in place (`word_flt`,
`flt_load`: tools/pathb-cg makes the two shifts one rotate), a literal's word is a constant, and the boxing of an operator's
result stays a runtime call. A `pvf` local's private box (written in place) is still a box. `--no-flonum` with a runtime built
`RT_CFLAGS=-DMRBBC_FLONUM=0` turns it off; a lowered program calls `mrbbc_abi_flonum` or `mrbbc_abi_boxed_flt`, so a mix of
the two does not link. It saves boxes, not reads: a decode is a few instructions where a boxed Float's read was a load, so a
program whose Floats are mostly read gains less than its allocation counts suggest. Doom (2027-01): 30.9k Float boxes a frame
(about 92% of its allocations) and 54.74M instructions a frame before, 53.6M after; optcarrot makes almost none.

Integer operators have an inline fast path when every operand is a small integer. In a word layout, `<`, `<=`, `>`, `>=`
compare the words (the tagging keeps the order); `+` and `-` compute on the tagged words (`x + (y - 1)`, `x - (y - 1)`)
with a wrapping operation and store the result unless it overflowed the word, which is exactly when it leaves the small
range; `*` shifts the integers out (only for factors of at most half the word, so the product cannot wrap) and stores the
result when it is in the small range. Otherwise `mrbbc_binop` runs, which boxes a larger result. See "Register facts"
for the constants and fused branches. In the 16-byte layout `+`, `-` and `*` are the
IR's checked `cadd`, `csub` and `cmul` (they trap on overflow). Everything else calls `mrbbc_binop`, which does the rest of
mruby's rules for integers, strings, arrays and symbols (`==` compares contents: strings by bytes, arrays element by
element).

The collector's roots are precise. Each function's slots (argument vectors, temporaries) are placed in its frame after the
registers, and the function registers the whole frame on entry (`mrbbc_gc_enter`, which sets it to nil) and takes it off
before each `(return)` (`mrbbc_gc_leave`); the record is a 32-byte slot `gcf`. The argument vector of a splat call, held
only in an IR register, is pinned to the caller's frame until its next splat call or its return. A runtime helper that
holds a new value in a C local across an allocation protects it (`gc_protect`). `-DMRBBC_GC_CONSERVATIVE=1` scans the C
stack instead (and keeps a set of object addresses to check its words against).

#### Live roots

The collector marks every register of every registered frame, so a register the function never reads again keeps its
object alive until the register is written: a large Array in a local that the rest of the method does not use survives
every collection of a long loop after it, and in `a = build; t += a.size; b = build` the first result is still reachable
while the second is built. MMC (miura1729's mruby compiler) gives its collector a per-call-site table of the live slots
(gctab). mrbbc instead stores nil into the dead registers (`live_clears` in `mrb_lower_plans.hpp`), which needs no change to the
runtime, the frame record or the marker:

- Liveness is computed per instruction over the bytecode CFG (backward, to a fixed point): `reg_use` lists the registers
  each opcode reads and writes (a call reads its receiver, arguments, keyword pairs and block register; a call without a
  block reads the block register too, to be safe); an opcode it does not model (`ARGARY`, `BLKPUSH`, `KARG`, `TDEF`, ...)
  reads every register. A store of nil into a register that is dead at that point is sound however control got there: no
  path reads the register before writing it. So the analysis decides only where stores are worth their cost.
- A forward pass tracks the registers that may hold an object (written by an instruction that can produce one, or a `MOVE`
  of such a register, and not cleared since): the loads of immediates, the comparisons and `ADDI`/`SUBI` are not counted.
- An edge of the CFG clears the held registers that are dead at its target and exposed there: a call (a send, `super`, a
  block call, an opcode `reg_use` does not model) is reached from the target before anything writes them, so a collection
  in it would mark them (an operator's slow path may allocate too, but it is not counted). The edges are: an edge into a pc a jump lands on (the start
  of a loop, the code after it, an arm of a conditional), and a fall-through where a local variable (a register below
  `nlocals`) dies; a temporary dies at nearly every instruction and is written again soon. An edge inside the innermost
  loop that holds both of its ends clears nothing, so a loop's stores run once, on the edges that enter and leave it. The
  stores of a fall-through go before the next instruction's label, those of a `JMP` before its jump, those of a taken
  `JMPIF`/`JMPNOT`/`JMPNIL` in its taken branch (fused comparisons too); none where an earlier instruction's code already
  did the next one (a literal run, a `def` run, an elided or fused instruction).
- Never cleared: register 0 (self), the registers past the irep's `nregs` (the lowering's working space) and, in a frame
  its closures keep (`c.heap`), the registers a block of the irep's subtree reads or writes (`GETUPVAR`, `SETUPVAR`, at any
  level) and the parameters up to the block register (a block's `yield`, zsuper's `ARGARY` and `BLKPUSH` read those of
  their method). An irep with a catch table is left alone: a handler reads registers after a raise from any pc of its
  protected range, and the regions run in functions of their own.

`--no-live-roots` leaves the registers alone. `tests/mrbbc/lower/gc_live_roots.rb` checks the paths (locals
that die in straight-line code and in loops, optional and keyword parameters, a frame its block keeps, zsuper, a yield,
rescue, ensure and retry around calls of methods that clear, `case`, `until` with `break`); run it with
`MRBBC_GC_THRESHOLD=1` too.

Not done: the argument vectors and temporaries in the frame's slots are still marked until the call site runs again, and
a register that dies inside a loop keeps its value until the loop's next write of it.

String literals and symbol names are data items of the IR module: `(data "mrbbc_strPC" (const (array N (const char)))
(string "..."))` for a `STRING` at pc PC, and one `mrbbc_symK` per distinct symbol name. Temporaries that the array
literals are built in are extra `MV` slots of the function.

### Register facts

Three ideas of [miura1729/mruby](https://github.com/miura1729/mruby)'s JIT (`include/mruby/jitcode.h`), made static. That
JIT compiles a trace from the values it sees, keeps for each VM register its type and, for a `LOADI`, its constant
(`mrbjit_reginfo`: `type`, `constp`, `MRBJIT_REG_IMMIDATE`), and exits to the interpreter when a guard fails. Ahead of time
there is no interpreter to exit to, so the lowering uses only what holds on every path:

| JIT (`jitcode.h`) | mrbbc (`mrb_lower.cpp`) |
| --- | --- |
| `gen_type_guard` returns early for a register whose type `reginfo` already records, and an operand in `MRBJIT_REG_IMMIDATE` is an immediate | KnownInts: before each instruction, the registers that hold a small integer constant (a `LOADI*`, copied by `MOVE`). `ADD`, `SUB`, `MUL`, `EQ`, `LT`, `LE`, `GT`, `GE` with such a right operand test only the left one and use the constant; the slow path reads the register, so no slot is made for it |
| `ent_jmpif_inline` / `ent_jmpnot_inline`: a comparison followed by `JMPIF` or `JMPNOT` branches on the flags (`ignor_inst_cnt = 2`) | Fused: a comparison whose result register the next instruction (`JMPIF` or `JMPNOT`) tests sets a bool on both of its paths (the integer comparison, or the truth of the value `mrbbc_binop` stored); the jump tests that bool instead of loading the value back. The value is still stored |
| `OVERFLOW_CHECK_GEN`: add the payloads, then `jno` | `+` and `-` on the tagged words of the word layouts, with the overflow told by the signs (`emit_word_op`), and one tag test for both operands (`x & y`); the fast path jumps past the slow path (no flag to test after it) |

The facts flow only along straight-line code. A pc something can reach other than from the instruction before (a jump
target, a catch handler or its range's ends, an entry `ENTER` picks for the optional parameters) starts with none, and
every instruction that may run program code (a send, an operator on an object, a yield) forgets all of them: a block can
set a local of the frame (`SETUPVAR`). A fused pair must be in the same function or protected region, and its jump must
not start a region or be the ensure clause's exit.

`tests/mrbbc/lower/reginfo_*.rb` check the
paths against the pinned mruby: the small range's edges of layouts 4 and 8 and past 64 bits, constants across a
conditional's join and a block that sets the local, comparisons of Floats and Strings, and a program `<` and `==` that
give `nil`, a Symbol or `0`.

#### Type facts

The JIT's guards recorded once, ahead of time (`type_facts` in `mrb_lower_plans.hpp`). A forward dataflow over each function's
bytecode, iterated to a fixpoint, gives for each instruction the registers whose kind of value is proved on every path
that reaches it: a small integer (the layout's unboxed one), an Integer (small, boxed or a Bignum) or a Float. At a join
two facts meet: a small integer and an Integer give an Integer, other different kinds give nothing. Unlike KnownInts, the
facts cross jumps and loop back edges.

The sources, each sound on its own:

- `LOADI*` (a small integer, or an Integer outside layout 4's range), `LOADL` of an Integer or a Float, and `MOVE`.
- `+ - * /` of operands with facts: a Float with a Float or an Integer (either side) gives a Float, an Integer with an
  Integer an Integer (boxed, or a Bignum, when it overflows; never a Float). These are the runtime's own operators, which
  the lowering applies to every such pair (a program's `def +` in `Integer` or `Float` changes neither the lowered fast
  paths nor mruby's). Neither runs program code, so they keep the facts that a call would drop.
- In a build without mruby-complex (`--without-gem=complex`, where no Complex value exists), a Float on the left of
  `+ - * /` gives a Float whatever the right operand is, since Float's operators give a Float or raise. With Complex,
  `2.0 * c` of a Complex `c` is a Complex, so the right operand must be proved a number.

Not a source: a guard that passed. After `x + y` the fast path knows `x` was a small integer, but the runtime's path
joins it at the same place, so on that join nothing is known of `x`. Keeping the fact would need the code after the
operator twice (the JIT has its side exit instead). Loop counters (`i += 1`) are therefore Integers, not small integers:
their `+` may overflow. A small loop of arithmetic does get that code twice ("Loops versioned on their operands' types",
below).

What drops facts:

- A write: a send (`SEND`, `SSEND`, their `0` and `B` forms, `GETIDX`, `SETIDX`) drops every register from its first one
  on, an instruction the pass does not model drops all of them.
- Program code that may run (a send, an operator whose operands are not proved numbers, a constant read, `STRCAT`'s
  `to_s`) drops the registers a nested block can set: every register a `SETUPVAR` of a nested irep names, at any level.
- An edge the bytecode does not show: a catch handler, the begin and end of its range, an entry `ENTER` picks for the
  optional parameters and a `JMPUW` target start with nothing, and so does a jump into or out of a protected range (an
  ensure clause may run on the way). These pcs are also entries of the iteration, so that what follows them is joined in.

What the operators do with them (`emit_int_op`, `emit_word_op`, `emit_flt_op`, `emit_binop_fast`):

- An operand proved a small integer is not tested; with both proved, `< <= > >= == != & | ^` have no runtime path.
- An operand proved a Float skips the integer path. Its double is loaded without the header test, and a Float with a
  Float or a small integer has no runtime path at all.
- With neither operand able to be a Float (both proved Integers), the Float path is not emitted.
- In layout 16 the tag tests of proved small integers go, and an operand proved a Float goes straight to the runtime.

`reginfo_types.rb` checks loops, joins of an Integer and a Float, overflow into a Bignum in a
loop, a local made a String or `nil` in one branch, a block (called by `each`, later, and by a program operator) that
sets a captured local, rescue, retry, ensure with break, optional parameters and the small ranges' edges;
`reginfo_types_nocomplex.rb` (with `--without-gem=complex`) a Float chain from a parameter and odd right operands.

#### Type flow

The register facts of one body stop at its parameters, its instance variables and what its calls give. `TYPE_FLOW`
(`mrb_lower_type_flow.hpp`) carries them over the whole program: the kind of each required parameter from every send that may
reach it, of each instance variable from every store in its class's family (nil too, unless every `initialize` sets it before
self can be read), and of each method's result from its returns. It is a least fixpoint over all bodies, so a cycle of calls
does not hide a kind. A send to a proved class then takes the method or the variable's slot with no class test
(`PROVEN_ARM`).

It is right only while the program's own code is all that calls its methods and stores its variables, so:

- a name also in a Symbol, an alias, a builtin, a hook or a native gives its parameters no kind;
- a program that computes a call (`send`, `method(x)`, `define_method`, `instance_variable_set`, `inject(sym)` of an unknown Symbol, ...)
  or loads code has no type flow at all. Loading code is Kernel's `load`, and, without `--closed-requires`,
  `require`, `require_relative` and `autoload`, which may name a file the program lacks;
- a `method_missing` that an instance method of a class or module declares (`METHOD_MISSING`) costs only what may reach it: a
  send whose receiver may be an instance of a class that has one and no public method of the name on its ancestors gives
  anything, takes its arguments' Arrays out of the flow and may keep its block; `method_missing`'s parameters have no kinds.
  One on a singleton, at the top level, in a core class or a module Object includes, a native's and an alias of the name still
  turn type flow off;
- a program with natives has none either, unless it says what they do: `--native-names=FILE` (every name the natives call, and
  `@name` for a variable they set), `--native-owners=FILE`, and `--type-flow-in=SCOPE` for each module or class whose instances
  no native, other image or `Marshal.load` makes or changes. `--type-flow-apart=SCOPE` names the program's other modules whose code
  never holds an object of those. The lowerer cannot check the last two. A wrong one is a miscompile.

`INIT_HELPERS` decides "every `initialize` sets it before self can be read". The walk (`flow_assured`) follows the jumps of
the body, so a variable counts when every path to a return has stored it, and three things that hold self without handing it
on:

- a call on self to the one method the object can have by the name (a method of a class on the chain that no subclass,
  module or singleton has another of, called with plain arguments): the callee's body is walked with the arguments the call
  passes when they are literals (`true`, `false`, `nil`, a Symbol, a `key: literal` Hash), so `opt.fetch(:key, default)` of
  such a Hash has its value and a jump on it goes one way (`reset(mapping: false)` skips the arm that hands self on);
- a block given at once to a builtin that runs it before it returns, on a literal Array, Hash, Range or Integer
  (`0x20.times { ... }`), when the block's body has no self as a value, no call on self, no closure and no `return`;
- `eval` of a String, which raises (`mrbbc_eval_string`): the path ends there.

Anything else that holds self ends the count (a `self` value, any other call on self, a kept block, `super`, which first adds
what the superclass's `initialize` sets): what is stored after it is not counted. Nothing is counted from a body with a
`rescue` or an `ensure` (a store may be skipped), from a walk that meets a recursion, or from above when a module has an
`initialize` (it may be the one `super` runs). A body the walk covers (an `initialize`, a helper, a block run at once) may run
before the variable is set, so a read there is nil-or-kind unless every path of every walk to it has stored the variable
(`g_flow.init_read`). `MRBBC_FLOW_INIT=Class` says where self escapes in that class's `initialize`.

`METHOD_LITERAL`: `method(:name)` and `public_method(:name)` of a literal name that only methods of the program have (not a
builtin's, a native's or one of the calls that run a method by name) do not turn type flow off. The Method object runs a
method of the name on a receiver and with arguments the facts do not follow, as a `&:name` does: the name's methods have
parameters of no kind, an Array they return is out of the flow, and the call of the Method gives anything. A computed name
(`method(x)`) still turns type flow off.

`COMPUTED_SEND_GUARD` (`--no-send-guard` turns it off; not with `--no-static-dynamic-sends` or `--module`): a computed
send (`send`, `__send__` or `public_send` of a name no literal gives) does not turn type flow off. Two things make that
sound.

- The methods of the program it may select take anything (`flow_send_names`, in the fixpoint, so the receiver's kind is
  used): every method the receiver may have (`flow_targets`: its class's family for an instance of a known class, none of
  the program's own classes for a number or a boolean, every method for a receiver of no kind) that takes the send's count
  of arguments (any count with a splat or keywords). Their parameters and keywords have no kind, a writer among them stores
  anything, an Array they return or a reader hands out is out of the flow, and so are the Arrays the send passes and its
  receiver. The send's own result has no kind. A name that is one of a few literals (`send(flag ? :a : :b)`,
  `reaching_names`) selects the methods of those names only.
- The names the flow reads at the sends that spell them are refused by the runtime when a computed send selects one
  (`flow_guard_names`, emitted as two texts and given to `mrbbc_send_guard_init` first thing in `mrb_irep_0`, only when
  the flow is on and the program has such a send). Strict, whatever the receiver's method is: the names `flow_refusal`
  refuses or checks by their spelling alone (`kFlowComputed`: the send family, `method` and the other Method makers,
  `define_method`, `instance_variable_set`, `remove_instance_variable`, `allocate`, `each_object`, the evals, `binding`,
  `callcc`; `inject`, `reduce`, `to_enum`, `enum_for` and `to_proc`, which call a method by a Symbol), and `initialize`,
  whose parameters have the kinds the `new` sites give. Refused when the receiver has no method of the program's of the
  name (the builtin would answer; a method of the program's is selected as any other): `require`, `require_relative`,
  `load`, `autoload`, `new`, `include`, `extend`, `prepend`, the `attr` family and `instance_variable_get`. The error is a
  NotImplementedError that names `--no-send-guard`.

`LITERAL_SEND`: a send of the family with a literal name (`send(:load_frame, x)`, `o.public_send(:m)`) is the call of that
name, and is lowered as one (`call_shape`, `lower_send_family`). It used to turn the facts off as a rebinding of methods
(`type_class_prepare`) although a computed send did not. Now it is no rebinding site when a computed send is none and
the name is neither a rebinder's (`send(:define_method, ...)`, `send(:extend, M)`: still off) nor one of the guard's
names (`send(:new)`, `send(:instance_variable_set, ...)`, a nested `send(:send, n)`: still off, as there is no runtime
check on a literal). What makes it sound is what makes a computed send sound, which may select the same name with any
receiver and arguments: in the fixpoint the site is a `send_sites` entry of the one name, so the methods of that name the
receiver may have take anything (also a private one, which a plain call could not reach) and the result has no kind. The
site's register facts are dropped for its lowering, since the operands move down a register over the name. `__method__`
given to `enum_for` or `to_enum` is read as the literal the lowering makes of it (the method's name, or nil).
`run.sh`'s `type_flow_send` table has the rows (`literal`, `literal_public`, `literal_block`, `literal_guarded`,
`literal_rebinder`, `literal_nested`, `method_name`); `type_flow_literal_send.rb` runs one.

`Struct.new` of more than fourteen literal members passes the names in an Array (`ARRAY`, then a send of n = 15):
`struct_names` reads that form too, so the class has static readers and writers and no run-time accessor
(`struct_wide.rb`; an Array the program computes is still the run-time kind). DOOM Ruby's `Drawseg` has nineteen, and
with it the program had "methods defined at run time".

The check runs where the runtime looks a computed name up (`mrbbc_find_dyn`, also for a name with an id past the symbol
table, and `mrbbc_send_splat`'s lookup), after the lookup and before the answer is kept: a refused name is never in
DYN_SEND_CACHE, DYN_SEND_CELL or SPLAT_KEPT's answers, so a kept hit needs no check and costs what it did. A send whose
name is one of a few literals may be bound without the runtime's lookup, so a guarded name among them turns the flow off
at build time instead. The rebinders stay `static_dyn_check`'s.

`METHOD_BUILTIN`: `method(:name)` of a literal name of a builtin that reads or stores an element, compares or counts
(`[]`, `[]=`, `<<`, `push`, `fetch`, `key?`, `include?`, `size`, `length`, the arithmetic and comparison operators, `to_s`,
`to_i`, `inspect`) leaves type flow on too. The Method runs the builtin on the receiver with arguments the flow does not
see: the receiver's Array or Hash is out of the flow at the `method` call (as at any call the flow does not know), and a
method of the program's of the name takes anything. Any other builtin's name still turns type flow off.

`IVAR_SET`: `instance_variable_set` does not turn type flow off where the variables it may store are known.

- A literal name (`x.instance_variable_set(:@v, y)`, any receiver): the variables of that name have no kind, in every
  class (`g_flow.ivar_none`).
- A computed name in self, in a method (or a block that runs with the method's self) of a class: no variable of the
  classes self may be of has a kind (`g_flow.ivar_any`: the class, and by `flow_ivar` every class above or below it). In
  a method of a module: of every class that has the module among its ancestors or a mixin the lowering could not name;
  not in a program that names `extend` (an object's own class is then not known).
- A computed name in any other receiver (`g_flow.ivar_sites`): the fixpoint adds the receiver's class to
  `g_flow.ivar_any` where it has a kind; a receiver of no known class, or a class or module itself, leaves no variable
  of any class with a kind (`g_flow.ivar_all`): the parameters, results and Array elements keep theirs. The value
  stored is out of the Array flow.
- A class variable's name and `remove_instance_variable` turn type flow off, as before. A computed send of
  `instance_variable_set` is the guard's (`COMPUTED_SEND_GUARD`).

`RUNTIME_READERS`: an `attr_reader` (or `attr`) of names known at run time does not turn type flow off when every one is
made in the body of a class of the program's, or in a block of that body that runs with the class as self
(`flow_dyn_readers`; `g_flow.dyn_classes` has the classes). Such a reader is a method of that class or of a subclass, so a
receiver that may be an instance of one of the classes, of one above or of one below (`flow_dyn_reach`: any receiver but a
number, a boolean, nil, a class or a module itself, or an instance of a class apart) may run it:

- a call with no argument on such a receiver gives anything (`flow_result`, which the lowering gives the count of
  arguments), whatever the program's methods of the name return;
- an Array stored in an instance variable of such a class, by a store or a writer, is out of the flow (the reader hands
  it out);
- no variable of such a class counts as set by `initialize` (INIT_HELPERS): the reader may be the method a call in an
  `initialize` runs.

The variables keep their kinds (a reader stores nothing). A site in a `def self.name` of such a class's body (or in a
`class << self` def) counts as one of the class's: self there is the class or a subclass, never a singleton class.

`RUNTIME_WRITERS`: with an `attr_writer` or `attr_accessor` among those sites, the classes also get stores of no known
kind: no variable of theirs has a kind (`g_flow.ivar_any`, as IVAR_SET's computed name in self), a call of a `name=`
with one argument on a receiver that may reach one gives anything, and an Array given to such a call is out of the flow.

An accessor made in a module's body or method, in a `class <<` body, in another object's method, on a receiver other
than self or by a computed send, a Struct of members known at run time, a program's own `attr_*` and `define_method`
still turn type flow off (`Shared::dyn_other_scope`): self there may be a singleton class or any class, and the calls on
classes and `new` would lose their facts too. With the classes known, the flow takes a send to an Array or a Hash of a literal
as the builtin's (`arrs_core_name`), as in a program without such readers; the lowering of that send is not changed.

A `require` turns type flow off unless the build says that every file one names is compiled in (`--closed-requires`,
`MRBBC_CLOSED_REQUIRES`, which a build of several sources sets). A build of one source that is a bundle of the whole
program says so with `closed_requires: true` (`ScriptWorldMrbbcBuild.build`): optcarrot's bundle does, as its remaining
requires (`zlib`, `stackprof`) name no file of it and are no-ops in the lowered program.

`METHOD_COMPUTED`: `method(name)` of a name no literal gives is a computed send its Method's callers make later. The site
is one of the guard's (`g_flow.send_sites`, `method_sites`): every method the receiver may have, of any count of
parameters, takes anything, an Array the receiver is leaves the flow, and the runtime makes the guard's test where it
makes the Method (`mrbbc_method_new`: "a computed method of 'name' is not supported ..."). `public_method` of a computed
name, and a Method given as a block argument (`&m`, "a computed block argument"), still turn type flow off.

The splat form (`send(*args)`, `mrbbc_send_splat`) makes the same two tests where it looks the name up
(`send_splat_rest`): the static test of a rebinder's name (`static_dyn_check`; a name the program does not use
statically misses the lookup there, and is a NoMethodError or a builtin's call) and the guard's.

`ALIAS_BY_NAME`: the flow reads the calls by name (`send`, `instance_variable_set`, `define_method`, `method`, `new`,
`require` and the other guarded names of `COMPUTED_SEND_GUARD`) at the sends that spell them. An `alias` or `alias_method`
of one of those names, or of such an alias, is that call under a name the flow does not read, so the program has no
type flow ("an alias of a call by name"); nor with an `alias_method` whose two names the lowering does not read (computed
names, another receiver: "an alias of a computed name"), which may be one and names a body no send was read under. A
computed send may not select `alias_method` (the guard's strict names). `method(:send)`, `public_method`,
`instance_method`, `:send.to_proc` and `&:send` turn type flow off by the rules above.

`CORE_RESULTS`: the kinds of what builtins give are the lines of `tests/mrbbc/runtime/mrbbc_core_results.inc`, which the
lowering's table and the runtime's check both include. An `ANY` line holds whatever the receiver is, and is taken for a send
of a name only core has (no method, accessor, Struct member or alias of the program's, and no native spells it): `!` and
`!=`, the predicates (`nil?`, `empty?`, `is_a?`, `include?`, `key?`, `respond_to?`, ...) true or false, `to_f` and Math's
functions a Float, `to_i` and `ord` an Integer, `gsub` and `tr` a String, `split`, `keys`, `chars` and `bytes` an Array. A line
of a class (`INTEGER`, `FLOAT`, `STRING`, `ARRAY`, `HASH`) is taken for a receiver the flow proves of exactly that class,
whatever the other classes' methods of the name give, when no method of the program answers it there (`core_program_free`,
as `ARRAY_ELEMS`'s builtins): an Integer's bit operators and `%` with an Integer or Float argument, `-@`, `abs`, `floor`,
`ceil`, `round`, `truncate`, a Float's the same, and `size` and `length`. Unknown receivers get no kind from these. Names
left out because the builtins do not agree: `===` (`Proc#===` is the call; Kernel's `===` of an object calls its `==` and
hands on whatever that gives), `&`, `|`, `<<`, `+` and the other operators, `to_s` and `inspect` (`Exception`'s message),
`floor` and friends of an unknown receiver.

A test build checks the lines: `--check-core-results` (`BC2CPP_MRBBC_CHECK_CORE_RESULTS=1`) puts a call after every send
that a line covers, which a runtime built `-DMRBBC_CHECK_RESULTS` asserts (`mrbbc_check_result`, which aborts with the name
and the classes); without the macro the calls do nothing, and without the switch there are none. Run the lowering suite
with both (`MRBBC_LOWER_FLAGS=--check-core-results RT_CFLAGS=-DMRBBC_CHECK_RESULTS`) after adding a line, and add the
line's edge cases to `tests/mrbbc/lower/core_results.rb`.

`==` of two kinds the flow does not know is true or false by the same rule; `<`, `<=`, `>` and
`>=` may also be nil (`Module#<`), and have no kind in a program with `method_missing`; two numbers compare to true or
false. A receiver that may have readers made at run time is not covered, nor is one that may reach `method_missing`.
An Array (exactly one: a literal's, or a variable the flow has as one) times an Integer is a new Array (`[0] * 16`), where
no `*` of the program's or a native's can be the Array's.
`--no-flow-core-results` turns it off. Variables with a kind: optcarrot's PPU 23 of 70 before, 35 after; DOOM's Renderer
10 of 47 before, 13 after (before `Array#*`). With `Array#*`, optcarrot's `@bg_pixels`, `@output_color` and `@sp_map` are
Arrays and its frame is 0.8M instructions shorter (33.3M in all).

`UNPACK_KINDS`: what a multiple assignment reads from an Array (`AREF`) has the element's kind, and nil past the end, when
the Array is (1) a literal made in the same straight line that nothing but these reads has used since, and that no block reads
or writes, or (2) a constant that is one frozen literal: its name is assigned once in the program, by `ARRAY`, `freeze`,
`SETCONST` with no jump between, `freeze` is the builtin's, and the program has closed constants and no `const_set`,
`remove_const`, `autoload` or `const_missing`. A constant that is not frozen has no kinds, whether or not anything changes
it; an element that is itself an Array or a Hash has none either. `--no-unpack-kinds` turns it off. It changes nothing in
optcarrot (`DUMMY_FRAME` and `BOOT_FRAME` are not frozen, and its computed `const_get` can reach them) or in DOOM.

`UNPACK1_KINDS`: `x.unpack1(format)` gives a number or nil where the format is a literal of one number directive (`c C s S
v n` a small Integer; `l L q Q j J i I V N U` an Integer; `e E f F d D g G` a Float), with any of `_ ! < >` and a count or
`*`. Only String has the builtin (`mrbbc_unpack1` raises NoMethodError on any other receiver) and it answers nil when the
String is too short, so the receiver's kind does not matter; no method of the program or of a native may have the name, and
no method_missing may take the send. Any other format, a computed one and `a2`, `vv` or `x2v` give nothing.
`--no-unpack1-kinds` turns it off. DOOM's map lumps are read this way: with it and `INT_ITER_DROP`, 12 of MapData's 14
variables have a kind (8 before) and the Vertex, Seg, Sidedef, Subsector and Node Arrays are followed.

`INT_ITER_DROP`: the value of a block given to `times`, `upto` or `downto` on a receiver of no known kind is dropped, so an
Array the block ends with (`n.times { @list << x }`) stays followed. The name must be the builtins' alone (no method,
accessor, Struct member, alias or native of it) and the program must have no `method_missing`: then the method that runs is
Integer's (or String's `upto`), which keeps no block's value, and any other receiver raises. `each` and the rest keep their
rule (a receiver of a core class itself): an Enumerator's `each` hands the block to `map`. `--no-int-iter-drop` turns it off.

`ARRAY_NEW`: `Array.new` with up to two arguments, on the constant `Array` that binds the builtin (no class or assignment of
that name, no `new` of the program's), is exactly an Array, of its own site of `ARRAY_ELEMS`. Its items are the second
argument; nil with a size alone; unknown with a block (the block's values are lost) or with one argument that may be an Array
to copy. A block that `break`s gives the send another value, so such a call has no kind. `--no-array-new` turns it off.
DOOM's Renderer has 28 of 47 variables with a kind (13 before), and with `INIT_FREE_BLOCKS` 8 of them may be nil (28 before).

`INIT_FREE_BLOCKS` (`INIT_HELPERS`): a block of `initialize` with no instance variable, no call on self, no self as a value,
no closure and no `return` can hand nothing of the object on, whoever is given it; and `warn`, `puts`, `print` and `p` as
self calls are Kernel's where the program has no method of the name and no `method_missing`. Neither ends the walk. An
`Array.new(n) { }` block runs before the call returns, as a builtin's block on a literal does. `--no-init-free-blocks` turns
it off.

A method of a followed Struct class may read a constant (`flags & FLAGS[:SOLID]`) and index what it reads: the instruction
names self as its scope, and hands it nowhere. No member of DOOM's map structs has a kind yet: a struct read from
`@subsectors[node_idx & ~SUBSECTOR_FLAG]` is not followed (the index may be false or an Integer to the flow), a Sector's
Array is lost at a `<<` of a value of no known kind, and a Linedef's at a `yield`.
`INT_OPS` (`--no-flow-int-ops`): `&`, `|`, `^`, `<<`, `>>` and `%` of an Integer and an Integer give an Integer, where
nothing of the program's or a native's answers the name for an Integer. Two small integers give a small one by `&`, `|`, `^`
and `%`, and a small left operand by `>>` of a literal count of 0 or more. A maybe:Integer receiver counts for `<<`, `>>`
and `%` (nil has none of them), not for `&`, `|`, `^` (`nil & 1` is false).

`NIL_ARITH` (`--no-flow-nil-arith`): `+`, `-`, `*` and `/` with an operand that may be nil, the other kinds numbers, give
what the numbers give: a nil right operand raises, and a nil left one does when NilClass has no method of the name and there
is no `method_missing`. An element read is always maybe:, so an emulator's sums of elements had no kind.

`ITER_PARAMS` (`--no-flow-iter-params`): the parameter of a block given to `Integer#times`, `upto`, `downto` or `step` is an
Integer (small when the receiver, and for `step` the limit and step, are; `step` needs all three Integers), and of `each`,
`map` and the like on a Range literal made just before with two Integer ends. The call must run the builtin (the test
`BLOCK_UPVARS` uses), and a Range's `each` must be the builtin's too.

`MAP_SITES` (`--no-flow-map-sites`): `map` or `collect`, with a block written at the call, of an Array or Range literal made
just before, makes an Array of a site of its own (`ARRAY_ELEMS`) whose elements are the block's values. Not with a `break`
in the block, and only where the program and its natives have no method of the name at all (an Array's and a Range's `map`
are `Enumerable`'s, which a module's method of the name may replace) and the receiver's `each` is the builtin's. It is decided from the instructions
alone. A `map` of any other receiver gives an Array with no element kinds, as before.

Measured on optcarrot (2027-01-01, callgrind, 180 less 60 frames): sends with no receiver kind 1230 of 2003 before, 1192
after; variables with a kind PPU 40 of 70 before, 44 after, APU 10 of 21 before, 12 after, CPU 6 of 31 both. Instructions a
frame 31.45M before, 31.39M after, all of the gain from `MAP_SITES` (PPU's `@name_lut`, `@attr_lut`, `@nmt_ref`,
`@sp_map_buffer`). `run.sh`'s `type_flow_counts` table has the rows of the four rules; `flow_map_sites.rb`,
`flow_int_ops.rb` and `flow_own_ops.rb` run them.

What keeps optcarrot's hot variables without a kind: CPU's `send(*DISPATCH[@opcode])` may run any method of CPU, so no
parameter of CPU's has one; what CPU reads from memory goes through `Method#[]`; and the PPU's and APU's registers are set
from what CPU writes. None of the four rules reaches those.

With `--type-flow-in`, a note says why there is no type flow. `--no-type-flow` turns it off, and `--report-facts` lists the kinds.

What a kind covers:

- the leading required parameters of a method, also one with optional parameters, a rest or keywords (not one with required
  parameters after a rest);
- a local across a `next` or a `break` of a loop, unless the jump leaves a `rescue` or an `ensure`;
- a value constant read through its module (`Codes::ADD`), as a bare read of the name;
- an instance variable of a class whatever a module, a class object or another class stores under the same name. An
  `attr_writer` that code outside the flow may call gives its own class's variable any kind.
- a local past a `begin`/`rescue` (not an `ensure`), a splat (`f(*xs)`, `[a, *xs]`), a `super` and a `yield`;
- a module nested in a module (`Game::Tools.on?`), and a method of a `class << self` in a class's or a module's own body: the
  class's or module's own, as a `def self.name` is, unless the body changes a visibility by name or aliases;
- a constant several scopes define, read where the source nests it in one of them (`LEXICAL_CONST`): the innermost enclosing
  scope's. Not from a `class A::B` body, which `A` does not enclose;
- a parameter given one of several classes of a family: `klass.new` makes an instance of the family, and reaches no other
  class's `initialize` (`CLASS_JOIN`);
- a parameter the body never sets again, read in a block: its kind whenever the block runs, kept or not;
- `freeze` of an Array, a String or a Hash: the receiver's kind.

`ARRAY_ELEMS` follows each Array and Hash literal the program makes (a site): the kinds of what the program stores in it,
through locals, parameters, instance variables, results, block parameters and a block's reads of its method's locals
(`BLOCK_UPVARS`), and keyword parameters from the calls that name them. A read of an element then has that kind (or nil), and
a builtin on the Array or Hash needs no check for a method of that one object. A site is given up, with every kind it had,
when a value of it reaches code the flow does not follow: a native, a builtin that keeps or hands on its argument, a method a
Symbol may name, a block kept past its call, `ObjectSpace`. `--no-array-elems` turns it off. `MRBBC_FLOW_STATS=1` prints the
rounds, the sites kept and where each instance variable's site was lost; `MRBBC_FLOW_BODY=NAME` the kinds before each
instruction of the methods of a name; `MRBBC_FLOW_WHY=NAME` (or `@name`) the call or store that leaves a parameter or a
variable without a kind.

A value that is nil or of one kind has no fact the lowering reads, but its send has: `NIL_SPLIT` tests the receiver for nil, then
lowers the send as the kind alone would (the class's method, the variable's slot, the builtin). Nil takes the send as written.

`EXACT_CORE_SEND`: a receiver the facts prove a value of a core class itself (an Array literal's, a String, a Hash, an Integer)
takes the builtin with no lookup, also for a name classes of the program define. Not for a name a module defines while the
program calls `include`, a top-level method's, or a native's without `--no-core-natives`.

#### Splat sends of a constant table's rows

`ROW_DISPATCH` (`mrb_lower_rows.hpp`, `row_dispatch` in `mrb_lower_send.hpp`; `--no-row-dispatch`,
`BC2CPP_MRBBC_NO_ROW_DISPATCH=1`) takes `send(*TABLE[i])` (or `__send__`), a computed send of a row of a constant
table, such as an interpreter's opcode table.

The rows are predicted, not proved. A small evaluator runs the program's top level and class bodies when the first such site
is lowered: literal Arrays, Hashes, Symbols, Integers and Strings, `each`, `each_with_index`, `map`, the program's own
class methods and a few operations of those values. It goes on past what it does not know (an unknown condition falls
through), so it may predict wrong rows or none. Soundness rests on the code at the send alone: it compares the index with
the table's size, then the Array found at run time with the predicted row, element by element (a Symbol's word, a small
Integer's), and only when all are equal stores the arguments and lowers `send(:name, ...)` of those literals. Any other
index or value takes the send as it was, so rows changed at run time, a program's own `[]`, and wrong predictions cost
speed only. Taken for a table of at most 1024 elements, rows of at most 8 (a program method's name, then Symbols and small
Integers), at most 256 distinct rows and one table of the constant's name. Off in module mode, in layouts without word
values (16), under `--no-ic`, and in a program that names `ruby2_keywords` or defines `send` or `__send__`. A predicted
call that the lowering refuses leaves its row to the send.

`ROW_ENTRY`: a method a row's arm calls that sends one of its parameters as a name (`send(mode, true, false)`,
`send(instr)`) is lowered again for the row's Symbols, as `mrb_m<n>_t<1000+k>`, within a budget of 20000 instructions
for all of them. Only a row's arm, which verified the Symbols, calls such an entry: where the body never writes the
parameter (no block, no rescue, no instruction with the register as its first operand) the send is the literal one,
otherwise it is tested for the predicted Symbol first.

optcarrot (`send(*DISPATCH[@opcode])`, 256 rows): 31.46M to 29.87M instructions a frame, binary 6.34 MB to 6.96 MB.

#### Struct members

`STRUCT_FLOW` (`mrb_lower_struct_flow.hpp`, `mrb_lower_struct_prepare.hpp`; `--no-struct-flow`,
`BC2CPP_MRBBC_NO_STRUCT_FLOW=1`) gives the instances of `Name = Struct.new(:a, :b)` (with a block or not) a kind in type
flow. Each class is one site of `ARRAY_ELEMS`, so an instance is followed into locals, variables, parameters and Arrays of a
literal by the same rules, and one the flow loses (a global, a Hash value, a method the flow does not follow, `send`) leaves
every member of the class without a kind. An instance in a register of no known kind is therefore never one of a class that
still has member kinds. Member kinds join what `new` is given (a missing argument is nil), the writers, and `[]=` (a literal
key: that member; any other: all of them). Readers and `[]` give them. `dup` and `clone` give the class again. `to_a`, `each`,
`inspect`, `==` with a `==` of the program's and the like keep the member kinds but drop what the Arrays held in the members
hold. Elements that are instances stay in their Array through a read by an Integer, a push, and a block of `each`,
`each_with_index`, `map` and the like whose parameter got the element; any other way out (`find`, `sort_by`, `[0, 1]`,
`first(n)`, a splat) loses the class. The lowering outside the flow sees no struct kind.

A class is not followed when: its name is defined more than once (so reopening it counts), is used as anything but `new`,
`===`, `members`, `is_a?` or a namespace; its block has more than plain `def`s that read members and take no `self`; a `def` or
member has the name of a Struct or Object method (`initialize`, `[]`, `each`, ...); `keyword_init`; or the program names
`ObjectSpace`, `Marshal`, `const_get` or `constants`. `class X < Struct.new(...)` and `class Y < X` are not covered: a
superclass that is an expression or not a known class turns type flow off altogether, as before.
`MRBBC_FLOW_STATS=1` prints each class, its members' kinds and where it was lost.

Measured gain on Doom and optcarrot: none (Doom 55.17M instructions a frame with and without). Doom's Structs are read with
indices unpacked from the WAD, which have no kind, so `@vertices[seg.v1]` may as well give a sub-array, and the classes are
lost. Tests: `tests/mrbbc/lower/struct_flow.rb`, `struct_flow_open.rb`.

#### Methods specialized by argument types

MMC generates each method once per tuple of argument types. mrbbc lowers each method once (`mrb_m<n>`), and inside that
body nothing is known of a parameter: every operator on one tests for a small integer and a Float at run time. A method can also have
specialized entries, `mrb_m<n>_t<k>`. Each is the same body lowered again, with the type facts of its parameters seeded.
A call site whose arguments' facts are proved calls the matching entry. The code is in `mrb_lower_plans.hpp` (`spec_site`,
`spec_call`, `spec_body`, `spec_hot`, `spec_useful`, `spec_loops`, and the `seed` of
`type_facts`) and `mrb_lower.cpp` (`spec_lower_entries`).

**The facts.** At a `SEND` or `SSEND` with 1 to 14 positional arguments and no keywords, the type facts give the kinds of
`R[a+1] .. R[a+n]` (a small integer, an Integer or a Float; `spec_site`). An entry seeds them as the facts of `R1 .. Rn`
after the body's `ENTER`. `type_facts` then runs as usual, so a parameter loses its fact where the dataflow says: when it
is written (`x = x.to_s`, a multiple assignment), or where program code may run and a nested block sets it (`SETUPVAR`). The
operators keep every path that the facts allow. An Integer parameter is any Integer, so `+`, `-` and `*` still test for
overflow and box the result, or make a Bignum, as the generic body does. A small integer parameter skips only the tag
test.

**The call.** The lookup is unchanged (`mrbbc_find_ic` and the others). In `emit_method_branches`, the branch of method m
calls `mrb_m<n>_t<k>` instead of `mrb_m<n>` (`spec_call`, one line at the branch). The argument vector, the block, the count
and the keyword flag are the same, and so is the rest of the call: `multi_ret`'s and `flt_ret`'s requests are taken by
the entry's `root_frame` as they are by the generic one. The arguments stay boxed values, so the caller and the entry share
no state, and the nfcast-rb tiers need nothing. Every other path calls `mrb_m<n>`: another id (a redefinition, a
`define_method`, a subclass's method), `method_missing`, `send` and `__send__`, the shared dispatcher (`--shared-dispatch`
with several methods of the name), `super`, a call with a block (`pblk_*`) or with fused array arguments (`vargs_*`), a
splat, keywords and a count that differs from the body's.

**Which methods** (`spec_body`): a program body with required parameters only (a `&b` is allowed), no catch table, and at
most 200 instructions with a loop or 60 without one. It cannot be an accessor, a `define_method` body, a run-time accessor
or a pruned body. An entry is made on the first call that asks for it (`spec_call`), when four conditions hold:

- the method has fewer than 4 entries;
- the entries of the module stay within 4,000 instructions;
- the site is hot (`spec_hot`): it is in a loop of its function or in a block, or the body has a loop of its own or
  calls its own name;
- the seeded facts prove more than the body's own facts at one of its operators or at one of the arguments of its calls
  (`spec_useful`).

Otherwise the site takes an existing entry whose facts are weaker: no fact, or an Integer for a small integer. If there is
none, it calls the generic entry. An entry's own calls can ask for entries too. `fib(n - 1)` in the `(small integer)`
entry of `fib` asks for the `(Integer)` one, which calls itself. `spec_lower_entries` lowers them after the blocks, until
none is pending.

**Unboxed Float arguments.** See "Float arguments passed unboxed, and cheaper specialized calls" below.

`spec_arg_types.rb` covers several cases:

- Integer and Float entries, with overflow into boxed Integers and Bignums at the edges of the layouts' small ranges;
- NaN and the infinities, floor division and its remainder, and division by zero;
- recursion, and more argument kinds than entries (String and Array arguments too);
- a parameter retyped in the body, by a block and by a multiple assignment;
- a `&b` method with and without a block, and a wrong count;
- a subclass's override with `super`, `method_missing` and `__send__`;
- a redefinition by `define_method` while the caller's loop runs, then by `def`.

`rterr/spec_arg_types_raise.rb` covers an uncaught error raised in an entry.

Not done:

- facts of `self`'s class;
- an entry for a call with a block, a splat or keywords, or for a method with optional parameters;
- facts other than the three numeric kinds (a String, an Array, an instance of a program class);
- entries chosen by a guard at run time, where the caller has no fact: that would need the facts of a passed guard (branch
  refinement).

#### Float arguments passed unboxed, and cheaper specialized calls

An entry `mrb_m<n>_t<k>` whose fact for a parameter is a Float takes the double, not a box, and keeps the parameter
as an unboxed Float local (`flt_local`). A caller that holds the argument unboxed passes the raw double and makes no box.
The code is in `mrb_lower_plans.hpp`: `spec_farg_param`, `spec_farg_pure`, `spec_farg_site`, `spec_farg_prelude`,
`spec_farg_call`, `spec_farg_fallback`, `spec_farg_take`, `spec_farg_materialize` and `spec_farg_leave`. Each hooks
in with a line or two: in `lower_irep`, its `unboxed_reader`, its `materialize` and the `SEND`; in
`emit_method_branches`; and in `root_frame`.

**Which parameters** (`spec_farg_param`). These conditions hold only for layout 8 on a 64-bit target and layout 4 on a
32-bit one (`flt_inline`):

- the body has no catch table;
- no nested irep reads or sets the parameter;
- no instruction of the body writes it.

Under these conditions, the parameter's flag is the constant true for the whole body. Nothing has to merge or reset it.

**The protocol.** It is static, so no state is shared between the caller and the entry through the IR's globals or the
runtime, and both nfcast-rb tiers need nothing. Only `spec_call` calls an entry, so every call of one goes through
`spec_farg_call`, which works as follows:

- The branch passes, as the entry's block, a raw slot of the caller's frame (`farg<pc>_<m>`, which the collector does
  not scan). A call lowered into a protected region's function (the body, a clause or the ensure of a `begin`; seen for a
  `begin` inside a block) has the slot in that function, which declares it next to its `felog`: the entry is the slot's
  only reader, so it need not outlive the call. The region function used to leave it out, and the emitter refused the
  IR ("slot farg... not declared"); `spec_float_args_rescue.rb` covers it.
- Word 0 of the slot is nil's word. The entry copies it into its block register, as it would for a blockless call.
- The double of each parameter the entry takes goes at `8 * position`.
- An argument the caller holds unboxed gives its double, and its place in the argument vector is set to 0.
- Any other argument gives the double of the Float in its place. The facts prove it a Float, so it is loaded without a
  test.

The entry loads the doubles before anything can raise or call (`spec_farg_take`). A read of the parameter that needs a
value, such as an argument of a call, a return or `equal?`, boxes it (`spec_farg_materialize`). The read keeps the
caller's box when the place in the vector held one, and makes one otherwise. At its leave, the entry writes that box back
to the caller's vector (`spec_farg_leave`). After the call, the caller's local that the argument came from adopts that
box if it still holds the same bits. So a Float stays one object, as when the caller boxed it: `x.equal?(y)` and identity
are kept.

A parameter that only Float operators read (`spec_farg_pure`: each read is a `MOVE` into a temporary consumed by
`+ - * /` or an ordering) has neither the leave copy nor the caller's adoption.

At a call whose arguments are unboxed, `unboxed_reader` leaves an argument unboxed only when a method of the name has an
entry for the call's facts that takes it (`spec_farg_site`). That check runs `spec_pick`, so it makes the entry as the
branch would. Before the branches, `spec_farg_prelude` boxes such an argument into its register and its place unless the
id is a method whose entry takes it. If no branch code takes the arguments (the `--shared-dispatch` path, or another way
of lowering the send), `spec_farg_fallback` boxes them before the call. In both cases the call sees what it saw before.
Redefinition, `define_method`, `send`, `method_missing` and `super` all reach the generic `mrb_m<n>`, which gets boxes.

**Cheaper calls.**

- The send cache's inline hit (`emit_find_ic`) reads `SendIC` at fixed offsets, and `mrbrt.c` asserts the layout
  (`send_ic_offsets`).
- `spec_call` takes an entry only for a send with no keywords and with the body's count of required parameters. An
  entry therefore binds its frame without testing the count or the keyword flag, and without the
  `mrbbc_method_enter_bind` path (`spec_bind` in `root_frame`).
- Facts reach `emit_unboxed_use`. An operand that the facts prove a Float, or a small integer, is read as a double
  with no tag or header test.

`spec_float_args.rb` covers these
cases:

- the methods `dot`, `clamp` and `lerp`;
- a parameter that is returned, passed on, compared by `equal?`, or read by a nested call;
- 14 parameters, and Float and Integer arguments mixed;
- an instance method;
- NaN, the infinities and -0.0;
- a redefinition by `define_method` and by `def` while the caller's loop runs;
- collections between the calls.

Not done:

- a Float parameter that the body writes, that a block reads, or in a method with a catch table;
- layouts where a Float is not one word (16, and 8 on a 32-bit target);
- the remaining cost of a call:
  - `mrbbc_frame_link` and `mrbbc_gc_leave`, which link the frame for the collector and also take the pending alias
    owner of an aliased method, so a frameless entry has to handle that;
  - `mrbbc_unwinding` after the call;
  - the `mrbbc_fret_*` handshake of a Float return.
- an entry for a call with a block, or for a method with optional parameters;
- facts of `self`'s class;
- entries chosen by a run-time guard.

#### Accessors at their call sites

miura1729's catalog of the JIT's optimizations ("mrubyのJITの最適化事典", <https://qiita.com/miura1729/items/391e6d86dec94f4322cc>,
linked from the overview "mrubyのJITの概要", <https://qiita.com/miura1729/items/a1828849ec8fec596e74>) names accessor inlining
the one that helps most where it applies: a method of three instructions whose second is `GETIV` or `SETIV`. In mrbbc the
branch of a send site's dispatch that the lookup picks for an
accessor `attr_reader`, `attr_writer` or `attr_accessor` defines (`Shared::accessors`, `emit_method_branches`, `emit_accessor_inline`) reads or writes the receiver's instance variable itself, through
an inline-cache cell of that site (`emit_getiv`'s cell check in the lowered code, `mrbbc_setiv_ic`); a writer gives its
argument. The lookup (`mrbbc_find_ic`) still chooses the method and checks the count and the visibility, so a
redefinition, a subclass's override, an alias and a frozen receiver behave as at any other send. The runtime's `check_arity`, on the
hit path of every send, moves its error message out of line (`arity_error`), so the hit needs no stack frame of its own.
`accessor_inline.rb` and `rterr/accessor_inline_frozen.rb` check it.

The catalog's other entries, as mrbbc stands:

| JIT optimization | mrbbc |
| --- | --- |
| boolean unboxing: `LT` then `JMPNOT` test the flags | Fused (above) |
| literal folding: `LOADI R2, 0; EQ R1` compares with the constant | KnownInts (above) |
| guard removal from the types the trace knows | KnownInts for constants, type facts (small integer, Integer, Float) merged at joins; a self's class is not tracked |
| overflow: compile as if none, invalidate the code when one happens | tagged `+`/`-` with an overflow test; the runtime boxes the result |
| `MOVE` removal: the destination is an alias of the source | QBE forwards the store of a `MOVE` to the next load already; the store stays (a later read may need it) |
| `LOADI` writes no type tag when the register held an integer | not needed in the word layouts (the tag is in the word) |
| `SEND :call` and `CALL` merged | `b.call` on a block parameter is a yield (see "Blocks") |
| method redefinition: patched entry points and callers | method epochs invalidate the send and ivar caches (see "Lookup speed") |
| `LAMBDA` Proc objects pooled; one-element `*args` kept unboxed (<https://qiita.com/miura1729/items/f6bab26eecfa1ebc78a8>) | not done: both need an escape proof of the Proc or the rest Array |
| method inlining in general | not done (the JIT's own author calls it the source of most of its bugs) |

[mrbbc-miura-survey.md](mrbbc-miura-survey.md) covers the rest of the author's work, including his blog series on the JIT
and his ahead-of-time compiler mruby-meta-circular. It also has a plan for what mrbbc takes next.

#### Small items a battle simulator's profile showed

`tools/battlesim/rpg2k.rb` against its C++ twin (`tools/battlesim/README.md`):

- `-x` of a small integer is `2 - w` on the tagged word, in place. The least small integer, whose negation is none, and any other
  receiver take `mrbbc_send0` as before (`uminus_inline.rb`).
- `Math` is a core constant (`CORE_CONSTS`) when its gem is in the build, so `Math.exp` reads it once at the start, not by name at
  each call; and `mrbbc_math1` compares a function's first byte before the `strcmp` (`not_inline.rb`).
- `mrbbc_setiv_ic` looked the variable's name up each time the variable was not set yet, once per variable in every `initialize`.
  When the cell's class has the slot it is taken by the layout's symbol (`obj_ivar_add_at`; `ivar_first_set.rb`).
- An Array that grows from empty starts with room for 8 items.

#### Integer division inline

`/` and `%` on two small integers run inline in the word layouts (`emit_binop_fast`). The code untags both operands,
divides with `cdiv` and `crem`, and moves the quotient and remainder toward minus infinity when the remainder and the
divisor differ in sign. A divisor of 0 or -1 takes the runtime path.

`builtin_op` counts Integer's `%`, `&`, `|`, `^` and `>>` as builtins, as it counts `+` and `/`. Two things
follow:

- These operators skip the method lookup.
- A top-level `def %` (an Object method) does not shadow `Integer#%`, which matches mruby.

`int_divmod_fast.rb` and `int_op_shadow.rb` check it.

#### Floats

The word layouts box every Float. Three things keep a Float loop out of the runtime's operator dispatch and
the allocator, with no change to what a program sees:

- `mrbbc_binop` (the slow path of every lowered operator) first checks for a Float with a Float or an Integer under
  `+ - * /` and the comparisons. That check is small enough to need no stack frame; everything else goes to
  `binop_rest`.
- A boxed Float comes from the object pool's free lists (`raw_alloc`, "the collector"), not from `malloc`.
- A Float literal (`LOADL` of a Float) makes its box once, into a zeroed static cell of its site (`mrbbc_flt_lit`). Every
  later run loads the cell and copies it. The box is not on the collector's list and is born marked, so no collection
  frees it or traces into it. In layout 4 the box comes from the arena, so its address fits in 32 bits. In layout 16 a
  Float is no object and nothing changes.

A Float `==` or `!=` with the same bits on both sides is equal, NaN included. mruby tests identity first, and its
word-boxed Float's identity is its bits.

`float_fast.rb` checks Float with Float and with Integer, NaN, the infinities, and
literals in a loop and a block.

##### Floats in the lowered code

Where a value word is as wide as a pointer (layout 8 on a 64-bit host, layout 4 on a 32-bit one such as the Wio Terminal),
the lowered code also does Float arithmetic itself (`emit_flt_op`, after the integer fast path):

- **The test.** A word is a Float when it is 8-aligned, nonzero, and the header's kind byte is `GC_FLT`. With 4- and
  8-byte pointers that byte is 4 bytes before the object; `mrbrt.c` checks the place and the value 12 at compile time.
- **The operation.** A Float with a Float or a small Integer, or a small Integer with a Float, under `+ - * /`, `<`, `<=`,
  `>` and `>=`, runs on the doubles. A result is boxed by `mrbbc_flt_box`; a comparison stores `true` or `false`.
  Anything else (a Bignum, an object, `nil`) goes to the runtime as before.

The JIT's unboxed doubles and MMC's `mrb_float2` locals, for the temporaries an expression makes. `float_unbox` in
`lower_irep` picks an operator `+ - * /` whose result register R:

- is a temporary, not a local, so no block can see it;
- is read next by a Float operator (`+ - * /` or an ordering) in the same straight-line code;
- is written again, after that reader, before anything reads it.

In between, and after the reader until that write, there may be only loads, `MOVE`s, those operators and `ADDI`/`SUBI`,
none of them reading R. No jump may land there and no protected region may start there.

Such an operator's Float result stays in a double, with a flag that says it is there; R keeps its old value, which is still
a valid value for the collector. The reader (`emit_unboxed_use`) works on the double when the flag is set and its other
operand is a Float or a small Integer. Otherwise it boxes the doubles into their registers first and takes its ordinary
path, so a `nil`, a String or an object meets a boxed Float, as before. A reader can leave its own result unboxed for the
next one, so in `x * x - y * y + c` only the final sum is boxed.

`float_unboxed.rb` checks chains of operators with Floats and Integers mixed, a comparison reading an unboxed sum, `nil`,
a String and an object of the program meeting an unboxed result, and division by zero.

##### Float locals across a loop's back edge

A temporary stays unboxed only within straight-line code. A local
can keep its Float in a double too (`flt_local` in `lower_irep`), in a function with no catch table, for a local no
nested block reads or sets (no `GETUPVAR` or `SETUPVAR` of it):

- **The pair.** Such a local L has a double `dL` and a flag `fL` that says the Float is there, made at the very start of
  the function's body. The flag is a value of the lowered code, so it is right after any join and around the back edge
  without a dataflow; while it is set, L's slot keeps an older value, which is still valid for the collector.
- **Setting it.** A `MOVE` into L of an operator's unboxed result (`float_unbox` accepts such a `MOVE` as the
  result's reader) or of another such local copies the pair. A `MOVE` of L into a temporary whose reader is a Float
  operator copies the pair into the temporary's own `Unboxed` (a snapshot, so a later write of L does not change it).
- **Boxing it.** Any other read boxes L into its slot first (`materialize`: `mrbbc_flt_box`, then the flag is cleared).
  The loads, `MOVE`, `NOP`, `JMP`, the conditional jumps and the operators box only the locals they read; every other
  instruction boxes all of them. A load or any other `MOVE` into L clears the flag. A run of literal loads
  (`mrbbc_lit_run`) takes only loads into other registers then.
- **Dead temporaries.** A temporary that an operator left unboxed must not be read after its reader until it is written
  again. That is checked along straight-line code; in a function with no catch table it is a liveness analysis
  over the jumps (an instruction it does not model reads every register), so a sum whose `MOVE` into the local is
  followed by the loop's `JMP` qualifies.

`float_unboxed_locals.rb` reads such locals by an operator, a send, a return, a test, a block (the
local is not unboxed then), string interpolation, `==`, an increment and another local, with optional parameters, an
Integer result turning into a Float, a `break` with a value, Infinity and NaN, and a loop of the main program.

#### Symbols by the address of their name

The lowered code passes a name as the address of a static string, the same at every run of a site. `intern` and
`intern_lookup` keep a direct-mapped cache of 256 entries from that address to the symbol. An entry is filled only when the
address is the one `sym_names` keeps for the symbol. That string stays valid and unchanged for good, so a hit is right even
when the same bytes at another address name something else, such as a buffer reused for names built at run time.
`ivar_node` also returns at once for an object with no instance variables yet, as in `initialize`.

`sym_dynamic_names.rb` mixes names built at
run time with static ones.

#### Instance variables inline

An object's instance variables are values in slots, not nodes: an `MIvar` node (name, value, next, symbol) costs four
words or more, a slot one value. A class keeps a layout (`MClass.ivl`, `ivl_n` symbols, at most `IVL_MAX` = 255): slot
`j` of its instances holds the instance variable named `ivl_sym(c, j)`, or `IV_UNDEF` (the word 12 below `true`, which
the collector and the counts skip) while it is not set, and `obj_new` gives a new instance a slot for every name of it.

A program class gets its layout before its body runs, so before it has instances (`mrbbc_ivl_static`, at the class body's
EXEC): `ivar_layout_prepare` lists every name a SETIV or an attribute writer of the instance methods of the class, its
modules and its superclasses sets, in the order a new instance most likely sets them (its `initialize`, through its self
calls and `super`, first). Under `--sym-ids` the layout is the names' two-byte indexes in the ROM symbol table, const
data of the lowered code (`mrbbc_ivl_static_k`, `ivl_rom`). A name the layout lacks (one a native sets, or a class the
lowering does not see, as `Class.new`) is learned the first time an instance sets it (`ivl_slot`; a ROM layout is
copied to RAM first). `--ivar-slot-hints` passes a method's ivar's slot in its class's layout (`mrbbc_getiv_s`, checked
against the receiver's layout), at the cost of an argument at every site. An attribute reader or writer of a class takes the
slot of its name in the class's layout the same way (its owner's layout; a module's accessor has none and keeps the lookup).

With inline caches in the 8-byte layout (`IVAR_DIRECT`; `--no-ivar-direct` turns it off) a method or block body of a
class reads `self`'s slots itself. Each class with a layout has a family number, its own first among those of the classes
below it; a body checks once at its entry that `self` is an object whose class has a number in its class's family and has
the slots the body uses, and each site then loads or stores the slot, for the names every layout of the family has where
the class's has them (a subclass that sets a variable of its own before `super` orders its layout otherwise). An unset
slot reads `nil`; an unboxed Float, the first set of a variable and a frozen object take the cell's call (a first set
there is one look at the cell's slot, with no look-up of the layout's symbol: `obj_ivar_add_at` needs it only for a
variable without a slot). The runtime
gives a class its number only where it is laid out as the lowered code assumes and its sites find the layout's symbols
(`mrbbc_ivl_family`), so a guard holds whatever `self` the body is run with. `ivar_direct.rb` has each case.
An accessor in the arm of a receiver guard (`RECV_GUARD`) does the same with the receiver, whose class the guard has found:
the slot is the one the variable has in the layout of each class of the arm.

A method or accessor of a module has no class layout of its own: any class that includes the module (directly, through
another module, or by a superclass) can receive it. Under `--ivar-slot-hints` (with `--no-ic --sym-ids`) its instance
variables get a slot hint (`mrbbc_getiv_s`, `mrbbc_setiv_s`) by `module_slot_hint` only when the closed world shows
every receiver: the program's classes whose ancestors include the module each have a layout that holds the name, and no
mixin into an undeclared (core) class, dynamic definition, prepend, extend or eval could add another receiver. The hint
is the slot most receivers have the name at (the lowest on a tie). A receiver whose layout has the name elsewhere, or
at no slot, takes the name lookup at run time, since `mrbbc_getiv_s` checks the slot against the receiver's ROM layout:
a wrong hint costs time, never a value. `ivar_module_slots.rb` has no dynamic ivar site; `ivar_module_slots_break.rb`
keeps the lookup for the one read of a name that a class including the module never sets. A short constant name in
`include Named` inside a nested class is not resolved by the mixin scan (the qualified `include Outer::Named` is), so
such a module keeps the lookup too.

An instance variable without a slot of its object (a name learned after the object was made, or past a full layout) is
an entry of the object's list (`MObj.iv`, an `IvList` of symbol and value, a `GC_IVL` block that only its object refers
to; the object marks its values). The variables are in the order they were set: while the slots set rise in that order
(`hi` is one past the highest) and come before the list, that is the order. A set that would break this (a name whose
slot is below one set already, or any slot while the list has entries) makes the object ordered (`obj_order`): the
list's order bytes (one a variable: its slot, or `IVO_LIST` for the next entry) say the order from then on, the values
staying where they are, so it stays exact for the compatibility layer's `instance_variables` and Marshal. Removing a
variable clears its slot or entry and its order byte.

Classes and globals keep their `MIvar` lists. An inline cache keeps a pointer to the variable's value, which is the start
of a slot, an entry and a node alike; anything that frees or moves one (a collection, a removal, a list that grows) bumps
the ivar epoch.

`ivar_inline_slots.rb` covers objects with more instance variables than the slots, instance variables set after `new`,
`remove_instance_variable` of a slot, `dup` and `clone` with `initialize_copy`, and values that must survive
collections (with `MRBBC_GC_THRESHOLD=1`); `ivar_layout.rb` instances that set the same names in other orders, subclasses
that add names, and more names than a layout holds; `ivar_static.rb` the layouts the lowering gives; `gc_test.c` the
order the compatibility layer sees.

#### Arrays that do not escape

An array literal (`ARRAY`, `ARRAY2`) reads consecutive registers, so `mrbbc_ary_lit` makes it in one call. The array has
exactly that many slots. With at most 8 items, the items sit right after the `MAry` in the same allocation, so there is
no second `malloc`. `ary_inline` tells such an array apart by its items pointer. `ary_reserve` moves the items to a buffer
of their own the first time the array grows past them, and `free_object` does not free inline items. Only those two
functions and `new_ary_value` assign or free an array's items.

A literal array whose only use comes right after it never escapes (`ary_fuse` in `lower_irep`). There are four
patterns (the fourth, `include?`, is under "Literal arrays that are only asked `include?`" below):

- **A builtin call.** A blockless call without arguments of `min`, `max`, `sum`, `first`, `last`, `size`, `length` or
  `empty?` follows the array. Examples are `[a, b].max` and `[x, y, z].sum`. These builtins run no program code and keep
  no reference to the array. The call must write the array's register, and neither the program, its gems nor its native
  methods may define a method of that name. The lowering then emits the answer instead of the array and the `SEND`.
  `first`, `last`, `size`, `length` and `empty?` become a move or a constant. `min` and `max` become `mrbbc_vals_minmax`,
  and `sum` becomes `mrbbc_vals_sum`. Each runs on the registers the loop that `Array#min`, `#max` and `#sum` share, so
  the results and errors are the same.
- **A near index.** A `GETIDX` of the array's register comes after one instruction that sets the index. That instruction
  is a `LOADI` of a small integer or a `MOVE` from another register (`[a, b][1]`, `[a, b][i]`). A constant index becomes
  a move of the item (or nil). A register index becomes `mrbbc_vals_aref`, which makes the array only for an index that
  is not an Integer (a Range, ...), and then calls `mrbbc_getidx`. Both run before the index's instruction, which may
  overwrite an item.
- **A far index.** A `GETIDX` comes after up to 16 instructions that neither read nor write the array's register, for
  example `[a, b, c][i + 1]` or `[k, 3][k % 2]`. The register must be a temporary. The instructions are those that
  `passes` allows (below). The items are copied to a slot of the function, which the `GETIDX`'s `mrbbc_vals_aref` reads.

The `GETIDX` of an Array and an Integer is the VM's own: as in mruby, no `[]` the program defines is called. In every
pattern, no jump lands on the call or the `GETIDX`, no protected region starts there, and it is not an ensure clause's
exit (`plain_pc`, `pend_leave`). A literal run of the main program or a class body (`mrbbc_lit_run`) stops before such an
array. The run's own `ARRAY` also makes one allocation (`mrbbc_ary_lit`).

**Temporaries that are not made** (`temp_read`, `core_op` in `lower_irep`). ARY_OPERAND, CHR_EQ, RANGE_INDEX and PIECE below
are one rewrite: a value that only the operator after it reads is not made, and a runtime form of the operator reads its
parts; for the receivers that form does not answer for, the value is made and the ordinary code runs. A rule of this kind
asks `temp_read` whether the operator is all that reads the temporary (the same straight-line code, no other rule's operator,
no Float left unboxed, no clears in between) and `core_op` for the operator's name, which is empty unless its method is the
core's (the closed-world condition). `temp_answered` and `temp_ahead` in `lower_insn` emit the jump past the operator, for a
form tried at the operator or at the instruction before it. A new rule needs only its runtime form and its table of names.
A rule whose operator comes further on (a far index, ARY_INCLUDE, OWN_SUM) looks past the instructions that `passes` allows:
those that neither read nor write the temporary, which no block sees. That is one table for every rule: moves, loads,
arithmetic, and literals, reads of variables and constants, blocks and calls whose registers are all above the temporary.
OWN_SUM uses `straight`, `passes` and `core_op` but not `temp_read`: its sites are found before the code is lowered, as the
plan of the unboxed Floats needs them, and `temp_read` asks what was lowered so far.

How often the operator is further on was counted over 304 scripts. For a literal array on the left it is 297 `include?` and
103 `+` (`[a] + xs`), which have their rules. For `s[i]` compared with something other than a literal it is about 370, but
nearly all of them index a Hash or an Array (two index a String), so CHR_EQ stays with literals. A Range (4) and an
`Integer#chr` (11) have too few for a rule. A right operand is always made just before its operator.

**Literal arrays that are only an operand** (ARY_OPERAND, `ary_operand` in `lower_irep`). The array is a temporary and the
instruction right after it is `x == [a, b]`, `x != [a, b]`, `x + [a, b]` (`v += [a]`), `h[[a, b]]`, or a blockless `key?`, `has_key?`,
`include?`, `member?` or `concat` with the array as its one argument. The `ARRAY` emits nothing, so the items stay in their registers, and the
operator first calls a function that reads them there:

- `mrbbc_vals_eq` compares an Array's items with them, in order, as `value_eq` does for two Arrays. A nil, a boolean, an
  Integer, a Symbol or a String is not equal to an array. A list of String literals is the packed table of ARY_INCLUDE
  (`mrbbc_strs_eq`), and its `STRING`s make nothing.
- `mrbbc_vals_key_aref` and `mrbbc_vals_key_p` look the key up in a Hash or a Set with the hash code and the comparisons
  that an Array key has (`key_code_items`, `key_eql`).
- `mrbbc_vals_add` makes the one Array of the result, and `mrbbc_vals_concat` pushes the items onto a receiver that is not
  frozen. The result of an ADD of a literal array is never a Float, and neither is a receiver it takes, so neither is kept
  unboxed for it (`ary_rhs`).

There is no static table for a constant list (`WORDS.include?(x)`): it would need a proof that neither the constant nor its
Strings change, and the profiles of `pathb-qbe-emit`, `pathb-c-emit`, `pathb-ssa` and `pathb-borrowck` show no such scan
that costs anything (the time in `mrbbc_str_one` is `getbyte` and `String#include?`).

When the function returns -1, the array is made and the ordinary code of the instruction runs. That is the case for a
program's object, an instance of a subclass, an Array of unboxed Floats, and a missing key of a Hash with a default (the
default proc gets the array and may keep it). `h[[a, b]] = v` and the second array of `h[[a, b]] ||= v` are always made,
because the Hash keeps them.

This is a closed-world rule: `ary_operand_core` requires that no core class, module, singleton, alias, `define_method`,
gem or native method of the program defines the name, and `--module` turns it off. A def of the name in a class of the
program does not, as its instances take the ordinary code.

mrbc never builds an array to destructure a literal. `a, b = x, y` and `a, b = [x, y]` compile to plain moves, so there
is nothing to fuse there.

**Characters that are only compared** (CHR_EQ, `chr_site` in `lower_irep`). `s[i] == "c"` made a String of one character for
each comparison. When the value of a `GETIDX` or `GETIDX0` is a temporary that is read only by the operator right after, the
lowering asks `mrbbc_chr_at` for the byte first:

- the operator is `==` or `!=` with a String literal, or `include?` with the character as its one argument
  (`WS.include?(s[i])`);
- for a String and an Integer in range the byte is compared in place with a literal of one byte (a literal of another length
  is never equal), and `mrbbc_chr_include` looks it up in a String or an Array of Strings;
- for any other receiver or index, and for an `include?` receiver that the runtime does not answer for (a Hash, a Set, a
  program's object), the `GETIDX` gives its value as usual and the ordinary code of the operator runs.

A character that a local keeps (`c = s[i]`) is made. The closed-world conditions are those of ARY_OPERAND
(`ary_operand_core`, for `[]` and the operator). In `pathb-ssa`, whose scanner reads each character several times, this
leaves out two thirds of the Strings made.

**A Range that is only an index** (RANGE_INDEX, `range_site` in `lower_irep`). `s[a..b]` made a Range that only the `GETIDX`
right after reads. The lowering asks `mrbbc_slice_at` first, which takes the bounds from their registers: for a String of no
program class or an Array, with bounds that are Integers or nil, it gives the slice and the `GETIDX` is passed over. For any
other receiver or bound the Range is made and the ordinary code runs, so bounds of another class raise as before. A Range
that a local holds is made. A receiver register that stands for an Array that is not made (a rest parameter, a parameter
passed as values) is left alone. The closed-world conditions are those of ARY_OPERAND (`ary_operand_core` for `[]`).

**Where a temporary's value goes** (`RegFlow`). `temp_read`, `straight` and `passes` see one run of straight-line code. `RegFlow`
follows the falls, the jumps, `ENTER`'s entries and the raise of a protected instruction to its handler, for one register that no
block sees, and answers two questions: which instructions read the value that one leaves (`reads`), and whether all that a read
may get comes from given instructions (`only_from`). It walks from the instruction asked about and stops where the register is
written, so a question costs what the value's life does (a walk of 4000 instructions is given up). Its users:

- OWN_SUM: in `"[" + (x ? x : "n") + "]"` the left operand is new on every path, so both sums append. The left operand may also
  be one of several new Strings.
- PIECE and JOIN_OWN (`far_append`): an arm of `s << (c ? "a" : "b")`, `"#{x ? xs.join : "none"}"` or `sum + (c ? "a" : "b")` is
  appended where it stands, and the code goes past the operator. Between the arm and the operator there is only a jump, or
  nothing. Only in a function with no catch table. The literal arms of an interpolation call no method, so they need no closed
  world, as with PIECE.
- CHR_LOCAL's `case` (`chr_whens`).

STR_ARG also takes the first literal of `split(sep, limit)` and of `start_with?` and `end_with?` of more than one argument.
Over the repository's scripts and tests this gives 10% more in-place sums and 11% more shared literal arguments. The scripts that
profiles are taken of spend little there, so their instruction counts hardly move.

Two uses were left out because nothing here has them. No function with a `rescue` or an `ensure` has a character local that is
compared with a character, so CHR_LOCAL still asks for no catch table. A slice (`t = s[a..b]`) that is only compared or appended was not found on the paths
the profiled scripts run: the slices they make are kept. The unboxed Float locals keep their own code for making the value
(`materialize`): they decide per kind of operator, share boxes between partners and have a pair per protected region, none of
which a character needs. What the two share is `prepend_body` and the reads that `reg_use` gives.

**Characters kept in a local** (CHR_LOCAL, `ChrLocals`). A scanner's `c = s[i]` is compared on every path and kept on few, so
"does the String escape" has no useful yes or no. The String is made where it is needed instead. In a function with no catch
table, for a local that no block reads or sets, an int variable of the function holds the byte and the String's encoding
(`mrbbc_chr_enc_at`), or -1 when the register holds the local's value (another receiver or index, nil, or a String already
made). While it holds a byte the register is `true`, which is what a jump on the local asks. The readers that the byte answers
are CHR_EQ's (`==`, `!=`, `include?`), a jump, and a `case` whose `when`s are all literals. Every other instruction that may read
the local makes the String first (`chr_make`) and sets the variable to -1, so all later readers share one object, as they would
have. That is the scheme of the unboxed Float locals. A rule may lower an instruction together with the next ones and read their
registers early, so the String is also made for the next two instructions of the same straight-line code, up to the one that
writes the local. A local that nothing compares with one character is left alone.
The rule needs the liveness of registers, which is computed only for values of a pointer's size (`flt_inline`), so
it is off for 16-byte values and for 8-byte values on a 32-bit target.
`case c` reads a copy of the local in a temporary. The copy gets a variable of its own when nothing but `when`s of literals
reads it (`chr_whens` follows the jumps, and refuses if another value of the register can get there). `when true` is not such
a literal, as the register of a byte is `true`. The `GETIDX` of `case s[i]` is taken the same way, with no local.

**The byte of a character in place** (`emit_chr_at`). CHR_EQ and CHR_LOCAL read the byte with the tests of `mrbbc_chr_at`
written out: the kind of the object, its `sub` byte, a small Integer index, and the length. They decide everything the call
decides, so there is no call behind them. A program lowered for size (`--compact`) keeps the call.
The inline Array index of the same site comes after the byte when the site looks like a scanner's: the index is no constant, and
the literal, if there is one, has one character. `node[0] == "let"` keeps the Array first.

**Comparisons and the jumps on them** (JUMP_THREAD, CMP_DIRECT, INLINE_COND). A condition of the bytecode leaves `true` or `false`
in a register and a jump tests that register, so `while i < n && s[i] != "x"` stored and read back a Boolean per term. Three
rules drop that. None of them assumes anything about the program, so `--module` has them too.

- JUMP_THREAD (`thread_jumps`, `--no-jump-thread`): a `JMPIF` or `JMPNOT` whose target tests the same register again goes where
  that test leads. The register has not changed on that edge, so the second test's answer is known. Only forward, and only where
  both jumps and the new target are in the same catch ranges.
- KW_REBUILD (`elide_kw_rebuild`, `--no-kw-rebuild-elide`; not a rule about comparisons, but made at the same place, where a body's
  instructions are decoded): a body with named keywords and no `**` parameter builds, after `KEYEND`, a Hash of the keywords and
  moves it into the keyword register, which vm.c reads for a zsuper. The lowering's `ARGARY` builds a zsuper's Hash from the
  keywords' registers, so nothing reads that one: its instructions become NOPs when no instruction of the body reads the register
  (`reg_use`; an opcode that table does not model keeps the Hash) and no block below it has a `GETUPVAR` or `SETUPVAR` of the
  register, an `ARGARY` or a call of `binding`. It reads only the body's own bytecode, so it holds with `--module` too
  (`kw_names_cached.rb`, `kw_rebuild_read.rb`, and the counts in `tests/mrbbc/lower/run.sh`).
- CMP_DIRECT (`cmp_direct`, `emit_cmp_direct`, `--no-cmp-direct`): an operator `== < <= > >=` whose operands are loaded just for it
  and whose result the next jump tests. Two small Integers are compared where they are and the code goes to the jump's edge; the
  Boolean is stored only on an edge where something still reads its register. Any other operands (and so a program's own operator)
  take the ordinary code, which has no Integer path then. When both operands are proved small, the ordinary code is left out, unless
  something else jumps to the group's jump. Word layouts only; off with `--compact`.
- INLINE_COND (`icond_site`, `Ctx::icond`): a call or an `==` whose result the next jump tests. A `return true`, `false` or `nil` of a
  callee that CALL_INLINE lowers there goes straight to the jump's edge, and so does the answer of a character's byte (CHR_EQ,
  CHR_LOCAL and CHR_SET, `emit_answer`).

**A character in a constant set** (CHR_SET, `const_string_reg`, `emit_chr_in`). `WS.include?(c)` of a byte is a bit test when `WS`
is always one frozen String literal: every assignment of a constant of that name is a `SETCONST` right after an `FSTRING` of
the same bytes, with no jump between them, and `const_resolve` finds the program's constant from there. The constant is still
read, so one that is not set yet raises as before. The rule asks for the closed constants (`closed_world_consts`), so what
turns those off turns it off (CONST_NARROW), as `--no-closed-consts` and `--module` do; a `const_set` or `remove_const` of the
constant's name leaves its reads alone. A literal that is not frozen can change, so it is left to `mrbbc_chr_include`.

**The literal of a comparison** (STR_CMP_IC, `emit_str_cmp`). The literal of `x != "lit"` was looked up in the table of frozen
literals at each evaluation. The site now keeps it in a cell, as FSTRING_IC does, and loads it when `x` is a String. Any other
`x` gets a new String as before. This assumes nothing about the program, so `--module` has it too.

**Joins that are only appended** (JOIN_OWN, `join_own`). `"(" + xs.map { ... }.join(" ") + ")"` and `"(#{xs.join(" ")})"` made
the joined String to copy it once. When the append right after is the join's only reader, and its left operand is a String that
nothing else holds (an interpolation's, or OWN_SUM's), `mrbbc_join_own` appends the pieces. It does so for an Array of plain
Strings in the left operand's encoding. Anything else (an item with a `to_s`, a nested Array) joins as before, with nothing done
first. The Array of the `map` is still made: an item that is not a String has its `to_s` called after the whole `map` ran.

**Literals that a call only reads** (STR_ARG, `str_arg`). The literal of `s.start_with?("x")`, `xs.join(", ")`, `"lit".b` or
`stmt(x, "  ")` was a new String per call. When the method only reads it, the literal is the site's one frozen String.

**What a method does with an argument** (ARG_USE, `mrb_lower_summ.hpp`). "Only reads" means that no use shows whether the String
is a new one: it is not kept, given back, changed or passed to code that is not known, and nothing asks for its identity or its
frozen state. There are two sources:

- the core's methods have a table (`core_use`): what the runtime's code of a name does with a String receiver, with the
  arguments of a String receiver, and with those of an Array receiver. An entry needs its runtime code read. `s.split(x)` may
  have a Regexp, which leaves `s` in `$~`, so only its argument is free. `Array#index` and `count` call the items' `==` with the
  argument, so they are entries for a String receiver only. As the lowering does not know the receiver's class, a literal
  argument asks for it at run time (`mrbbc_str_new_arg`), and any other receiver gets a new String;
- the program's methods are read (`scan_param`): a walk over the paths of the body with the set of registers that hold the
  parameter. An instruction that is not listed is a use, and so is a register that a block names, a `rescue` in the body, a
  splat, keywords, `super`, `binding` and a key of a `[]`. A parameter passed on has the use of the callee's, so parameters are
  solved together until none changes, starting from "only reads" (methods may call each other).

A call may run any of the program's methods of its name, so all must only read the argument (`only_program_bodies`). It gives none,
and the literal stays a new String, when anything else could answer the call: a name of the core or of a gem, an alias, a
`define_method`, a run-time accessor or a `method_missing`. A closed-world rule, off with `--module`.

The gain is small in the scripts here (0.1% of the instructions of `pathb-c-emit` and `pathb-qbe-emit`): of the Strings that are
still made from literals, most start a sum or an interpolation, and 3% to 9% are arguments or receivers.

**Hash lookups that repeat a key** (HASH_HINT, `hash_index` in `mrbrt.c`). `h.key?(k) ? h[k] : 0`, `h[k] ||= v` and a run of
reads of one key asked the index for the same key each time, and computed its code each time. A Hash with an index keeps the
place its last lookup found (`fl.hint`) and looks at the key there first. A key found there is the key wherever the hint came
from, since a Hash holds a key once, so deleting, moving or adding keys resets nothing. `compare_by_identity` and Hashes below
`HASH_INDEX_MIN` keys do not use it; a static Hash (ROM_LIT) has fewer keys and may be in read-only memory, so nothing is
written to it. A store after a lookup that missed (`mrbbc_hash_set`) puts the key into the index with the code the lookup
computed (`hash_index_put`); it used to be computed again at the next lookup. This is all in the runtime, so it needs no closed
world. A slot remembered per site for a literal key was considered and left out: in the three Path B scripts nearly all literal
keys are Symbols in Hashes of two or three keys, found at the first or second key (`mrbbc_getidx` compares them in place).

**Iterators of a plain Array.** `mrbbc_it_begin` takes `each` and `map` of an Array before anything else, in a frame of its own.
`mrbbc_enum_wrap`, which a program with an Enumerable class of its own calls before each such send, answers for an Array or a
Hash from the header's kind.

**Strings that are only appended or added** (PIECE, `piece_next` in `lower_irep`). A String that only the next instruction
reads, to append it or add it, is not made:

- the literal pieces of an interpolation (`"a#{x}lit"`): `mrbbc_strcat_lit` appends the bytes. A `STRCAT` of a String calls
  no method, so this has no closed-world condition;
- `s << "lit"` and `s << i.chr` (0 to 127): `mrbbc_append_lit` and `mrbbc_append_chr`, for a String of no program class that
  is not frozen;
- `s + "lit"`: `mrbbc_add_lit` makes the sum, for a String of no program class.

For any other receiver or operand the String is made and the ordinary code runs. The closed-world conditions are those of
ARY_OPERAND (`ary_operand_core` for `<<`, `chr` and `+`). The jump of an answered site passes over the operator's own code,
so nothing after it may depend on what that code sets: the sum of a literal is never kept as an unboxed Float (`ary_rhs`),
whose flag the operator's code would clear.

**Sums that append to their left operand** (OWN_SUM, `own_add` in `lower_irep`). `"(" + x + ")"` copied everything so far at
each `+`. The String of the `STRING` is new and in a temporary, and until the `ADD` that reads it only registers above it are
written, so nothing else holds it (`RegFlow`, above, over jumps too). A core `+` gives a new String again or raises, and so does
an interpolation, so each `ADD` of the chain is one that may append: `mrbbc_append_own` for two Strings of one encoding, and
`mrbbc_append_lit` for a literal (PIECE). For another operand the ordinary code runs. A chain that starts with any other value
(`x + "a" + y`) is left out: a program's `+` may give a String that it keeps. The sums of a literal array,
`[a] + xs + [b]`, are the same: `mrbbc_append_own` for two Arrays, and `mrbbc_vals_concat` for a literal array on the right
(ARY_OPERAND), whose items are pushed. A loop of three such sums takes a quarter less time. The closed-world condition is that `+` is the
core's (`ary_operand_core`). As with PIECE, neither the sum nor its operands are kept as unboxed Floats (`ary_rhs`).

**Room for the pieces** (STR_ROOM, `str_room` in `mrb_lower_plans.hpp`). The String that an interpolation or a sum appends to
starts as its first literal, often empty, so most outgrew the object and paid for a malloc, a copy and a free. The `STRING` now
asks `mrbbc_str_new_room` for room in the object: the bytes of the literal pieces and 24 for each other piece, at most 127 (8 and
47 with 32-bit pointers). It is only a guess about size: a String that needs more grows as before, and nothing about the pieces
or their order changes, so the rule needs no closed world and `--module` has it too. The emitters run 1 to 4% fewer
instructions. Holding the pieces back to add up their exact lengths was not done: with the room, growing is about 0.1% to 1% of the
emitters' instructions, and a piece may only wait when no later one can run code that changes it.

**Bytes of a String in place** (`emit_str_getbyte`, `emit_ary_size`). `s.getbyte(i)` and `s.bytesize` test the kind of the
object and load the byte or the length, as `Array#[]` and `size` do: an `MStr` has its length and its bytes' address where an
`MAry` has its length and its items' (`mrbrt.c` checks it). An index out of range and any other receiver or argument take the
runtime call, whose own first test this repeats, so there is no closed-world condition: where the program has a method of the
name, this is the branch in which the lookup did not find it. The byte is widened with `iconv`, which the C emitter takes for an
unsigned char only.

**`String#setbyte` in place** (`emit_str_setbyte`). `s.setbyte(i, v)` stores the byte where the registers hold a String and two small
Integers, the index is in range, the String is neither frozen nor static (bits 2 and 32 of the header's flags) and it owns its bytes
(its capacity is not 0: a borrowed String copies them at its first write). It clears `MStr.ascii_len`, as `check_mutable` does.
Every other case, and every error, is `mrbbc_str_setbyte`'s. A method of the program named `setbyte` is found before this code, as
for the call. The size builds (`--compact`) keep the call.

**A packed Integer stored in place** (WORD_STORE, `word_store`). In `s.bytesplice(at, 4, [v].pack("V"))` the ARRAY, the STRING, the `pack` and
the `bytesplice` are four instructions in a row whose temporaries nothing else sees. Before the ARRAY, `mrbbc_str_store` tries to
store the little-endian word (`V`, `L<`, `l<`: 4 bytes; `Q<`, `q<`: 8); when it did, the code goes past the `bytesplice`, whose value, the
String, is already in its register. It stores only in a binary String that owns its bytes and is not frozen, at a place wholly
inside, with a length equal to the format's size and an Integer that is no Bignum. Anything else is left to the four instructions,
which are lowered as anywhere, so an error is the calls' own. The rule holds when `pack` and `bytesplice` are the core's
(`ary_operand_core`: no method of these names on a core class, no alias, `define_method` or name made at run time that could be one;
never in module mode); another class may have its own `bytesplice`, as only a String is stored into. Not in size builds.

**The store at the call of a method that is only the store** (WORD_STORE_CALL, `word_store_callee`). A method of three parameters
whose body is one WORD_STORE of them, `def put32(out, at, v) = out.bytesplice(at, 4, [v].pack("V"))`, is what a program writes
once and calls from every loop. A self call that is bound direct to such a method copies the String, the place, the length and
the value to four slots and asks `mrbbc_str_store` first; when it stored, the call's value is the String and no call is made
(no frame, no arguments' vector). When it did not, the call is made as anywhere, so every error is the method's own. The
arguments are read from the frame, so a site with one held unboxed is left. It is part of CALL_INLINE (`--no-inline-calls`
turns it off) and rests on the same proof as any direct-bound self call, plus WORD_STORE's `ary_operand_core`.
`tests/mrbbc/lower/word_store_call.rb` has the store, each case that takes the call, a subclass with a put of its own and a
method that is more than the store. It reaches scripts/nfld.rb's `put32` and `put64` through REOPEN_FIRST_BODY, below.

**A reopened class's opening body** (REOPEN_FIRST_BODY, `scan_reopen_order`, `g_reopen_first_defs`). A class that code reopens
after something ran (`g_reopened_after_call`) binds a self call direct only to a method its first body is known to define. That
was a def before the body ran anything; a class body that makes a constant first (`DIRS = %w[...].freeze`) lost every method
after it, and with them every direct self call of the class (scripts/nfld.rb's `Nfld::Linker`, which a dozen files reopen: 628
sends). Now a def anywhere in the body that opens the class counts, outside a loop and a branch: every later body runs after
it, so the class is to that method what a class with one body is. A later body's def of the name is a second def (`def_at`
refuses), a def only in a later body stays on the lookup (`direct_reopen_order.rb`), and so does a def under a condition.
`tests/mrbbc/lower/reopen_first_body.rb` has each. It rests on `--no-direct-static-sends` as the bindings it feeds do.

**A packed Integer read in place** (WORD_LOAD, `word_load`, `emit_str_word`). In `s.byteslice(at, 4).unpack1("V")` the `byteslice`, the STRING
and the `unpack1` are three instructions in a row whose temporaries nothing else sees. Before the `byteslice`, the code reads the
little-endian word (`v`: 2 bytes; `V`, `L<`, `l<`: 4; `Q<`, `q<`: 8) where it is and goes past the `unpack1`: neither the piece nor the
format is made. It reads only from a String of no program class (`MStr.sub`: a subclass may have its own `byteslice`), with an
Integer place that is wholly inside and not negative, and a length equal to the format's size; a 64-bit word that the layout does
not hold inline (past the small range in a word layout, an unsigned one past 2^63) is left too. Anything else is left to the three
instructions, which are lowered as anywhere, so nil for a short piece and every error are the calls' own. The rule holds when
`byteslice` and `unpack1` are the core's (`ary_operand_core`, as for WORD_STORE; never in module mode). Not in size builds, nor
where a word is 4 bytes. A word of 4 or 8 bytes is one load, for a little-endian target; `--big-endian` reads byte by byte, and
`mrbrt.c` refuses to compile for a big-endian target without `MRBBC_BIG_ENDIAN`. nfld reads a relocation's three words so: its
writers made an Array of each piece of a table before (a tenth of their time).

**Several packed Integers read in place** (WORD_LOADS, `word_loads`, `emit_str_words`). `a, b, c = s.byteslice(at, 24).unpack("q<q<q<")`
is WORD_LOAD's three instructions with `unpack`, then one AREF for each word. When the format is two to eight of WORD_LOAD's
words and the AREFs follow in order, the code before the `byteslice` reads every word where it is, with one test of the String
and one of the place for all of them, stores them in the AREFs' registers and goes past the last AREF: no piece, no format and
no Array. The tests are WORD_LOAD's, with the words' sizes added up for the length, and they all come before the first store,
so the instructions that run when one fails find the registers as they were. The Array is not made, so nothing else may read
it: its register is a temporary that is written again before it is read on every way from the last AREF (`reg_dead_after`
follows the jumps; an irep with a catch table is left alone). So `x = (a, b = s.byteslice(...).unpack(...))` and a method that
ends with the assignment keep the calls. The rule holds when `byteslice` and `unpack` are the core's (`ary_operand_core`;
never in module mode), and is off where WORD_LOAD is. `tests/mrbbc/lower/word_loads.rb` has the forms, and
`word_loads_redefined.rb`, `word_loads_own_slice.rb` and `word_loads_subclass.rb` the programs that have their own methods.

A large file read whole can be mapped rather than read (`-DMRBBC_MAP_READS=1`, `map_reads: true` of a helper in
scripts/nfcxx-mrbbc.rb): the String borrows the mapping, which stays until the end. Only for a program whose inputs do not change
while it runs, as a mapping would show the change (or fault past the end of a file that was cut). The pages are not asked
for ahead (no `MAP_POPULATE`): a forked process gets none of the mapping's pages from its maker, so a program that leaves
the reading to such processes, as nfld does, would pay for them twice (`docs/notes/nfld.md`, "Reading").

`size` and `length` test for an Array or a String at once (their kinds are 1 and 2, and both objects start with the length), and
`!` is the nil or false test for every receiver of the builtin.

**Multiple values returned without an array** (`multi_ret`). Some method bodies give a new literal array of the same n
values (2 to 16) at every return, for example `def pair(a, b) = [a + b, a - b]`. The conditions are:

- each `RETURN` (or `RETURN_BLK`) comes right after the `ARRAY` that writes its register, and no jump lands on it;
- the body has no other return, no catch table and no block.

A self call of such a method whose value is only destructured right after gets the values with no array (`mret_site`).
`s, d = pair(i, 3)` is `SSEND a` followed by `AREF`s of `R[a]` for 0 .. n-1. The registers `R[a]` .. `R[a+n-1]` must be
temporaries that the code after the `AREF`s writes before it reads them.

The world stays open. The call looks the method up as any call does (`mrbbc_find_ic`). Only the branch for a method number
whose body is a `multi_ret` body of the same n asks for the values. It calls `mrbbc_mret_ask` and then the body's
function. The function takes the request and clears it on entry (`mrbbc_mret_take` in `root_frame`), before anything can
raise or call. The request is the runtime's, not a cell of the module: nfcast-rb's compiled object has its own copies of
the module's data, and a caller in one tier may call a function in the other. At the
`ARRAY` before a return, the function then writes items 1 .. n-1 to the caller's registers after `ret`. It leaves item 0
in the returned register, so the return writes it to `R[a]`. Without the request, the same function makes the array.

When a call finds another method, the redefined one or any other, that method gives an ordinary value. `mrbbc_aref_spread`
then destructures that value into `R[a]` .. `R[a+n-1]` as the `AREF`s would. After either path, the `AREF`s copy from
`R[a+k]`. A method defined later with another length or a single value is handled the same way.

Calls through `send`, a call with a receiver, and a value that is kept still get the array. `ary_multi_ret.rb` covers
these cases:

- returns from several places;
- other lengths;
- an exception before the return;
- a method of a class;
- redefinitions at run time to a single value and to three values.

`ary_literal_noescape.rb` covers inline arrays that grow, shrink and are copied, the fused `min` and `max` on mixed values,
and a `min` the program does not define. `ary_literal_noescape2.rb` covers each fused builtin and the near and far
indexes. `ary_literal_noescape3.rb` defines `sum`, `first`, `last` and `empty?` on Array, and `size` and `length` on a
class of its own, so those calls keep the array.

**Literal arrays that are only asked `include?`** (ARY_INCLUDE). `%w[if unless while].include?(tok)` builds three Strings
and an Array at every evaluation, to answer one question. Two ideas of Wang and Wang's "Lifecycle Cost Modeling for Shared
Enumeration and Redundant Computation Elimination" (arXiv 2612.36869, on MEMOIR and ADE) apply to it: a computation is
simplified according to the uses of its result, and a collection that is read-only after its construction is packed into
contiguous storage and its items located by offset and length. Here the result's only use is membership, and the
collection is constant.

- **The array is not made.** A blockless `include?` with one argument of a literal array's register is `ary_fuse`'s
  fourth pattern (*inc*). The `SEND` comes after the instructions a far index allows (up to 16), which set the argument:
  one `MOVE` (`[a, b].include?(x)`), or what works it out (`[a, b].include?(x.to_s)`, `.include?(list[i])`,
  `.include?(@v)`, `.include?(xs.find { ... })`). The `ARRAY`
  copies the items to a slot of the function, as those instructions may overwrite their registers (one item stays in its
  register), and the `SEND` is `mrbbc_vals_include` on the items and the argument, read where the `SEND` read it. That
  function is Array#include?'s loop (`value_eq` of each item and the argument, in order), so an item's `==` that the
  program defines still runs, as often as before. A call whose argument another rule does not leave as a value in its
  register, for a method of the program named `include?`, is left to that rule: a literal array, a parameter or a rest
  parameter passed as values (`vargs_sites`), and a Float passed unboxed (`farg_at`).
- **String literals are a packed table.** When every item is a `STRING` or `FSTRING` right before the `ARRAY`, in the
  same straight-line code (`inc_strs`), those instructions make nothing. The literals' bytes are one data item, each
  literal as its length (4 bytes, low byte first) and its bytes, shared by every list of the same words.
  `mrbbc_strs_include` compares a String argument with the table (length, first byte, `memcmp`) and allocates nothing. An
  argument that is not a String gets each literal as a String and `value_eq`, as the array's items would have been
  compared. Not in the main program or a class body, whose literal runs (`mrbbc_lit_run`) take the loads, and not in a
  function with unboxed Floats.

The rule is a closed-world rule (`ary_operand_core` in `mrb_lower_passes.hpp`, as CASE_LIT's `case_eq_is_core`):
`include?` of a literal Array must be the core's. Every def of the name must be an instance method of a class body other
than Array's or one of its ancestors' (Enumerable, Comparable, Kernel, Object, BasicObject); a def in a module, at the top
level, on a singleton or in a block turns the rule off, as do an alias, a native method or a gem's Ruby of that name,
`define_method` of a name that may be it, and a name made at run time. `--module` turns it off too. The name goes in
`sh.shadow`, so a run-time accessor of that name is refused. In a function whose arithmetic is versioned, or where a jump
lands between the `ARRAY` and the `SEND`, the array is made as before.

Not done: a constant argument (`%w[a b].include?("a")`: its `STRING` is not one of the instructions a far pattern allows);
a frozen constant list (`WORDS = %w[...].freeze` and `WORDS.include?(x)`, which makes nothing per call already but scans
the Array); a hash or a bitmap of the items in place of the scan; and the paper's partition selection, which needs a profile of the keys in the order they are first seen.

`ary_include_fuse.rb` covers both forms with items of every literal kind, registers, objects whose `==` is the program's,
arguments of other classes than the items, a rest parameter, bytes that are not text, a 300-byte word, loops, a block and
a rescue. `ary_arg_recv.rb` has the call that `vargs_sites` keeps.
`ary_include_own.rb`, `ary_include_alias.rb` and `ary_include_dm.rb` give Array an `include?` (a def, an alias,
`define_method`): the arrays are made and the program's method runs. `ary_include_other.rb` defines `include?` on classes
of its own (one takes a Float), which keeps the rule. `run.sh` checks the IR of each form (no `mrbbc_ary_lit` and no `mrbbc_str_new` on the
fused path; no `mrbbc_vals_include` or `mrbbc_strs_include` for a def in Array, in a module, at the top level or on a
singleton, an alias, `define_method`, and `--module`).

`MRBBC_GC_STATS=2` adds a line of the objects allocated by kind (`str`, `ary`, `obj`, `ivar`, `clo`, `flt`, ...; `vec`
is a heap frame or a buffer of values) to `MRBBC_GC_STATS=1`'s report. It shows which allocations a change removes.

### Marking on several threads (MARK_PAR)

A build with the conservative collector on Linux or macOS (the pool's bit maps: a program with C extensions, the Discourse
world) shares the walk from the gray objects among the program's thread and helper threads once the heap has 32 MB of live
objects. The program is stopped as before and the roots are marked by its own thread; each thread then walks from a list
of its own, gives half of a long list to a common pool when that is empty, and takes from the pool when it has nothing. A
mark bit and an object's cover bits are set in one atomic step, so each object has one thread, and nothing else of the heap
is written. A foreign object's mark callback (a C extension's) is set aside and run by the program's thread when the walk
is over. There is one helper per processor beyond the first, two at most; `MRBBC_GC_THREADS=n` asks for `n` at any size of
heap (`0`: none), and `-DMRBBC_NO_GC_THREADS` builds without it. On the Discourse world (about one million live objects,
134 MB) the walk of a collection fell from about 74 ms to about 39 ms with one helper and 29 ms with two. The sweep is not
shared, but half of it was `free` of the dead Strings', Arrays' and Hashes' buffers (about 190,000 objects a collection
there): with helpers the sweep lists those buffers and one helper frees them while the program runs on (the next collection
waits for it first), which took the sweep from about 38 ms to about 27 ms.
`tests/mrbbc/runtime/cruby_compat/test/run.sh` runs every extension's program a second time with
`MRBBC_GC_THREADS=2 MRBBC_GC_THRESHOLD=100000`.

#### Array arguments read by index

`dist([i, 1], [2, i])` passes two arrays that `dist` only reads as `p[0]` and `q[1]`. Such arguments are passed as
values, with `multi_ret`'s pattern: one body, and a request from the caller that the runtime holds.

**The callee** (`vargs_body`). A required parameter j (at most the 14th) qualifies when the body reads it only as the
receiver of an index:

- `GETIDX0 d j`, where d and d+1 are not j;
- `MOVE t j` for a temporary t, then `GETIDX t` (or `GETIDX0 t t`), in straight-line code that no jump lands in. The
  instructions in between are loads, moves, operators, sends and indexes that neither read nor write t. mrbc writes
  `p[1]` as `MOVE t p; LOADI_1 t+1; GETIDX t`.

No instruction may write j (a reassignment), and none may read it in another way: a store, a send, a return, zsuper's
`ARGARY`, or an opcode that `reg_use` does not model. The body has no catch table, no block (a block could see j as an
upvar), and no keyword or post parameters. It calls no method whose name reads locals (`binding`, `eval`,
`instance_eval`, ...; mrbbc has no Binding, but the check is cheap). Optional parameters, `*rest` and `&blk` may come with
it: a required parameter is `argv[j]` whatever the count. A default value may index j too. A `GETIDX`'s index is a
constant k when the instruction right before it is a `LOADI` of t+1.

Such a method takes the mask of fused positions on entry, before anything can raise or call (`mrbbc_vargs_take` in
`root_frame`, next to `mrbbc_mret_take`). A slot `vargs<j>` of its frame holds the parameter's length (an Integer) and its
first items. For each fused j, the body's first lines copy them from the caller (`mrbbc_vargs_fill`). The frame is nil
on entry, so an item past the length reads as nil. The slot keeps max(k) + 1 items when every index is a constant k >= 0.
Otherwise it keeps `kVargsCap` (8), the most items a fused argument has.

Each `GETIDX` of j tests j's bit (`emit_vargs_getidx`). When the bit is set, a constant index k >= 0 copies the slot's
item, or stores nil past the slot. A register index or a negative constant calls `mrbbc_vargs_aref`. That is
`mrbbc_vals_aref` of the slot's items: an Integer index gives the item or nil, and any other index (a Range, ...) makes
the array and calls `mrbbc_getidx`. As in mruby, Array's `GETIDX` with an Integer index calls no `[]` that the program
defines. With the bit clear, the `GETIDX` runs its own code (`emit_ary_get` and the runtime). The parameter's register
holds nil, which the body never reads otherwise.

**The caller** (`vargs_sites`). A candidate is a blockless `SSEND` with 1 to 14 positional arguments and no keywords. An
argument `R[a+pos]` qualifies when it is a temporary that an `ARRAY` or `ARRAY2` of 1 to 8 items wrote. The code from
the `ARRAY` to the `SSEND` must be straight-line: no jump lands in it (`plain_pc`, and not the ensure exit), no
protected region starts there, and no instruction jumps. No instruction in it may read or write `R[a+pos]`. The fused
positions are the largest set that some method of the name takes (`vargs_method` leaves out accessors, `define_method`
and run-time accessor bodies, and pruned bodies). The site asks only the methods that take all of the fused positions.
The `ARRAY` copies its items to a slot of the caller (`vitems<pc>`) and stores nil in `R[a+pos]` (`emit_vargs_array`). The
slots are frame roots, so the collector keeps the items until the callee copies them, and after that too.

Nothing that mrbc emits reads an argument register after the call: in the VM, the callee's frame starts at `R[a]`, so
its registers overwrite `R[a+1]` and up. A literal run of the main program or a class body (`mrbbc_lit_run`) stops at a
fused `ARRAY` and at its `SSEND`.

**The open world.** The call looks the method up as before (`mrbbc_find_ic`). `emit_method_branches` gets the site
(`va`). It first jumps past the fallback when the id is one of the asked methods. Otherwise it makes each array in the
argument vector from the slot (`mrbbc_ary_lit`): this covers a method defined later, another method of the name, a
`method_missing`, and an id that has no branch (`emit_vargs_prelude`). The branch of an asked method calls
`mrbbc_vargs_ask(pos, items, n)` for each argument and then the body's function, which takes the request at once.
With `--shared-dispatch` and more than one method, the dispatcher runs the call, so the arrays are always made. When
another path of `SSEND` lowers the call (a builtin of the name, `--no-ic --shared-dispatch`'s `mrbbc_find_and_call`,
...), `emit_vargs_fallback` puts the `mrbbc_ary_lit` of each array into its register at the start of the call's code.
Calls with a receiver, `send` and `public_send`, `super` and blocks pass arrays and never ask, so the method reads its
parameter as usual. The request lives in the runtime, as `multi_ret`'s does, so both tiers of nfcast-rb see it.

`ary_arg_index.rb` covers these cases:

- constant indexes in range, past the end and negative;
- register indexes in range, past the end, negative, and a Range;
- an Integer, a Float and a String item;
- parameters that escape: stored, returned, passed on, reassigned, read by `size`, or read through a local;
- a default value, a default that indexes the parameter, `*rest`, `&blk`, `yield` and a keyword parameter;
- a loop and a branch;
- a method of a class called with and without a receiver;
- `__send__` and a splat;
- a wrong argument count;
- run-time redefinitions to a method that keeps the arrays and to one that indexes them again.

`ary_arg_index_send.rb` covers `send`, `public_send`, a receiver's method of the same name, a `method_missing`, and a call
from a block. `rterr/ary_arg_index_item.rb` covers an error that a fused item raises.

Not done (calls with a receiver and parameters passed on are in the next section):

- a non-literal array argument, which already exists anyway;
- arrays of more than 8 items.

#### Array arguments passed on and calls with a receiver

The previous section's request also comes from two more places. The code is in `mrb_lower_plans.hpp` (`vargs_sites`,
`vargs_pass`, `vargs_pass_check`, `vargs_passed_args`, `vargs_send_begin`, `vargs_send_end`), `mrb_lower_passes.hpp` (`emit_vargs_make`) and in
`mrbrt.c` (`mrbbc_vargs_pass`, `mrbbc_vargs_make`).

**Calls with a receiver.** `vargs_sites` takes a blockless `SEND` as it takes an `SSEND`: `obj.dist([i, 1], [2, i])`,
`Geo.dist(...)` (a class method), `self.dist(...)`. The candidates are the methods of the name in any class, as for a self
call. The `SEND` case hands the site to `lower_send` through the context (`vargs_send_begin`). `lower_send`'s dispatch
passes it to `emit_method_branches`, the same branch as a self call's, and `vargs_send_end` says whether it did. A
receiver's call has more ways out than a self call: the lookup finds no program method (`id < 0`), and the builtin of the
name runs on the registers (`[[1, 2]].include?([1, 2])` in a program that defines `include?`), or a native method runs on
the argument vector. So the prelude of such a site (`VargsCall::recv`) makes each array in its register and copies it to
the argument vector. Either path then sees the arrays. Every other lowering of the `SEND` (the
shared dispatcher's `find_and_call`, `send`, a `call` of a block value, a builtin the program does not define, ...)
never gets to `emit_method_branches`, and `emit_vargs_fallback` makes the arrays in their registers at the start of the
call's code. A private method (`pt.secret([1])`), a wrong count, a `nil` receiver and `method_missing` give an id that
the site does not ask, so the arrays are made and the error or the call is the same.

**Parameters passed on.** `def far(p, q) = dist(p, q) + 1` passes `p` to a method that only indexes it. `vargs_body`
also lets a parameter j through when it is read as `MOVE t j` and t is argument pos of a following `SEND` or `SSEND`
(straight-line code, no jump lands in it, the instructions in between leave t alone), and some method of the call's name
takes pos as values (`vargs_pass`, which records the pass in `VargsBody::passes`). `vargs_pass_check` then keeps the
pass only when:

- the parameter is passed on once;
- the body jumps only forward, so the pass runs at most once per call (a callee that keeps the array gets one array,
  made once);
- no index of the parameter comes after the pass, because a callee that is not asked may change the array.

A parameter that fails is not fused at all. A passed parameter's slot keeps `kVargsCap` items, all a fused
argument can have. At the pass site (`vargs_passed_args`), the argument is `VargsArg::param` = j. Whether it holds
values is known only at run time, from j's bit in the frame's mask. So an asked branch calls `mrbbc_vargs_pass`, which
asks with the length and items of j's slot when the bit is set. When the bit is clear, the method was given an array:
the register holds it and the call passes it as usual. The prelude, and the fallback of another lowering, call
`mrbbc_vargs_make`, which makes the array from the slot only when the bit is set. The site always handles a passed
parameter. It asks only the methods that take every fused position (the literals that some method takes, and all the
passed ones). Recursion through `vargs_body` (a method that passes a parameter to itself) sees the partial answer (no
positions) and does not fuse.

`ary_arg_recv.rb` covers an instance's method, a class method and `self.`'s, the main program's loop, passing on to
self's and to another class's method, a pass after an index, a pass beside a literal, the cases that are not fused (an
index after the pass, a pass in a loop, two passes), another class's method of the name that keeps its argument, a
builtin of a name the program defines, `method_missing`, `__send__`, a private method, a wrong count, a `nil`
receiver, and run-time redefinitions (to a method that keeps the array, which `far`'s pass then makes, and back to one
that indexes it).

#### Lambdas reused in a loop

`f = ->(x) { x * k }; t += f.(i)` in a loop body makes a Proc on every round.
The Proc of the previous round is dead by then, and the site remakes it in place. The code is `clo_reuse_sites` in
`mrb_lower_plans.hpp` and `mrbbc_clo_recycle` in `mrbrt.c`.

**The proof** (`clo_reuse_sites`, per function). A `LAMBDA` site qualifies when it writes a local L and every read of L
in the function is `MOVE t L` to a temporary t that is the receiver of a blockless `SEND` of `call`, `lambda?`, `arity`
or `parameters`, with no keywords, in straight-line code that no jump lands in. The instructions in between must leave
t alone, and the program must not define any of those four names. The `SEND` writes t, so after it only L holds the
Proc. No nested irep may read or set L as an upvar (a lambda that calls itself through L, for example). The function
calls no method that reads locals (`binding`, `eval`, `instance_exec`, ...), and every instruction is one that `reg_use`
models. Under these rules, nothing but L ever holds the Proc after a call. When the site runs again, L is the register
it overwrites, so the Proc that its last run made is unreachable. The rule is the one of "Objects that do not escape"
(only guarded uses, here builtins that keep nothing), but it needs no flow analysis: the uses are syntactic and the
value has one home. A Proc that is stored (`out << f`), compared (`same.equal?(h)`), asked for its `object_id`, passed
(`apply(f, x)`), returned, or read by a block keeps its own object, because its local has another read.

**The run time.** The site's slot `clo<pc>` keeps the Proc that the
site made last. It is a frame root, and it is nil on entry. Before the site's `mrbbc_block` or `mrbbc_lambda`, the
lowering calls `mrbbc_clo_recycle(slot)`. The next `mrbbc_block` takes the slot's `Clo` instead of allocating one, sets
the fields it always sets, and stores the value back in the slot. The fields it does not set (`lambda`, `lam_min`,
`lam_max`, `disp`, `returns_here`, ...) were written by the same site the last time, and no use the proof allows
changes them, so they are already right. A call does not keep its Proc: `mrbbc_call_any` yields it, and the block's
frame record (`MrbbcGCFrame.clo`) holds it only while the call runs. Each activation of the function has its own slot, so
recursion and fibers keep their own Procs.

`lambda_reuse.rb` covers a call after the loop, `arity`, a strict lambda (no frame) with optional and rest parameters,
lambdas in a block, the main program, a body that raises and is rescued in the loop, and the cases that keep their own
object: stored in an array, `equal?`, `object_id`, passed to a method, returned, and a lambda that calls itself through
its local.

Not done:

- `BLOCK` sites: a block value is passed to a method (`SENDB`), and only the "blocks given to program methods" analysis
  can say the method keeps nothing. `proc { }` and `lambda { }` of a literal block are such calls.
- a temporary that holds the lambda (`->(x) { }.call(1)`) and a lambda read through another local;
- a pool keyed by the irep across frames (as the object pools are): the per-site slot covers the loop, which is where the
  allocations were.

#### Objects that do not escape

MMC allocates an object that does not leave its frame on the stack. mrbbc cannot do that, because the open world may
still see the object: `object_id`, `dup`, `freeze`, `instance_variable_get`, a redefined method, `method_missing`.
Instead it **reuses** an instance once the lowering has proved it dead, and it checks at run time everything the
lowering cannot prove. The code is in `mrb_lower_plans.hpp` (`simple_init`, `esc_flow`, `esc_prepare`, `esc_plan`,
`esc_send_hook`, `esc_new_fast`, `esc_sinit_data`) and in `mrbrt.c` (`mrbbc_new_simple`, `mrbbc_obj_dead`,
`mrbbc_esc_ret`, `mrbbc_esc_take`, `mrbbc_esc_epoch`, `mrbbc_esc_bump`).

**A simple new.** A *simple initializer* is an `initialize` whose body is only `ENTER` (required parameters),
`MOVE` and `SETIV` of parameters (each name once, at most 8), and a final `RETURN`. An example is
`def initialize(x, y) = (@x = x; @y = y)`. A `C.new(args)` site (no keywords, no splat, no block) calls
`mrbbc_new_simple` first when the program has a simple initializer of that arity. The site's cell holds the class it
last saw and `meth_epoch`. When the class is plain (what `mrbbc_alloc` makes with `obj_new`) and its `initialize`, found
as `find_chain` finds it, is one of those bodies by method number, the call makes the instance and sets its instance
variables in the order the initializer sets them. It does not call `initialize`. Otherwise it returns 0, and the
site's usual code runs (`mrbbc_alloc`, `mrbbc_find_init`, the call). A redefined `initialize` or `new` changes the
method number or the epoch, so the cell is filled again. When the program defines a `new`, the site's lookup finds it
before this code runs.

**Ownership.** In the lowered code of a method, a bool per register says "this register holds an instance this frame
owns": nothing but this frame's registers has seen it. Two things give ownership:

- a simple new that took the fast path;
- a call of a *producer*: a method whose return may give an instance it owns. The method calls `mrbbc_esc_ret` at every
  return, and the caller calls `mrbbc_esc_take` in the branch of that method's number, which compares the value.

`esc_flow` computes, per register and instruction, which sources the register may hold: the parameters (self is 0)
and the owning sites. A use that may let a value out clears the flags of every register that may hold the same
instance, before the use runs. Such uses are a store (`SETIV`, `SETGV`, ...), an operator, an index, a call with a block,
`super`, the operands of a new, or a call that is not guarded. A write clears the register's own flag. A call may write
every register from `a` up (a multi-value spread). A `MOVE` hands the flag over when the source dies there. An array
literal clears every flag, because it may do a later `SEND`'s or `GETIDX`'s work (`ary_fuse`).

**Calls.** A blockless send without keywords or splat dispatches on the number of the method the lookup found
(`emit_method_branches`). `esc_prepare` gives each method body of the program a summary, iterated to a fixpoint: the
parameters it never lets out (`keeps`) and whether it is a producer. At a send whose operands may be tracked, the
site's hook (`esc_send_hook`) sets a bool when the number is an accessor (only the receiver tracked) or a body whose
summary keeps every tracked position. Any other method counts as unsafe: a redefinition, `define_method`,
`method_missing`, `send`, a builtin such as `dup`, `object_id` or `freeze`, or a native method. After an unsafe call,
the code clears the flags of what the call was passed. If the frame passed one of its own parameters, it also calls
`mrbbc_esc_bump`: the frame's caller owns that instance, and the bump means no frame that started before it reuses
anything. Each frame reads the epoch (`e0`) when it starts. `mrbbc_obj_dead` and `mrbbc_esc_ret` do nothing once it
has moved.

ESC_INLINE: with RT_DIRECT and a 64-bit `long` the frame's read of the epoch and the bump are a load, and a load, an add and
a store of `mrbbc_rt_esc_epoch`, not calls (`--no-rt-direct` keeps the calls; a bump that would wrap is the runtime's).
DOOM Ruby bumps about 84,000 times a frame: 52.52M to 52.24M instructions.

**Death.** An owned operand of a guarded call dies there when the call writes its register or it is dead after the call
(`reg_use` liveness) and no register live after the call may hold it. Before the call, its value and flag are saved.
After the call, when the call was safe, `mrbbc_obj_dead` puts the instance in its class's pool. A return does the same
for the owned registers it does not return. `mrbbc_obj_dead` takes only an instance that is a plain object of its class:
not frozen, with no singleton methods and no extension. The pool holds 4 per class and drops duplicates.
`mrbbc_new_simple` takes an instance from the pool only when its instance variables are exactly the initializer's names
in its order. One that gained `@z` through `instance_variable_set` stays out. It then stores the values in the existing
nodes, so the ivar inline caches stay right. A pooled instance is still on the collector's list and stays valid. A
collection (`gc_runs`) empties every pool, so pools need no marking, and the precise collector marks the instance
variables as before.

Only method bodies with no block, no catch table, no heap frame and only the opcodes `esc_modeled` lists are analyzed.
The main program and class bodies are not. A body the analysis refuses keeps today's code. When the fast new applies,
the site still runs the rest of its usual code.

`obj_noescape.rb` covers reuse in loops and an alias, a global, an array, an ivar, `self`, `dup`, `freeze`,
`object_id`, a subclass, an exception, a method redefined with `def`, `define_method`, a redefined `initialize` with
another layout, and `method_missing`. `obj_noescape_meta.rb` (CRuby's value) covers `send`, `public_send` and
`instance_variable_get` and `instance_variable_set`.

Not done:

- an `initialize` with defaults, computed values or calls; an instance whose instance variables a method other than
  `initialize` adds;
- blocks and bodies with a catch table;
- reuse across a collection;
- scalar replacement (the instance variables in registers). It needs the object never to
  be seen by a call the lowering cannot resolve, and in the open world any call can be redefined. For stack allocation,
  with a move to the heap where a call might keep it, see "Objects kept on the stack" below.

#### Objects kept on the stack

The pools of "Objects that do not escape" reuse a dead instance, but each `C.new` still goes through the runtime's
`new_simple` and gives an instance at a new address each time, so the inline caches of the instance variables and of the
sends (keyed by the object's address) miss at nearly every read. A `new` whose instance does not leave the method is
made in a slot of the method's C frame (MMC's stack allocation), and it moves to the heap at the first use that might keep
it. The code is in `mrb_lower_plans.hpp` (`stk_sealed_of`, `stk_safe`, `stk_prepare`, `stk_plan`, `stk_pre`, `stk_send_hook`,
`stk_post`, `stk_new_rec`) and in `mrbrt.c` (`mrbbc_new_stack`, `mrbbc_new_stack_flt`, `mrbbc_stk_escape`,
`mrbbc_stk_fix`, `mrbbc_stk_counter`).

**The object.** A slot of `MRBBC_OBJ_REC_BYTES` (512) that the collector does not read (`Ctx::raw_slots`, as the block
records of "Blocks given to program methods") holds a forward pointer, a collector header with the `stack` bit, and an
`MObj` with an inline slot for each name of its class's layout, as many as fit. `mrbbc_new_stack` does what the simple
new does (the site's cell, a plain class, an `initialize` of the program's simple ones) and fills the slot instead of taking
a pooled or new instance; it answers 0 otherwise, and the site's usual code runs. The object is on no list of the
collector, so no sweep frees it. `mark_obj` leaves its mark bit clear, so each reach traverses it: its instance variables,
the list of the ones added past the slots, and its forward. The reaches are only the frames' registers and slots,
because nothing of the heap ever refers to one (below), so the traversal ends. The pools never take one (`mrbbc_obj_dead`),
and a producer never hands one back (`mrbbc_esc_ret`). Under `MRBBC_GC_CONSERVATIVE` (nfcast-rb) the slot is on the C stack
(QBE's `alloc`, the C backend's locals, the interpreter's `alloca`), whose scan finds the same values.

**Who may see it** (`stk_sealed_of`, `stk_safe`). The instance may go only to:

- an accessor of the program (`attr_reader`, `attr_writer`, `attr_accessor`) whose receiver it is (not a writer's argument);
- a method body whose parameter at that position is *sealed*: the body is one `esc_flow` analyzes, and the registers that may
  hold the parameter are read only by a `MOVE`, a conditional jump, `GETIV`/`SETIV` of self (the parameter is self), and as
  the receiver (self, for a self send) of a send whose name some accessor of the program has. A store, a return (`RETSELF`
  included), an operator, an index, an array literal, an argument of any call and a `super` make it not sealed.

At each send of such a body that has a sealed parameter as its receiver, the body tests the number the lookup found against
the accessors of the name. Any other method (the accessor redefined by `def`, `define_method`, `method_missing`) gets every
register of the body that may hold one of its sealed parameters escaped first, since two parameters may be the same object.

**The sites** (`stk_prepare`, before the lowering). A `new` that `esc_flow` gives a source bit (a simple initializer of its
arity exists) in a method body `esc_flow` analyzes is a site when:

- no register live after it, other than the one it writes, may hold the instance it made the time before (the slot is filled
  again, and a register that still held the old one would see the new one);
- some send that may be passed the instance has a method that keeps it (an accessor or a body sealed at those positions);
- no such send is in a loop the site is not in (a site before the loop would save one allocation and pay the checks below at
  every step: vec's `acc` and `d` are not sites);
- the program names nothing that can reach a frame's registers or every object: `eval`, `binding`, `instance_eval`,
  `local_variables` and the like, `ObjectSpace`, `each_object`, `count_objects`.

A 4-byte value of a 64-bit target cannot hold a stack address, so that layout has no sites, as for the block records.

**The plan of a body** (`stk_plan`). The stack objects of a body are the instances of its sites and, when some site may pass
an object to the body, its sealed parameters. From `esc_flow`'s sources and liveness:

- before an instruction that may let a value out (`esc_leaks`, a `RETURN`, an array literal, which may do a later call's
  work), every register that may hold one of the objects it reads is escaped (`stk_pre`, `mrbbc_stk_escape`);
- at a send that may be passed one, the hook after the lookup (`stk_send_hook`, next to `esc_send_hook`) jumps past the
  escapes when the number is a method that keeps it (the accessors when it is only the receiver, and, for the site's own
  objects, the bodies sealed at those positions); any other number (a method defined later, a builtin, `send`, a native
  method, the negative number of lower_send's builtin path) escapes every register that may hold them, and copies them
  again into the argument vector, which was made before the lookup;
- a send that another path lowers (a builtin such as `dup`, `freeze`, `instance_variable_get`, the shared dispatcher)
  never runs the hook: its escapes go at the start of the instruction's code (`stk_post`, as `pblk_fallback`);
- after a send that called a body, the count of moves (`mrbbc_stk_counter`, a runtime word whose address the prologue reads
  once) is compared with its value before the call; when a callee moved something, every register of the frame that may
  hold one of the site objects takes the copy (`mrbbc_stk_fix`).

**Escaping.** `mrbbc_stk_escape` leaves any value that is not a stack object. The first escape of an object copies it to a
heap object with the same class and instance variables (in the same order, Floats kept unboxed), stores the copy in the
slot's forward and counts a move; every later escape or fix of the same object gives that copy. The forward is marked through
the slot, so the copy lives while any register still holds the old address. A body escapes only its own registers, so its
caller replaces its own after the call. The objects reach a body only from a site's frame (every other path escapes them
first), so one level of callees is all there is to fix.

**The caches.** An ivar cache and a send cache name an object by its address. The pool's reuse keeps that right because a
reused instance keeps its nodes; a slot is filled again with a new object, possibly of another class, possibly by another
method whose frame is at the same address. A table by address (`stk_layouts`, 64 entries in sets of four) keeps the class and the
initializer's names of what was made there last. Any difference (another class, another `initialize`, an entry another
address took, an object that gained an instance variable since, which `obj_ivar_add_at` records, `stk_forget`) bumps the ivar and method
epochs before the object is made. In a loop the address and the layout stay the same, so the caches hit from the second step
on. (With one entry per hash, two slots used in turn could share it and bump the epochs at every `new`: pathb-qbe-emit's 45
slots did so 1,374 times in one run, all of its bumps but the first ones, and how often depended on the frames' sizes.)

**The open world.** A redefinition of an accessor or of a sealed body is a new method number, so the next call escapes.
`initialize` redefined changes the cell (the simple new no longer applies, and the site makes a heap object, which every
escape and fix leaves alone). `object_id`, `dup`, `freeze`, `equal?`, `==`, `inspect`, `send`, `instance_variable_get`
and `method_missing` are calls the hook does not keep or builtins it never sees, so they get the heap copy, and so does
everything after them in the frame. An object can be the receiver of an inlined accessor writer that adds an instance
variable, or of a sealed body that sets one, so the layout entry is dropped then.

`obj_stack.rb` covers instances read by accessors and by sealed bodies (with both operands the same object), an accessor
writer, a body that writes self's instance variables and one that adds an instance variable on odd steps (read back as nil
on the even ones), a global, an array, a return and an ivar that keep one, `dup`, `freeze`, `object_id`, `equal?` and
`to_s`, two classes with their instance variables in opposite orders made at one site, two methods whose slots share an
address called in turn, Strings and Arrays held only by the object (run it with `MRBBC_GC_THRESHOLD=1` too), Float
instance variables (`mrbbc_new_stack_flt`), recursion, an accessor redefined at run time to keep self (a sealed callee moves
the object, and its caller then holds the copy: `equal?` and a later write agree), sealed bodies redefined to keep their
arguments, `method_missing`, and a Fiber.

Not done:

- Scalar replacement (the instance variables in registers): every read of them is a send whose method the lookup decides,
  so the object would have to be made at any send that does not find the accessor, and the inlined accessor would read the
  register; with the sealed bodies the object is passed whole anyway.
- Blocks, the main program, bodies with a catch table or a heap frame, and any opcode `esc_flow` does not model (as for the
  pools), and `new` with keywords, a splat, a block or an `initialize` that is not a simple one.
- The 4-byte value of a 64-bit target.

#### Objects a callee makes in its caller's slot

In `def add(o) = V.new(@x + o.x, @y + o.y)` the instance is made by the callee and returned,
so it is no site of "Objects kept on the stack" (whose sites are news of the frame itself). MMC bump-allocates such objects in the frame of the caller one or two levels
up. mrbbc lets the caller hand its slot down: the callee's last new fills the caller's slot. The code is in
`mrb_lower_plans.hpp` (`sret_body_news`, `sret_prepare`, `sret_target`, `sret_site`, `sret_setup`, `sret_ask`, and three lines in
`stk_prepare`, `stk_plan` and `stk_new_rec`) and in `mrbrt.c` (`mrbbc_sret_ask`, `mrbbc_sret_take`, and
`mrbbc_new_stack` with a NULL slot).

**The callee** (`sret_body_news`). A body `esc_flow` analyzes (as for the pools: no block, no catch table, only modeled
opcodes) whose new of a simple initializer's arity (not a self send) is followed only by `MOVE`s of its value and the
`RETURN` of it. The new is the body's last act, so nothing of the callee reads its parameters after the slot was filled
again, even when its receiver was the object the slot held before (`acc = acc.add(d)`). Such a body takes the request on
entry (root_frame, before anything can raise or call, as `mrbbc_fret_take`): a pointer, NULL when its caller did not ask.
Its new calls `mrbbc_new_stack` with that pointer (`stk_new_rec`), which makes the instance in the slot as for a stack site,
or does the simple new on the heap when the pointer is NULL. So a call from `send`, a block, the main program, a body that
did not ask, or a caller that raised before the call makes a heap object.

**The caller** (`sret_site`, in `stk_prepare`). A guarded call some method of whose name is such a body, and to which
`esc_flow` gives a source bit (a producer), is a stack site under the same tests as a new: no register live after it, other
than the one it writes, may hold the instance it made the time before; some send passes the result to a method that keeps
nothing of it; no such send is in a loop the site is not in; and the program names nothing that sees frames. `stk_plan`
then treats the result like a site's instance (escapes before stores, returns, operators and calls that do not keep it,
the fix after a body moved it). In `emit_method_branches`, the branch of each such method asks with the slot
(`mrbbc_sret_ask`, `sret_ask`) right before it calls the method's function; any other method of the name (an accessor,
a body whose new is not its last act, a redefinition) is not asked and returns a heap object, which every escape and fix
leaves alone. The request is the runtime's, so both tiers of nfcast-rb see it.

**What the callee returns.** The callee is a producer, so its `RETURN` reports the instance to `mrbbc_esc_ret`, and the
caller takes ownership (`mrbbc_esc_take`). `mrbbc_esc_ret` does not test the stack bit: a body's own stack objects are
moved to the heap before any `RETURN` (`stk_plan`), and one made in the caller's slot is the caller's, which
`mrbbc_obj_dead` never pools (it tests the bit).

`obj_sret.rb` covers a callee's instance read by accessors and sealed bodies, a callee with two returns of a new, the slot's
previous object as the receiver and another site's object as the argument, the previous result passed back in, a global,
an array, an ivar and a return that keep one, a variable that keeps the previous result (the site makes heap objects), a
recursive producer, `dup`, `freeze`, `object_id`, `equal?`, Strings and Arrays held only by the object (run it with
`MRBBC_GC_THRESHOLD=1` too), callers that do not ask (the main program, a block), an exception in the callee after it took
the request, `method_missing`, an accessor redefined to keep self, the callee redefined to keep its operands in the instance
it makes and to keep what it made, a redefined `initialize` with another layout, and a Fiber.

Not done: see the list under "Operators, return slots past the last act, blocks and the main program" below.

#### Sealed bodies that pass their parameters on

A *sealed* body ("Objects kept on the stack") may pass a
parameter on to a guarded call (`def near?(o, r) = dist2(o) < r * r` with `def dist2(o) = dx(o) * dx(o) + ...`), at any position (self and the arguments), when some method of the call's name keeps it: an
accessor when it is only the receiver, or a body sealed at every position the call passes one at. The code is in
`mrb_lower_plans.hpp` (`stk_deep_bad`, `stk_deep_sealed`, `stk_deep_callees`, and two lines of `stk_plan`).

- The sealed positions are a greatest fixpoint (`stk_deep_sealed`): every analyzed body starts sealed at all its parameters,
  and `stk_sealed_of` drops a position when a call passes it to a name no method of which keeps it (`stk_deep_bad`), until
  nothing changes. Recursion keeps its positions.
- The bodies a callee may pass them to are callees too (`stk_deep_callees`, to a fixpoint), so each has a plan.
- In a callee's plan, a call that passes its parameters on checks the number the lookup found against the accessors and the
  sealed bodies, and escapes every register that may hold one of them for any other method, as a site does. After a call of
  a body it compares the count of moves and replaces its registers that may hold a moved object (`mrbbc_stk_fix`), its
  parameters included; its own caller then does the same after it returns, so each level fixes its own registers.

`obj_stack_deep.rb` covers parameters passed on two and three levels down at self and argument positions, the same object at
two positions, mutual recursion, a body that writes its own and its parameter's instance variables, Strings held only by the
objects (with `MRBBC_GC_THRESHOLD=1`), the deepest body redefined to keep its parameter (every level above then holds the
copy: `equal?` and a later write agree), `method_missing` two levels down, an instance variable added two levels down, and
a Fiber.

#### Operators, return slots past the last act, blocks and the main program

These shapes also keep their objects on the stack or in the caller's slot ("Objects kept on the stack", "Objects a callee
makes in its caller's slot"): an operator method called as `a + b`, a callee that uses its new before it returns it, a
callee that returns another producer's result, and the news of blocks and of the main program.

##### Operator methods called through the guarded branches

`def +(o) = V.new(@x + o.x, @y + o.y)` called as `a + b` is `ADD`, whose slow path is the runtime's: `mrbbc_binop` finds
the method (`obj_op`, `user_method`) and calls it, a use that lets both operands out. Such an operator is a guarded call
instead. The code is in `mrb_lower_plans.hpp` and `mrb_lower.cpp` (`opsend_name`, `opsend_prepare`, `opsend_esc_call`,
`opsend_begin`, `opsend_call`, and a line each in `esc_prepare`, `esc_flow`, `call_binop` and the operators' case) and in
`mrbrt.c` (`mrbbc_find_op`).

- **The analysis.** In a program that defines `+`, `-`, `*` or `/` as a method body of one required parameter
  (`opsend_prepare`), `ADD` .. `DIV` of that name are guarded calls of R[a] with the argument R[a+1] (`opsend_esc_call`,
  right after `esc_call`). So the pools, the stack sites, the sealed bodies and the slots see them as named sends: an
  operator body is a producer, its caller's site may be a stack site and ask for its slot, and the operands are sealed
  when every operator body of the name keeps them. An operator writes only R[a] (no spread).
- **The lowering.** The integer and Float paths of the operator are unchanged. When a plan has a site at the operator
  (`opsend_begin`), its slow path (`call_binop`) becomes a call (`opsend_call`): `mrbbc_find_op` gives the number of the
  program method that `obj_op` would call for an object left operand (a cell per site keeps the class and the method
  epoch, for an object with no singleton method and no extension), and -1 for any other operand (a String, an Array, a
  Float the inline path did not take, a Set, an object without the method). The number goes through the hooks of a send
  (`esc_send_hook`, `stk_send_hook`) and `emit_method_branches` (so `sret_ask` asks for the slot), then the unwind check;
  -1 runs `mrbbc_binop` as before. The other paths pass nothing, so `opsend_begin` marks the pools' site safe and reads the
  count of moves before them, and the slow path clears the mark again.
- **Floats.** A body that returns an operator's result is no producer (`esc_flow`'s `opbits`): `def dot(o) = @x * o.x +
  ...` stays a Float return (`flt_ret` refuses producers), and its caller simply does not own what it returns.

`method_missing` is not called for an operator (`obj_op` raises NoMethodError). A singleton operator, an
extended module's, a redefinition and `define_method` change the number the lookup gives, and the hooks escape the operands
for it. `obj_opsend.rb` covers + - * / of stack and slot objects in loops, chains (`a + b + c`), Integer, Float, String and
Array operands in the same methods, a global, an Array and a return that keep results, `dup`, `equal?` and `object_id`, a
singleton and an extended operator, a class without the operator, an Integer with an object operand (TypeError), the
operator redefined to keep its operands, and `define_method` of one.

##### Return slots past the last act

Besides a new that is the body's last act, a callee's new fills its caller's slot in two more
shapes (`sret_more`, called by `stk_prepare`); `sret_late_ok` checks the first, and `stk_plan` and `sret_ask` take a line each.

- **A new used before its return** (`r = V.new(...); r.half!; r.bump!(1); r`): from the new to the `RETURN` of its value
  the code is straight (no jump lands in it) and only moves, loads, guarded sends, operators and `ADDI`/`SUBI`, and no
  instruction reads self or a register that may hold a parameter, since the slot's previous object may be one of them (`acc
  = acc.mid(d)`). A send with a receiver passes self to the lookup, which reads its class only for a protected method, so
  such a send counts as a read of self in a program that names `protected`. The new is in `sret_news` and `sret_late`: the
  body's plan treats the instance as one of its sites' (escaped before any use that might keep it, fixed after a call that
  moved it, and the bodies it is passed to are callees with plans) but leaves it at that `RETURN`, which gives it to the
  caller. An exception after the new leaves the slot filled, which no frame can see: the caller holds nothing that may be
  the previous object (the site's test), and the callee does not read its parameters again.
- **A call that passes the slot on** (`def add(o) = sum(o)`): a guarded call some method of whose name may make its
  instance in the slot, followed only by `MOVE`s of its value and the `RETURN` of it (a fixpoint, so `add2` calling `add`
  calling `sum` is three levels). The body takes the request on entry like any slot body, and the branch of such a method
  asks with that pointer (`sret_ask`), NULL when its own caller did not ask. An operator body may pass it on, and an
  operator site asks for its slot as a named send does.

`obj_sret_late.rb` covers both shapes from loops (the slot's previous object as the receiver and as the argument), an
operator that passes the slot three levels down, callers that do not ask (the main program, a block), a store of the
result, an exception after the new (a subclass whose `half!` raises), `half!` redefined to keep its receiver (the callee moves
the instance before it returns it), the passed-on producer redefined to return its receiver, and `method_missing` in the
callee after the new.

##### Stack objects in blocks

A block body (a function of its own, called by the runtime's iterator or directly by an inlined loop) is analyzed when it
has no nested block and no catch table, and is not a class body's, a `define_method` body or a `Class.new` block
(`stk_blocks`). `esc_flow` models `GETUPVAR` (a value it does not track) and `SETUPVAR` (a store, which lets the value out).
Its news and producer calls are stack sites under the tests of a method's, and its plan escapes them before a store into an
upvar, before its `RETURN` (a `next` value) and before any call that does not keep them. A block's frame is on the C stack
(it makes no closure), and each call of its function makes its own objects. The operators of the block go through the
guarded branches too. `obj_stack_block.rb` covers `times`, `map` and a program method's `yield` with stack objects, stores
into the method's variables, an Array and a global, the block's value, lambdas, Strings and Arrays held only by the object
(run it with `MRBBC_GC_THRESHOLD=1`), the operator redefined to keep its operands, and a Fiber that yields from a block.

##### Stack objects in the main program

The main program is analyzed when it has no catch table and makes no closure: `esc_flow` lets its reps be (they are the
bodies it defines, which do not see its registers; `BLOCK`, `LAMBDA` and `METHOD` are not modeled, so a main program with a
block is not analyzed) and models `TCLASS`, `OCLASS`, `CLASS`, `MODULE`, `EXEC`, `SCLASS`, `TDEF`, `ALIAS`, `UNDEF` and
`STOP` (a class body is passed only the class). Its news and operator and producer calls are stack sites, as a method's
(`stk_blocks`, `sh.stk_main`). `obj_stack_main.rb` covers top-level loops with stores into a global, an Array and a constant,
and a class body between two loops that aliases the operator and redefines it to keep its receiver.

Not done:

- An operator of a comparison (`==`, `<`, ...), `method_missing` for an operator, and operators of a class whose operator
  body has an optional or a rest parameter.
- A new used before its return in code with branches, or that reads self or a parameter after it.
- Blocks with a nested block, bodies with a catch table (a region's code runs in a function of its own, so the slot would
  have to be its parent's), and a main program that makes a closure.
- Scalar replacement (the instance variables in registers): every read of them is a send whose method the lookup decides;
  with the stack objects the object is made in place and the caches hit, so what is left is the lookups themselves.
- The 4-byte value of a 64-bit target: a stack address does not fit in it. The slots would have to be in the arena below
  2 GB, in a stack of their own that an exception unwinds.

#### Array indexing inline

The JIT's primitives (the blog's part 11, [mrbbc-miura-survey.md](mrbbc-miura-survey.md)) compile `Array#[]` and its
kind at the send site. mrbbc does the same for three of them, ahead of time:

- `GETIDX` and `GETIDX0` (`a[i]`, `a[0]`): `emit_ary_get`.
- `SETIDX` (`a[i] = v`): `emit_ary_set`.
- `size` and `length` with no arguments (the zero-argument builtin's `SEND0`): `emit_ary_size`.

Each tests the receiver in the lowered code and runs the operation there, then jumps past the runtime call, which stays
as the slow path:

- The receiver is an Array. In the word layouts it is an object word (8-aligned and not 0) whose header's kind byte, 4
  bytes before the object, is `GC_ARY`, as the Floats test `GC_FLT`. In the 16-byte layout its tag byte is `MRBBC_ARY`
  and the address is at offset 8.
- The index is an Integer: a small one in the word layouts, a tagged int64 in the 16-byte one.
- The index is in range. A negative index counts from the end: the sign mask of `i` adds the length, and one unsigned
  comparison checks `0 <= i < len`.
- For `[]=`, the frozen bit of the header (bit 1 of the byte after the kind) is clear.

An index out of range, a Float or Bignum index, a Range, any other receiver (a Hash, a String, an object with its own
`[]`) and a frozen Array go to the runtime as before. So do a read that gives `nil` and a write that grows the Array.
The element address is `items + i * sizeof(MV)`, an `offset` by a register. The C emitter, the QBE emitter and
nfcast-rb accept such an offset.

Where it applies:

- The word layout must be as wide as a pointer (layout 8 on a 64-bit host, layout 4 on a 32-bit one).
- The 16-byte layout needs an LP64 target, where the C `long` of `MAry`'s length is the index's int64.
- Layout 4 on a 64-bit host keeps the calls.

The runtime's `Array#[]` and `[]=` look up no program method (mruby's `OP_GETIDX` and `OP_SETIDX` do not either). Still,
a program, gem or native method that defines `[]` or `[]=` turns that inline path off for the whole program.
`size` and `length` run inline only on the builtin's path: with a program `size`, it is the branch where the lookup found
none.

`mrbrt.c` checks `GC_ARY`'s number and `MAry`'s field offsets at compile time. `rterr/ary_index_inline_frozen` checks the
frozen bit. `ary_index_inline.rb` covers:

- in-range, negative and out-of-range indices, and `[][0]`;
- a big index;
- String, Hash and default-Hash receivers;
- a Range index;
- `[]=` that grows the Array, and a Hash `[]=`;
- `size` and `length` of an Array, a String and a Hash;
- a frozen Array.

`ary_index_shadow.rb` has a class with its own `[]`, `[]=` and `size`.

#### Rest parameters that do not escape

The JIT's varargs idea (miura1729's survey: "a `*args` that holds one element is kept in a register, and `OP_ENTER` is
rewritten"), made static. `mrbbc_bind` makes a new Array for a method's `*a` at every call. For a body that only indexes
the rest, asks its size or passes it on in a splat call, `vrest_plan` (`mrb_lower_plans.hpp`) leaves the Array out:

- `mrbbc_vrest_bind` binds the parameters as `mrbbc_bind` does, but puts the Integer count of the rest arguments into
  R(rest). It copies the elements into extra registers of the frame, past the irep's registers: `ext + 1 .. ext + n`,
  for up to 8 elements (`kVrestMax`, the runtime's `MRBBC_VREST_MAX`). For more, it makes the Array at once.
- From then on R(rest), and any copy of it, holds the count or the Array, and never anything else. The uses the plan
  knows read either. Any other read of R(rest) first makes the Array from the registers and stores it into R(rest)
  (`mrbbc_vrest_force`). So the plan holds on every path, whatever ran before.

The uses that keep the count (all in a method body, at pcs no jump lands on):

- `a[i]`: `GETIDX0` of R(rest), or a `MOVE` of R(rest) into a temporary followed, within 8 instructions that do not touch
  it, by the `GETIDX` of that temporary (`mrbbc_vrest_getidx`). An Integer index reads the register or gives nil, as
  `OP_GETIDX` does for an Array, which calls no program `[]`. Any other index (a Range) makes the Array and indexes it.
- `a.size`, `a.length`, `a.empty?`, `a.first` and `a.last`: a `MOVE` into a temporary and the `SEND0` of it
  (`mrbbc_vrest_send0`). These must be the builtins: neither the program, its gems nor its native methods may define
  a method of that name, as for the literal arrays of `ary_fuse`.
- `f(*a)`, `f(*a, &b)`, `f(*a, **k)` and `...`: mrbc compiles them as `LOADNIL x; MOVE x+1 R(rest); ARYCAT x`, then up
  to 17 instructions that leave `x` alone (the block, the keyword hash), then a `SEND`, `SENDB`, `SSEND` or `SSENDB`
  of `x - 1` with the splat `x`. The `ARYCAT` copies the count into `x` (`mrbbc_vrest_arycat`). The call's vector is
  then the extra registers themselves: self goes into `ext`, and the keyword hash after the elements
  (`vrest_call_args`, `mrbbc_vrest_argv`). The callee copies its arguments out at its entry, as it does from a slot.
  The call is looked up and checked as any call, so a redefined target, `method_missing` and the arity errors are
  unchanged. Some send paths read the splat register directly (a builtin such as `push`, `send`), and the lowering
  cannot tell them apart ahead of time. So the forwarding call is lowered, and its text is then checked: if it names
  the splat register other than through `vrest_call_args`, it is lowered again after `mrbbc_vrest_force` of the splat.

The plan is all or nothing per method. It is off unless at least one of these uses is found, and it is off for:

- a method that writes R(rest) (`a = [..]`);
- a block below the method that reads or writes R(rest) (`GETUPVAR`/`SETUPVAR` at any level) or runs `ARGARY`
  (a zsuper in a block);
- a method that calls `binding`, `eval`, `local_variables`, `local_variable_get` and the like, or `instance_eval`,
  `instance_exec`, `class_eval` or `module_eval`, at any depth;
- a method with a catch table (its regions are functions of their own, without the method's `argv`);
- a `&nil` parameter, and blocks, lambdas and `define_method` bodies.

A mutation (`a << x`, `a.shift`), `each`, `map`, a return of `a` and passing `a` whole are other reads: they make the
Array there, and then the Array is the rest from that point on. The callers do not change, so `send`,
`method_missing`, `Method#call` and every runtime path that calls a method bind the same way.

An empty `**h`, which `...` passes too, is no argument, as in CRuby (vm.c counts it as a positional one on `ENTER`'s fast
path): `mrbbc_kw_flag` gives 0 for it.

`vrest_noescape.rb` checks each use with 0 to 10 arguments, across the eight registers: indices (negative, out of
range, a Range), the five builtins, optional and post parameters, keywords with the rest, forwarding with a block, with
keywords and through `...`, a forwarding call that falls back (`[0].push(*a)`), `__send__`, `new(*a)`, and
redefinitions of the target at run time. It also checks the methods that make the Array: a mutation, a block that
captures the rest, a return, an argument, a reassignment, `each` and `dup`. `rterr/vrest_arity*.rb` check the arity
errors of such methods and of their forwarding calls, and `rterr/vrest_kwarg.rb` a missing keyword.

Not done:

- Inline code for `a[i]` and `a.size` on the count. They are runtime calls now, and the Array path loses
  `emit_ary_get`'s inline read.
- The `**` hash of `...`, which `mrbbc_bind` and `HASH`/`HASHCAT` still make at every call.

#### Blocks that do not escape

On the general path, a literal block given to a builtin iterator makes a closure (a `Clo` of the collector) at each `BLOCK`, puts
the frame of its maker on the heap (`c.heap`), and runs through the yield path at each step: the runtime's iterator,
`mrbbc_yield`, the `mrbbc_user_yield` dispatcher and its `mrbbc_blk_id`, `_frame`, `_home`, `_disp` and `_args` calls.
The survey's "pooled non-escaping LAMBDAs" (Plan item 3) is done for a block that only a
builtin iterator yields (`iter_inline` in `mrb_lower_plans.hpp`):

- **A site** (`iter_inline_sites`) is a `SENDB` of `each`, `map` or `collect` with no argument, `times`, or `upto` or
  `downto` with one, with no keywords, whose block register (a temporary) the instruction just before writes with a
  `BLOCK`. The name must be one that neither the program nor its native methods define: lower_send would take the call
  as the runtime's builtin anyway (`mrbbc_iter`, `mrbbc_int_times`, `mrbbc_int_step`), and the program cannot redefine it
  later. No jump and no catch-table edge lands on the `SENDB`, and it is not the `each` of a `to_enum` (`enum_each_site`).
  The maker is a method or the main program, so the block's depth is 1 and its `disp` is empty. The block
  (`iter_block_ok`) has no `&b` (`mrbbc_blk_param` reads the block a yield was handed), no keyword parameters, makes no
  closure of its own (a heap block takes its closure from `mrbbc_blk_enter`), and is not a lambda's or a define_method's
  body. A block with no `ENTER` (no parameters) is one.
- **The loop** (`emit_iter_inline`). `mrbbc_it_begin` checks the receiver: a plain Array (not one of an Enumerator's
  several values, `multi`) for each and map, an Integer for times, an Integer receiver and limit for upto and downto. It
  fills a slot of ten values of the frame (a root; "Nested blocks and more builtin iterators" lists them) and answers 1. Then each step takes the next item (`mrbbc_it_ary` reads the Array's length at each step, as
  `mrbbc_iter` does; `mrbbc_it_next` steps the Integers, whose bounds are read once), calls the block's function
  `mrb_bN(ret, argv, 1, frame, frame, frame)` directly (the frame and home a closure of this frame would give; the disp is
  not read at depth 1), and for map pushes the value (`mrbbc_it_push`). `mrbbc_it_end` gives the value (the receiver, or
  map's Array) and clears the slot.
- **Exits.** A pending exit after the call (`mrbbc_unwinding`) ends the loop and goes to the call's `emit_block_site`, as
  the runtime's iterator returns at once: a `break` is taken there (its home is this frame), a `return` from the block
  passes on to the function's unwind exit, and `next` is the block's own return. An exception unwinds through the loop as
  through the runtime's. `block_given?` and `yield` in the block read the method's block slot in the frame, as before.
- **For size** (`--shared-dispatch`), a site whose loop needs nothing of its own (no disp, no unboxed Float result, no
  unmade rest parameter) calls `mrbbc_it_run`, which runs the same steps, and both paths share one block site. `Klass.new`
  of a program with several `initialize`s is one call there too (`mrbbc_new_site`; tests/mrbbc/lower/size_loops_new.rb).
  Sites of one shape share a generated function (`iter_site_call`: `mrbbc_iter_siteN(st, dst, frame, fn, site)`) that runs
  `mrbbc_it_run`, the other path and the block site; the site passes its block function and its packed description.
- **The other path.** When `mrbbc_it_begin` answers 0 (a Hash, a Range, a Set, a String, a Lazy, an object), the `BLOCK`
  that the site left out is made there (`emit_iter_closure`, the `OP_BLOCK` case's `mrbbc_block` and `mrbbc_clo_own_top`),
  and lower_send's call runs as it did. The `OP_BLOCK` case emits nothing for a site's block.
- **The frame** (`iter_stack_frame`). A function whose every closure is the block of a site of each, times, upto or downto
  keeps its frame on the stack. The builtins of the other path (`mrbbc_iter`'s each of an Array, a Hash, a Range, a Set or
  a Lazy, `mrbbc_int_times`, `mrbbc_int_step`) yield the block during the call and keep no reference to it, so no closure
  outlives the frame. map is not one: a Lazy's map keeps its block in the Enumerator. `live_clears` still keeps the
  registers the blocks read (it is told the function has closures).
- **The bind.** The block's prologue still binds its parameters (`mrbbc_bind`); its common case (only required
  parameters, as many as given) is tested before the shape is decoded.

- **Tiers.** In nfcast-rb a block function called directly in a loop can switch from its interpreted copy to its
  compiled one in the middle of the loop, and each copy has its own data items. A frozen string literal
  (`mrbbc_str_new_frozen`) at an address it has not seen takes the String of a literal of
  the same bytes, so the two copies of a site give one String (`fstring_literal_site` under `tests/nfcast-rb/run.sh`), as
  CRuby's frozen literals of equal content are one object.

The direct call does what `mrbbc_yield` does for such a block: `argv[0]` is self (R(0), which the closure copied), there is
no handed block, no lambda arity, no `returns_here`, and the home is live. A program method that defines one of the names
(`class Integer; def times`) turns the sites of that name off for the whole program, and the call dispatches as before.

`blocks_iter_inline.rb` covers each, map,
collect, times, upto and downto with break, next, a return from the block, a raise and an ensure across it, `block_given?`
and `yield` in the block, an Array that shrinks and grows under each, blocks without parameters and with an optional one,
destructuring pairs, the fallback receivers (a Hash, a Range, an each_with_index's pairs), a frame that also makes a
lambda (it stays on the heap), a `Fiber.yield` from the block, and Strings made in the block (run it with
`MRBBC_GC_THRESHOLD=1` too). `blocks_iter_inline_redef.rb` defines `Integer#times` and a class's `each`.

Not done:

- The block's own frame setup (`mrbbc_gc_enter`, which clears the frame with `memset`) and its bind; an entry of the
  block function that takes the item in a register would remove the bind.

#### Nested blocks and more builtin iterators

The loops of "Blocks that do not escape" also take blocks made by blocks, and more builtins (`iter_kind_of`,
`iter_inline_sites` and `emit_iter_inline` in `mrb_lower_plans.hpp`, `mrbbc_it_*` in `mrbrt.c`):

- **Blocks made by blocks.** A site may be in a block (`a.each { |x| b.each { |y| ... } }`, `n.times { |i| n.times { |j|
  ... } }`): the creator is a method, the main program or a block that is not a lambda's or a define_method's body and
  is not in one (`iter_block_creator_ok`; their frames, returns and upvars are their own). The direct call gives the block
  the frames its closure would have (`mrbbc_block_nested`): the creator's frame (`%3` of the block), the creator's home
  (`%4`: the method's frame, which a `return` leaves and level `depth - 1` reads), and a disp. A block at depth 1 or 2
  reads no disp (its level 1 is the home), unless it makes blocks itself, which take the disp on; a block at depth 3 or
  more reads its levels 2 and up there (`mrbbc_upframe`). For those (`iter_needs_disp`) the site fills a slot of the
  creator that the collector does not read (`Ctx::raw_slots`, 16 pointers: the frames are rooted by their own records)
  with the creator's frame and the creator's own disp (`mrbbc_it_disp`), and passes it. A creator with a catch table
  does not take such a site (its protected regions are functions of their own, without the slot): the call goes through
  the closure as before. A block's break goes to its maker's frame, as before, so a `break` in the inner block leaves
  the inner loop, and a `return` at any depth passes through each loop's block site to the method.
- **Blocks that make blocks.** A block whose every closure is the block of one of its own sites, of a builtin whose other
  path does not keep the block (`iter_stack_frame`), keeps its frame on the stack, so `iter_block_ok` takes it too: the
  outer block of a nested loop is inlined, and its method's frame stays on the stack. A block with a `map`, `select` or
  `reject` site is not one (a Lazy keeps those blocks): it runs through the yield path, with a heap frame, and its own
  sites still run as loops, unless its frame may be opened ("Rest parameters passed to a method that indexes them, map
  frames of blocks and of protected bodies" below).
- **More builtins.** `each_with_index`, `select`/`filter`, `reject`, `inject`/`reduce` with and without an initial value,
  `sum`, `count`, `any?` and `all?` with a block, `each_index`, and `each_with_object(obj)` of an Array; `each` and `each_pair` of a
  Hash, `each_key` and `each_value`; `each` of a Range of Integers; and `Integer#step(limit[, step])`. The slot is ten
  values: the receiver, the limit (or each_with_object's object, or a Hash's pairs), the index, the block's argv
  (self and one or two arguments), the block's value, the result being made, step's step (or each_key's count), and the
  kind the receiver gave (each of a Hash or a Range is not each of an Array). `mrbbc_it_begin` answers the block's
  argument count, or 0 for a receiver the builtin does not take here: a Set, a Lazy, a Struct, an Array of an
  Enumerator's several values (`multi`), a Hash for the Array methods, a Range of other bounds or of 2**20 values or
  more (mrbbc_iter raises there), a limit or step that is not an Integer, a step of 0. The step is `mrbbc_it_ary` (one
  item of an Array), `mrbbc_it_each` (an Array's item, else a Hash's pair or a Range's Integer), `mrbbc_it_int` (times,
  upto, downto) or `mrbbc_it_next`; `mrbbc_it_post` takes the block's value where the builtin uses it (select's and
  reject's element, inject's accumulator, sum, count, and the stop of any? and all?); `mrbbc_it_end` gives the value.
- **The runtime's semantics.** Each step is the builtin's: an Array's length is read at each step (an element pushed in
  the block is visited, one popped is not), inject without a value starts from the first element (nil for an empty
  Array), and the value is the receiver, the result, the accumulator or each_with_object's object. Hash#each yields the
  pairs the Hash had when it started (`hash_iter` makes them first): `mrbbc_it_begin` copies the keys and values to one
  Array, and each step makes the `[key, value]` pair, or, for a block of exactly two required parameters (`|k, v|`,
  `pairs2`), passes the key and the value as two arguments, which binds them as the pair would be spread. each_key and
  each_value read the count once (`hash_each_side`); step stops after the value whose next would overflow. A `break`
  leaves the loop with its value, as before. For `sum` with a block, a site adds the block's values (see "Map frames on the stack, Hash and Range loops" for those
  that are not Integers). A receiver the site does not take goes to `MRBBC_M_SUM`.
- **The other path.** `each_with_index` whose receiver is a blockless `map`, `each`, `select` ... is that call's
  `with_index` (`mrbbc_with_index`) and not a site. The closure of a site in a block is `mrbbc_block_nested` (and
  `mrbbc_clo_own_nested` in a heap frame), as the `OP_BLOCK` case makes it.

`blocks_iter_nested.rb` covers nested loops at depths 2 to 4 with upvars of each level,
break, next and return at each depth, a raise and an ensure across them, `yield` and `block_given?` in an inner block,
instance variables, the new builtins with their break values, mutation under each_with_index, select, inject, Hash#each
and each_key, the fallback receivers (a Hash, a Range, pairs, an Enumerator's pairs), blocks in a lambda, a
define_method body and a Fiber, and Strings made in the blocks.

Not done:

- A frame with a `map`, `select` or `reject` site: see "Map frames on the stack, Hash and Range loops" (a method's and
  the main program's) and "Rest parameters passed to a method that indexes them, map frames of blocks and of protected
  bodies" (a block's) below.
- Hash#count (the runtime has none).
- A site in a block with a catch table, at depth 3 or more or making blocks, uses the closure.

#### Map frames on the stack, Hash and Range loops

The code is `iter_open_frame`, `emit_iter_closure` in
`mrb_lower_plans.hpp`; `mrbbc_clo_open`, `mrbbc_gc_leave_open`, `frame_close`, `it_src_begin`, `it_src_next` and `it_keep` in
`mrbrt.c`.

**Map frames on the stack** (`iter_open_frame`). A method or the main program whose only closures are the blocks of
iter_inline sites may have a `map`, `select` or `reject` site: when the receiver is not
one the loop takes, the other path makes the closure and calls the runtime, and a Lazy's `map` keeps the block in its
Enumerator (an object's Enumerable `map` gives it to the program's `each`, which may keep it too). Such a frame stays on the stack when the blocks of those sites make
no closure of their own (their closure's frames are then the function's frame alone, as frame and home). The closure is
handled as Lua handles upvalues:

- **Open.** The other path makes the closure on the stack frame as before, then calls `mrbbc_clo_open(blk, recv)`. A
  receiver whose builtin runs the block during the call or raises (an Array, a Hash, a Range, an Integer, nil, true,
  false) leaves it there. Any other receiver gets the closure listed on the frame's record: the outermost record whose base
  is the closure's frame takes, in its `clo` (free on a record of a stack frame), an Array of its opened closures, which the
  collector marks. While the function runs, the closure reads and writes the frame itself, so a Lazy forced in the method
  sees the method's later assignments and the method sees the block's.
- **Close.** The function's exit calls `mrbbc_gc_leave_open` instead of `mrbbc_gc_leave` (root_frame, `Ctx::open_frame`).
  When the record lists closures (`frame_close`) the frame is copied to a heap frame, and each listed closure's frame, home
  and disp entries that pointed at the stack frame take the copy and own it (`frame_o`, `home_o`, `disp_o`), as
  `mrbbc_clo_own_top` makes a closure of a heap frame. A raise past the frame (`raise_record`, before its `longjmp`) closes
  the records between the top and the guard's (`RuntimeGuard::gc`, `frames_close_to`); `open_frames` counts the records
  with a list, so a raise walks nothing in the common case. A closure run after the method returned reads the values the
  frame had at its exit, as it would read the heap frame; its `return` and `break` find no live home, as before.

The record stays a stack record for every receiver the loops take, so the common path costs one more call only on the
other path. For a block with a `map`, `select` or `reject` site, and a function with a catch table, see "Rest parameters passed to a method that indexes them, map
frames of blocks and of protected bodies" below.

**Names the program defines too** (`IterSite::guard`, `iter_core_guarded`, `MRBBC_IT_GUARD`). A program with an `each` or `map`
of its own, or with an `extend`, a `prepend` or anything else that can rebind a method, gives no proof that Array's is the
builtin (`iter_core_overridden`); the closed world's prelude has all of these. The site stays a loop and asks at run time:
`mrbbc_it_begin` with the guard bit looks the name up as the send would (`it_program_name`: `core_override`, then the chain of a
class without the builtin) and answers 0 when it finds a method, so the other path's send runs it. The answer is kept per
iterator and class for the method epoch, which any def, alias, include, prepend or removal bumps. `--no-recv-guards`, module
mode, `--compact` and `--shared-dispatch` (a loop is more code than the call) turn the guarded sites off. The other path
may keep the block at every site whose name the program defines, guarded or not (`IterSite::keeps`: `def each(&b) = @b = b`), so
those closures are opened like a `map`'s, whatever the receiver is (`tests/mrbbc/lower/iter_kept_block.rb`,
`tests/mrbbc/prelude/iter_guards.rb`).

**Hash and Range loops** (`it_src_begin`). The Array kinds of a site also take a Hash for `map`/`collect`,
`select`/`filter`, `reject`, `sum`, `inject`/`reduce` with and without a value, `each_with_index`, `each_with_object`,
`any?` and `all?`, and a Range of Integers (fewer than 2**20 values, as mrbbc_iter) for those and `count`. The receiver's
kind (st[9]) is the site's with `IT_SRC_HASH` or `IT_SRC_RANGE`:

- A Hash's methods walk the pairs it had at the start: st[1] holds its keys and values in turn (mruby's Hash#each, which
  its Enumerable methods and select and reject call, walks keys and values taken first), so a pair added, changed or
  deleted in the block does not change the walk. Each step makes the `[key, value]` pair (one argument, which a block of
  `|k, v|` spreads), or, for map, select, reject, sum, count, any? and all? with a block of exactly two required
  parameters, passes the key and the value as two arguments (`IT_SRC_PAIR2`, the site's `pairs2`), which binds the same.
  inject passes the accumulator and the pair, each_with_index the pair and the index, each_with_object the pair and the
  object. `select` and `reject` build a Hash of the kept pairs of the start (`it_keep`); the other results are the Array
  methods' (map an Array, inject the accumulator, each_with_index the receiver). The runtime's own Hash#select and reject
  (`hash_filter`) walk the pairs of the start too.
- A Range's values are its Integers from st[2] up to st[1] (st[8] is the first, for each_with_index's index), made one
  at a time: no Array of the values. The last value lowers the bound instead of stepping past it (no overflow at the
  largest Integer).
- `sum` adds Integers inline and takes the values' `+` (`mrbbc_binop`) for anything else, a Float, an overflow or a
  program's `+`, as the runtime's `sum` with a block does. `inject(sym)
  { }` is left to the runtime (mruby takes the Symbol as the operator).
- `mrbbc_it_ary`, the step of the one-item kinds, takes an Array's item while st[1] is nil (a Hash and a Range set it)
  and goes to `mrbbc_it_next` otherwise; `mrbbc_it_post` and `mrbbc_it_end` dispatch on the kind's low bits.
- The runtime's Range#sum and count with a block, each_with_index and each_with_object run on
  the Range's values (`RANGE_AS_ARRAY`), so the other path and the loop agree. Hash#count is not a method of the
  runtime, and a site leaves it to the runtime.

`blocks_iter_hash_range.rb` covers the Hash methods with blocks of one, two, three and a rest parameter and a pattern,
empty receivers, break, next, a return from the block, a raise across the loop, mutation in the block (select, reject,
map, sum, each_with_index), floats and big integers in sum, the Range methods with exclusive, empty and negative ranges,
nested loops of both, Strings made in the blocks, and a lambda's body that runs the runtime's methods (Range#sum, count,
each_with_index, each_with_object, Hash#select and reject with mutation). `blocks_iter_open_frame.rb` (CRuby's run)
covers a Lazy's map, select and reject kept past the method, assignments after the site seen by the forced Lazy, a
counter in the frame updated after the method returned, a raise out of the method that closes the frame, recursion with
an open frame at each level, and Strings in the copied frame.

Not done:

- A site whose block makes closures.
- Hash#count (no runtime method), Range#step, a Range of other bounds, and the pairs of an `inject` or
  `each_with_index` block of a Hash, which are still made one per step.

#### Blocks given to program methods

On the general path, `b.each { |x| s += x }` of a program's `def each; ...; yield @a[i]; ...; end` makes a closure on the heap at each `BLOCK`
(`mrbbc_block` and `mrbbc_clo_own_top`), and each `yield` goes through `mrbbc_yield`, the
`mrbbc_user_yield` dispatcher and its `mrbbc_blk_id`, `_frame`, `_home`, `_disp` and `_args` calls. The code is in
`mrb_lower_plans.hpp` (`pblk_body`, `pblk_sites`, `pblk_prepare`, `pblk_block`, `pblk_prelude`, `pblk_call`, `pblk_fallback`,
`pblk_entry_prologue`, `pblk_push`, `pblk_direct`), `mrb_lower.cpp` (`pblk_lower_entries`) and in `mrbrt.c` (`mrbbc_block_rec`,
`mrbbc_blk_promote`, `mrbbc_blk_fwd_safe`).

**The callee** (`pblk_body`). A method body keeps no reference to its block when:

- it makes no block or lambda of its own (`reps` is empty), so no closure can keep its frame, where the block is;
- it has no `super` or zsuper (`SUPER`, `ARGARY` pass the block on);
- none of its symbols is `proc`, `lambda`, `Proc`, `binding`, `send`, `__send__`, `public_send`, `method`,
  `define_method`, `to_proc`, or one of the names that read locals (`eval`, `instance_eval`, `instance_exec`, ...);
- every `BLKPUSH` is of the method's own block (level 0) and is right before a `BLKCALL` of the same register, and every
  `BLKCALL` is right after one, with no argument that holds `&b`;
- with `&b`, the registers that may hold the parameter (`block_flow`, the analysis `block_param_unread` uses) are read
  only by a `MOVE` (the flow follows the copy), a conditional jump (`if b`), `b.call(args)` (a `SEND` of `call` on a
  register that must hold it, no splat or keywords, the parameter not among the arguments, and no program method named
  `call`), or a `SENDB` that passes it on as the block of `each`, `map`, `collect` or `times` with no argument or
  `upto`/`downto` with one (the receiver and the arguments do not hold it). Any other read (a store, a return, an
  argument, an opcode `reg_use` does not model) refuses the body.

`block_given?` reads the block slot and is allowed. A catch table is allowed: a yield in a protected region takes the
usual path (`mrbbc_yield`) with the record.

**The site** (`pblk_sites`, in `pblk_prepare` before the lowering). A `SENDB` or `SSENDB` with fewer than 15 positional
arguments and no keywords, whose block register (a temporary) the `BLOCK` right before writes, that no jump lands on,
in a method or the main program with no catch table. The block must be one the direct call runs as `mrbbc_yield` would
(`iter_block_ok`: depth 1, no closure of its own, no `&b`, not a lambda's or define_method's body). The site's methods
(`ids`) are those of the name (`methods_named`, aliases included) that `pblk_body` accepts.

**The record** (`mrbbc_block_rec`). The `BLOCK` of a site makes the closure in a slot of the caller's C frame that is
not a root (`Ctx::raw_slots`, `blk_rec_bytes` = `MRBBC_BLK_REC_BYTES`, 640 bytes): a collector header and a `Clo`,
cleared and filled as `mrbbc_block` fills one. The header has the closure's kind and is marked once and for all, and it
is on no list of the collector, so a mark of the value stops at it and no sweep frees it. That is safe because the record
holds nothing the caller does not root: its self is the caller's R(0) and its frame and home are the caller's frame. It
also takes the owner of the caller's heap frame (`frame_o`), for a promotion. The block's value is the record's address,
so every runtime path that takes a block value (`mrbbc_yield`, `mrbbc_call_block`, `block_given?`) reads it as it reads a
heap closure. A 4-byte value of a 64-bit target cannot hold a stack address (its objects are in an arena below 2 GB), so
`pblk_prepare` makes no site there.

**The open world.** The call's lookup (`mrbbc_find_ic` and friends) is as before. `emit_method_branches` takes the site
(`pblk_take`) and, before its branches, jumps past `mrbbc_blk_promote` when the id is one of the site's methods
(`pblk_prelude`). Any other id (another method of the name, one defined later by `def` or `define_method`,
`method_missing`, a builtin or a native method, the negative id of lower_send's builtin path) gets the closure moved to
the heap: `mrbbc_blk_promote` copies the record into a heap `Clo` that owns the caller's heap frame, as `mrbbc_block` and
`mrbbc_clo_own_top` make it. With `--shared-dispatch` and several methods the dispatcher runs the call, so the record
is always promoted. When another path of the instruction lowers the call (`send`, `__send__`, `to_enum(...).each`, the
`--no-ic --shared-dispatch` finder, ...), `pblk_fallback` puts the promotion at the start of the call's code, so no code
that may keep a block sees a record. The record lives as long as the caller's call, which outlives every use of a proved
callee. A method redefined while the caller runs (even by the block itself) is a new id, so the next call promotes.

**The frame stays on the heap.** A caller that makes such a block still has a heap frame (`c.heap`): its call may promote
the block to a closure that outlives the call, and a closure must own its frame. Keeping the frame on the stack would
need the frame to move to the heap at the promotion, and the lowered code names its registers at fixed addresses of the
frame. Only the closure's allocation goes.

**The second entry** (`pblk_lower_entries`). Each method that some site may call gets a second function, `mrb_m<n>_y`, its
body lowered again; the branch of a site's method calls it (`pblk_call`) instead of `mrb_m<n>`. Its prologue reads the
record's frame and block number once (`pblk_entry_prologue`: `mrbbc_blk_frame`, `mrbbc_blk_id` of `%2`). A `BLKPUSH`
copies `%2` (the record is never nil: `pblk_push`). A yield or `b.call(args)` (`pblk_direct`) puts the caller's R(0) in
argv[0] as the block's self, compares the number with the blocks that the method's sites pass (`PblkState::blocks`), and
calls `mrb_b<k>(ret, argv, n, frame, frame, frame)`, the call `mrbbc_yield` makes for such a block (no handed block, no
lambda arity, no `returns_here`, the home alive). A number no site passes takes `mrbbc_yield`. Then the unwind check: a
`break` out of the block is pending for the caller's frame and ends the method's loop, the caller's `emit_block_site`
takes it; a `return` from the block passes through the method to the caller's unwind exit; `next` is the block's own
return; an exception unwinds through as before. The first entry is unchanged and gets heap closures only.

**Passing the block on.** `def each(&b) = @a.each(&b)` passes the record on. In the second entry such a call is a site
of its own (`PblkState::fwd_sites`). Its prelude keeps the record when the id is a method that `pblk_body` accepts and
that passes no block on (its first entry is called), or when no program method answered and `mrbbc_blk_fwd_safe` finds a
receiver whose builtin iterator keeps no reference to the block: a plain Array for each, map and collect (not an
Enumerator's several values), an Integer for times, upto and downto. A name only the runtime defines (`n.times(&b)`) is
not dispatched, so its fallback makes the same receiver test. Anything else (a Hash, a Range, an object whose `each`
keeps the block, another forwarder) gets the promoted closure.

`blocks_program_method.rb` covers a yield in a loop, `b.call` with two arguments, `if b`, `block_given?` with and
without a block, two yields of different arity; `break` (the call's value), `next`, a `return` from the block through
the method, and one from a nested site; an error raised in the block and rescued around a method that yields in a
protected region, `ensure` in the method, a rescue in the method; Strings made in the block (run it with
`MRBBC_GC_THRESHOLD=1` too); `Fiber.yield` from the block in the middle of the method's loop; a recursive `&b` method; a
site in the block of another site; another method of the same name that keeps the block; a redefinition at run time to
a method that keeps the block (called after the caller returned, across a collection) and back; a `define_method` run
from inside the block the method is yielding; `__send__`; and forwarding to an Array, a Range, a Hash, a forwarder, a
bag of the program, an object that keeps the block, `map`, `times` and `upto`, with `break` and `return`.
`rterr/blocks_program_method_raise.rb` covers an uncaught error raised in a directly called block.

Not done:

- The caller's frame on the stack (see above).
- A callee that makes blocks of its own, such as `def each; @a.each { |x| yield x }; end`: its closure keeps the frame
  where the block is, and the closure goes to `@a.each`, which the program may define.
- A site in a caller with a catch table, a site in a block (depth 2), and a block that makes closures or has `&b`.
- `yield` in a protected region of the callee takes the usual path; so does a block number no site passes.
- The record is cleared whole (`memset` of about 500 bytes); the block's own frame setup and bind remain per yield.

#### Heap frames handed back (FRAME_REUSE)

A function with a block literal that is not a builtin iterator's has its frame on the heap (`mrbbc_gc_enter_heap`), because
a closure it makes may outlive the call. Whether one does is known only when the call ends: the BLOCK may be on a path not
taken, or a record of "Blocks given to program methods" that was never promoted. The runtime sets a bit in the frame's
header (`GCHdr.fitems` of its `GC_VEC`) whenever a closure takes the frame as an owner (`own_store`, and the copy a
promotion makes, `clo_copy`). At its exit, before the record is unlinked, such a function calls `mrbbc_frame_done`: a frame
without the bit, when no exception is passing, goes on a list by its number of values, and `mrbbc_gc_enter_heap` takes the
next frame of that size from it and makes it nil. The frames on the lists are unreachable objects, so the lists are good
for one count of collections, as a class's pool of dead instances is. Region functions (rescue, ensure) do not call it: they
run inside their function's frame. `--no-frame-reuse` leaves the call out.

In the pinned Discourse world a round of 32 pages makes about 101,000 heap frames (13.6 MB of the 53 MB it allocates) and
about 60,000 of them end with no closure.

#### Records for callees found at run time (BLK_REC_DYN)

"Blocks given to program methods" makes a record only where the lowering finds a method of the name that keeps no reference
to its block. With compact sends the callee is found at run time, so the site makes the record whenever its call may be a
compact send (`mrbbc_send_ic_blk`), and the runtime decides: the lowering emits `mrbbc_yield_only`, one character per method
number, '1' for a body that only yields its block (`pblk_body`, with no `&b` parameter). The send keeps the record for such
a method, and moves it to the heap (`mrbbc_blk_promote`) before any other method, `method_missing`, or a core method it
calls itself. When no method answers and the site runs the name's builtins, the record is still one: the lowering puts a
promotion before every statement of that code that names the block register or calls anything (`blk_rec_dyn_code`), except
before `mrbbc_int_times` and `mrbbc_hash_fetch_blk`, which only yield, and before `mrbbc_iter`, where
`mrbbc_blk_promote_iter` keeps the record for a plain Array or a Hash (not for `chunk` and `slice_when`) and promotes for
any other receiver (a lazy Enumerator keeps the block). A site whose code has another shape promotes before its call, as
before. A method defined at run time has no '1', and a redefinition replaces the number, so the table needs no guard.
`--no-blk-rec-dyn` turns the rule off, and it is off without compact sends (`--module` included).

In the pinned Discourse world a round of 32 pages made about 51,000 closures and 60,000 heap frames before the rule and
33,000 and 45,000 with it (44 MB allocated in place of 48.5 MB).

#### Records in block bodies and beside rescue (BLK_REC_WIDE)

Two kinds of site made no record. A body with a catch table had none because the code of a protected region is a function
of its own (`mrb_m<n>_r...`), which had no slot for the record, and because the block register, which is in the body's
frame and a root, would still name that slot after the region's function returned or a raise left it by `longjmp`. Now a
region's function declares the slots its code asked for, and after every `mrbbc_protect` call of such a body the block
registers of its sites are made nil when they hold a record (`pblk_region_drop`, `mrbbc_blk_rec_drop`). That is before
anything can allocate: `protect_run` allocates nothing after the jump lands. No record of the body is live at a protect
call, since a site's BLOCK is the instruction before its call and a region's edge at either makes it no site
(`landing_pcs`), and no register of a body with sites holds another function's record (a body that is handed a record as
its block has no block literal, `pblk_body`).

A block body had no sites because a second entry calls its block with the caller's frame as frame, home and disp, which is
a block of depth 1 only. A site in a block body is therefore a compact send's site only (BLK_REC_DYN, no methods of its
own), and its record is filled as `mrbbc_block_nested` fills a closure: the creator's frame and disp, and, when the block's
own frame is on the heap, the owners `mrbbc_clo_own_nested` gives (`mrbbc_block_rec_nested`; the record's slot has room
for the disp of `--max-depth`). A promotion copies all of it (`clo_copy`). The bodies of `define_method` are left out.

`--no-blk-rec-wide` turns both off, and so does `--module`.
#### Keywords without a Hash (KW_REC)

A call with literal keywords, `o.f(x, a: 1, b: y)`, built a Hash of the pairs at the site, which the callee's prologue
took apart again (KARG removes each key, KEYEND reports what is left), and a method with keyword parameters called without
any got a new empty Hash from the bind. With compact sends, in the 8-byte word layout:

- The lowering lists the methods whose body reads its keyword register only by KEY_P, KARG and KEYEND
  (`kw_direct_body`: named keywords, no `**` parameter, no other read of the register in the body or from a block below
  it, as KW_REBUILD asks). The main program hands the list to the runtime (`mrbbc_kw_direct`, "ID:R:names;": the method's
  number, the count of required keywords, the names with the required ones first). Such a body's shape has bit 21 set
  (the fast bit of a body without keyword parameters), and `mrbbc_bind` leaves the empty record, the Integer 0, in its
  keyword register for a call without keywords.
- A compact send whose Hash this instruction's `emit_kwargs` built, with nothing between that code and the send that
  calls, branches or names the vector, takes the code out and becomes `mrbbc_send_ic_kw`, which gets the address of the
  pairs in the caller's registers and their count (up to 7). The runtime looks the method up first. For a method of the
  list whose names hold every key of the call, once, with every required one given, argv[n + 1] is a record: an Integer
  holding the pairs' address and count. KEY_P and KARG find a key in the pairs, and KEYEND has nothing to report. For
  any other callee (a `**rest` body, a method without keyword parameters, method_missing, a define_method body, a
  native, the site's own builtins when nothing answers) and any call the check refuses (an unknown or a missing
  keyword, a key that is no Symbol), the runtime builds the Hash as the site did and goes on as `mrbbc_send_ic_blk`
  does, so every error reads as before.

The record is sound because only a listed body ever sees one and such a body cannot hand its keyword register to
anything; the pairs are the call's own registers, above the locals, which nothing writes while the callee runs; and a
method defined at run time is not in the list. A Hash is never an Integer, so the three readers tell the two apart, and a
listed body called any other way (a static call, `send`, a splat) still gets a Hash. `--no-kw-rec` turns the rule off;
the runtime keeps to the Hash with counted references, a moving collector or small symbols.

#### Floats across calls

Which layouts box a Float: layout 16 never does (the tag byte says Float and the int64 holds the double's bits, so a Float
is an immediate value there). Layouts 8 and 4 box every Float: a value word is a small integer, a symbol, nil, false,
true or the address of an object, and no bit pattern is left for a double. mruby 4.0's word boxing loses two bits of the
double instead; mrbbc keeps Floats exact, so a Float is a `GC_FLT` object. The lowered code works on the doubles itself
only where a value word is as wide as a pointer (`flt_inline`: layout 8 on a 64-bit host, layout 4 on a 32-bit one), and
everything below is limited to those.

The unboxed temporaries and locals of "Floats in the lowered code" also cross calls, indexes and instance variables
(`V.new(@x + o.x, ...)`, `@x * o.x + ...`, `w[j] * row[j]` in a block):

- **Across calls and indexes** (`flt_window_op`, `flt_reg_use`). The instructions whose reads and writes of the frame are
  all in `reg_use` (GETIDX, SETIDX, GETIV, SETIV, GETUPVAR, a blockless SEND, ARRAY, STRING, ...) may sit between an
  unboxed temporary's producer and its reader when they do not touch it, and box only the unboxed locals they read. A callee never sees the caller's registers, no block reads such a local, and the slot keeps a
  valid older value for the collector. A blockless call passes nil as its block, so its block register is not read. The
  liveness of the temporaries takes these reads and writes too, and RETNIL, RETTRUE, RETFALSE and RETSELF box nothing.
- **Float returns** (`flt_ret`, `fret_site`). A method body whose RETURN comes right after a `+ - * /` (or returns a local
  such a result is moved into; not a sum whose left operand was last written by a String, Array, Hash or Symbol
  literal or STRCAT, which is no Float), with no catch table, that is not a producer of owned instances (`esc`) and gives no
  multiple values, takes a request on entry (`mrbbc_fret_take`, like multi_ret's). A blockless call whose value a Float
  operator, a Float local or such a return reads asks in the branch that calls the body's function directly
  (`mrbbc_fret_ask`, in `emit_method_branches`). Asked, the RETURN of an unboxed result gives the double to the runtime
  (`mrbbc_fret_give`); after the call the caller takes it (`mrbbc_fret_got`, `mrbbc_fret_slot`) as an unboxed result,
  or reads the register as after any call. Every other path (another method of the name, a redefinition, `send`,
  `method_missing`, a native method) asks nothing and gets a value. The state is the runtime's, so both tiers of
  nfcast-rb see it.
- **Float instance variables** (`IvSlot.d`, `MRBBC_W_FLTIV`, `MRBBC_IVAR_FLT`). An instance variable can hold a Float
  unboxed: its value is the word 8 (below `true`, so the collector skips it, and never a valid value) and the double is
  `d`, 8 bytes past it. Only a runtime built with `MRBBC_IVAR_FLT` (the default on a hosted target) has room for `d`;
  without it every slot is one value and `mrbbc_setiv_flt` boxes. A SETIV of an operator's unboxed result stores it so
  (`mrbbc_setiv_flt`). The runtime's readers box it on the first read that needs a value and keep the box in `val`
  (`ivar_val`: `mrbbc_getiv`, the inline cache's runtime
  path, `instance_variable_get`, `remove_instance_variable`, `dup` and `clone`, the compatibility layer), so every later
  read gives the same object. The inline GETIV, and an `attr_reader` inlined at its call site, read the double directly
  when the reader is a Float operator (`emit_getiv`'s give, `getiv_site`, `mrbbc_getiv_ic_give`); any other reader goes
  to the runtime, which boxes.
- **Float arguments of a simple new** (`fnew_site`, `emit_fnew_fast`). The `new` of a class whose `initialize` only sets
  instance variables from its parameters (`esc_new_fast`'s simple new) takes arguments that operators left unboxed: they
  are staged as doubles (`mrbbc_flt_stage`) and `mrbbc_new_simple_flt` makes or reuses the instance with those
  instance variables holding them unboxed. When the simple new does not apply (another class, a redefined `initialize`),
  the arguments are boxed into their registers and the call's own lowering runs.

Identity stays as it was: a double given out of an instance variable goes only to a Float operator (never to a local, a
return or another store), so the variable's own box, made when a read needs a value, is the only box of that Float; `dup`
boxes before it copies, so the copy shares it. The values stored unboxed (an operator's or a method's result) had no box
yet. `float_across_calls.rb` covers temporaries across sends and indexes, unboxed returns to operators, locals,
comparisons and arrays, instance variables set by `new` and by SETIV and read by readers, `dup`, `clone` and `freeze`,
`equal?` and `object_id` of a read twice, Integer, String and mixed values, and redefined `dot` and `Float#+` (mruby's
`+` opcode ignores the latter, as mrbbc does). `float_ivar_reflect.rb` reads such variables with
`instance_variable_get`, `instance_variable_set` and `remove_instance_variable` (CRuby's result: the pinned mruby has no
mruby-metaprog).

Not done: a Float returned through a block (for a method with a catch table, see "Wider Float returns" below), a double given out of an
instance variable to a local (that would need the variable's box to be made later, or its identity to be its bits), a
free list of dead boxes, and the layouts whose value word is not a pointer (layout 4 on a 64-bit host, layout 8 on a 32-bit one), where
the lowered code does not read Floats.

#### Float conversions of an operator's result (FLT_CONV)

`(a * b).to_i` and `(a + b).truncate` are readers of the operator's unboxed result, as a Float operator is
(`unboxed_reader`, `fconv_code`): when the pair's flag is set the send is `mrbbc_flt_send0(dst, d, code)`, which stores
the Integer of a value an Integer word holds (|d| < 4e18) with no box and no lookup, and boxes anything else for
`mrbbc_send0` (a Bignum, NaN's and the infinities' FloatDomainError). When the flag is not set the register holds a
value and the send is lowered as before. The rule holds only in a program that defines no method of the name anywhere
(a `def to_i` on Float or on any class makes the send a lookup of the boxed value; `flt_conv_redef.rb`), which is when
the send is the builtin's for every receiver; module mode and `--no-flt-inline` turn it off. DOOM Ruby's floor loop has
two of them a pixel: 114.4M to 102.0M instructions a frame (`mrbbc_send0` 7.6M and `mrbbc_flt_box` 5.7M become
`mrbbc_flt_send0` 3.3M, and the collector's sweep of the boxes goes).

In the 8-byte word layout the in-range case is in the lowered code: two compares with the bounds (a NaN fails both),
`cf2i` and the Integer's tag, with the call for the rest. `cf2i` traps out of range, which the compares exclude; the C
emitter has the op for a long (`mrbbc_c_cf2i_l`, `abort()` out of range). 95.2M to 94.6M instructions a frame.

#### Float items of Arrays

In `w[j] += 0.01 * err * row[j]`, a Float that an
operator computed in a double is put in an Array, and read back by the next operator. An Array may
keep such an item unboxed, in the layouts where the lowered code reads Floats (`flt_inline`: a value word as wide as a
pointer).

- **The representation.** `MAry` has a fourth field, `fd`, the doubles of the unboxed items (NULL until the first one). An
  unboxed item is the word 8 (`MRBBC_W_FLTIV`, as for instance variables: an immediate the collector skips, never a
  value) and its double is `fd[i]`. Only an Array whose header has the `fitems` bit (bit 4 of the byte after the
  kind) holds such items.
- **Who sees them: no runtime code.** `mrbbc_ary_lit`, the literal arrays of the lowered code, sets `fitems` on the
  Array it hands back. `ary_of`, through which the runtime reads every Array (the gems and the
  compatibility layer's `RARRAY_PTR` included), clears it: when the bit is set it calls `ary_flt_seen`, which boxes the
  unboxed items into their slots, frees `fd` and clears the bit for good (it is never set again). So an Array has unboxed
  items only while no runtime code has read it since it was made, and no runtime code can hold its items across a call
  back into the lowered code (an `each` that yields to a block storing into the same Array has read it first). Every
  runtime path (each, map, sort, dup, inspect, ==, hash, Marshal, pack, a nested Array's inspect, ...) sees boxed
  values, unchanged. `ary_flt_seen` runs inside `ary_of`, where a caller may hold new objects in C locals only, so it
  allocates its boxes without collecting (the next allocation collects). The collector skips the word 8, and
  `free_object` frees `fd`.
- **Stores** (`fset_at`, `fset_move`, `emit_ary_set_flt`). A SETIDX whose value is an operator's (`+ - * /`) unboxed
  result, directly (`a[i] = x * y`) or through a MOVE into the value register (`w[j] += ...`, across instructions that do
  not touch it), stores the double when the receiver is an Array with `fitems` and not frozen and the index is in range:
  the item becomes 8 and `fd[i]` the double (`mrbbc_ary_fd` makes `fd`, one double per item of room, at the first such
  store; the length cannot change while the bit is set, as only the runtime changes it). Neither the value register nor
  R[a], where SETIDX leaves its value, may be read after it. Otherwise (a Hash, a frozen Array, an index past the end,
  an Array the runtime has read or made) the Float is boxed into the value register and the ordinary paths run. Only an
  operator's result is stored so: it has no box yet. A local's Float may have one (`x = a * b; v[0] = x; v[0].equal?(x)`),
  so a MOVE from an unboxed local boxes as before.
- **Reads** (`fidx_site`, `emit_ary_fitem`). The inline GETIDX (`emit_ary_get`) tests the item for 8. When its result is
  read by a Float operator (`unboxed_reader`, operators only, as for an instance variable), it gives the double to that
  operator and leaves the register. Any other read boxes the item into its slot first (`mrbbc_ary_fbox`), so this read
  and every later one, the runtime's included, give the same object (`a[0].equal?(a[0])`, a stable `object_id`).
- **Only where a store can happen** (`fitem_scan`). A program none of whose functions has both a SETIDX and a `+ - * /`
  never makes an unboxed item, and its GETIDX neither tests for one nor gives a double (which would cost an Integer
  operand of the reader a flag test). A module of the open world
  (`--module`) always tests, as another module may store one.
- **The iterators.** `mrbbc_it_begin` reads an Array receiver through `ary_of`, so the steps of the inline iterators
  (`it_ary_step`, `mrbbc_it_next`) read it without the test.

The identity of an item stays as it was: a double given out goes only to a Float operator, and an item's box is made once,
by the first read that needs a value, and kept in the slot. `x = a[0]; a[0] += 1.0; x` keeps the old Float (a store makes
a new item, as before). `float_ary_items.rb` covers the perceptron, value reads before and after a store, the runtime's
readers (each, map, sort, dup, ==, hash, join, include?, index, first, last, reverse, min, max, to_s, inspect), stores
after the runtime read the Array, an Array nested in another and in a Hash, a store past the end, a Hash and an
`Array.new` receiver, Integer and `nil` items, negative indices, more items than the inline ones, a literal made in a loop
(run it with `MRBBC_GC_THRESHOLD=1` too); `rterr/float_ary_items_frozen.rb` a frozen Array with unboxed items.

Not done: the items of an Array the runtime made (`Array.new(n, 0.0)`, `map`'s result, `dup`) or that it has read once
(an Array passed to a method that only indexes it is still read inline; one given to `each` is not), a literal whose
items are operator results (`[x * 2.0, y]` boxes them, then they are kept boxed), a Float method result or local stored
into an Array, and a Float item of an Array read by a value read and then by an operator (it is boxed in its slot).

#### Wider Float returns, and rest parameters walked by a block builtin

##### Wider Float returns

"Floats across calls" gives a method's unboxed Float to a caller from a RETURN that comes right after the operator,
in a body without a catch table. `flt_ret_wide` (`mrb_lower_plans.hpp`) takes three more shapes, and `flt_ret` asks it when its
own pass finds none:

- **Joins.** `if c then x * 2.0 + y else y * 2.0 + x end`, a ternary or a `case` as the method's value compile to a
  RETURN that a jump lands on, with an operator's result reaching it on each path. The body is taken when the RETURN's
  fallthrough or a `JMP` to it comes right after a `+ - * /` of its register. The lowering folds the jump into the
  return (`FretFold`): a `JMP` to a RETURN of a temporary that holds an unboxed result there is lowered as that RETURN
  (`emit_fret_give`, then the return), and so is the end of the instruction that falls into it (`fret_fold_emit`).
  `unboxed_reader` takes such a jump or fallthrough as the value's reader, so an operator's result or a call's given
  double stays unboxed up to it. Each path gives its own double; a path whose value is not unboxed (a literal, an
  Integer, a String) jumps to the RETURN as before and returns its value. A RETURN with code of `esc_plan`'s around it is
  not folded, and only a body without a catch table folds.
- **Returns of another method's value.** `def fwd(x) = pick(x, 1.0)`: a RETURN right after a blockless call of its
  register to a name some body of which may give its Float (`fret_target`), or a RETURN of a local such a call's value is
  moved into. The call asks (it is a `fret_site`, whose reader is the RETURN), and the RETURN gives what it got. The
  answer for a body is set to no while it is being decided, so mutual recursion ends; the first body asked keeps the
  answer it got then (`odd_even` and `even_odd` in the test).
- **Bodies with a catch table** whose handlers are all rescues (`flt_ret_catches_ok`): their RETURNs outside every
  protected region are in the method's own function, which took the request, so `def f(s); y = begin ... rescue ... end;
  y * 0.5; end` gives its double. `unboxed_reader` takes a RETURN as the reader only outside the regions (a region's
  function has no request), and an ensure clause's returns, held through `retpend`, are not taken.

`flt_reg_use` does not count R[a] as read by a self call (`SSEND`, `SSEND0`): the call writes self into its own
vector, and R[a] only takes the value.

The protocol is unchanged: the caller asks only in the branch that calls the body's function directly, the request and
the given double are the runtime's (`mrbbc_fret_ask`, `_take`, `_give`, `_got`), and every other path (a redefinition, a
body that gives nothing, `method_missing`, `__send__`, a native method) returns a value. `float_ret_wide.rb` covers
if/else, ternaries, `case`, a literal on one path, Integer and String values on others, forwarding through two methods,
a local from a call, mutual recursion, a rescue in the middle and around the body, readers in locals, comparisons and
arrays, `method_missing`, `__send__`, and redefinitions of the callees at run time.

Not done:

- A RETURN in a protected region (the `a / b` of `def f(a, b) = a / b rescue 0.0` is in the region's function, which has
  no request): the request would have to be kept in the frame for the region's functions, and a JMP out of a region to
  the RETURN folded into the region's own return.
- A `return` from a block (RETURN_BLK unwinds to the method through `mrbbc_unwinding`): the method's request would have
  to be read by the block, which is a function of its own, and the double held across the unwind.
- A method that returns an instance variable it reads (`def x = @x` without `attr_reader`): giving the double out of the
  variable keeps its identity only when the caller's reader is an operator (`kFretAcc`'s rule), so such bodies would need
  a second kind of target whose callers ask only then.
- Float block results: see "Float block results and Float readers" below.
- Calls whose callee returns an Integer still ask (the reader is a Float operator, which may get either); the request
  costs a store and a load on each such call.

##### Rest parameters walked by a block builtin

`vrest_iter_site` adds one more use that keeps the
count of "Rest parameters that do not escape" (`xs.each { }`): a `MOVE d R(rest)` whose temporary is, a few instructions later (its arguments and its `BLOCK`, which must leave
`d` and R(rest) alone), the receiver of an `iter_inline_sites` site of an Array's builtin: each, map, select, reject,
inject with and without a value, sum, count, any?, all?, each_with_index or each_with_object. The site's loop
(`emit_iter_inline`) begins with `mrbbc_it_vbegin` and steps with `mrbbc_it_vstep`, which pass the extra registers. For
the count, the loop's slot is set up as for an Array, with the count in `st[0]` and a mark in `st[8]` (which the Array
kinds do not use), and each step reads `ext[1 + i]`. For an Array (more than eight elements, or one that an earlier use
made) they are `mrbbc_it_begin` and `mrbbc_it_next`. The block cannot reach R(rest) (`vrest_tree_clean` rejects a
block that reads it), so nothing changes the elements under the loop.

The value of each and each_with_index is the receiver. When a straight path from the call may read the call's register
before writing it (or leaves through a jump), the Array is made after the loop (`mrbbc_vrest_make`), and R(rest) holds it
from then on when it still holds the count, so `e = xs.each { }; e.equal?(xs)` is true. The loop's other path (a
receiver the builtin does not take) makes the Array first too, though a rest's receiver is always one the loop takes. A
map, select or reject site of a rest copy does not put the frame on the heap (`vrest_stack_sites`): its receiver is
never a Lazy, so its other path does not keep the block.

The blockless `xs.sum` is one of the `SEND0`s that keep the count too (code 4 of `mrbbc_vrest_send0`, `vals_sum` of the
registers, so `def sum3(*xs) = xs.sum` makes no Array).

`vrest_iter.rb` checks each kind with 0 to 10 arguments: each's value returned, compared with `equal?` and followed by a
mutation, break, next and return in the block, sizes and indexes before the loop, a mutation that makes the Array before
it, a raise across it, Strings made in the block, keyword and optional parameters around the rest, and a forwarding call
after a loop.

Not done: a
site in a block (the rest is a method's, and a block that reads it keeps the Array); and Hash and Range kinds, which a
rest never is.

#### Loops versioned on their operands' types

The type facts (above) take nothing from a guard that passed: the runtime's path of an operator joins its fast path right
after it, so nothing more is known of its operands there. A loop whose operands are parameters, or locals computed from
them, therefore tests them on every iteration, and its counter is an Integer, not a small integer, since its `+` may
overflow. MMC narrows a variable's type on each branch of a test (branch refinement) and the JIT compiles a trace from the
types it saw, with a side exit when a guard fails. mrbbc does both for one shape of loop, once per loop entry
(`ver_loops` in `mrb_lower_plans.hpp`):

- **The copies.** A qualifying loop gets two more copies of its instructions, appended to the function's past the end of
  the iseq (new pcs, labels of their own). A jump of a copy out of the loop (its exit, a `break`) goes to the original code.
  `next` and `break` are `JMPUW`s, plain jumps in a function with no catch table, and `JMP`s in the copies.
- **The guard.** On the fall-through into the loop's header (not its back edge), the lowered code tests the guard's
  registers, and jumps to the fast copy's header when each holds what the guard asks: a small integer (the low bit of its
  word) or a Float (the header test of the Float fast paths). An unboxed Float local (see "Float locals across a loop's back
  edge") is read through its flag: set, it is a Float and not a small integer, and it is not boxed for the test.
- **The fast copy.** `type_facts` takes the guarded kinds as the facts at the fast copy's header (with what holds before the
  loop), and joins them with its back edge as in any loop. In the fast copy, a `+ - *` (and `ADDI`, `SUBI`, `ADDILV`,
  `SUBILV`) of two proved small integers leaves the copy when its fast path fails (an overflow; for `*`, also factors past
  half the word): after the runtime's path it boxes the Floats that operators of the copy left unboxed for a later reader
  (the slow copy reads registers), and jumps to the slow copy's next instruction. On the path that stays, its result is a
  small integer, so the counter and a sum stay proved: `i < n` compares words, `i * step` and `s + ...` have no tag
  tests, and with Floats no header tests.
- **The slow copy.** It starts at those exits with the facts that hold there (the fast copy's before the operator, and an
  Integer in its result); they are landing pcs, so no straight-line state of the fast copy (KnownInts, Fused, unboxed
  temporaries) is assumed there. Its back edge and a `next` go to the original header. The original loop is untouched: its
  own straight-line state, and its facts, are the same as without the copies (the copies' facts at a pc are at least the
  original's, so their exits do not weaken a join).

All three run the same bytecode, so a fact the original code has at a pc holds of any execution that reaches it through a
copy. A copy has the same liveness as the original, pc for pc, so the analyses that do not see the guard's edge or the
exits' (live roots, the liveness of the unboxed temporaries) stay right. Integer's and Float's operators are the runtime's
own whatever the program defines (see "Type facts"), so the guard needs no method lookup.

A loop qualifies when the layout is a word layout (8 or 4), the function has no catch table and ends in a return, and the
loop is a `while` or `until` shape: a back `JMP` to an earlier header, innermost (no other jump inside goes back past the
header), of at most 48 instructions, all of them loads of constants, `MOVE`, `NOP`, `+ - * / == < <= > >=`, their
immediate forms and the jumps. Nothing in it runs program code, so no block of the frame runs in it. The guard's
registers are those the loop reads before it writes them, whose fact at the header is not a small integer or a Float.
What each is asked to be is a guess, which costs only the guard when it is wrong: what it is when the loop is entered
(`zr = 0.0; i = 0` before the loop), else a small integer, or a Float when its value meets a Float in an operator of the
body (`t = zr * zr - zi * zi + cr`). A guarded kind must survive the back edge of the fast copy (`s = s / 2.0 if ...`
drops `s`), each guarded register must take out an operator's test, and there must be two such tests at least.
`--no-ver-loops` turns it off.

`ver_loops.rb` checks the
guard's failures (Floats, Bignums and `nil` as operands), overflow in the middle of an iteration in layouts 4 and 8 (the
exits), `break`, `next`, `until`, nested loops, a local that turns into a Float, unboxed Float locals at the entry, and
loops of the main program and of a block.

Not done:

- Loops with a send, an index (`GETIDX`, `w[j] * row[j]`) or a block, and outer loops.
- Branch refinement, facts from an operator's own test outside such a loop, and a second fast copy for the other
  guess: see "Runs of arithmetic versioned on their operands' types" below.

#### Runs of arithmetic versioned on their operands' types

The machinery of "Loops versioned on their operands' types" also gives (`ver_regions`,
`ver_version`, `ver_type_test` and `ver_reads` in `mrb_lower_plans.hpp`, after `ver_loops`): facts from an operator's test
outside a versioned loop, branch refinement on a type test, and a second guess for a loop.

**Regions.** Outside a versioned loop, `x * x + y * y + x * y` tests `x` and `y` at each operator, and the `+` that adds
two products tests their results again, since the runtime's path of each operator joins its fast path. A region is a run
of the instructions `ver_op` allows (loads, `MOVE`, the operators and jumps; nothing that runs program code). It starts
after an instruction that is not one of them (a send, an index, `ENTER`) or after a conditional jump (a branch of a
test), and it ends before a loop's header, after at most 48 instructions. It does not start in a versioned loop's body.
The region gets the two copies a versioned loop gets. A guard on the fall-through into it tests, once, the registers it
reads before it writes them. When each holds what the guard asks, the guard jumps to the fast copy, which is lowered with
those facts. There a `+ - *` of two proved small integers leaves for the slow copy when it overflows (`ver_exit`). Both
copies go back to the original code where the run jumps out, and at its end (an appended `JMP`, unless the run ends in
one). The original run is untouched, so a wrong guess costs only the guard's tests.

The guesses are the loops' guesses: what the register is on entry (an Integer: a small integer); a Float when its value
meets a Float in an addition, a subtraction or a comparison; else a small integer. A product or a quotient with a Float
says nothing here, since `2.0 * y / size` has an Integer `size` as often as not. In a loop's guess it counts. A region's guard runs every time the region is entered, so it must take out more operand tests than it makes.
Each guarded register must take out one test at least, or two for a register guessed with no evidence.

What keeps the copies away from the lowering's other plans is a rule on what they read. Every register an instruction of
the fast copy reads (an operand, a `MOVE`'s source, a conditional jump's register unless the comparison right before it
wrote it) must be proved a number there. The region is cut before the first instruction that reads anything else. A copy
thus reads only numbers and the booleans of its comparisons, never an Array kept in registers, an object on the stack or
any other object a plan keyed by the original pcs would handle. The guard is not emitted while a Float operator's result
is held unboxed for a reader (the copy would read the register). The copy's first instruction is a landing pc, so no
straight-line state (KnownInts, Fused, the unboxed temporaries) is assumed there.

**Branch refinement.** A region that starts the true branch of a type test takes the test's class as its guess
(`ver_type_test`): `x.is_a?(C)`, `kind_of?`, `instance_of?`, and `C === x`, which is a case's `when C`. The class must
be the constant `Integer` (a small integer) or `Float`, and the guess goes to `x` and to the registers it was copied from
(a case's temporary). The guard tests the value's own tag, so the result of the program's `is_a?` or `===` does not
matter: a redefined `is_a?` that answers true for an object of a program class leaves its guard false. No lookup is
needed, and the open world is kept. A test that the facts decide already (an `Integer` branch of a register proved a
Float, in a specialized entry) gets no region. The `else` side, the `nil?` and `== nil` tests and truthiness are not
refined. The facts know only numbers, so a fact of `nil`, `true` or of a program class would take out nothing yet.

**A second guess for a loop.** A loop of `ver_loops`' shape may get a second fast copy (and its slow copy), guarded
after the first. It asks for a Float for each register the first guessed a small integer with no evidence, unless that
register meets an Integer in an addition, a subtraction or a comparison, through `MOVE`s only. In `sum_to(n, step)`, `n`
meets the counter in `i < n` and stays a small integer, and `step` becomes a Float. The sum, an Integer on entry that
turns into a Float, is not guarded: its kind does not survive the back edge. The second copy runs when `step` is a Float.
A region gets no second guess: a second copy of a region in a function the
QBE backend allocates registers for makes its other paths spill more.

**The unboxed temporaries.** An operator whose operands the facts prove Integers does not leave its result in a double
for its reader (`float_unbox`): the result cannot be a Float.

`ver_regions.rb` covers the regions after sends, in a case's branches and after `is_a?` and `===` (with a class whose
`is_a?` answers true and whose operators are its own), a branch inside a run, NaN and the infinities, Bignums, `nil`,
Strings and Arrays at the guard, and overflow at the edges of the small ranges in the middle of a run, in methods,
blocks and the main program. `ver_guess2.rb` covers the second guess of a loop: Float and Integer steps from an Array,
a Float count, steps that are Bignums, infinities, `nil` or a String, and an empty loop. `--no-ver-regions` turns both
off.

Not done:

- regions and loops that read Array items (`GETIDX`), instance variables, upvalues or call results (nn's `w[j] *
  row[j]`, vec's `@x * o.x`): their copies would meet the plans keyed by pc (Arrays kept in registers, arguments
  passed as runs of values, objects on the stack), which a copy at new pcs does not find. A copy would need those plans
  to map its pcs to the originals, or to be proved absent for the registers it reads;
- a guard that is the operator's own test (a split at the operator, whose fast path jumps into the copy): the region's
  guard tests once before the first operator instead, which costs the same when the guess is right and one test more
  when it is wrong;
- facts of `nil`, `true` and `false` and of a program class, and refinement on `nil?`, `== nil` and truthiness: no
  operator's work depends on them yet;
- outer loops and loops with sends or blocks;
- a second guess for a region (see above), and a third for a loop.

#### Integer loops over Arrays, for the vectorizer (`VEC_LOOPS`, `--no-vec-loops`)

`c[i] = a[i] + b[i]` in a `while i < n` loop tests, on every iteration, the kind of each Array, the range of each index,
the tag of each item and the overflow of the sum. Each test is a way out of the loop, and the code generator's vectorizer
(`tools/pathb-cg/vec.cpp`, `-V`) takes loops with one. `vec_loops` (`mrb_lower_vec.hpp`) finds such a loop in the
bytecode and `emit_vec_loop` writes code before its header that runs most of its iterations with no test inside the
loop. The header, the body and every fact about them are untouched: the new code is entered only by the fall-through
into the header, and what it leaves is what the loop's own code leaves after as many iterations.

**The loop.** A back `JMP` to a header that the code before it falls into, in a function with no catch table, of at most
64 instructions and none with a jump but the test: `MOVE`, the integer loads, `GETIDX`, `SETIDX`, `+ - *` and their
immediate forms, `& | ^` (a `SEND`), `size` and `length` (a `SEND0`), the three sends of a String's bytes (below), and one comparison with its `JMPNOT` out of the
loop, before any store. The lowering runs the body once on names (`VecNode`): what a register holds is a constant, a
register as the loop found it, an item `a[i]`, an Array's length or an operator on two of those. Then:

- the test is `i < n`, `i <= n` (or `n > i`, `n >= i`), where `i` is a register that is `i + 1` after an iteration (the
  counter) and `n` a constant, a register the loop does not write, or the length of an Array in such a register;
- every index is the counter as the iteration found it, and every Array a register the loop does not write;
- a register the loop reads before it writes it is the counter, a register it does not write, or a **reduction**:
  `s = s + x - y` or `s = s ^ x` (one of `& | ^`), with `s` read nowhere else in the loop;
- every other operator's operands are computable (no comparison, no value of a reduction), and each such operator is
  run with its tests, also one whose result the loop does not use: it may raise, or make a Bignum;
- a `GETIDX` after a `SETIDX` is the value stored when that store was into the same register's Array, and is refused
  otherwise (the two registers may hold one Array).

`& | ^`, `size` and `length` are sends, so they are taken only where the name is the core's (`ary_operand_core`, the
closed-world rule of ARY_OPERAND: no def of the name in a core class, a module or a singleton, no alias, native or
computed name; not in `--module`). The operators with an opcode and the index are the runtime's own for a small integer
and an Array, as the inline paths take them, so the rest holds in an open module too.

**The guard**, once, before the chunks. The counter is a small integer and not negative. Each Array is an Array, of no
program subclass with its own `[]`, `[]=`, `size` or `length` (`ary_index_core`), not frozen where the loop stores
into it, and with no unboxed Float item where the loop reads it (the header's `fitems` bit). A register that is an
operand is a small integer, and none that is read is an unboxed Float local whose flag is set. The count is the
iterations left less the last, cut to the shortest Array. With fewer than `kVecMin` (8) the header takes the loop.

**The chunks**, of at most `kVecChunk` (512) iterations. A chunk is two loops over the same indexes:

1. `va`: everything is computed, nothing is stored and nothing is tested. The tests are gathered in words that the code
   looks at after the loop: the `and` of every item that is an operand (the tag bit), the `or` of each sum's overflow
   sign (`(t ^ s) & (y ^ s)`), the `or` of each reduction term plus 2^50 (a term past 50 bits fails, so that 512
   iterations of 8 terms cannot leave the word from a register within a quarter of it) and the `or` of each factor plus
   2^31 (a factor past 32 bits fails, so a product is a small integer). The reductions go to words of the chunk.
2. `vb`: the stores, with the values computed again.

When a test fails nothing was stored and no register was written: the code jumps to the header, whose code runs the
rest, with its Bignums and its errors, from the last chunk that passed. A chunk that passes commits the reductions and the
counter to their registers. A loop with nothing to test (a copy, a fill) has only `vb`, and one with nothing to store
only `va`.

Two passes are right whatever Arrays the registers hold, the same one too: every read and write of an iteration is at
its own index, and the reads of a chunk's first loop see what its second loop sees, as no store of the chunk came before
them at that index. The last iteration is never run ahead, so a register that the body only writes (a temporary, the
`x` of `x = a[i]`) has after the loop what the last iteration gave it.

Nothing in the chunks allocates or calls, so no collection runs and no length or item buffer changes under them. A store
is a plain word (the collector has no write barrier in the lowered code; with counted stores, `--rc-counts`, the rule
is off). It is also off where an Array is not indexed in place (a value wider or narrower than a pointer).

**What the code generator makes of it.** The two loops are counted loops with one test and no call, which `pathb-cg`
keeps in registers. With `-V` they are vectors of two words (SSE2), with `-V -Y` of four (AVX2); a product, or the
shift of its factor, needs `-Y`. Where the stores may overlap the loads (the same Array on both sides), the vectorizer's
own test leaves that chunk to the scalar loop. `scripts/mrbbc-codegen` passes `-V -Yd` unless `MRBBC_CODEGEN_FLAGS` says
otherwise (empty: none; `-V`: SSE2 alone; `-V -Y`: AVX2 without a test): a loop that gains from vectors of 32 bytes has
them behind a test of what the runtime found the processor to have (`__pathb_avx2`, `docs/notes/pathb-cg.md`), and the
vectors of 16 bytes behind those. `MRBBC_NO_AVX2=1` in a program's environment runs it without.

4,096 items, 50,000 times `c[i] = a[i] + b[i]` and then `s += c[i]`, one core, seconds:

| the loop's own code | the chunks | with `-V` | with `-V -Y` | `-V -Yd` (the default) | the same, `MRBBC_NO_AVX2` |
| --- | --- | --- | --- | --- | --- |
| 2.30 | 0.44 | 0.23 | 0.15 | 0.14 | 0.25 |

`vec_loops.rb` and `vec_loops_ops.rb` run such loops against Arrays that break what the chunks assume at the first, a
middle and the last item, and at a chunk's edge (a Float, `nil`, a Bignum, a sum or a product that leaves the small range
and one that comes back, a frozen Array, a short one that the store grows, the same Array on both sides, a subclass with
its own `[]`, a String and a Hash, unboxed Float items); `vec_loops_own.rb` is a program with its own `Integer#&`
and `Array#size` and a subclass with its own `length`. `run.sh` counts the two loops in the IR of each shape, and
that the shapes above that are refused have none. `MRBBC_VEC_STATS=1` says, for each loop, that it was taken or what
kept it out.

**Bytes of Strings.** `s.getbyte(i)`, `d.setbyte(i, x)` and `s.bytesize` are taken as an Array's item, store and
length are, where the names are the core's (they are sends: `ary_operand_core`, so not in `--module`). The guard takes
a String of no program subclass (`MStr.sub`), and for one that is written what `emit_str_setbyte` takes: not frozen,
not static, owning its bytes; it clears the String's cached answer about its bytes (`ascii_len`) as `check_mutable`
does. A register is a String or an Array in one loop, not both; a byte read after any store is refused. A byte stored
is the low 8 bits of a small integer, so the value is tested as an operand is.

A byte is 0..255, which the lowering knows without a test. `emit_vec_loop` bounds each node (a byte: 255; a constant;
a register in the tree of a byte stored: 32 bits, which the guard tests; a sum, a product, `& | ^` of bounded nodes),
and a node below 2^60 is **exact**: a small integer whatever its operands, with no overflow or range test, computed
without its tag. A byte stored from an exact tree, and a reduction whose terms are exact and below 2^18, are computed
in 32 bits (the low bits are all a byte stored keeps; 512 iterations of 8 such terms stay below 2^30), which is the
width the code generator narrows from: `d.setbyte(i, s.getbyte(i) + k)` has only the `vb` loop, of 16 bytes a vector
(32 with `-Y`), and `t += s.getbyte(i)` 4 (8) sums of 32 bits. A loop with bytes and items of Arrays in one tree
(`a[i] = s.getbyte(i)`, `d.setbyte(i, a[i])`) has the chunks, in words; its vectors need a byte widened to 64 bits,
which the vectorizer does not do.

4,096 bytes, 50,000 times `d.setbyte(i, s.getbyte(i) + k)` and then `t += d.getbyte(i)`, seconds:

| the loop's own code | the chunks | with `-V` | with `-V -Y` | `-V -Yd` (the default) | the same, `MRBBC_NO_AVX2` |
| --- | --- | --- | --- | --- | --- |
| 3.29 | 0.20 | 0.034 | 0.022 | 0.021 | 0.034 |

`vec_loops_bytes.rb` is the test: frozen Strings, a literal, a subclass with its own `getbyte`, counts past the end,
the same String on both sides, values that are no small integers at the chunks' edges, an Array or `nil` in the
String's place, a String that grows.

**An index off the counter** (`a[i + 1]`, `a[i - 1]`, `s.getbyte(i + 2)`; a constant of at most 1024 either way). The
guard counts the iterations for which every index of an Array is inside it (`len - i - hi`, and none where `i + lo` is
below 0, which would count from the end), so the sums that make the indexes are not tested. What matters is a read below
a store of one object: `a[i] = a[i - 1] + 1` reads what the iteration before stored, and the first loop of a chunk, which
tests before anything is stored, would test other values than the second stores. With one register such a loop is not
taken; with two (`b[i] = a[i - 1] + 1`) the guard tests that they hold two objects. A read above a store
(`a[i] = a[i + 1]`) or at it (`a[i] = a[i] * 3`, which the vectorizer takes as well) reads what no iteration of the
chunk has stored yet, in both loops. `vec_loops_off.rb` runs these, with one Array in both registers, items that are
no small integers at the offsets, indexes past the end and below 0, and stores that grow the Array.
A stencil `c[i] = a[i - 1] + a[i] * 2 + a[i + 1]` over 4,094 items, 50,000 times: 2.48 s with the loop's own code, 0.20 s
with the chunks and `-V -Yd`, 0.36 s where the processor has no AVX2.

**Shifts by a constant** (`x >> k` and `x << k`, `k` a literal of 0 to 30; sends, so where the names are the core's,
as `&` `|` `^` are). The left operand is tested to be a small integer as any operand is, so an Array's or a String's
`<<` is the loop's own code. A right shift of the word with the tag put back is the floor Ruby gives and needs no
test; a left shift is tested by shifting back (the difference `d` is 0 when nothing was lost, and `d | -d` joins the
word of overflow signs), so one that would make a Bignum leaves the chunk to the loop's code. On bytes a left shift
multiplies the bound, and a right shift in 32 bits is taken only of a value below 2^31 (it is done in the word
otherwise). `vec_loops_shift.rb` runs these with operands at the edges of what `<< 30` keeps small, with other objects
in the items and with an Array as the left operand; `vec_loops_own.rb` has an `Integer#>>` of the program's.
`c[i] = (a[i] + b[i]) >> 1` over 4,096 items, 50,000 times: 1.60 s with the loop's own code (the shift is a call
there), 0.13 s with the chunks and `-V -Yd`, 0.26 s where the processor has no AVX2.

**Blocks** (`n.times { |i| c[i] = a[i] + b[i] }`, `a.each_with_index { |x, i| s += x * b[i] }`, `a.each { |x| s += x }`,
`a.each_index`, `m.upto(n)`, `(m...n).each { |i| }`). An inline iterator's block (`iter_inline_sites`) is a function of
its own that the creator's loop calls; where its body is one run of instructions up to its `RETURN`, `vec_block_loops`
reads it as a loop's body: the block's registers are numbered after the creator's, a `GETUPVAR` or `SETUPVAR` of
level 0 is a move from or to the creator's register (so a sum into a local of the creator is a reduction, as in a
`while` loop), the counter is a register of neither, and the block's parameters start as the counter and as the
receiver's item at it. The chunks are written after `mrbbc_it_begin` took the receiver, so a `times` or an
`each_with_index` of the program's own, a subclass with its `each`, a Hash, a Float never reach them. They test the
kind the slot holds (each of an Array and each of a Range are two loops for one call), start at the slot's next index
(value 2) and store there how far they came; the iterator goes on from it and calls the block for the rest, the last
iteration always. A store through a local above the item the iterator gives (`a.each_with_index { |x, i| b[i + 1] = x
}`) is of two registers, so the guard tests that they hold two Arrays. `vec_loops_blocks.rb` runs these with other
receivers, items that are no small integers, a creator that is a block and one whose frame a lambda keeps;
`vec_loops_blocks_own.rb` has a `times` and an `each_with_index` of the program's.
`add` (times), `dot` (each_with_index) and `total` (each) over 4,096 items, 20,000 times: 2.7 s with the block called
for each item, 0.13 s with the chunks and `-V -Yd`, 0.21 s where the processor has no AVX2.

**Blocks that make a value** (`a.map { |x| x * 2 + 1 }`, `a.sum { |x| x * x }`, `(0...n).map { |i| a[i] + b[i] }`,
`(m..n).sum { |i| a[i] * b[i] }`). The value of the block is the tree its `RETURN` gives. For `map` the chunks store
it at the counter in the Array the iterator is filling (the slot's value 7, which `mrbbc_it_begin` made with room for
every item): the guard tests that this Array is as long as the counter (so the Array's item at the counter is the next
one `mrbbc_it_push` would write; a Range that does not start at 0 leaves the chunks out), and that it has room; the
first pass tests each value as for a store, and the commit writes the Array's new length. For `sum` the slot's
accumulator (value 7 too) is a register of the body that the block's value is added to: a reduction, which leaves the
chunks where the total is no small Integer (a Float, a total past the small range), so the compensation the runtime
keeps for Floats is never theirs to update. Of a Range the slot's kind carries the runtime's `IT_SRC_RANGE`, the
block's parameter is the counter and the limit is the slot's value 1, as for `each`. A `sum` from a value
(`a.sum(1) { }`) is the runtime's. `vec_loops_blocks.rb` runs these as it runs the others, and with a block that both
sums into a local and gives a value; `vec_loops_blocks_own.rb` has a `map` and a `sum` of the program's.
`a.map { |x| x * 2 + 1 }` and `a.sum { |x| x * x }` over 4,096 items, 20,000 times: 1.84 s with the block called for
each item, 0.11 s with the chunks and `-V -Yd`, 0.18 s where the processor has no AVX2.

`inject` and `reduce` with a block of two parameters (`a.inject(0) { |t, x| t + x }`, `a.inject { |t, x| t ^ x }`,
`(0...n).inject(0) { |t, i| t + a[i] * b[i] }`) are the same reduction: the block's first parameter starts each
iteration as the slot's accumulator and the block's value is moved back into it, so the body is taken where that is a
sum the chunks know (`+`, `-`, `^`, `|`, `&` of the accumulator and a tree) and left to the iterator otherwise
(`{ |t, x| x }`, `{ |t, x| t * 3 + x }`). Without a start value the iterator has made the first item the accumulator
and starts at the second. A start that is no small Integer (a Float, a String) fails the reduction's test at the
guard. `a.inject(0) { |t, x| t + x }` and the dot product over a Range, 4,096 items, 20,000 times: 2.77 s to 0.07 s
(0.14 s without AVX2).

**A block in a block** (`rows.times { n.times { |i| c[i] = a[i] + b[i] } }`, `reps.times { a.each { |x| s += x } }`).
The creator of the inner block is the outer block, and `a`, `b`, `c`, `s` are locals of the frame that one was made
in: the inner block's `GETUPVAR` and `SETUPVAR` of level 1. Where the creator is a block they are registers of the
loop like the others, numbered after them, whose place is the creator's `%3` (the frame its own `GETUPVAR` of level 0
reads) at the local's offset: the guard reads the Arrays from there each time the inner loop is entered, so a local
the outer block gave another value is seen, and a sum is a reduction that is read from and stored to that frame.
Level 2 and further (a block three deep reading the method's locals, which the lowered code finds through
`mrbbc_upframe`) stays the iterator's. `vec_loops_blocks.rb` has these with a local that changes between the loops, a
frame a lambda keeps and blocks three deep.
A store loop and a sum, each in a `times` block, 4,096 items, 20,000 times: 1.4 s to 0.09 s.

Not done:

- Float items (a flat buffer of doubles, in place of the word 8 and `fd`), a shift by more than a constant, `%`,
  comparisons and a condition in the body, `min` and `max`.
- Bytes and words in one vector (a byte widened to 64 bits), `getbyte` after a `setbyte` of the same String, and the
  other readers of bytes (`unpack1` of a word, `byteslice`).
- A step other than 1, a loop that counts down, an index that is more than the counter and a constant (`a[n - i]`,
  `a[i * 2]`), and a loop that starts where an index is below 0 (`a[i - 1]` from `i = 0`: the chunks are tried once,
  where the loop is entered).
- `select`, `count`, `each_with_object`, an `inject` that is no sum and a `sum` from a value, `downto` and `step`, a block with a
  condition, `break` or `next`, a block three deep that reads a local three frames out (`GETUPVAR` of level 2), and
  `until`.

#### Float block results and Float readers

These hold in the layouts where
the lowered code reads Floats (`flt_inline`). `float_blk_results.rb` covers them all.

- **Float block results** (`flt_blk`, `emit_flt_iter_loop`, `mrb_lower_plans.hpp`). A block that an inline loop of `sum`,
  `inject` (with or without a value) or `map` runs (`iter_inline_sites` of its creator), with no catch table, whose RETURN
  comes right after a `+ - * /` (or returns a local such a result is moved into) takes a request on entry, as a method of
  `flt_ret` does (`root_frame`: `mrbbc_fret_take`), and gives its Float unboxed at that RETURN (`emit_fret_give`). The site
  runs a loop of its own first: each call asks (`mrbbc_fret_ask`) and takes what the block gave (`emit_fret_got`). While
  the block gives Floats, `sum` adds them in a double (the total so far starts from `st[7]`, an Integer or a Float, as
  `Integer#+` and `Float#+` add), `inject` keeps the accumulator in a double, and `map` pushes each one as an unboxed item
  of its result (`mrbbc_it_push_flt`: the word 8 and the double in `fd`, the representation of "Float items of Arrays",
  while the loop's Array has room). The first value the block does not give so (an Integer, a String, `nil`) boxes the
  accumulator into `st[7]`, takes the site's own step and goes on in the site's own loop, which is unchanged: a loop of
  Integers pays one request. The end of the loop and a `break` box the accumulator before `mrbbc_it_end`. Any other caller
  of the block (a yield of the runtime, the site's other path) asks nothing and gets a value.
- **inject's accumulator** (flt_blk's `fpin`). The accumulator is the next step's first block argument (`st[4] = st[7]`),
  so keeping it unboxed needs the block to take it unboxed too. An inject block of exactly two required parameters whose
  first (R1) no nested block reads or sets makes R1 one of its unboxed Float locals (`flt_local`): the loop stages the
  double with the request (`mrbbc_fret_ask_fpin`, bit 2 of the request), and the block's start sets R1's pair from it
  (`flt_fpin_take`); its ENTER leaves R1's pair alone and fills the slot with an older value, still valid for the collector.
  An inject block that does not take it is not asked (its argument must be a value).
- **Map's results and `Array.new(n, 0.0)`**. `mrbbc_it_push_flt` sets the Array's `fitems` bit: map's result is the loop's own Array, which nothing else reaches until `mrbbc_it_end` gives
  it out, so no runtime code holds its items. `mrbbc_array_new` (whose only caller is the lowered code's `new`) sets the
  bit on an Array of copies of a Float, so `w[j] += ...` stores into it unboxed as into a literal's. `fitem_map_scan`
  turns `Shared::fitems` on for a program with a `map` whose block computes, so the inline GETIDX tests for the word 8.
  Every runtime read still goes through `ary_of`, which boxes the items first.
- **Float readers** (`fret_reader_body`, `fret_reader`, `emit_reader_getiv`). A method of no parameters whose body is only
  `GETIV; RETURN` (`def x = @x`) takes a request on entry and, asked, gives the double of a variable that holds its Float
  unboxed (`MRBBC_W_FLTIV`, emit_getiv's give) instead of a value. Its callers ask only when the call's value is read by a
  Float operator (`fret_site`'s `kFretAcc`, the rule of an inlined `attr_reader`), so the variable's own box, made when
  another read needs a value, stays the only box of that Float. It is not a `fret_target`, so a method that returns its
  value (`def fwd = x`) is not given the double.
- **The identity of copied locals** (`flt_local_partners`, `flt_local_box`, `flt_local_share`, `mrbbc_flt_box_share`,
  `mrbbc_flt_same`). `c = a * b; d = c; c.equal?(d)` is true, as in mruby, though a MOVE of an unboxed local into another
  copies the double. The partners of a local are the (up to two) locals a MOVE copies it
  from or to. When one is boxed, a partner that still holds the same bits unboxed takes the same box, and a partner whose
  slot holds a Float of the same bits gives its box. mruby's word-boxed Float's identity is its bits, so sharing a box of
  equal bits never makes `equal?` true where mruby says false. (A partner's slot may have been cleared by "Live roots"
  before it is read, so the first rule is the one that matters.) An inject block's `a = s` copy of its unboxed accumulator
  needs it too.

The protocols are the runtime's state (`mrbbc_fret_req`, `mrbbc_fpin_d`), so both tiers of nfcast-rb see them. The block
heuristic: a block with no Float literal whose value operator reads an Integer literal (`x * 2`), or whose inject starts
from an Integer literal (`inject(0)`), or whose receiver is a Range made right before it (`(1..n).map`: a Range walks
Integers only), is left alone, as its loop is likely one of Integers and the block's take would cost it. Any other loop
of Integers pays one request per run of the loop before it goes on in the site's own loop. `float_blk_results.rb` covers sum, inject and map of Floats, Integers, Strings, `nil` and mixes, Hash and Range
receivers, `next` and `break` with values, a raise in the block, a Bignum total, an accumulator read by a nested block, by
`<<` and copied into a local and compared with `equal?`, map's results read by index, by the runtime's readers and
mutated, `Array.new` of Floats and of Integers, frozen, readers of Floats, Integers and Strings, a reader redefined at run
time, and copied locals compared with `equal?`.

Not done:

- Float locals of a function with a catch table, and Float locals that a block reads or writes (upvars), beyond what
  "Floats across rescues and in blocks' upvars" below does.
- A Float block result of the other loops (each_with_object), and an inject block whose
  accumulator a nested block reads.
- Map's unboxed items reach the runtime boxed: a `map` whose result goes to another inline loop (`ys.sum { }`, `ys.each`)
  is read through `ary_of` by `mrbbc_it_begin`, which boxes them all; only reads by index keep them unboxed.
- A reader of more than `GETIV; RETURN` (`def x = @x * 1.0`, `def x; @x; end` with a line of code before), and readers
  with parameters.

#### Rest parameters passed to a method that indexes them, map frames of blocks and of protected bodies

**A rest parameter passed whole** (`vrest_pass_site`, `vrest_pass_sites` in `mrb_lower_plans.hpp`, `vrest_pass_ask`, `vrest_pass_make` in
`mrb_lower_passes.hpp`; `mrbbc_vrest_ask` in `mrbrt.c`). In `def f(*a) = dist(a)`, where `dist` only indexes its parameter
(`vargs_body`), the `MOVE d R(rest)` is one
more use that keeps the count: d is argument pos of a blockless `SEND` or `SSEND` of 1 to 14 positional arguments and no
keywords, a few instructions later (no jump lands on them, they leave d alone and do not read R(rest)), and some method
of the call's name takes pos as values (`vargs_method`). The call becomes a site of the kind `vargs_sites` makes (a third
kind of `VargsArg`, beside a literal and a parameter passed on): `vrest_pass_sites` adds it to the site of the call, or
makes one, and keeps as asked only the methods that take every fused position.

- An asked branch calls `mrbbc_vrest_ask(pos, d, ext)`: while d holds the count, the callee is asked with the frame's
  extra registers `ext[1..n]` as the items (`mrbbc_vargs_ask`), which it copies into its own slot at its entry
  (`mrbbc_vargs_fill`), before anything can run. When d holds an Array (more than eight arguments, or one an earlier use
  made), nothing is asked and the callee gets the Array.
- Every other path makes the Array (`mrbbc_vrest_make`): the prelude of an id that is not asked (a method defined later,
  another class's method of the name, `method_missing`, a native method), and `emit_vargs_fallback` when another
  lowering of the call runs (a builtin of the name, the shared dispatcher). R(rest) keeps that Array from then on when
  it still holds the count, so a callee that keeps or changes the Array shares it with the caller's later reads (a
  redefinition to `def pick(p, i) = (p << :more; p[i])` and the caller's `a.size` after it agree). The ask reads d, not
  R(rest), which may be dead and cleared (`live_clears`).

`f(*a)` to a method whose own rest only is indexed is done by the forwarding splat call ("Rest parameters
that do not escape"): the callee binds the vector of the frame's registers with `mrbbc_vrest_bind`.

**Map frames of blocks** (`iter_open_chain`, `iter_open_block`, `iter_open_whole`, `iter_open_below` in
`mrb_lower_plans.hpp`; `mrbbc_clo_open_nested`, `frame_record`, `clo_open_frame` in `mrbrt.c`). The frame of a block with a `map`,
`select` or `reject` site
stays on the stack under the conditions of a method's (`iter_open_frame`: every closure it makes is a site's block, and
the blocks of those three kinds make no closure), when the block is made in a method or the main program at any depth
(`iter_open_chain`: not in a class body, whose frame is the class's, and lambdas and `define_method` bodies have no
sites). Such a block may also be run directly by its creator's loop (`iter_block_ok` takes `iter_open_whole`), so a
method whose `each` block maps keeps its own frame on the stack too.

The closure the other path opens refers to the block's frame, its home and its disp: the frames of the block's
lexical ancestors. `mrbbc_clo_open_nested(blk, recv, nd)` resolves each of them as `frame_live` searches the frames
(this stack's chain of records, then the chains of the contexts that resumed this fiber):

- a frame on the stack (a record whose `own` is NULL): the closure is listed on its outermost record, as
  `mrbbc_clo_open` lists a method's closure, and that record's exit or a raise past it copies the frame to the heap and
  gives the copy to the listed closures (`frame_close`);
- a frame on the heap with a running record: the closure keeps its owner (`own`), as `mrbbc_clo_own_nested` makes it;
- a frame on the heap with no record (a frame that a running closure keeps): the closure keeps the frame itself, which
  is its own owner (`mrbbc_frame_alloc`).

Every lexical ancestor of such a block that keeps its frame on the stack must then close it at its exit, though it
opens nothing itself: `iter_open_below` sets `Ctx::open_frame` (`mrbbc_gc_leave_open`, which costs a test when nothing
was listed) on a method, the main program or a block that has such a block below it at any depth.

**Frames with a catch table.** `iter_open_frame` takes a function with a catch table too. Its regions run in
functions of their own with records of the same frame, pushed after the function's own record; the closure is listed
on the outermost record of the frame, the function's own, which lives as long as the frame. A raise that a region of
the function rescues closes the records above the guard's (`frames_close_to`), which hold no list; one that leaves the
function closes its record as before.

**A native mark callback reading an Array with unboxed Float items** (`foreign_marking` in `mrbrt.c`). A gem's mark
callback (`mrbbc_foreign_new_marked`, a CRuby extension's `dmark`) may read an Array through the runtime's accessors in
the middle of a collection. `ary_of` then boxes its unboxed items (`ary_flt_seen`), and the collector may have traced the
Array already (its unboxed items are words it skips). So the traversal of a foreign object counts the callback
(`foreign_marking`), and `ary_flt_seen` marks each box it makes while it runs. Under MMTk, where a scan may not
allocate, the items stay unboxed instead (words that `mrbbc_gc_mark` skips), and the next read outside the collection
boxes them. `native_program` (`run_native_program.sh`) checks it: a native `Holder` whose mark callback reads the
items of a literal Array the program filled with Floats, and marks only the Array, across two collections.

`vrest_pass.rb` covers 0 to 10 arguments through constant, negative, register and Range indexes, a literal beside the
rest, optional and post parameters, a rest made before the pass, a pass in a loop, Strings, calls with a receiver, a
class method, a parameter passed on again, `method_missing`, another class's method that keeps its argument,
`__send__`, and redefinitions of the callee at run time. `blocks_iter_open_block.rb` (CRuby's run) covers a Lazy's
map, select and reject made in an `each` block and in nested blocks, kept past the method and forced after it, a
counter of the method updated by the block after it returned, a raise out of the block, a block run as a closure by a
program method, a block in a Fiber, a method and a block with a rescue and with an ensure, and Strings in the copied
frames.

Not done:

- A rest passed whole to a call with a block, keywords or a splat, and a block's rest parameter (`vrest_plan` takes
  methods only).
- An opened closure whose block makes closures of its own (its closures' frames would need the same resolution), and
  blocks in class bodies.
- A native mark callback under MMTk sees the unboxed words, not Floats.

#### Floats across rescues and in blocks' upvars

These hold in the layouts where the lowered code reads Floats
(`flt_inline`). `float_rescue_locals.rb`, `float_upvar_locals.rb` and `float_ary_sum.rb` cover them.

- **Float locals of a function with a rescue** (`flt_catch_mode`, `flt_catch_pairs`, `mrb_lower_plans.hpp`; `flt_region_edge`, `mrb_lower_insn.hpp`).
  A function whose catch table is one rescue (no ensure, not nested, mixed or hosted: one protected region, with its
  handler in the function's own code) keeps unboxed Float locals as one with no catch table does. The region is a function
  of its own, so each function has its own pair (double and flag) of each such local, made at its start; `flt_local` is
  switched to the pairs of the function the instruction is lowered in. The code before a protect call boxes the locals the
  region may read (live at its first pc), and the region boxes, at its fall-out and at each exit trampoline
  (`finish_region`), the locals live where the code goes on. A raise leaves the region by a long jump and loses its
  doubles, so a local is taken only when it is dead where the handler starts: the liveness of the temporaries runs in
  such a function too, with an edge from each protected pc to the handler and the reads and writes of EXCEPT, RESCUE and
  RAISEIF (`flt_catch_use`). A rescue clause that reads the local (`rescue; s + 100.0`) leaves it boxed.
- **A Float returned from the protected region** (`flt_ret_region`). `def f(a, b) = a / b rescue 0.0`: the region's last
  instruction is a `+ - * /` of a temporary R (or a MOVE of an unboxed local into it) and the code after the region is
  `RETURN R` or a JMP to one. Such a body is a `flt_ret` body; the function takes the request on entry as before and posts
  it again right before the protect call (`flt_region_ask`), the region's function takes it first thing
  (`flt_region_take`), and the region's end gives the double (`emit_fret_give`): `unboxed_reader` takes the region's end
  as R's reader. The RETURN outside then returns R's older value, which the caller does not read, as it got the double. A
  region that raises took the request and gave nothing, so the handler's value is returned as a value.
- **Float upvars of blocks** (`pvf_all`, `pvf_frame`, `pvf_set`, `pvf_upvar`, `pvf_return`, `pvf_expose_reads`;
  `mrbbc_pvf_set`, `mrbbc_pvf_expose` in `mrbrt.c`). In `s = 0.0; xs.each { |x| s += x * k }` the SETUPVAR makes no box at each step. The creator's slot is the only place both functions see, and it holds values, so the double is kept in a box
  that only that slot references: a private box, marked by the header bit an Array uses for `fitems` (no Float has items).
  A local L of a body (not a class body) is a pvf local when a block sets it with SETUPVAR right after a `+ - * /` of the
  value, every GETUPVAR and SETUPVAR of it in every block is one lowered here (level 0, the frame `%3`, or level 1 of a block
  at depth 2, the home `%4`), no block in the body uses ARGARY, and a Float is likely (the body loads a Float literal into L,
  or a block that sets it has a Float literal: a loop of Integers would only pay the tests). Then:
  - a SETUPVAR of an operator's unboxed result writes the double into the slot's box when it is a private Float box (an
    inline test of the kind byte and the bit), and otherwise makes one (`mrbbc_pvf_set`);
  - every read that copies the slot's value out first makes the box an ordinary Float (clears the bit,
    `mrbbc_pvf_expose`): the body's own instructions that read L (by `reg_use`), and a block's GETUPVAR whose reader is not
    a Float operator. The next set then makes a new box, so an object a program holds never changes;
  - a GETUPVAR whose reader is a Float operator copies the box into the temporary without exposing it, as the operator
    reads only its double; the operator's slow path (`call_binop`, `Ctx::pvf_held`) exposes it first, as the runtime's
    operator may hand it to program code;
  - the block's value after `s += x` (a RETURN of the SETUPVAR's register right after it) would copy the box out: an inline
    loop that drops the block's value (`pvf_drops`: each, times, upto, downto, each_with_index, each_with_object, step and
    the Hash loops) puts the word 8 (never a value; the collector skips it) in the block's ret slot before the call, and
    the block then returns its register's older value. Any other caller gets the slot's box, exposed (`v = l.(2.0);
    v.equal?(s)` is true, as before), and a `flt_blk` loop that asked gets the double.
  The bit needs no change in the collector: a private box is an ordinary Float object that one slot references.
- **The blockless `Array#sum` of Floats** (`vals_sum_fd`). It
  computes mruby's `Enumerable#sum` (0, then `+` of each element in order: an Integer sum until the first Float, a Float
  from there on), and for an Array that still has unboxed items (`fitems`: map's result, a literal stored into) it reads
  their doubles without boxing them, so `xs.map { |x| x * 0.5 }.sum` makes no box for the items.

Not done:

- Float locals of a function with an ensure, several rescues or nested regions, and a local the rescue clause reads (it
  would need the doubles stored where the handler can read them, before each instruction that may raise).
- A Float returned from inside a region by an early `return`, or by a call whose value the region's end returns.
- Float upvars at level 2 and deeper (`mrbbc_upframe`), upvars a block only reads (no box is made then anyway, but the
  operator reads it boxed), and the creator's own Float operators on such a local (they expose it: `s += x` in the
  creator between the block's runs makes a new box at the block's next set).
- map!, min_by and the other iterators the runtime runs (their blocks are called through `mrbbc_yield`), `min` and `max` of
  an Array with unboxed items (they box them), and readers more general than `GETIV; RETURN` (`def x; @x; end` is the same
  bytecode and is a Float reader).

### Opcodes

Lowered (`mrb_lower_insn.hpp`):

| Group | Opcodes |
| --- | --- |
| No-op | `NOP` |
| Moves and constants | `MOVE`, `LOADI__1`, `LOADI_0` ... `LOADI_7`, `LOADI8`, `LOADINEG`, `LOADI16`, `LOADI32`, `LOADL` (integer and Float constants, and bigint constants: one past 64 bits is a runtime Bignum, `mrbbc_bigint_lit`), `LOADNIL`, `LOADTRUE`, `LOADFALSE` |
| Integer arithmetic | `ADD`, `SUB`, `MUL`, `DIV` (floor division, as mruby), `ADDI`, `SUBI`, `ADDILV`, `SUBILV` (the last two add an 8-bit immediate; `ADDILV a b c` adds `c` to local `a`, as `i += 1` compiles to) |
| Comparison | `EQ` (identity on nil, booleans and integers; contents on strings and symbols; elementwise on arrays), `LT`, `LE`, `GT`, `GE` |
| Strings and symbols | `STRING` (a new string of a pool entry), `STRCAT` (`R[a] << to_s(R[a+1])`, for `"#{x}"`), `LOADSYM` (a symbol with a plain name: an identifier, optionally ending in `?`, `!` or `=`) |
| Arrays | `ARRAY`, `ARRAY2` (a new array of registers), `ARYPUSH` (push R[a+1..a+b] onto R[a]), `GETIDX`, `GETIDX0` (`R[a] = R[b][0]`), `SETIDX` (`R[a][R[a+1]] = R[a+2]`, and R[a] gets the value, as `vm.c` does), `AREF` (the destructuring of `a, b = x`, `mrbbc_aref`: an array's element, else the value at 0 and nil) |
| Methods | `SEND0` with `to_s`, `size`, `length` or `!`; `SEND` with one argument and an operator (`+ - * / == != < <= > >=`, which is the binop of the opcode); see the method table below |
| Jumps | `JMP`, `JMPUW` (the same as JMP when the irep has no catch table, which is checked; mruby emits it for `break`), `JMPIF`, `JMPNOT`, `JMPNIL` |
| Returns | `RETURN`, `RETNIL`, `RETFALSE`, `RETTRUE`, `STOP` (nil, as `vm.c` returns) |
| Methods of the program | `TDEF` (defines the body of child c as the method `Syms[b]` on Object at the top level, or on the class that a class body's self is, and R[a] becomes the symbol, as `vm.c` sets it), `SSEND0`, `SSEND` and `SSENDB` (a self call, R[a] = self's method, with up to 15 positional arguments and, for SSENDB, a block in R[a+n+1]); `SEND0`, `SEND` and `SENDB` with an explicit receiver of a method the program defines in a class; see "Methods" |
| Classes | `CLASS` (defines or reopens a class, with the superclass R[a+1] when it is not nil), `EXEC` (runs a class body with self R[a]), `TCLASS` (the class a def goes to), `GETCONST` (a class by its name, or Object), `GETIV` and `SETIV` (an instance variable of self), `RETSELF` (in a method, a block or a class body); see "Classes" |
| Super | `SUPER a b` (the method of the superclass of the method's own class), `ARGARY` (the arguments of a zsuper: the method's required and optional parameters, read in a method or in a block that a method makes); see "Super" |
| Break | `BREAK` (from a block, to the call the block was passed to); see "Blocks" |
| Blocks | `BLOCK` (a block made from child b, closed over this frame), `BLKPUSH` (the method's own block, in a method), `BLKCALL` (yield), `GETUPVAR` and `SETUPVAR` at level 0 (the frame the block was made in); see "Blocks" |
| Parameters | `ENTER` with required, optional, rest and post parameters and keyword parameters (in a method or a block, at pc 0; `mrbbc_bind` fills them as vm.c's ENTER does, and the jump ENTER picks sets the optional ones' defaults; a block may have two or more); `KEY_P`, `KARG`, `KEYEND` and `HASH` (the keyword hash); see "Parameters" |

The method table. A `SEND0` or `SEND` (with `c` = n | k<<4, so n = 0 or 1 and k = 0) names its method by a symbol. A
method outside the table is refused at lowering time with `refused: SEND0 of method 'NAME' is not lowered yet (pc N)`:

| Method | Receiver and result |
| --- | --- |
| `to_s` | integer, nil, true, false, symbol, string (itself), array (its inspect) |
| `size`, `length` | string and array (byte count and length); symbol (its name's length); `size` of an integer is 8, as `sizeof(mrb_int)` |
| `!` | any value: true for nil and false |
| `+ - * / == != < <= > >=` (one argument) | the binop helper, as the opcode |
| `<<` (one argument) | appends an element to an array, or a String/byte integer (0..255) to a string; returns the same receiver. Of an Integer it is the left shift (see "Integer shifts") |
| `first` (no argument) | the first array element, or nil |
| `join` (no argument) | array elements joined with no separator; nested arrays are flattened and other elements use `to_s`, as mruby does |
| `map`, `find`, `each` (no argument, explicit block) | array iteration; `find` returns the original matching element or nil, `each` returns the receiver |
| `each_with_object` (one argument, explicit block) | Array/Hash iteration yielding the element/pair with the object; gives the object (Symbol blocks and blockless enumeration remain unsupported) |
| `ord` (no argument) | the first byte of a string (`empty string` is an ArgumentError); any other receiver is a NoMethodError |
| `String.new` (zero or one String argument) | a fresh mutable copy of the bytes and encoding, or an empty String |
| `String#-@` (no argument) | a frozen copy, or the receiver when already frozen |
| `String#hash` (no argument) | mruby's 32-bit FNV-1 byte hash; embedded NULs and high bytes participate |
| `object_id` (no argument) | the identity word (integers by value, heap objects by address); stable for the same object |
| `dup`, `clone` (no arguments; a block is ignored, as mruby ignores one given) | a shallow copy (ivars, elements, bytes and hash pairs are shared, not duplicated): `dup` is unfrozen, `clone` keeps the frozen state; an `initialize_copy` the program defines runs on the copy; immediates are themselves, as mruby answers them |
| `include?` (one argument) | whether a string contains the argument (a String, else a TypeError) or an array has an element `==` to it |
| `delete_prefix`, `delete_suffix` (one argument) | the string without the leading/trailing argument (a String, else a TypeError), or a copy of itself |
| `delete_prefix!`, `delete_suffix!` (one argument) | the same in place and self, or nil with no match (`delete_prefix!` checks the match before the frozen state, `delete_suffix!` the frozen state first, as mruby orders them) |
| `partition`, `rpartition` (one argument) | `[head, separator, tail]` around the first/last argument (a String, else a TypeError), or the whole string and two empty ones |
| `casecmp` (one argument), `casecmp?` (one argument) | `-1`, `0` or `1` (ASCII case-insensitive), or `true`/`false`; a non-String is nil, as mruby answers it |
| `equal?` (one argument) | identity (same value, same bits, same object) |
| `String#[]=(start, length, value)` | replaces a byte-indexed slice with a String, preserving aliases and the receiver's encoding; other String assignment forms remain unsupported |
| `getbyte` (one argument) | the byte at the index (negative wraps), or nil past the ends; the index converts as `mrb_as_int` does |
| `start_with?`, `end_with?` (any number of arguments, none: false) | whether the string starts/ends with any prefix (each a String, else a TypeError in order) |
| `chomp`, `chop` (zero or one argument for `chomp`) | the string without one trailing record separator (`chomp("")` strips all trailing newlines; `chop` removes one byte, `\r\n` counting as one), or a copy |
| `chomp!`, `chop!` (zero or one argument for `chomp!`) | the same in place (a FrozenError, even with nothing to remove), or nil with no change |
| `strip`, `lstrip`, `rstrip` (no argument) | the string without leading/trailing `isspace` bytes (trailing NUL bytes also strip, as mruby does), or a copy |
| `downcase`, `upcase`, `capitalize`, `swapcase` (no argument) | the ASCII case mapping (first-letter wording for `capitalize`), or a copy |
| `strip!`, `lstrip!`, `rstrip!`, `downcase!`, `upcase!`, `capitalize!`, `swapcase!` (no argument) | the same in place (a FrozenError, as the non-bang check runs first), or nil with no change |
| `byteslice` (one or two arguments), `index`, `rindex` (one or two arguments) | the 1-byte or clamped substring (nil past the end; `byteslice(3)` of length 3 is nil, `byteslice(3, 1)` is `""`), or the start offset (nil past the end; a negative offset wraps, still negative finds nothing; `rindex` searches at or before the offset, clamped to the end) |
| `setbyte` (two arguments) | writes the value (an Integer truncated to a byte) into the string at the index and gives the written byte (past the end is an IndexError) |

`tests/bc2cpp/mrbbc_each_with_object.rb` compares mutable/frozen receivers, Array/Hash/nil/false/Integer memos,
object identity, receiver growth/shrinkage, ignored block results, overrides, break and nonlocal return across
all layouts with normal/stress GC. It also checks invalid blocks, explicit nil/Symbol blocks, frozen-memo mutation,
receiver errors and refused argument counts/blockless enumeration. Symbol blocks remain unsupported for
`each_with_object`. Iterator IDs keep the existing String `each_byte` code unchanged.

`Hash#each` yields one `[key, value]` pair (destructured for two block parameters), and returns its receiver.
`Hash#each_with_object` yields the pair and memo and returns the original memo. Both walk a shallow pair snapshot,
as the pinned mruby does: additions, deletions and value replacement during a block do not change the current pass.
This differs from CRuby's mutation behavior. `hash_iter_mutation.want` records the pinned interpreter's output;
`tests/bc2cpp/mrbbc_hash_iteration.rb` uses it for mutations and CRuby for compatible ordinary cases in all layouts
and GC modes. String keys are frozen snapshots of mutable keys, or retain an already-frozen key's identity.
Frozen receivers, key immutability, nested traversal, break/nonlocal return, memo identity and invalid blocks are
covered. Other Hash iterators and blockless enumeration remain unsupported.


Append preserves aliases of strings and arrays. Hash insertion snapshots String keys, so appending to a key's original
alias does not rename the stored entry. Iterators read the array's current length each turn, preserve destructuring,
and propagate `break` and nonlocal `return`. The receiver, block, result and callback arguments remain GC roots across
callbacks. Program-defined methods of these names retain their normal dispatch ahead of the builtin fallback.

A self call (`SSEND0`, `SSEND` and `SSENDB`) the program does not define also lowers `puts` (0-14 positional arguments,
no keywords; the call is nil), `raise` and `fail` (see "Explicit errors"), and the zero- and one-argument reflection
builtins on self (see "Methods").

A self call the program does not define also lowers `tap` (no arguments; without a block it is LocalJumpError, as a
yield without one is), `then` and `yield_self` (no arguments with a block; without one they are refused, as the
Enumerator has no lowering yet), `loop` (no arguments with a block; without one it is refused for the same reason),
`object_id` (no arguments; the identity word, stable for the same object), `method_defined?` and `const_defined?` (one argument, or two for the latter with the inherit flag; the name must be a Symbol or a String, and a
constant name must start uppercase, as mruby checks them), and the metaprogramming declarations `alias_method` (exactly
two names), `module_function` (any number, copying each named instance method to a singleton one; none is a no-op, as mruby
leaves the mode unimplemented) and `private_class_method` (at least one name), in the main program, a class body, a method
or a block (only a bare `module_function`, which sets a body's mode, is refused outside the main program and class bodies). The
declarations use the runtime's method tables directly (`alias_method` copies the visible definition, `module_function` only
runs on a module and copies each named instance method to a singleton one, `private_class_method` privatizes each named
class method in place; the rest of the lookup stays the program's). A name is a Symbol or a String, for `module_function`
too (CRuby's; the pinned mruby takes Symbols only). `K.private_class_method(names)` of an explicit receiver, a literal send
of it and `M.send(:module_function, names)` are the same declarations on the receiver (`metadef_receiver.rb`; a
`public_send` of `module_function`, private in CRuby, stays refused). The one- and two-argument String builtins, the no-argument ones and `method_defined?`/`const_defined?` also
answer dynamic `send` calls of a literal name; `instance_method` and `singleton_class` are refused (singleton objects are
not lowered yet). `define_method`, `define_singleton_method` and `proc` are in "define_method and proc" below.

`private_constant(*names)` as a self call of a class or module body (not a `class << obj` one; no block, keywords or splat)
is CRuby's (the pinned mruby has none): `mrbbc_private_constant` marks each named constant of self private (`MConst.priv`;
a class or module nested in the body gets a constant entry of its own to carry the mark) and gives self. A name that is not
a Symbol or a String is CRuby's TypeError (`3 is not a symbol nor a string`), one that is not a constant of self itself
CRuby's NameError (`constant Foo::X not defined`). A private constant reads as before without a scope (the class's body,
its methods and blocks, a nested class's, a subclass's), and with an explicit scope (`Foo::X`, `self::X`, `Sub::X` of an
inherited one: `mrbbc_getmcnst`) it is CRuby's NameError `private constant Foo::X referenced`, naming the class that has
it. `const_get` and `const_defined?` still see it (as CRuby's do). `private_constant.rb` (its `.want` is CRuby's run) and
`rterr/private_constant_*` check it.

### Method visibility

`private`, `public` and `protected` on self accept zero arguments in the main program or a class/module body, or Symbol
names for existing program methods, or one Array of such names (`private attr_accessor :a`). The default is local to that execution of the body: a reopening starts public,
and nested classes have their own defaults. Top-level definitions start private. Named declarations copy inherited
entries locally without changing the superclass. Aliases retain the source visibility; redefinitions use the current
default, and singleton definitions remain public (the defs of a `class << obj` body take that body's default, see
"Classes"). The initialization hooks are private unless explicitly made public
by a named declaration. Program-defined overrides of the declaration methods still dispatch normally.

The lookup paths enforce stored visibility: implicit calls and `send`/`__send__` can reach private/protected methods,
while explicit receiver calls and `public_send` reject them, except that a protected method takes an explicit receiver
call made from inside its owner (a method or block of that class or a subclass, or of a class including that module),
as mruby 4.1 and CRuby do (the pinned mruby 4.0 rejects it): the lowered call passes self (`mrbbc_find_ic_self`), and
`protected_ok` checks self's class against the method's owner. `respond_to?` follows CRuby (`mrbbc_respond_to`): a private or protected program
method answers true only with a truthy include_all (the pinned mruby reports it either way). Its generated accessors are
public regardless of the default visibility; named declarations can change them. Named visibility changes on a frozen
class are also permitted by the reference.

Defaults outside the main program or a class body, splatted declarations, and changing builtin method visibility are
not supported yet. Public Object methods sharing a builtin name on primitive receivers are explicitly refused at
runtime: the runtime does not yet model the core method tables well enough to choose that lookup safely.
`visibility_*.rb` and their error/refusal cases check lookup, overrides, aliasing, accessors, inheritance and scope.

### Symbols and common predicates

`SYMBOL` interns a pooled string and `INTERN` interns the string built by interpolation (`%i`, `%I`, and interpolated
symbol literals). `String#to_sym`/`intern` copy the name into the symbol table, so later string mutation or collection
cannot change it; Symbol's conversions return itself. Duplicate names reuse a symbol. The runtime retains interned
names for the process lifetime. NUL-bearing symbols remain unsupported: literals are refused at lowering time and
runtime interning raises NotImplementedError, rather than truncating the name.

`nil?` works on every value. `empty?` works on String, Array, Hash and Symbol; other receivers raise NoMethodError.
Hash `size` and `length` return its entry count. The new calls preserve program-defined overrides and support dynamic
send names; the predicates and symbol conversions also work as Symbol blocks (`map(&:nil?)`, for example).
`symbol_*.rb`, `predicate_*.rb` and their error cases compare against mruby, including interning under GC stress,
source string mutation, empty/binary/Unicode names, and the explicit NUL limitation.

`positive?`, `negative?` and `nonzero?` of an Integer or a Float are lowered (`num_pred*.rb`; other receivers raise
NoMethodError, and `nonzero?` gives the receiver or nil).

### Frozen values

`freeze` and `frozen?` work for the runtime's values, including implicit self calls and names dispatched through
`send`/`__send__`. A program-defined `freeze` retains its normal dispatch. Freezing is shallow and returns the receiver:
aliases see the same frozen state, while referenced children remain mutable. Numbers, symbols, nil and booleans are
already frozen. A frozen bit independent of the collector's mark bit preserves the state through collections.
Mutation checks cover array append/index writes, hash insertion/replacement, string append/resize, instance variable
writes, class/module constants, nested class creation, aliases and method installation (including singleton methods).
These raise mruby's FrozenError. As in mruby, appending an empty string is allowed even when the receiver is frozen. FSTRING literals use the same frozen bit; concatenating them makes a new mutable string.
Hash `[]` and `[]=` also use the existing key lookup and insertion primitives; missing keys read as nil, and inserted
String keys are copied. `freeze_*.rb`, `fstring_frozen.rb`, `rterr/freeze_*.rb` and `hash_{get,set}.rb` cover these paths.

### Methods

`ALIAS` in the main program or a class/module body copies the program method visible when the instruction executes,
including its arity and keyword handling. Later redefinitions of the source leave the alias unchanged. Alias chains,
inherited methods, accessors and operator names are supported. Dispatch includes every body an alias can copy, while
runtime lookup selects the actual definition. As in mruby, an inherited alias starts `super` at the installing class,
using the original method name; the invocation's root frame records that context, including for `super` inside blocks.
A missing source raises NameError. An alias of a builtin the program does not define runs the builtin by its name on the
receiver, with the arguments of the call: any builtin of no argument or of one that a send of a run-time name finds
(`mrbbc_send_zero_dyn`, `mrbbc_send1_dyn`), and of two `respond_to?`, `fetch`, `[]`/`slice`, `start_with?` and
`end_with?`; another builtin or count raises NotImplementedError when called (`alias_builtin_arity.rb`). The alias keeps
the builtin when the program then defines the old name (`alias old_to_s to_s; def to_s; old_to_s; end`): while it runs, the
runtime's lookups of the program's method of that name on that receiver find none (`alias_skips`), and an alias of such an
alias is one too (`alias_builtin_redefined.rb`). `alias` (the ALIAS opcode) outside the
main program or a class/module body remains unsupported; `alias_method` of two literal names is lowered in methods and blocks
too (`alias_method_block.rb`), and one of a computed name lets the send family look up names the program does not define. `alias_*.rb` covers these construction steps.

A method is a child irep that a `TDEF` names. Each such body is a function of its own,
`mrb_m<N>(MV *ret, MV *argv, MV *blk, long argc)`, numbered over the module in the order the TDEFs are found (the main
program is `mrb_irep_0`, as before). `argv[0]` is self and `argv[1..argc]` are the arguments the call gave: the prologue
copies them into R(1)..R(n), n the method's required and optional parameters, and sets the other registers to nil. `argc`
is the count at the call site (a constant of the SEND, or the count of a runtime call), which the optional parameters need.
`blk` is the block the call gave, or a nil value. The signature also has a `kw` argument (`long`, 1 when the call gave
keyword arguments; the hash is then `argv[argc+1]`; `%4`). A method's ENTER must be its first instruction. A method's block
parameter (`def m(&b)`, bit 0) is the block the call gave, in the parameter's register from the prologue on (`blk`, or nil
when the call gave none): an ordinary value the body may test (`b.nil?`), call (`b.call(args)`, a yield of the block when
the register holds it; on any other register, such as an instance variable read later, the value's call,
`mrbbc_call_any`), pass on (`h(&b)`), return or keep in an instance variable, and that its blocks read as an outer local
(`xs.sort { |a, b| cmp.call(a, b) }`). The block outlives the call: a closure is a heap object, and the frame of a function
that makes one is on the heap, owned by its closures (`makes_frame_closure`, `mrbbc_clo_own_top`), so a block kept in an
instance variable and called after its method returned, with collections in between, still reads its creator's locals
(`blk_param_proc.rb`, under `MRBBC_GC_THRESHOLD=1` in the suite's GC run). A block given as `&:name` is the Symbol in the
register: `b.call(x)` on the register runs the method (as a yield does), and a call of a copy of it is refused at run time
(NoMethodError: the runtime has no Proc of a Symbol). A block's own block parameter is the block its yield was handed
(`pr.call(args) { }`), else nil (`mrbbc_blk_param`); `**` (aspec bit 1) and `&nil` (bit 23) are lowered, and any other parameter is too. A block with a
`&nil` parameter is refused.

A method of a builtin name defined on the core class of a primitive value (rpg-maker-clone's `class Array; def
sort(&block)` and `sort!`, which normalize the comparator before calling a native sorter) replaces the builtin for that
class: an explicit call's lookup (`mrbbc_find_send`, and send's `mrbbc_find_any`) takes the class's own method of the
name before the builtin (`core_override`), and only the class's own: Object's or a module's method of a builtin name does
not take the builtin's place (`blk_param_reopen.rb`).

Parameters (vm.c's ENTER, mruby 4.0's layout): the required, optional, rest and post parameters fill R(1..len) in that
order (len = req+opt+rest+post); with keyword parameters the keyword hash is R(len+1); the block slot is R(len+kd+1). The
prologue calls `mrbbc_bind(R(1), argv, argc, kw, m1, o, r, m2, kd, strict)`, which writes those registers the way vm.c's
ENTER does (missing required ones are nil; the rest is an array of the middle arguments; the post ones are the last m2;
for a block, one array argument is splatted when it takes two or more) and returns the count of optional parameters given,
which the jumps choose the defaults by. A keyword hash given to a method without keyword parameters is a positional
argument (vm.c's rule, also in the arity count). The arity error is CRuby's: `wrong number of arguments (given N, expected
M)`, with M the required count, `MIN..MAX` when there are optional parameters and `MIN+` with a rest parameter; N is the
positional arguments, with the keyword hash when the method takes no keywords (`rterr/kw_positional_arity.rb`,
`kw_kd_noargs.rb`, `kw_opt_count.rb`, `arity_error_messages.rb`; the pinned mruby names the required count only, so these
carry a `.want`). A method with required keywords names them after the count, as CRuby's (`expected 1; required keyword:
k`, `required keywords: k, j`): the lowerer gives the runtime one string of them for the program's bodies that have some
(`reqkw_table`, `mrbbc_reqkw`; a program without one carries nothing), which only the error reads
(`arity_error_keywords.rb`). A lambda with keyword parameters has no count check (its call's keywords are not told from a
Hash argument), so it reports a missing keyword instead. A call with keyword arguments
builds the hash from its pairs at R[a+n+1..] (`mrbbc_hash_new`, `mrbbc_hash_set`) and passes it as `argv[n+1]`. A
missing keyword is `missing keyword: :NAME` (ArgumentError, from KARG), or `missing keywords: :A, :B` with every required
keyword the call lacks, in the order declared, as CRuby's: a required keyword with others after it is taken by
`mrbbc_karg_req`, which reads those from the same string as the arity error (`missing_keywords.rb`),
and the keywords the method does not take are `unknown keyword: :NAME` or `unknown keywords: :A, :B` (from KEYEND, after the
body's keywords are taken), as CRuby words them. A block with keyword parameters gets an empty
hash (a yield gives no keywords). Keyword defaults may refer to positional parameters, not to other keywords (mruby 4.0
says `undefined method`, and the producer refuses such a call: `err/kw_default_kw.rb`).

A `**` parameter is the keyword hash itself (R(len+1), the `kd` of the prologue), so its local needs no move; the keyword
parameters take their keys out of it (`KARG`), as vm.c does. A `&nil` parameter makes a block given to the method an
ArgumentError `no block accepted` on entry (`mrbbc_noblock`). A `**h` splat in a call is built as vm.c's codegen builds
it: `HASH` (an empty hash), then `HASHCAT` (`mrbbc_hash_cat`: the pairs of a hash, later keys winning; nil or another
value is a TypeError; an object whose class has `to_hash` is converted with it first, as CRuby does, and a result that is not a Hash is CRuby's TypeError `can't convert D to Hash (D#to_hash
gives Integer)`; the pinned mruby does not convert, so `hashcat_to_hash.rb` carries CRuby's value),
then the `HASHADD` of the pairs after it. The call's keyword flag is `mrbbc_kw_flag`: 1 when the hash has a key,
0 when it is empty, so `one(**{})` passes no argument, as in CRuby (vm.c's ENTER fast path binds `{}` to `def one(x)`).

Optional parameters (vm.c's `ENTER`, `ci->pc += ...`): after ENTER come n+1 JMPs, the one at index k for k optional
arguments given (k = argc - required, clamped to 0..n), and the last one jumps past all the defaults. The producer's
ENTER is a dispatch on argc: it jumps to the JMP of index k, which goes to the default of optional k (the defaults follow
the JMPs, in order, then the body). An arity error is the count outside required..required+optional, with CRuby's message
that names the range (`expected 1..2` for `def f(a, b = 1)`).

Frames: every function keeps its registers in one contiguous slot, `frame`, of 16 bytes per register, and R(i) is the
register number 4 + i of the IR (the emitter names registers by digits only). The frame's address is what a BLOCK stores
for its closure.

- `TDEF a b c` calls `mrbbc_def(name, N, m)`, which adds the method to the runtime's table (Object, the only class
  a program of this subset defines methods on), then R[a] = the symbol, as `vm.c` sets it. A redefinition wins.
- `SSEND0 a b`, `SSEND a b c` and `SSENDB a b c` (self's method, with `n` = c arguments): the arguments R[a+1..a+n] are
  copied into a vector of their own, self first. `mrbbc_find(name, n)` returns the number of the latest definition of
  the name, or raises. The call is then one branch per method of the module with that name (the runtime only gives
  numbers a def of the name registered): `if id == N then mrb_m<N>(&R[a], argv, blk)`, where blk is R[a+n+1] for SSENDB and a nil slot otherwise. A method's return writes R[a] through `ret`, so the
  caller's register gets the result as `RETURN` gives it.
- Only names the program defines are lowered for a self call (`sh.defined`). A self call to a name the program does not
  define is refused, so `foo` with no `def foo` is not in the lowered set, and the `NoMethodError` of an undefined
  method comes only from a name the program defines later (the call runs before its TDEF).
- `SEND` and `SEND0` (an explicit receiver) of a name the program defines are refused: a method of Object is private
  there and is reached only by a self call.

Messages (checked against mruby 4.0.0 by the `rterr/` programs): a self call before its TDEF runs gives
`undefined method 'NAME' for Object` (NoMethodError); a call with the wrong count gives
`wrong number of arguments (given N, expected M)` (ArgumentError; CRuby's `M..MAX` and `M+` forms, see "Parameters"). Both
are raised by the runtime.

Deviation: a self call to an Object or Kernel method that the program also defines (`to_s`, `inspect`, `p`, ...) is
refused, because before the TDEF runs mruby calls the inherited one. The list of those names is `object_method` in
`mrb_lower.cpp`; a name missing from it would be a miscompile, so the list is conservative.

### define_method and proc

`define_method(name) { |params| body }`, `define_method(name, a_lambda_or_proc)` and `define_singleton_method` of either
form (as a self call, on another receiver, or through a literal-name send) are lowered when the block's body is a literal
BLOCK of the call or a value at run time. Each such body is one more program method, `mrb_m<dm_id>`
(`lower_dm_body`, one id for the whole module, in every method dispatch): the TDEF of a def is replaced by
`mrbbc_define_method(dst, self, name, body, dm_id, min, max, flags, mode, shadow)`, which checks the receiver (a class or
module, or main, which defines on Object; `define_singleton_method` on any object takes its singleton class), the body (nil
is ArgumentError `tried to create Proc object without a block`; a Method object or a builtin's collect closure is
NotImplementedError), the shadow names and frozen classes, then adds an entry that carries the closure (`MDef.proc`, marked
by the collector) and gives the name's Symbol. A call of it is an ordinary program call: `check_arity` checks the count
against the block's parameters with a lambda's strictness (CRuby's: `wrong number of arguments (given 1, expected 0)`; a
lambda body keeps its own arity), and `mrb_m<dm_id>` calls `mrbbc_dm_call`, which runs the closure through
`mrbbc_user_yield` with argv[0] = the receiver, so self, instance variables and self calls in the body are the receiver's
while the outer locals stay the creator's. Keyword parameters of the block take the call's keyword hash (`mrbbc_dm_kw`). A
`return` in the body returns from the defined method (the body is a lambda body; `mrbbc_dm_call` pushes a frame whose base
is the closure's home so a `return` from a nested block finds it live). `alias_method`, `method`, `instance_method`,
visibility changes and `module_function` copy the closure with the entry. `mrbbc_dm_call` also takes the block the defined method's call gave
(`%2`), which is the body's `&b` parameter (`mrbbc_dm_call` leaves it for the block's prologue, `mrbbc_blk_param`; nil
without one), as CRuby's.

The defined method takes the default visibility of the body it is called in, as CRuby's does: in a class body the current
`private`/`protected`/`public`/`module_function` mode; in a block of a class body (`%i[a b].each { |n| define_method(n) {
... } }`) the mode of the last bare visibility call before the class body made the block, when the body has no jump before
that and no backward jump (otherwise a bare non-public visibility call refuses it: `err/define_method_private_block.rb`). In a
`class << obj` body `define_method` defines singleton methods; `define_singleton_method` is always public.

In a define_method body and the blocks in it, as in CRuby:

- `super(args)` is the superclass method of the name define_method defined (an alias of the method still looks up that
  name), from the class it defined it on: `mrbbc_define_method` records the class, the name and the owner's kind on the
  entry (`MDef.dm_owner`, `dm_sym`, `dm_kind`, copied with the entry by aliases, visibility changes and Method objects),
  `mrbbc_dm_call` keeps them in its record (a GC frame of five values, the second a marker Symbol), and `mrbbc_dm_super`
  finds that record from the body's frame (the body's own frame record is the one after it, with the home's frame between
  them; a block in the body passes the body's frame from its closure, `dm_frame`) and looks the method up as SUPER does
  (`super_lookup`, shared with `mrbbc_find_super`: the superclass, a module's next ancestor, a class's or an object's
  singleton). The call goes through the program's dispatcher (`mrbbc_user_call_kw`). Without a block argument the super
  passes the block of the method the body was made in (CRuby's; mruby passes none): that method's block slot.
- A zsuper is CRuby's RuntimeError `implicit argument passing of super from method defined by define_method() is not
  supported. Specify all arguments explicitly.` (`mrbbc_dm_zsuper`, at its ARGARY). mrbc compiles a zsuper with ARGARY only
  when a method of parameters encloses it; elsewhere (a class body, a method of none) it compiles `super` as it compiles
  `super()`, and both call (`define_method_super_none.rb`). `mrbc_rb --mruby41` writes an ARGARY of no parameters for the
  bare one, which raises (`tests/mrbbc/gem_forms/nokey_parameter.rb`).
- `yield` and `block_given?` read the block of the method the body was made in, as any block's do (CRuby's: not the block
  the defined method's call gives, which only a `&b` parameter takes). A body made in a class body has none (its
  `block_given?` is false; its `yield` is CRuby's SyntaxError), one made in a method has that method's, also after the
  method returned (its heap frame).
- A `break` in the body itself leaves the defined method with its value, as a `return` does (the body is a lambda body);
  one in a block value used as the body (`define_method(:m, &b)`) too (`mrbbc_dm_call` takes a break whose target is the
  frame the block was made in).

Refused in a define_method body: a `&nil` parameter. A name made at run time (`define_method("#{n}?")`) is defined, but self calls of it are not
lowered (the closed world needs the name); `__send__`, `send` and `public_send` reach it.

`proc { ... }` (a self call with a literal block, the program not defining `proc`) is the block itself, as `Proc.new` is in
mruby; a `break` in its body is refused. `define_method_*.rb` (`define_method_return.rb`: `return x * 2 if x > 0` in the body and a return
from a block within it; `define_method_super.rb`, `define_method_block_param.rb`, `define_method_yield.rb` and
`define_method_break.rb`, whose `.want` is CRuby's run), `define_singleton_method_forms.rb`, `proc_literal.rb` and the
`rterr/define_method_*.rb` programs (`rterr/define_method_zsuper.rb`: CRuby's RuntimeError) cover these.

`obj.singleton_class.alias_method(new, old)` (and `singleton_class.alias_method` of self), where the singleton class is only
the receiver of the alias_method (`singleton_alias_site`: the instructions between them set the arguments in the registers
above it, with no jump), is an alias among obj's singleton methods of names known at run time (Symbols or Strings,
`mrbbc_alias_singleton_dyn`, which refuses a name the lowering calls as a builtin, as `mrbbc_define_method` does). Its
value is the new name's Symbol (CRuby's); the program's send family then looks names up at run time. The singleton class
itself is still not a value. The same shape (`singleton_alias_site`, its kind `kScl*`) takes three more calls on
`obj.singleton_class` (or `singleton_class` of self), all on obj's own singleton method table:

- `remove_method(names)` (Symbols or Strings) removes each name's singleton method of obj (`mrbbc_remove_singleton`; a name
  it does not have is a NameError, as CRuby's), when the next instruction does not read the call's value (CRuby's value is
  the singleton class, which the lowering does not make): Discourse's `ensure singleton_class.remove_method(:later)`.
- `class_eval`/`module_eval` of a literal block that only defines methods and loads literals, with no parameter
  (`self_free_block`: its self, the singleton class in CRuby, is never read): the block runs with obj as self
  (`mrbbc_instance_eval`) and its defs are singleton methods of obj (`instance_blocks`, as an instance_eval block's).
- `define_method(name) { }` (or a body value), and `send`/`__send__`/`public_send(:define_method, ...)`: obj's
  `define_singleton_method`.

- `prepend(mod, ...)` (its value not used): the modules go in front of obj's singleton methods (`mrbbc_prepend_singleton`:
  the object's `ext->incs`, searched last prepended first before its singleton methods and extended modules); a `super` in
  a prepended module's method goes on to the next prepended module, then obj's singleton methods and extended modules, then
  its class. A builtin Exception's `message` and `to_s` answer such a super (`mrbbc_super_builtin`). Only an object
  receiver (NotImplementedError otherwise); a class is a TypeError, as CRuby's (`singleton_class_prepend.rb`,
  rterr/singleton_class_prepend_class.rb).

Left: any other use of the singleton class as a value (`self` in a class_eval block of it, `instance_methods`,
...): the runtime makes no singleton class object. `singleton_class_alias.rb` and `singleton_class_calls.rb` (CRuby's run)
cover these.

### Class.new and Struct.new blocks

The literal block of `Class.new { ... }`, `Class.new(superclass) { ... }` (the receiver the constant `Class`) and of a
`Struct.new(:a, ...) { ... }` of literal members is a class block (`Shared::class_blocks`, `class_exec_site`): the runtime
makes the class (`mrbbc_class_new_blk`; the struct's members first) and runs the block with the class as self and as its
argument (`mrbbc_class_exec`), as CRuby's `class_eval` of the block does. In a class block a `def` is a method of self
(`mrbbc_def_in_block`, NotImplementedError when self is not a class), a bare `private`, `protected` or `public` sets the
block's default visibility (its own visibility slot, public at its start), and `define_method` takes it; `def self.m`,
attr_*, define_method, instance variables and super in its methods are the class's. A `break` in the block is the call's
value. A `define_method` in a block nested in a class block is refused when the class block has a bare non-public
visibility call. A def in any other block is still refused (its self is the receiver of a call the lowering does not
follow), but `def obj.m` (SDEF) is lowered in methods and in any block: it defines on obj whatever runs it.

A class `Class.new` or `Struct.new` made is not found by its placeholder name until a constant names it, so `GETCONST
Class` is the builtin after `k = Class.new`.
`class_new_block.rb` (CRuby's run: the pinned mruby ignores a bare `private` in the block), `struct_new_block.rb` (CRuby's:
the pinned build has no Struct) and `sdef_in_method.rb` cover these.

`Module.new { ... }` (the receiver the constant `Module`, no argument) is a class block too: `mrbbc_class_new_blk` makes an
anonymous module (registered, named by the first constant that holds it) and runs the block with it as self. A bare
`module_function` in any class block sets the block's mode to module functions (its defs are also public singleton methods
of self), as it does in a module body. `module_new_block.rb` (CRuby's run) covers a module included, extended, a
`Module.new` included in a class body whose method calls super, private, attr_accessor, `def self.m` and module_function.

A constant set to an anonymous class or module in a named class or module (`A::X = Data.define(...)`, `class A; X =
Struct.new(:a); end`) takes the full name `A::X`, as CRuby's does. A class
made with a Struct or Data class as its superclass (`class Row < Struct.new(:id)`, `class P < Data.define(:x)`) has its
members (`inherit_members`: a copy of the superclass's list), so its new, inspect, equality and to_h are the Struct's or
Data's.

### Data.define

`Data.define(:a, :b)` and `Data.define(:a, :b) { ... }` of literal Symbol members (the receiver the constant `Data`, no
keywords; `data_names`; none for `Data.define`) lower at their site (`Shared::data_sites`): `mrbbc_data_define` makes the
class (a subclass of the builtin `Data`, `MClass.is_data`; NotImplementedError when the receiver is not the builtin), and
`mrbbc_data_member` defines each member's reader, an accessor of a method number the lowering fixes (as a Struct member's
is) that reads the member by its plain name: an instance has no instance variables of its own. The literal block then runs
as a class block (`mrbbc_class_exec`). CRuby 4.0's Data:

- `new` takes the members positionally or by keywords (a Symbol or a String key, `data_init`); a missing one is
  ArgumentError `missing keyword: :b` (`missing keywords: :a, :b`), reported before an unknown key's `unknown keyword: :c`
  (`unknown keywords: ...`); more positional arguments than members is `wrong number of arguments (given 3, expected
  0..2)`, and positional and keyword arguments together `wrong number of arguments (given 2, expected 0)`. The instance is
  frozen: an instance variable set in its method is a FrozenError (the runtime's class FrozenError, a RuntimeError, is
  rescuable by `rescue => e` and by its name). An initialize of the program in a Data class (which `new`'s keywords
  would reach) is NotImplementedError; `Data.new` is CRuby's NoMethodError.
- `==` (the same class, the members `==`), `eql?` (the members `eql?`; `eql?` of one argument lowers for any receiver,
  `mrbbc_eql`, as a Hash key's equality), `hash` (equal for eql? instances; also a Struct's), `to_h` (`{a: 1, b: 2}`, a
  Struct's too), `members` (of the class or an instance, a Struct's too, `mrbbc_data_members`), `with` (the receiver with
  no keywords, else a new frozen instance with the keywords' members; positional arguments and unknown keywords are
  ArgumentErrors, `mrbbc_data_with`), and `inspect`/`to_s` (`#<data Name a=1, b="x">`; `#<data a=1>` for a class no
  constant names). A self call of `members`, `with` or `to_h` in a program that defines none of them is the receiver's call
  on self.
- super in a method of a Data or Struct class (or a subclass of one) reaches the builtin `to_h`, `inspect`, `to_s`, `==`,
  `eql?`, `hash` or `members`, and a Struct's `initialize` (`super_lookup` records it, `mrbbc_super_builtin` runs it: `def to_h = super.merge(...)`).

`data_define.rb` (CRuby's run: the pinned mruby has no Data) covers these, with a class method and a private method of
the block, a nested and an anonymous class, a subclass of a Data class and of a Struct class.

### class_eval blocks

`X.class_eval { ... }`, `module_eval`, `class_exec(args) { ... }` and `module_exec` with a literal block
(`eval_block_site`; no keywords or splat, no argument for class_eval and module_eval) lower when the receiver is a program
class or module: a constant that a CLASS or MODULE names, or that a SETCONST sets to what a Class.new, Module.new,
Struct.new or Data.define site makes (`Shared::type_names`; R[a] the GETCONST or the last name of a GETMCNST, no jump into
the instructions between it and the call), or self in a class or module body (not a `class << obj` one) or in a class
block (LOADSELF R[a], or the self call). This also covers a literal eval nested inside a known class eval block.
The block is a class block (its defs are methods of the receiver, its bare
private/protected/public/module_function its own mode, define_method and attr_* the receiver's), and `mrbbc_eval_blk` runs
it with the receiver as self (and as its argument; the _exec forms give it the call's arguments): NoMethodError when the
receiver is not a class or module, NotImplementedError for a builtin class. The call's value is the block's, a `break`'s
value too.

A program that defines a method of the call's name keeps its call (the site is not taken). The blocks keep their lexical
scope for constants, as CRuby's blocks keep their cref: a constant in a class_eval block or in a method it defines is
looked up in the scopes the block is written in, then in the ancestors of the innermost of them, not in the receiver
(CRuby's `A.class_eval { def m = X }` in class B reads B's X, and a constant only A or A's superclass has is a
NameError). A constant set in such a block is a constant of the block's lexical scope too (see below). Left: a class_eval of a receiver the
program does not make (a gem's class: its self is outside the closed world), and
ActiveSupport's `included do` and `class_methods do` blocks, which the gem runs with a self the lowering cannot see.
`class_eval_block.rb` (CRuby's run) covers these.

The same calls with any other block (a block value, `k.class_eval(&blk)`, `class_exec(*args, &blk)`, or a literal block of a
receiver the lowering does not know) and of any receiver, also as self calls (`class_eval(&block)` in a Class.new block), run
the block with the receiver as self (`mrbbc_eval_blk_val`: a copy of the closure with the receiver as its self, as
instance_eval's, through `mrbbc_yield`, so a lambda's arity, a Method's own receiver and a block's `return` keep their
meaning); the receiver must be a class or module (NoMethodError otherwise), and a def in such a block stays refused (its
self is not known where the block is written). A self call's `class_eval(string)` raises NotImplementedError when it runs, as
a receiver's does (`rterr/class_eval_string_self.rb`).

`instance_exec(args) { ... }` (a literal block or a block value, a splat of arguments, as a self call or on a receiver; no
keyword arguments) runs the block with the receiver as self and the call's arguments (`mrbbc_instance_exec`, as
`mrbbc_instance_eval`'s copy of the closure); a break is the call's value. A `def` in the literal block of an instance_exec or
an instance_eval (`Shared::instance_blocks`, when the program defines no method of the call's name) is a singleton method of
the receiver, as CRuby's (its cref is the receiver's singleton class): of an object, or a class method of a class.
`instance_exec_block.rb` (CRuby's run) covers these. With keyword arguments (`instance_exec(**args, &method)`),
`mrbbc_instance_exec_kw` runs a block whose shape line (`mrbbc_blk_shapes`) has keyword parameters with the keywords
(`dm_entry_kw`, which its prologue reads by `mrbbc_dm_kw`), any other block with the hash as one more argument (none for an
empty `**h`), and gives the number of the program method of a Method block, which the site calls with the keyword flag
(`mrbbc_user_call_kw`, as a method's own call is, so its parameters check them). `instance_exec_kw.rb` and
rterr/instance_exec_kw_arity.rb (CRuby's run and error) cover these. `proc.call(args, **kw)` (Proc#call and Method#call with
keyword arguments, or a splat and keywords) is lowered the same way (`mrbbc_call_kw`, with the block's own self).

A constant assigned in a block (SETCONST in a block: a Class.new, Struct.new, class_eval or each block in a class body or at
the top level) is a constant of the block's lexical scope, as CRuby's cref, not of the block's self
(`mrbbc_setconst_lex` with the scope `Shared::lexical` names, `mrbbc_setconst_object` at the top level; an anonymous class it
holds takes its name as a class body's constant gives it). A block in a `class << obj` body is still refused; a method cannot
assign a constant (CRuby's SyntaxError). `setconst_block.rb` (CRuby's run) covers it.

### Classes

A class body is a child irep that an `EXEC` runs, as the function `mrb_k<N>(MV *ret, MV *argv, MV *blk)` (numbered over
the module like the methods); argv[0] is the class, which is self (R(0)) in the body. mruby compiles `class Foo` at the
top level to `LOADNIL` (the cbase and the superclass), `CLASS a b` and `EXEC a b`, and a `class` inside a class body the
same way: the cbase is nil there too, so the class is defined under the body's self.

- `CLASS a b` (`mrbbc_class`): R[a] = the class Syms[b], defined under the class R[a] names, else under the class body's
  self, else at the top level. A class of the name that exists is reopened. A new class's superclass is R[a+1] (a class,
  or Object when it is nil). A reopened class must have that superclass, else `superclass mismatch for NAME` (TypeError);
  a superclass that is not a class is `superclass must be a Class (V given)` (TypeError). The names of the core classes
  are refused (NotImplementedError at run time), except Object, which GETCONST gives as the root class.
- Method lookup walks the superclass chain: the class of the receiver, its superclass, ..., Object last (`find_chain`).
  Each class is followed by the modules it includes (see `include` below).
- `include M1, M2` (a self call in a class or module body, the main program's include into Object, or `C.include(M)`;
  `mrbbc_include`) records the modules on the class (`MClass.incs`), the arguments from the last to the first, as Ruby does.
  The lookup (`find_chain`) visits a class's own methods, then its modules (the last included first, each before the modules
  it includes itself), then the superclass: Ruby's ancestors (`mro_of`). The lookup reads the module, so a def added to it
  after the include is found. A module self's ancestors already have is skipped, and one whose ancestors have self is
  `cyclic include detected` (ArgumentError); an argument that is not a module is `wrong argument type C (expected Module)`
  (TypeError). `is_a?`, `kind_of?`, `===` and `rescue` take an included module; `Module#include?` and `Module#ancestors`
  (Object, then a Kernel module value, then BasicObject, as in mruby; refused for the builtin classes that include
  Comparable or Enumerable) answer from the same list. A constant is looked up in the lexical scopes, then the ancestors of
  the innermost class (its superclasses and included modules), then Object (`anc_const`); `C::X` also takes an ancestor's.
- `prepend M1, M2` (a self call in a class or module body or a `Class.new` block, or `C.prepend(M)`;
  `mrbbc_prepend`, and `mrbbc_send_prepend` for an explicit receiver, which is Array#prepend for anything but a class or
  module) records the modules on the class (`MClass.pres`), the arguments from the last to the first as `include` does, so
  the first is nearest the front and a later prepend comes before the earlier ones. The lookup (`find_chain`,
  `find_in_pres_hit`) visits a class's prepends (the last prepended first, each after its own prepends and before the modules
  it includes) before its own methods; a module included or prepended elsewhere brings its prepends along (`find_in_incs`,
  `find_in_module`, `mro_expand`). `ancestors` (`mro_of`: the prepends, the class, its includes, per class), `is_a?`,
  `===`, `Module#include?` and the cyclic check see them (`has_ancestor`). A `super` in a prepended module's method goes on
  along those ancestors (`super_lookup`'s path for a module owner), so to the class's own method and then up its superclasses
  and their modules. The same module prepended again is skipped (CRuby's), an include after a prepend of the module is
  skipped (its ancestors have it), a module whose ancestors have self is `cyclic prepend detected` (ArgumentError), and an
  argument that is not a module is `wrong argument type C (expected Module)` (TypeError); main has no prepend
  (NoMethodError, as CRuby's). Not lowered: a prepend of a module the ancestors have through an include (the class's own or
  a superclass's): CRuby lists it twice (`[M, C, B, M, ...]`), which the lowered `super` (the first place of its owner in the
  ancestors) does not tell apart, so it is a run-time NotImplementedError; a superclass prepending a module after a
  subclass did has the same ambiguity and is not detected. Refused: `prepend` in a `class << obj` body.
  The program's `prepended`, `inherited`, `method_added` and `singleton_method_added` run (`definition_hooks` in `mrb_lower.cpp`;
  `const_added` does not). (`class_prepend.rb`, `rterr/class_prepend_type.rb`, `_class`, `_cyclic`,
  `_included`.) The singleton-class form is `mrbbc_prepend_singleton` (see "define_method and proc").
- `extend M` of a class (a self call in its body, or `C.extend(M)`) puts the module's methods among its class methods
  (`MClass.exts`, read by `find_sdef_chain`, inherited by subclasses); `obj.extend(M)` among the object's singleton methods
  (`MObj.ext`, a hidden class whose `exts` lists them, read by `find_obj_sdef`). The value is the receiver.
- `instance_of?` (`mrbbc_reflect`, `MRBBC_R_INSTANCE_OF`) is the exact class; an argument that is not a class or module is
  mruby's `V is not class/module` (TypeError).
  A self call (`mrbbc_find`), an explicit receiver (`mrbbc_find_send`) and the initialize of `new` (`mrbbc_find_init`) all
  use it. An explicit receiver that reaches a top-level def (Object's, private in mruby) is a NoMethodError.
- `TCLASS a`: R[a] = Object at the top level, the class body's self in a class body (a method or a block is refused).
- `TCLASS a; METHOD a+1 c; DEF a b` is mrbc's def of a body past child 255 (TDEF has one byte for c), lowered as `TDEF a b c`.
- `SCLASS a; METHOD a+1 c; DEF a b` is the same for a `def obj.b` (SDEF) past child 255, lowered as `SDEF a b c` (R[a] is obj).
- `class << obj` (`SCLASS a; EXEC a b`) runs its body with self R(0) = obj, not obj's singleton class, which the lowering
  does not make (`Shared::sclass_bodies`). Its defs and its attr_reader, attr_writer and attr_accessor of literal symbols
  are singleton methods of obj (`mrbbc_def_singleton_mode`), with the body's visibility: `private`, `public` and
  `protected` with no arguments set it (the call is nil, CRuby's value; the pinned mruby gives the singleton class, and
  does not check a singleton method's visibility, which the runtime does). `alias new old` and `alias_method` of two
  literal names (Symbols or Strings) copy obj's singleton method `old` visible when they run (a class's own, inherited
  or extended class methods, `mrbbc_alias_singleton`; none is mruby's NameError `undefined method 'old' for class
  #<Class:Foo>`); `alias_method` gives the new name's Symbol (CRuby's; mruby's is the singleton class). In a
  `class << self` of a class or module body (`LOADSELF a; SCLASS a; EXEC a b`, `Shared::sclass_self`) a constant
  `X = v` is a constant of the class's singleton class (`MClass.sconsts`, `mrbbc_setconst_singleton`): the body, the
  methods defined in it and their blocks read it first (their lexical scope is `Outer::<<`, which
  `mrbbc_getconst_lex` reads as the singleton class's constants, then the scope `Outer` as before, so the outer class's
  constants and its superclasses' stay visible), while `Outer::X` and a `def self.m` outside the body do not see it
  (CRuby's lookup; mruby finds it from any class method of Outer). Code that does not use self is lowered as in any class
  body: literals, calls on other receivers, constant reads, and blocks that do not use self. What acts on self is refused
  in the body and in the blocks it makes (`sclass_self_op`): a self call other than those above (named in the refusal:
  `include`, `delegate`, `define_method`, `private :name`, ...), `self` itself, instance and class variables (the
  singleton class's own), a nested `class <<`, `undef`, `super`, and a constant, a class or a module of the
  `class << obj` of an object. `sclass_body_more.rb`, `sclass_alias_redefine.rb`, `rterr/sclass_*` and `err/sclass_*`
  check it.
- A class or module opened in a `class << self` body of a class or module (`CLASS`/`MODULE`, then the `EXEC` of its body
  unless it is empty; translate_accelerator.rb's `class MissingTranslation` in `I18n`'s) belongs to the singleton class
  (`mrbbc_class_singleton`): a constant of it (`MClass.sconsts`), named as CRuby 4.0 names it, `#<Class:0x...>::Name` (the
  singleton class is anonymous to `name`; the address here is the outer class's, CRuby's is the singleton class's), which
  `name`, `inspect`, `to_s` and an error's class give, and a class nested in it is `#<Class:0x...>::Name::Inner`. It is
  registered under that full name only, so a plain read of `Name` outside the body's lexical scope (another method of the
  outer class, the top level) is CRuby's NameError, while the body, the methods and blocks defined in it and the class's
  own body and methods read it: their lexical scopes are `Outer::<<` and `Outer::<<::Name`, which `getconst_lex_walk` resolves
  through the outer class's sconsts (`scope_class`): the class's constants and nested classes, then the singleton class's
  constants, then Outer's scopes, then the innermost class's ancestors. Opening it again in another `class << self` body
  reopens it (a class of the name that is a module, or another superclass, is the TypeError). A `class A::B` with a cbase
  there is any class body's. `sclass_class.rb` checks it, `err/sclass_object_class.rb` the object's `class << obj`.
- A self call of `new` the program does not define is `self.new(...)`: Class#new of a class method's self, keywords and a
  splat included (an instance's self gives NoMethodError).
  `METHOD` and `DEF` in any other sequence, and an `SCLASS` followed by neither this nor the `EXEC` of a `class << obj`
  body, are refused.
- `attr_reader`, `attr_writer` and `attr_accessor` of literal symbols in a class body define one generated method per
  accessor on the class (`mrbbc_def_in`, 0 or 1 argument), which reads or sets the instance variable. The call's value is
  CRuby's Array of the names it defines (`attr_accessor :a` gives `[:a, :a=]`; `mrbbc_attr_value`), built only where the
  value may be read (`private attr_reader :a`, a class body's last expression whose value is used): elsewhere it is nil
  and costs nothing (`attr_value_dead`). `attr_value.rb`.
- `attr_reader`, `attr_writer` and `attr_accessor` of names known only at run time (other arguments in a class body, a
  splat among them, or any such call in a block, as optcarrot's `OPTIONS.each_value { |o| o.each { |id, _| attr_reader id } }`)
  are run-time accessors (`mrbbc_attr_dyn`). Every reader is one method number and every writer another
  (`Shared::dyn_reader`, `dyn_writer`); each name is an entry of the class's methods with that number and the instance
  variable in `MDef.ivar`, which the lookup that picks the entry (`check_arity`) hands to the body (`mrbbc_dyn_attr_call`).
  A Symbol or a String is a name (another value is a TypeError, a name that is no identifier mruby's NameError), self must be
  a class (NoMethodError otherwise), and the class body's visibility applies (public in a block). In a program with such a
  call, a call of a name the program defines nowhere and that an accessor could answer (no arguments and an identifier, or
  one argument and `identifier=`; no block or keywords; not a builtin name of mruby, `mrbbc_builtin_names.inc`) is
  dispatched as a program method's is, with the run-time body among its branches, and is a NoMethodError at run time when no
  accessor of the name exists; `send` of a name value tries the accessors last (`mrbbc_dyn_attr_find`). A program without
  such a call keeps the closed world: those calls stay refused. The calls the lowering runs as builtins never look at the
  program's methods, so their names (`mrbbc_dyn_shadow`) are refused at run time for a run-time accessor
  (NotImplementedError when the attr_* runs). An attr_* of an explicit receiver (`K.attr_reader(:a)`, `mrbbc_mod_op`) and a
  literal send of one (`K.send(:attr_reader, :a)`) are run-time accessors too. The accessor's method and its instance
  variable are names of run-time values, so under `--no-sym-names` a program with one keeps every symbol's string, and a
  program that calls `instance_variables` keeps its instance variables' (`keep_runtime_names`;
  `attr_explicit_receiver.rb`). Other forms (`define_method`, a run-time accessor of a `class << obj` body, a
  reader called with arguments) are refused.
- `EXEC a b`: runs class body b with self R[a] and R[a] = its value (`mrb_k<N>`, called directly: the child is static).
- `TDEF` in a class body defines the method on that class (`mrbbc_def_in` with self), at the top level on Object
  (`mrbbc_def`). A class has its own list of methods, newest first, so a redefinition wins; the lookup for a self call
  (`mrbbc_find`) is self's class, then Object, and for an explicit receiver (`mrbbc_find_send`) the receiver's class only.
- `GETCONST a b` (`mrbbc_getconst`): the class named Syms[b] (any class of the program, by its plain name, so a nested
  class is also found from anywhere); an unknown name is `NameError` (`uninitialized constant NAME`).
- `SEND0`, `SEND` and `SENDB` with an explicit receiver: when the program defines the name in a class, one branch per
  method of the name is taken for the id `mrbbc_find_send` returns (the receiver's class's method, with its arity
  checked); otherwise the builtin of the name runs (`new`, the SEND0 methods and the binary methods), and a name none of
  those has is NoMethodError (`undefined method 'NAME' for CLASS`). A name only a top-level def defines is refused (it is
  private in mruby, and that error is not reproduced).
- `send`, `__send__` and `public_send` (`lower_send_family`) take the name as their first argument. A literal name (a LOADSYM
  or a STRING that reaches the call on every path) makes the call the method's own call, with the arguments moved down over
  the name. A name known at run time is tested in turn against each program name and each builtin of that arity, and a
  call with no match is `mrbbc_send_fail_dyn`: NoMethodError; under public_send a top-level def is private; a builtin name
  the lowering does not run (the names of `mrbbc_builtin_names.inc`, from mruby's sources) is NotImplementedError. A dynamic
  name may forward a block to program/native methods; builtin fallback with a block and
  keyword arguments remain unsupported. `send` also reaches top-level defs (`mrbbc_find_any`).
- Keyword arguments (`public_send(name, x, k: 1)`, `send(:m, **opts)`, also of a splat of the positional ones:
  `lower_send_family_kw`) build the keyword hash as a direct call does and run the program method the run-time lookup
  finds (`mrbbc_find_dyn`, else `mrbbc_send_fail_dyn`) through `mrbbc_user_call_kw`, a branch per method of the module that
  passes the hash as `argv[argc+1]` with `kw` = 1; a splat's argument vector is `mrbbc_splat_argv_name`
  (`send_family_kwargs.rb`). A builtin is not tried with keywords.
- When the program makes method names at run time (`define_method` or `alias_method` of a name that is not a literal),
  a send-family call of a literal name the program does not define, and that is not an mruby builtin, takes the dynamic
  path (the run-time lookup) instead of being refused.
- A splat (`send(*DISPATCH[op])`, `__send__(name, *args)`, `public_send(*a)`: R[a+1] is the Array [name, args...]) runs
  the program method of the name on the receiver (`mrbbc_send_splat`: the lookup of send or public_send, then
  `mrbbc_user_call` with the other elements as the arguments and the call's block); with none, a builtin of no argument or of
  one is tried by the name (`mrbbc_splat_shift` gives the name and the count), and any other name is `mrbbc_send_fail_dyn`'s
  error. An empty splat is `wrong number of arguments (given 0, expected 1+)` (ArgumentError).
- `instance_variable_get`, `instance_variable_set` and `instance_variable_defined?` (`mrbbc_ivar_dyn`) and `const_get`
  (`mrbbc_const_get`, a path such as `A::B`) take a name value on any receiver. `respond_to?` of a name the program does not
  define is false; of a builtin name it is refused (NotImplementedError at run time).
- The pinned mruby build has no `send`, `public_send` or `instance_variable_*` (no mruby-metaprog), so their value tests carry
  a `.want` file (see tests/mrbbc/lower/WANT.md) instead of a run of that build.
- `new` (`SEND0` or `SEND` of a class): `mrbbc_alloc` makes the instance (an object of the class, its ivars empty), its
  `initialize` runs with the arguments (`mrbbc_find_init`: when the class has none, no argument is allowed and the
  message is mruby's ArgumentError), and the instance is the value. `new` with a splat (`APU.new(conf, cpu, *spec)`) builds
  its argument vector from the Array (`mrbbc_splat_argv`, the instance first); the builtin Class, Hash and Array, whose new
  is lowered for a fixed count, are refused there at run time (`mrbbc_alloc_splat`).
- `GETIV a b` and `SETIV a b` (`mrbbc_getiv`, `mrbbc_setiv`): self's instance variable Syms[b] (an object or a class; nil
  for an unset one). The top level's self is the main object (`mrbbc_main_object`, R(0) of the main program): an instance
  of Object that prints as `main`, so its ivars, `self`, and the reflection of an implicit receiver work as in a method.
- `GETGV a b` and `SETGV a b` (`mrbbc_getglobal`, `mrbbc_setglobal`): the program's globals `$name` (a plain identifier;
  unset ones read as nil), kept in a list the collector marks. `$_`, `$DEBUG`, `$VERBOSE`, `$LOAD_PATH`, `$LOADED_FEATURES`,
  `$FILENAME`, `$PROGRAM_NAME` and the host streams are not program globals: `SETGV` of them is refused, `GETGV` of the
  streams and `$0` is the host's, and any other special global is refused. `$?` (the status of the last child process the
  thread waited for) is `mrbbc_child_status`: the Process::Status that backticks, `system` or `Process.wait` last took in
  the libuv runtime (see "Child processes"), nil before the first one as CRuby's (`global_child_status.rb`), and always
  nil without the host, which starts no process.
- A class prints its name, as `p` does. The printing of instances is in "Operators, to_s and inspect" below.

### Class data in static storage

The methods and constants a class body defines once at boot are records of the program's static data (flash on a
microcontroller), linked into the class's lists in place instead of being built on the heap:

- A def table's rows (DEF_ROM, `mrbbc_def_rom`) are a run node with the tail of a GC header (the flags marked and stack,
  so the collector and the counts never write it). Consecutive tables of one body with nothing between them that runs code
  share a node; a later `private :name` (public, protected) of the body is folded into the node's visibility.
- A constant set to a small Integer, nil, true or false (CONST_ROM, `mrbbc_setconst_rom`, the literal run's
  `SETCONST_ROM`) is a static `MConst`; it needs `--sym-ids` (the node names its constant by static symbol).
- A constant set to a frozen literal Array or Hash (fewer than 16 keys) of immediates, or to a frozen String literal, is a
  static object (the frozen flag set too). Its items may also be frozen Arrays and Hashes of such items (any depth up to 4;
  a Hash's keys too), frozen Strings, constants the program defines once as an immediate (`A::B`) and sums, differences and
  products of those Integers (ROM_LIT, `rom_lit_object`). The Strings an Array or Hash literal holds may be static ones too when the
  lowering proves (`const_rom_strings_kept`, a taint of the constant's reads over the closed world) that no write reaches
  them. The literal is still made; `mrbbc_setconst_rom` takes the static object only when the two are the same, and gives
  the register the static one, the literal's only other holder.
  That taint gives each value a set of four kinds, and a value of several kinds must be allowed as each: a *flat container*
  (the constant; an Array whose items are its Strings), an *element* (one of the Strings), a *deep container* (its items
  may be containers of the Strings too: a `partition`, `zip`, `each_slice`, `each_cons`, `group_by` or `product`, an
  Enumerator, a Hash's `to_a`, an Array or Hash literal that holds a tainted container, any Hash made from tainted values,
  what a `map` whose block gives a container makes) and a *holder* (what a builtin made from a tainted argument: it may
  be the argument or keep it). An item of a flat Array is an element, of a Hash an element or a pair, of a deep container
  or a holder anything; an index, `fetch`, `at`, `dig`, `first`, `last`, `min`, `max`, `find`, a destructuring (refused)
  and the block parameters of an iteration give items, so a value read out of a nested one is still followed
  (`CONST.partition { ... }[1][0] << "!"` and `[CONST][0][0] << "!"` answer no). An index that is not a literal Integer,
  Symbol or String may be a Range, so `CONST[i]` is an element or a part of the Array; `first(n)` likewise. A block's
  value goes to the send that took the block (`[1].map { CONST }`, a `break`'s value, a block's `return` to its method),
  a method's value to every send of its name, of its aliases, of a send by name and of a `&:name` block, and to a
  `super` in a method of that name; a local a block writes is tainted at every point of its body. An element may go to
  the String methods that make a new value (with a block `each_char`, `scan` and the like give the receiver back, and
  `+str` is the String itself); a method only Strings have is taken on a value that may be a container too (a container
  raises), and one only containers have on a value that may be an element. Anything the classification does not know
  answers no: an unknown method, a store (an instance variable, a global, `[]=`, `<<`, `push`, a method ending in `!` or
  `=`), a Range of tainted ends, a lambda's value, a block's value given to a program method, a `yield`, a `value[x]`
  with a tainted index when the program may hold a Proc, a method object, an operator the program defines that returns
  a tainted value. Once a tainted value is an argument of a builtin that may look it up (`h[x]`, `dig`), the block of
  every `new` has tainted parameters (a Hash's default block takes the key); once one is an argument of a builtin that
  may compare it with other values (`include?`, a Hash lookup), the first parameter of the program's `==`, `eql?`,
  `<=>`, `===` and the like is tainted. A builtin that compares a container's items (`sort`, `max`, `uniq`, `any?(x)`,
  `count(x)`, `a - b`) counts as such a comparison unless its receiver is the constant itself, read right before the
  send, with no argument or a literal one: another container may hold an object of the program, and an argument may be
  one (`[obj, CONST[0]].sort`, `CONST.any?(obj)`). A `to_str` that returns a tainted value is not followed (answers no),
  like `to_ary`, `to_a`, `to_proc`, `coerce`, `call` and `each`. The answer is by name and kind (an Array
  and a Hash of one name are asked apart). `tests/mrbbc/lower/const_rom_strings.rb` and
  `tests/mrbbc/lower/const_rom_strings_nested.rb` have both sides.
  *What the taint assumes about the core classes.* Every method the classification names is taken for the builtin of
  String, Array, Hash, Symbol, Comparable, Enumerable, Kernel and Object, and a builtin is taken to call only builtins on
  the Strings and their containers. The program's own `def` in the body of one of those classes or at the top level is
  read: a send of such a name to a tainted value answers no. Everything else that may change those classes makes every
  constant's answer no (`core_methods_changed`, one test of the whole program):
  a `prepend`, `include`, `alias_method`, `remove_method`, `undef_method`, `attr*`, `define_method`, `class_eval`,
  `module_eval`, `class_exec` or `module_exec` sent to a core class's constant, to a value that is no constant
  (`[String].each { |c| c.prepend M }`; a String's `prepend("text")` is told apart by the argument, which must name a
  class or module the program opens), or to self outside the scope of a class of the program
  (the top level is Object's: `include M` there); an `alias` or `undef` there; a `send`, `__send__` or `public_send` of
  one of those names, or any of them to a core class's constant; `instance_eval` or `instance_exec` on a core class;
  `refine` or `using` anywhere; a core class under another name (`S = String`); a class opened through a path counts by
  its last name (`class Object::String`). A method the program defines in a value class (String, Array, Hash, Symbol,
  Comparable, Enumerable, Enumerator, Set, Struct, Range, Proc, MatchData, Regexp, Integer, Float, Numeric, NilClass,
  TrueClass, FalseClass) under the name of a core method
  (`core_method_name`: `Array#each`, `String#==`) also answers no for all: a builtin may call it on its own. So does one
  defined on Object, Kernel, BasicObject, Module, Class or at the top level under a name builtins send to any value
  (`to_s`, `to_str`, `to_ary`, `==`, `hash`, `eql?`, `<=>`, `each`, `coerce`, `inspect`, `dup`, `freeze` and the like).
  A method of a new name on a core class (`String#blank?`) costs nothing but the sends of that name. Not seen: a
  `prepend` whose class and module both come from variables, and what `--module` or the dynamic switches already turn off
  (`define_method` and `send` of a computed name answer no through `dm_dynamic`; `method_missing` answers no).
  `tests/mrbbc/lower/const_rom_strings_core.rb` is the static side and the `const_rom_strings_core_*.rb` programs
  the breaking one (eleven, and `const_rom_strings_core_string_eq.rb`, below). The tests are known to detect the holes: the lowerer before the nested rule (`3f50a7c5d`) lowers
  `const_rom_strings_nested.rb` and its binary ends with a fault (exit 139, a write into read-only memory), and the one
  before this paragraph does the same for ten of the eleven core programs and for `const_rom_strings_core.rb`.

  *Where a builtin does call the program.* Three places in the runtime call a method of the program that the paragraph
  above would otherwise read as "only builtins", and the rule already answers no for each:
  - `STR_OWN_OP`: once the program defines `==`, `!=`, `<`, `<=`, `>` or `>=` in String itself, the comparisons of two
    Strings that the runtime makes in place (`mrbbc_binop`, `mrbbc_eq_strlit`, `mrbbc_case_str`, `mrbbc_strs_include`,
    `value_eq`: `include?`, `index`, `delete`, `count`, `assoc`, `Array#==`, `Hash#==`, a `when` of a literal) call the
    program's method, as the pinned mruby does (its VM sends `==`, `!=` and `<` of two Strings; `+` it adds itself, so
    a program's `String#+` is still not called for two Strings). The test is one word per comparison
    (`str_own_state`, looked up again after a change of a method table that may give String such a method), which a
    loop of nothing but String comparisons pays as 6.5% more instructions (callgrind, 299.7M to 319.3M). Such a def is a core method's name in a value class, so `core_methods_changed` keeps
    every constant on the heap (`const_rom_strings_core_string_eq.rb`; `string_own_ops.rb` is the dispatch, and the
    builtin's comparisons before the def runs).
  - `SET_SMALL`: `Array#-`, `#&`, `#|`, `difference`, `union`, `intersection`, `intersect?` and `uniq` of Arrays that
    hold an instance of a program class with an `==` of its own ask that `==` (`#|` asks `eql?`) element by element up
    to 32 elements, as the pinned mruby does; past that, and for an instance without one, the comparison is by `hash`
    and `eql?` as before. A String is asked the program's `String#==` the same way. The comparison methods of the program were already readers that may change their argument
    (`const_rom_strings_set_eq.rb` runs the write; `ary_set_ops_own.rb` is the order of the calls).
  - `SPLAT_COUNTS` and `NAMED_MORE` add no call of the program: a builtin called with a splat (`K.first(*n)`) is lowered
    as the call of each count the splat may have, each classified as the call written with its arguments
    (`const_rom_strings_splat_first.rb`: one constant static, two not), and a send of a computed name answers no by
    itself.
  - `CORE_ARITY`, `NAMED_BLK`: a builtin called with a count of arguments it does not take, where the count is known
    only when the call runs (a splat, a send of a computed name), is mruby's ArgumentError: `mrbbc_send_fail_n` and
    `mrbbc_send_fail_dyn_n` take the count, and `mrbbc_core_arity.inc` (written by `scripts/mrbbc-core-arity.rb`, which
    asks the pinned mruby each method with 0 to 16 arguments) has the counts of each core method. A send of a computed
    name with a block and arguments runs the builtin (`core_named_blk`: the iterations with an argument, inject, sub and
    gsub, a Hash's fetch, delete and merge). Neither adds a call of the program (`splat_builtin_arity.rb`,
    `named_send_block.rb`).
  - `Hash#value?` and `has_value?` ask the argument (`arg == value`, as the pinned mruby does; `key`, `include?`, `index`,
    `count` and `delete` ask the element). An object of the program given to them gets the Hash's values as arguments
    (`const_rom_strings_value_eq.rb`: the constants asked so are the heap's; `hash_value_operand.rb` is the order).
  - `EQL_OWN`: `Array#eql?` and `Hash#eql?` ask an element of a program class its `eql?` alone (no `hash`, as mruby and
    CRuby do: `ary_eql_own.rb`). A Hash's key lookup and `uniq` still ask `hash` first and then `eql?` at any size, as
    CRuby does (`eql_hash_keys.rb`); the pinned mruby asks only `eql?` up to its small-table size.
  - `intersection` and `union` with several arguments ask in the pinned mruby's order (`ary_set_ops_multi.rb`).
  - A program's `to_s` on a core class, where a builtin makes a String of a value (an interpolation, `join`): nil, true
    and false are sent `to_s` once the program defines one for their class (`bool_to_s_overridden`, one word tested per
    append); an Integer and a Symbol are not, as in mruby's `mrb_obj_as_string` (`to_s_core_own.rb`). The program's
    method gets the receiver alone, so the taint needs nothing new for it.
  - Not dispatched, and different from mruby: a program's `String#<=>` is called by `<=>` and by a block that calls it,
    and not by `max`, `min`, `sort`, `minmax`, `between?` or `<` of Strings (mruby's `Comparable` and `Enumerable` call
    it; `STR_OWN_OP` covers `==`, `!=`, `<`, `<=`, `>`, `>=` defined themselves). A program's `Symbol#to_proc` is
    refused (`err/sym_to_proc_own.rb`): the block of a `&:name` is lowered as the call of the method named.

  A program that defines `each` in Array, Hash or Range themselves runs it from Enumerable's names, as CRuby does
  (`CORE_REDEF_LOWER`, below): `map` of a Range or a Hash, `sum` or `find` of an Array. A method the class has of its own in
  CRuby (`Array#map`) keeps its own. The each of a subclass or of a class of the program is the program's own
  (`core_each_subclass.rb`); the builtins do not run the each of a subclass of Array.

Each node's `next` is the node the lowering expects before it on the same list (the class bodies in the order the boot runs
them). The runtime links a node only when the list's static part is that node and the list has none of the node's names,
and for a constant only when the value is the node's; anything else takes the heap path, so a program the guess does not
fit runs as before. A change to a static entry (a redefinition, a visibility change, `private_constant`, a set of the
constant) copies the static nodes in front of it to the heap first. `--no-def-rom` and `--no-const-rom` turn them off.

### Constant slots (STATIC_CONST, on by default; `--no-static-const`)

A constant the program defines at a place the lowering knows (a CLASS, MODULE or SETCONST in the main program, a class body or a
block; `const_resolve`) is read from a slot of its own, `mrbbc_getconst_ds`, when the lexical crefs (innermost first) or the
top level give it. Each defining site writes the slot (`mrbbc_cslot_set`, also a literal run's `LIT_CSLOT` op); a read of a slot
that holds no value (not yet defined, or false) takes the lookup, so a NameError and a redefinition behave as before. `A::B` is the
slot of `A::B` when the receiver is the constant of a class or module the program defines only by `class`/`module`
(`mcnst_static_def`). A name some site defines at a place the lowering does not know (`A::B = v`, a `class << x` body), a
constant an ancestor may give and a core constant stay on the constant cache, and so does every `A::B` in a program that calls
`private_constant` (which makes it raise). What switches the slots off, or keeps one name a lookup, is CONST_NARROW's
(below). The slots are no roots (the class's constant list keeps the value), so a moving collector
(`MRBBC_GC_MMTK`, which needs `--no-static-const`) and the 16-byte layout have none; neither has `--strip-symtab`, the lowerer's
own default (bc2cpp passes `--sym-names`).
`--static-const-only=FILE` limits the slots to the constants it names (a RAM-bound target's hot ones); `--static-const-list=FILE`
and `-DMRBBC_CSLOT_PROFILE` (read counts per slot) make that list; `--static-const-report` counts the GETCONST sites by kind.

### Closed constants (`--closed-consts`)

For a closed program whose constants do not change after their definitions have run, a read is resolved when lowering
(`closed_const`, `closed_mcnst`): the cref chain, then the ancestors of the innermost cref from the program's own superclass and
`include` declarations, then Object. A constant that one `X = <Integer, nil, true or false>` defines is inlined at each read; a
class or module (only `class`/`module` define it) and any other single assignment is one global (`mrbbc_cslots`) its definition
writes and the read loads, with no check and no cache. A definition counts only when each of its sites is in the main program or a
class body that runs once, unconditionally; a read in such a body must come after the first definition in the load order (a
read in a method or a block is assumed to run after the load). A read that cannot be shown stays a lookup, and raises NameError
where it did: a name assigned twice or defined in a block, a read while loading of a host constant, and every `A::B` in a program
that calls `private_constant`. A core or host constant that exists at the start is read once there into a global
(`--closed-native=FILE`, "NAME" or "NAME PATH" such as `Rect RGSS::Rect`; the members of those and of the program's classes the
program does not define are too); the host's constants set before the entry runs (`--closed-host=FILE`) are read once at the start
of `RPG2k#initialize`. A constant of a `class << x` body is `Outer::<<::NAME` and read in its scopes. What switches all of
it off, or keeps one name a lookup, is CONST_NARROW's (below).
`--static-const-report` counts the reads by outcome and lists the
names that stay lookups. Not valid where a read before an `include` or a definition in a method must raise.

### What changes a constant (CONST_NARROW, on by default; `--no-const-narrow`)

Closed constants, constant slots, the static immediates of CONST_ROM and what builds on them (ISA_INLINE, a constant frozen
String) are off for the whole program when it

- defines `const_missing`, `remove_const` or `const_set` of its own (the hook may define constants from `super`, and a
  method run while loading may read one that only `const_missing` gives);
- calls `autoload` or `const_missing`;
- calls `const_set` or `remove_const` with a name no literal gives (computed, a splat, keywords): any constant may change.

`const_get` changes nothing: it reads the runtime's constant tables, which every definition still fills (a static read is a
second place the value goes, never the only one), it reads a private constant as CRuby's does, and what it can run, an
autoload or the program's `const_missing`, is a reason of its own above. A program with a `const_get` still has no static
String Arrays (the escape analysis of CONST_ROM's objects has its own list, `body_notes_dyn.rb`).

`const_set` or `remove_const` of a literal name (also by `send(:const_set, :X, v)` of literal names) changes the constants
of that name alone (`const_dynamic`). They stay lookups: every constant with that name anywhere in its full name (so a class
or module that is replaced takes what is read through it along, `Out::Inner::D` after `const_set(:Inner, ...)`), and every read
of that name, since a new constant may come before the one a read found (`M::X` before the top level's `X`, a subclass's
before its superclass's). The name is not narrowed to the receiver: the lowering does not prove which module it is. Neither
is a name the lowering takes as a superclass or a mixin then. Every other constant is as in a program without the call.
Stderr lists the names. With final constants (the default) the call can only add a constant; with `--no-const-final` it may
also reassign or remove one, and the rule is the same. `--no-const-narrow` switches everything off at any of these calls, and
at `const_get`, as before.

The other ways to reach the two methods are refused at run time, so they change nothing behind a static read
(`const_narrow_indirect.rb`): `method(:const_set)`, `instance_method`, an alias of one, `:const_set.to_proc`, a computed
`send` of the name (`static_dyn_check`'s rebinders).

The kinds of `type_class_prepare` are still off in a program with `const_set` or `remove_const` (they are on with `const_get`),
and the type flow's facts of constants are off with a `const_set`.

The tests are `const_narrow_get.rb`, `const_narrow_set.rb` (reassigned, `--no-const-final`), `const_narrow_shadow.rb` (added,
final constants), `const_narrow_computed.rb` and `const_narrow_missing.rb` (everything off).

### `remove_const` of a class

The class stays in the registry with `MClass.gone` set, which every lookup by name skips; the classes nested in it become entries
of its constants, and assigning it to its old name brings it back. A lexical scope is a name (`"Outer::Item"`), which a new class
may have taken, so in a program that has the name `remove_const` a scope also names the class bodies it is in (SCOPE_BODY,
`"Outer::Item#3,1"`): each body records the class it opened (`mrbbc_scope_body`), and a constant is read from those classes. A body
that runs twice (in a loop) has one record, so its methods read the constants of the class it opened last.

### `super` to a core class's builtin

CORE_SUPER: a `super` in a method of an Array or Hash subclass, or of a module, that finds no program method runs the core class's
builtin on self. The SUPER has the send of the name lowered in place, with the program's methods left out, for a call without a
block and one with it, and `mrbbc_super_core` picks one (a splat or a bare `super` picks by its count, up to three). A `define_method`
body, and a send that is not lowered, take the runtime's builtins by name. A builtin mrbbc does not have (`Array#assoc`) is a
NotImplementedError, as its plain call is. A String subclass's has its own path (`str_super`).

CORE_CONSTS (on with closed constants, `--no-core-consts` turns it off): the classes and modules of the core layer
(`Array`, `String`, `Hash`, `Integer`, `Float`, `Symbol`, `Object`, `Kernel`, `Comparable`, `StandardError` and the like)
exist before the program's first instruction and stay the objects they are, so a read of one is the same global read once
at the start, without a `--closed-native` file. It applies where the resolution is sure the name is the core's: no
definition of the name in a scope the read sees, or a top-level `class`/`module` that reopens it. A name the program
assigns in any scope (`Array = x`, `M::String = y`) is left to the lookup, and so is a read the resolution only knows by
its last name. Only the class itself is taken to exist at the start: `Object::Item` and `String::LIMIT` may be the
program's own, defined later, so a member read through a core constant keeps its rule (the member rule above is for
`--closed-native`'s names). In `scripts/pathb-ssa-build`, 295 of 373 reads that stayed lookups became globals.

CORE_FIRST (`--no-core-first` turns it off): a send with an explicit receiver of a name the program defines looks the
method up before the builtin runs, so one `def size` anywhere made every `x.size` a lookup. Where no definition of the
name can be on a core value's chain, the lowered code tests the receiver's kind byte first: an Array, String, Hash or
closure takes the arm lowered as if the program defined no such method (the builtin, inline where it has an inline
form), and any other receiver the lookup as before. The names are `size`, `length`, `empty?`, `first`, `last`, `clear`,
`bytesize` (no argument), `include?`, `key?`, `getbyte`, `<<` (one; a small Integer of `<<` too), `setbyte` (two), `push` and `call`, without a block,
keywords or a splat; each tests only the kinds that have the method. Every definition of the name
must be an instance method of a program class whose chain is known and has no core class but Object, a method of a module
while the program never calls `include`, a member of a `Struct.new` class, or a `def self.name` of a class body. A native
of the name refuses unless `--no-core-natives` is given (with `--sym-names`), which says that no native method of these
names is on a core value's class; the runtime raises when one is registered. A top-level def is Object's and refuses, as
do an alias of the name, a native of it, a run-time definition, another object's singleton method, and a program that
`direct_static_prepare` disables (prepend, extend, refinements, eval, method removal). The rule stays off a send whose
arguments another rule keeps out of their registers (a literal Array left virtual for the callee, a stack site with
arguments). `tests/mrbbc/lower/core_first.rb` has the static path and
`core_first_shadow.rb` a subclass of Array, a reopened String, a module included in Hash and a top-level def.

An Array with an Integer index is read and written inline at GETIDX and SETIDX also in a program that defines `[]` or `[]=`,
as the runtime never looks one up for it; with `--shared-dispatch` (size builds) only in a program that defines none.
An instance of a subclass of Array and an Array with singleton methods (`MULTI_SUBCLASS`) may have one of their own, so in
a program that defines the name the inline code tests that mark and leaves them to the runtime (`ary_index_own`).

MIXIN_ONLY (`--no-direct-static-sends` turns it off): a program that `direct_static_prepare` disables only by `prepend`,
`extend`, `singleton_class` or a block `class_eval`, `module_eval` or `instance_eval` still binds a self call whose name has
one method in the whole program, a def in a class or module body. Those change which of two methods a receiver finds, so a
single one is found either way: a second def (in a module, a block or a singleton) is a second method. It stays off for a
builtin or native name (a mixin may bring one), an alias, a `define_method` or `attr_*` outside a class body, and in a
program with `remove_method`, `undef_method`, `refine`, `using`, a superclass that is not a constant, or (under
`--no-static-mixins`) a computed `send` with an argument. Every other rule that `direct_static_prepare` gates stays off.
`tests/mrbbc/lower/direct_mixin_sole.rb` has the static path and the breaking cases, `direct_mixin_named.rb` the run-time
names. It does not help the Discourse world, which has the excluded constructs: 2380 sends bound direct before and after.

VERIFIED_DIRECT (`--no-direct-static-sends` turns it off; not with `--no-ic` or `--module`): a self call that no rule proves
(no block, keywords or splat) still has a predicted target: the one `def` of the name in the program, else the one in the
caller's own class or module. The site runs the runtime's cached lookup (`mrbbc_find_ic`, as a send does) and calls the
prediction directly only when the lookup gives its number; anything else (an override, a singleton or mixed-in method, a
removal, an alias, a `define_method`, `method_missing`) takes the ordinary send. It proves nothing about the program, so
the closed world's assumptions do not matter to it, and the count is apart from `direct_static_sends` (stderr:
`verified_direct`). It saves the dispatcher's switch on a hit, not the lookup. On the Discourse world it covers 61,826
self calls, against 2,380 sends bound direct.

UM_PLAIN (`--no-um-plain` turns it off; not with `--module`): `owner.define_method(as, mod.instance_method(name))` is how
ActiveSupport's `CodeGenerator` gives each model its attribute methods: the method is compiled once into a shared module
and every model gets it by its UnboundMethod. The runtime used to make that a `define_method` entry (the one
`define_method` number, a Method bound to the receiver at each call), so no lookup of the name ever gave the def's own
number. Now, when the body is the UnboundMethod of a plain `def` that sits in a module's own table, the entry keeps the
def's number, as an alias's does, with the owner as `alias_owner` and `DM_UM_PLAIN` in `dm_kind`
(`mrbbc_define_method`, `um_plain_body`). What Ruby shows is the new owner's method: `Method#owner` and `name`, the
arity, the default visibility, `method_added`, and a `super` in the body goes on after the owner (`mrbbc_find_super`
asks `um_plain_in`). The cases kept on the old path: a class's method (it binds to its own instances only, checked at
each call), a module that is already an ancestor of the owner, an alias, a `define_method` body, an accessor made at run
time, a native or builtin method, a singleton target. The entry makes any method number a name's, which is what an
`alias_method` of computed names does, so the lowering sets `singleton_alias_dyn` (every call runs whatever number its
lookup gives, `mrbbc_user_call_kw`) and tells the runtime with `mrbbc_um_plain` at the program's start; without that
call the runtime keeps the old path. The lowering turns it on only for a program that gives `define_method` a value as
the body (two arguments, no literal lambda) and calls `instance_method`: a body the scan misses (a computed send) finds
the flag unset or set by another site, and both are sound, since the flag says what the whole program's calls do.

ATTR_LINK (`--attr-link=FILE`; off without the file, with `--no-um-plain` and with `--module`): VERIFIED_DIRECT's
prediction for those shared methods. The file (`scripts/mrbbc-attr-link.rb` writes it from a `structure.sql` and the
model directories) lists each model class with its table's columns, and the names a shared reader's and writer's body
calls (`_read_attribute`, `_write_attribute`), which tell the shared def from another block's def of the same name. In
a method (or its block) of a listed class that has no def of the name itself, a self call of a column (no argument) or
of its writer (one) is predicted to be the one such def a block defines (`block_defs`: a `class_eval` or `module_eval`
block's, which is how the recorded eval units compile the shared module). It is only a prediction: the site still asks
the lookup and calls the def directly when the lookup gives its number, so the model's own def, a prepended or included
module's, a redefinition, a removal or a class that never got the method take the ordinary send
(`tests/mrbbc/lower/attr_link.rb` runs each). A wrong line costs a second lookup at that site. `--attr-link-count` makes
each predicted call report to the runtime, which prints the hits and misses at exit under `MRBBC_ATTR_LINK_STATS`.
Like VERIFIED_DIRECT, the sites exist only where a self call is lowered as a lookup (a program with `method_missing`,
`--compact`, no `--no-ic`).

A bc2cpp build of Ruby sources passes the link by itself (`backend.rb` and `native_main.rb`, `attr_link_args`): when a
source is under an `app/models` directory, `scripts/mrbbc-attr-link.rb --sources` links the model files among the
sources against the `db/structure.sql`, else `db/schema.rb`, of the nearest directory above each (a plugin's models
use the application's), and the build gives the lowerer the file it wrote (`OUT_DIR/attr.link`). A program with no
such file, or no schema above it, is lowered as before, and the script is not run. `BC2CPP_MRBBC_ATTR_LINK=FILE` names
a link in place of the detected one, and `BC2CPP_MRBBC_NO_ATTR_LINK=1` turns both off
(`tests/bc2cpp/mrbbc_attr_link_default.rb`). The schema is read at build time only: a column added later is an
ordinary send, and one removed is a prediction the lookup refuses.

TOP_DIRECT (`--no-top-direct` turns it off): a self call of a top-level def binds direct, as a class's own methods do
under `direct_static_prepare`. A top-level def is Object's, so a lookup from any self finds whatever precedes Object on
that self's chain first, and the rule holds when nothing can: the name has that one definition in the whole program (no
class, module, singleton or block defines it, no accessor or Struct member, alias, run-time definition or native has
it), it is no builtin's name (no core class's method answers it for a core self), no class descends from BasicObject
alone, every class's chain is known, and the proof of `direct_static_prepare` holds. The caller is a method or a
method's block. The top-level code's own calls keep their lookup, since a def may not have run yet while the program
loads; a method is taken to run after the defs have (as a constant read in a method is). `tests/mrbbc/lower/top_direct.rb`
has the static path, `top_direct_shadow.rb` a class and a module singleton with the name, and
`top_direct_basic_object.rb` a class under BasicObject.

CALL_INLINE takes two more forms in a callee, which the helpers of s-expression code are made of: ISA_INLINE's pair (the
class's constant and the `is_a?` or `kind_of?` after it; the test is inline and any other receiver calls the runtime, with
the site's unwind check), and the returns of nil, true, false and self (`return nil unless ...`).

It takes the accessors of packed fields too (`(@bits >> SHIFT) & 15`): a send of `&`, `|`, `^`, `>>`, `%` and the other
operators the runtime answers as it does `+`, when neither the program nor a native defines the name, and a constant the
closed world resolves. A send whose receiver the type facts prove (`PROVEN_ARM`) is inlined as a direct-bound one is. The
callee's own locals are nil at each inlined call. `MRBBC_INLINE_WHY=NAME` says where a call of the name is inlined and why one
is not.

ISA_INLINE (`--no-isa-inline` turns it off): `x.is_a?(Array)`, `x.kind_of?(String)` and `x.is_a?(Hash)`, where the
argument is the `GETCONST` just before the send and resolves to the core class (no definition of the name the read could
see), in a closed program with a word layout as wide as a pointer. The lowered code reads the receiver's word and, for a
heap value, its kind byte: an Array, String or Hash is of the class when its kind is the class's (an instance of a
program subclass has the kind too), and a small Integer is of none. Every other receiver calls `mrbbc_reflect` as
before, since an instance may be a `BasicObject` or need the full answer. The test sits in the branch of the send that is
the builtin's: a program `is_a?` or `kind_of?` is found by the lookup before it. `Symbol` is a fourth such class and a
Symbol a fourth such receiver: its word, `(index << 2) | 2`, is of Symbol alone, so `x.is_a?(Symbol)` and
`x.is_a?(Integer)` of a Symbol are decided in place (`pathb-ir-flat`'s arrays hold Symbols and Integers, and a tenth of
its time on `sqlite3.c` was these calls); `isa_inline_symbol.rb` and `isa_inline_symbol_shadow.rb` are its programs, and
`run.sh` checks the test in the IR. `tests/mrbbc/lower/isa_inline.rb` has the
receivers and `isa_inline_shadow.rb` the programs that break each assumption (a constant of the name in a module, a
class with its own `is_a?`, a reopened core class). An instance of a program class is of none of the three, which the
test also decides inline while no class sits under BasicObject alone (such an instance has no `is_a?`, and
`isa_inline_basic_object.rb` checks that the runtime still raises for it). The same test serves the class's `===`
(`when Array`): the receiver is the `GETCONST` and the argument the `MOVE` between it and the send, the answer goes to
the receiver's register, and a program object is always decided (a class's `===` is Module's, which every object can be
the argument of). A program that defines `===` looks it up first (`when_core_class.rb`, `when_core_class_own.rb`).

ISA_INLINE also takes a class of the program that stands apart from the core ones (`class_apart`): `x.is_a?(IRStr)` of a
compiler pass is mostly asked of a String or an Array, and the answer is false. The class is a `class` statement that
CLOSED_CONSTS proves the read finds, and each superclass is such a class too, up to Object or a core exception class. So no
String, Array, Hash or Integer is of it, not even an instance of a subclass of theirs. An instance of exactly the class is
of it (the object's class word is compared); any other object goes to the runtime, which walks its superclasses. Left to
the runtime are a subclass of a core class, a name that the program also assigns (`Node = String`), and a superclass that is
an expression. `isa_program_class.rb` runs them all, and `run.sh` checks which ones are tested in place.

One function answers for every form of the test (`class_test`): which class the send asks about, whichever way it is written
(`x.is_a?(C)`, `kind_of?`, `C === x`, `when C`) and however the constant is read (`C`, a superclass's `C`, `A::B`). So `when
Node` and `is_a?(Shop::Item)` have the inline test too, and so does a program class's `is_a?` in a callee that CALL_INLINE
lowers in place. Integer is a core class of the test: a small integer is of it, and a heap Integer goes to the runtime. A
core class that the program only reopens stays the core class; one it assigns (`String = Mine`) does not. The class of a
`Struct.new` of literal members stands apart as well, as a constant (`Point = Struct.new(:x)`) or as a superclass
(`class Point < Struct.new(:x)`), when `Struct` is the core's, the constant has one definition, the call's value is all that can
reach it (`c ? Struct.new(:x) : String` is not taken) and its block has no `break`, whose value would be the call's.
`class_test.rb`, `class_test_struct.rb` and `class_test_shadow.rb` run these and the programs that break them.

A block's frame (and the top level's) is entered inline in a word layout with `--no-enter-inline` off, as a method's is:
one store of nil per register and the record's fields, where `mrbbc_gc_enter` was called at every yield. A block with
only required parameters (at most eight) also binds in place when the yield gives as many arguments, which is
`mrbbc_bind`'s first case; any other count calls it (`tests/mrbbc/lower/block_bind_inline.rb`).

### Super

`SUPER a b` (`super` in a method): R[a] = the method of the superclass of the class the current method is defined in,
called on self R(0). `mrbbc_find_super` looks from `owners[N]`, the class the TDEF of method N named (Object for a
top-level def, recorded by `mrbbc_def` and `mrbbc_def_in`), through the superclass chain of that class. When the owner is a
module, or a class that includes modules, the lookup is the next of self's ancestors (`mro_of`) after the owner, so a
class's `super` reaches its modules and a module's `super` the next module or the superclass; a module that self's class
does not include (one the object extends) continues at self's class. The arguments are
R[a+1..a+n] (b = n) and the block R[a+n+1], as `vm.c` takes them: a block of `super { }` or the method's own block
(`super` with no arguments in a method without parameters copies R(1), where the caller leaves the block).

- A zsuper (`super` with no arguments) of a method with parameters is `ARGARY` followed by `SUPER a 15`. Codegen puts the
  required and the optional parameters in ARGARY's count m1 (the method's `def f(a, b = 2)` gives m1 = 2). The producer
  lowers it when the SUPER directly follows the ARGARY (the count 15 is a splat otherwise, which is refused): the arguments
  are the method's R(1..m1), the current values of the parameters, as mruby passes them. A method's block is kept in
  R(m1+1) (the prologue writes it there), where ARGARY reads it.
- A zsuper of a method with rest, post or keyword parameters is lowered as vm.c's ARGARY builds it: the array is the m1
  values, the elements of the rest (when it holds an Array, `mrbbc_ary_cat_array`), then the m2 post values; with keyword
  parameters (kd) R[a+1] is the method's keyword hash R(len+1) and R[a+2] the block, and the SUPER that follows is
  `n = 15, k = 15` (the array and the hash). With named keywords the hash is a new one, as CRuby's: the `**` parameter's
  pairs, then each named keyword with its local's current value (`named_keywords`, the method's KARGs); mruby passes the
  hash that KARG left. mruby also clears the block there, by a LOADNIL that `keep_zsuper_blocks` takes out before the
  lowering. tests/mrbbc/lower/zsuper_keywords.rb. One
  difference in a message: a zsuper whose keyword hash is empty, to a method without keyword parameters, that is short of
  arguments says "given n" where mruby counts the empty hash (n + 1).
- A zsuper in a block that a method makes directly (level 1 of the ARGARY) reads the same values from the method's frame
  (the block's %3), and the block from the method's R(m1+1): the block sees the parameters as the method has them,
  including an assignment the block made to one of them, as mruby's shared environment does.
- When the superclass chain has no program method of the name: `initialize` is the builtin BasicObject#initialize, which
  takes no argument (ArgumentError otherwise) and gives nil; a builtin name of Object (`to_s`, `inspect`, `==`, ...) is a
  NotImplementedError (the builtin is not lowered); any other name is `super: no superclass method 'NAME' for CLASS`
  (NoMethodError).
- A `super` in a block is lowered with its arguments and an explicit block (or none). The owner is the method the block is
  made in (`block_method`, at any depth), so `super` in a block of a block finds the same superclass method. Two limits:
  the zsuper of a block made by a method is lowered (see above), and so is the zsuper of a block that a block of a method
  makes (ARGARY at level 2, which reads the method's parameters and block from the home frame: a block of the method's
  block passes the real block, as mruby does); a zsuper in a deeper block is refused. A super with arguments and no explicit
  block passes the method's block at any depth, as CRuby's does. Its implicit block is an upvar of a level past the
  method, which mruby reads as nil. tests/mrbbc/lower/super_blocks.rb.
- `def f = expr` (no parentheses) declares no local for the method's block, and its temporaries start at R(1), where a
  super and the blocks below read the block. `reserve_block_register` moves them up by one before the lowering, which gives
  the bytecode of `def f() = expr`. tests/mrbbc/lower/endless_def_block.rb.
- A `super` with a splat (`super(*a)`) or with keyword arguments (`super(a: 1)`, `super(x, k: 1) { }`) is lowered. A splat
  is the array in R[a+1] with count 15 (vm.c's `CALL_MAXARGS`): the producer's `mrbbc_splat_argv` builds the argument
  vector from it and `mrbbc_ary_len` gives the count, so a zsuper (the ARGARY's array) and an explicit splat share the path.
  A splat of keyword arguments (`**h`, k = 15) is lowered (see "Parameters"), and so is a splat with keyword arguments
  (n = 15 and k pairs or `**h`, in a super and in a call of a program method): `mrbbc_splat_argv_kw` puts the keyword hash
  after the elements, where the callee finds it.

### Operators, to_s and inspect

The operators (`+ - * / == != < <= > >=`, the opcodes and the SEND forms) and `to_s`, `inspect` of an instance of a
program class dispatch to the program's method of the name when the instance's class (or a superclass) has it. The
integer fast path is unchanged: both operands integers, the inline operation. Everything else calls `mrbbc_binop`, which
for an instance (`obj_op`) calls the method (`user_method`, the chain of the receiver's class), with the result of the
method as the value of the operator (mruby does not convert it, so `==` may give 5). Without the method, `==` and `!=` are
identity, or `!=` negates a `==` that the program defines (mruby's `BasicObject#!=`); the other operators are a
NoMethodError (`undefined method '+' for CLASS`). Only an instance has methods of the program (an integer, a string or
nil does not get a user method), so `1 == obj` is false, as mruby's Integer#== is.

- The runtime calls the program's methods through `mrbbc_user_call`, which the lowered module defines (one branch per
  method, as a self call has): `call_user(ret, id, recv, arg)`. An argument count that is wrong is an ArgumentError.
- `value_eq` (the `==` of arrays and of the operators) is identity first, then the instance's `==` (a truthy result is
  equal), as `rb_equal` does: `[P.new(1)] == [P.new(1)]` calls `P#==` on the elements.
- `==` and `eql?` of a recursive Array, Hash, Struct or Data terminate, as mruby 4.1's and CRuby's do: the pairs being
  compared further out are kept (`eq_pairs`, up to 256 deep, restored by a rescue), and a pair met again counts as equal,
  so `a = [1]; a << a; b = [1]; b << b; a == b` is true (the pinned mruby 4.0 answers false).
- `Kernel.puts`, `Kernel.format` and Kernel's other module functions called on the constant `Kernel` are self calls:
  `mrbbc_lower` rewrites the `GETCONST :Kernel` receiver's `SEND` to `SSEND` (`kernel_calls_as_self_calls`, mruby 4.1's
  Kernel module functions), unless the program defines or aliases a method of that name or reopens or reassigns Kernel.
- Pattern matching (case/in, `in`, `=>`): `MATCHERR` raises NoMatchingPatternError "pattern not matched" (mruby's class,
  under StandardError, and message) unless its register is truthy (`mrbbc_matcherr`). An array pattern's `deconstruct` is
  an Array itself or a Struct's or Data's member values (CRuby's; mruby 4.1's Struct has none), a hash pattern's
  `deconstruct_keys` a Hash itself or a Struct's or Data's members of the keys asked for (CRuby's: the keys up to the first
  that names no member, `{}` for more keys than members, every member for nil), and mruby 4.1's codegen's internal `__pat_values(keys)`
  (the values, or false when a key is missing) and `__except(keys)` (the Hash without them, a `**rest`) are lowered
  (`mrbbc_core_extra`). As in mruby, an array pattern sends `deconstruct` to any subject (CRuby tests `respond_to?`
  first), so a subject without one raises NoMethodError rather than failing the clause.
- `method_missing`: in a program that defines one, a call of a name the program defines nowhere is dispatched instead of
  refused, and when no method answers (an explicit receiver, a self call, `send`; not `public_send`, a block or keyword
  arguments) the receiver's `method_missing(:name, *args)` runs (`mrbbc_method_missing`; a private one too, as mruby 4.1
  and CRuby use it and the pinned 4.0 does not), NoMethodError without one. Its `super` with no program method above is
  BasicObject's: the NoMethodError of the name. `respond_to?` of a name no method answers asks the program's
  `respond_to_missing?(:name, include_all)`, whose `super` is false.
- `STRCAT` (`"#{x}"`) and `to_s` (`SEND0`) of an instance call its `to_s`. A `to_s` that gives no string is mruby's
  default to_s (an address), which is not lowered (NotImplementedError).
- `p` of an instance (the driver's print, and an instance inside an array) calls its `inspect` and writes the string
  (its to_s, when the inspect gives something else). An instance without an `inspect` of the program prints mruby's
  default `#<Foo:0x...>`, which is not reproduced: NotImplementedError. So is the `to_s` of an instance without a
  program `to_s`.
- An operator the program defines at the top level (an Object method every value inherits) is lowered: `mrbbc_binop` calls
  it for an operand whose class has no operator of its own (nil, true, false, a Symbol's `+`, an Array's `<`, the objects of
  a class without that operator). Integer, Float, String and Array keep their own operators, as mruby's lookup gives.
  A `def` of an operator name is lowered (its symbol prints as `:+`).

### Blocks

A block is a child irep that a `BLOCK` names. Its body is a function `mrb_b<N>(MV *ret, MV *argv, long argc, MV *frame)`
(numbered over the module like the methods). `frame` is the frame of the function that executed the BLOCK: its registers
are the block's outer locals.

`BLKCALL` and the runtime's array iterators use `mrbbc_yield`; it invokes the module's `mrbbc_user_yield` dispatcher
for a closure. Symbol blocks such as `map(&:first)` call a program-defined method or a supported zero-argument builtin
on the first yielded argument. Other dynamic Symbol calls raise `NotImplementedError` (NoMethodError for a name the
value's core class does not have). Lowered modules export
both `mrbbc_user_call` and `mrbbc_user_yield`; regenerate saved IR when updating the runtime.

Method objects: `method(:name)` (a self call of a program that does not define `method`) and `recv.method(:name)` (a Symbol
or String name) make a Method (`mrbbc_method_new`): a block value (class `Method`) that keeps the receiver and the body the
lookup finds when it runs, as a call would look it up, private methods included (an object's singleton methods and class
chain, a class's singleton methods then Object's, the top-level methods for any other value). A later redefinition of the
name does not change the Method, as in Ruby. The builtins it takes are Array#[] and #[]=, Hash#[] and #[]=, and String#[]
(`method_builtins`); another builtin name raises NotImplementedError, and a name nothing answers NameError (mruby-method's
`undefined method 'x' for class 'C'`). `mrbbc_yield` calls a Method (the arity is checked, then `mrbbc_user_call` or the
builtin), so `m.call(...)`, `m.(...)`, `m[...]` (GETIDX, the two-argument `[]` of `mrbbc_acc_fn`, and `mrbbc_aref_any` for
no argument or three and more; these reach a Proc too) and `&m` work wherever a block value does. `arity`, `owner` (an
instance method or a builtin; a singleton method's is NotImplementedError), `receiver`, `name` and `to_proc` (itself) are
lowered; `==` and Hash keys compare the receiver (identity) and the body, so optcarrot's `@peeks[peek] ||= peek` finds the
Method of an earlier `method(:peek)`. A Proc is `==` only to itself. Tests:
`method_objects.rb`, `method_objects_eq.rb`, `rterr/method_*.rb` (CRuby's output, `.want`).

Static resolution of Method objects (bind the body at build time, call it directly, type the parameters over the Methods a
call may see) is not done: measured on optcarrot (Lan_Master, frames 300-600, 33.8M instructions a frame) it does not pay.
93 Method calls a frame run; `mrbbc_method_new` runs only at start-up; DOOM Ruby makes no Method object. A call costs
about 220 instructions more than a direct one (`m.call(x)`), and `t[i][i]` with a Method in the table about 330 more again
(`mrbbc_getidx` reaches `mrbbc_yield` last, in `getidx_full`), so under 0.2% of a frame. Giving the parameters of the
`peek_*`/`poke_*` methods, or the results of `fetch`/`peek16`, the kind Integer by hand in the fixpoint (the most a sound
rule could give) moved the instruction count by under 0.1% and left the hot blocks as they were: other unknowns
dominate, among them the computed `send` of the CPU's dispatch.

`Proc#arity`, `Proc#parameters`, `Proc#lambda?`, `Method#arity` and `Method#parameters` (`mrbbc_proc_query`) read the
parameter lists of the program's blocks and methods, which the lowering writes as two data items when the program makes
one of these calls (`param_shapes_data`: `mrbbc_blk_shapes`, a line per block number, `mrbbc_meth_shapes`, a line per
method number; each line `L` for a lambda's or a method's, `P` for a proc's, then the kind and name of each parameter
from the ENTER's aspec and the local names, the keywords from the body's KARG and KEY_P). The arity is CRuby's: min is
the required parameters plus one for any required keyword, max the required and optional ones plus one for any keyword,
unlimited with a rest; a lambda or a method gives min when min == max, a proc min when max is limited, else -min-1
(`proc { |x = 1| }` is 0, `lambda { |x = 1| }` -1). A proc lists its required parameters as `:opt`; an anonymous `*`,
`**` and `&` are named so. A block is a lambda when it is a `->` body or the literal block of `lambda { }` (or made
strict by `mrbbc_lambda`). A block given as `&:name` (a Symbol here) is Symbol#to_proc's lambda: arity -2,
`[[:req], [:rest]]`. A Method of a builtin has unnamed parameters by its arity, an accessor's by its counts.
`lambda?` of a Method value and a block with `&nil` raise NotImplementedError. A `**nil` parameter (`--mruby41`) is
`nokey`: keywords given to the body are CRuby's ArgumentError (`mrbbc_nokey`, at its KEYEND). `proc_arity.rb` (CRuby's
output, `.want`).

- `BLOCK a b` fills a 32-byte closure in a slot of the caller's frame (`mrbbc_block`: the block number, a copy of R(0)
  as self, the frame), and R[a] is the closure's address with the BLK tag (7).
- `SSENDB a b c` is a self call with the block R[a+n+1] (see "Methods"; `blk` is that register, or nil for SSEND).
- `BLKPUSH a b` in a method copies the method's block into R[a] (`mrbbc_blk_load`: a nil block raises
  `unexpected yield (LocalJumpError)`, as vm.c does). In a block made directly by a method (level 1) or by a block of one
  (level 2, or any depth n at level n), it reads the method's block slot in the method's frame (`%3`, or the home `%4`), when
  the operand's parameter fields name that slot (`blk_yield_in_block.rb`, `blk_yield_deep.rb`: a yield three and four blocks
  deep, as `lib/final_destination.rb`'s `yield` in the blocks of `safe_session`, `request` and `read_body`). `block_given?`,
  a self call to the Kernel method with no arguments that the program does not define, is `false` at the top level and in a
  class body, `block_given?` of the method's own block in a method, and in a block of a method (any level) that method's
  block (its block slot in the method's frame, as a yield from the block reads it; `block_given_in_block.rb`); in a block
  with no method it is false. A `define_method` body answers as any block does (the block of the method the body was made
  in; false in a class body). It is refused in a lambda that must be strict.
- `BLKCALL a b` (yield with b arguments in R[a+1..a+b]): argv[0] is the closure's self and the arguments follow; the
  block number picks the function, as the method number does for a self call.
- The block's prologue takes its required and optional parameters from the arguments the yield gave (`mrbbc_bind`:
  argv[i] for i up to argc, nil past it, so a proc takes what it is given). With two or more parameters (required and
  optional together), a yield of one array argument is splatted instead, and the count is the array's length
  (also `mrbbc_bind`), as mruby does for a block. The count then chooses the optional parameters' defaults, by the same
  dispatch on ENTER as a method's.
- `BREAK a` in a block (`mrbbc_break`, home = `%3`, the frame that made the block): the call that the block was passed to
  returns R[a]. The call is the `SENDB` or `SSENDB` in the frame that executed the `BLOCK`, and it is the only call on the
  stack from that frame, so the pending break is taken there (`mrbbc_break_take`): the value goes to the call's register
  and the code goes on after the call (`emit_block_site`). Calls on the way (the yielding method, the blocks between)
  return at once, as for a return, since their home is not the break's. A break from a block of the top level is the same
  mechanism (the main program's frame is the home).
- `GETUPVAR a b 0` and `SETUPVAR a b 0` read and write register b of the frame the block was made in. Level 0 only for a
  block made by a method, the main program or a class body (depth 1). A block made by a block (depth 2) reaches the frame
  its chain starts in at level 1: the home, `%4`, which BLOCK passes on (`frame_owner`). So `GETUPVAR a b 1` in such a
  block reads the method's, the main program's or the class body's register b, as vm.c's uvenv does (checked against the
  reference: a method's local, and a top-level local, set from a block in a block). The home's register must be one of its
  locals (below its `nlocals`), else refused. Level 2 from a depth-2 block is past that frame, nil for the block slot (see
  the next bullet); any other level 2 read of a depth-2 block is refused. A block made by a method
  reads level 1 as nil: the method's proc has no environment above it.
- Blocks nested three or more deep. The level counts the scopes out from the creator: level 0 is the frame the
  block was made in (`%3`), level 1 the creator's own creator, and so on up to the method or the main program (checked
  against the reference, `blk3_locals.rb`, `blk4_upvar.rb`). The closure keeps those frames in its `disp` array (`Clo`,
  `MRBBC_MAX_DEPTH` = 16): a block made by a block gets its creator's `%3` first and the creator's own `disp` after it
  (`mrbbc_block_nested`), and a block function takes its closure's `disp` as its `%5` parameter (`mrbbc_blk_disp` at the
  call). `GETUPVAR` and `SETUPVAR` at level L >= 1 of a block of depth 3 or more read the frame `disp[L-1]`
  (`mrbbc_upframe`), and the register must be a local of the body at that level (`upvar_body` walks the creators). A
  return out of such a block and a break from it use the home and the call frame as before (`blk3_return.rb`,
  `blk3_break.rb`). A block nested more than 16 deep (MRBBC_MAX_DEPTH) is refused.
- `GETUPVAR a b 1` in a block that a method makes directly, with b = the method's parameters + 1 (its block slot R(n+1)), is nil. The
  compiler emits it for the implicit block of a `super` in the block (gen_blkmove), and mruby 4.0.0 reads nil there: the
  method's proc has no environment, so the upvar of level 1 is nil. Checked against the reference (`sup_blk_noblock.rb`:
  the method's block is not passed on, and `block_given?` of the superclass method is false). Any other level-1 read is
  refused.
- `RETURN` in a block is a local return (`next`).
- A block's own block parameter (`|x, &b|`) is set up in its register (`mrbbc_blk_param`): the block that
  `pr.call(args) { ... }` handed it (`mrbbc_call_any_blk`, a call of a block value with a literal block or a block value, for
  a program that does not define `call`; a break out of the handed block ends that call), and nil for a yield, an iterator
  or a call without a block, which give none. Every block function is entered through `mrbbc_yield`, which leaves the handed
  block (or nil) for the prologue just before it calls the block, so no stale block is read. A block given to the call of a
  Method object is NotImplementedError. `block_block_param.rb`.
- `RETURN_BLK` (a `return` that leaves the block, to the method the block was made in) makes the value the pending return
  of the block's home and returns the block. The home is a closure field: the frame of the method (or of the block's
  creator, for a block in a block), passed to a block as its `%4` parameter. The runtime keeps one pending return
  (`mrbbc_return_block`). After every method or block call in a method or a block, the function checks it
  (`mrbbc_unwinding`) and, if one is pending, `mrbbc_unwind_take` gives the value to its own `ret` when its frame is the
  home, and the function returns either way, so the return passes up the calls until the home takes it.
- A `return` from a block whose home is the main program ends the program: `mrbbc_unwind_top` takes the value into the
  ret of `mrb_irep_0` (the main program checks the pending return after each call, when it has such a block), and
  `mrbbc_top_exited` makes the driver print nothing, as mruby stops the script silently (`blk_return_top*.rb`).
- A return from a block of a class body: a class body is no frame a return can leave, so it raises CRuby's LocalJumpError
  `unexpected return` where the return is (`mrbbc_return_unexpected`), whenever the block runs (in the class body or later,
  from a method). The pinned mruby ends the class body there instead, so the tests carry CRuby's output
  (`class_block_return.rb` and `rterr/class_block_return.rb`, `.want`). A block that is, or is in, the block of `lambda { }`
  returns from the lambda (the pending return of the home, which the lambda's yield takes, `mrbbc_lambda_returns`). A return
  in a block within a `define_method` body leaves the defined method (see "define_method and proc"); one in a block within
  the body of a `->` lambda leaves the lambda.
- The block of `define_method(name) { }` and `define_singleton_method(name) { }` (the literal block of the call, when the
  program does not define that name; `Shared::literal_block_of`) is the body of the method it defines: its RETURN_BLK is a
  return from the block's function, as a lambda's, at any home (vm.c's RETURN_BLK of a strict proc): the nine of
  `lib/html_to_markdown.rb`'s `visit_*` bodies. `define_method_return.rb` checks it, with a return in a block nested in a
  body, against CRuby.
- LocalJumpError is a class of the runtime (a StandardError, `BC_LOCAL_JUMP_ERROR`): `rescue LocalJumpError` and
  `rescue => e` take the runtime's own raises of it (`local_jump_error_rescue.rb`).
- A `->` lambda that reads its creator's frame (not strict, so made as a block) has the lambda's arity
  (`mrbbc_lambda_arity`: ArgumentError for another count) and binds its parameters as a method does (no splat of one Array
  argument; a strict `->` lambda binds that way too). A `return` or a `break`
  in its own body leaves the lambda (`lambda_frame_return.rb`, as `lib/email/receiver.rb`'s `is_duplicate`); a return in a
  block within it leaves the lambda too (`lambda_nested_return.rb`): its home is the frame of the lambda's body.
  The literal block of Kernel#lambda (`lambda { |a, b| }` in a program that defines no `lambda`) has the same arity check
  and binding (`kernel_lambda_strict.rb`); `lambda(&blk)` of a block that is not literal is refused, and `proc { }` and
  `Proc.new { }` stay procs.
- A pending return that no frame takes is impossible in this subset: a block is only yielded during the call of the
  method it is passed to, so its home is on the stack while the block runs.

Lifetime: a closure is a heap object, and the frame of a function that makes a block is a heap frame owned by its closures
(`makes_frame_closure`), so a closure the program keeps (a method's block parameter stored or returned, a Hash default
proc) keeps the frames it reads alive; the collector traces them. A block may be called after its home returned; a
`return` or `break` out of it then has no frame to take it.

Refused by name (exit 3, `refused: opcode NAME is not lowered yet (pc N)`): every other opcode, `LOADL` of a string (`LOADL` never holds one: mruby compiles a
string literal to `STRING`), and a catch table of a shape that no rescue or ensure mode takes (`refused: ... has a catch
table`; an ensure in a class body is one). In particular `SENDB` of a name that neither the program defines nor a builtin
takes with a block (`"a".byteslice(1) { }`), `RETURN_BLK` in the main program or a class body, `BREAK` outside a block, `GETUPVAR`/`SETUPVAR` at a level or register outside the
cases above, `BLKPUSH` at a level other than those above (a yield in a block that names a block between it and the method), any other
method name, `ASET`,
a global variable that is special and not kept by the runtime (`$_`, `$;`; the last match's `$~`, `$1`, ... are lowered), `TCLASS` and
`CLASS` in a method or a block, a block with a `&nil` parameter, a method definition
whose name is not plain and not an operator, a `def` in a method's own body (one in a block, and a `def obj.m` anywhere, are lowered), and `ARGARY` other than the parameters of a method (or of a block a method
makes, at level 1 or 2) are refused. A keyword or
splat call to a builtin method that does not take one (`center(w: 1)`, `first(*a)`) is refused.
`SUPER` and `ARGARY` outside a method (the main program, a class body, or a block of one) are not refused: vm.c raises
NoMethodError `super called outside of method` when they run, and so does the lowered code (`mrbbc_no_super`).

### Fiber

`Fiber.new { }`, `resume(args)`, `Fiber.yield(args)` (from any depth of calls), `transfer(args)`, `Fiber.current` and
`alive?` are lowered, so a program like
optcarrot's PPU (a `main_loop` in a fiber whose methods call `Fiber.yield if @hclk_target <= @hclk` several calls deep) runs
natively. The fibers are stackful: each runs on its own C stack, so a yield from a method the block calls, or from a block a
runtime iterator (`times`, `each`, `map`) yields to, suspends every C frame between it and the fiber's start.

- Lowering: `Fiber.new { }` is the `new`-with-a-block call that `Hash.new { }` lowers to (`mrbbc_hash_new_blk`; the runtime
  makes a fiber when the receiver is the builtin `Fiber`). `resume`, `transfer` and `yield` with up to 14 positional
  arguments pass the argument vector (`mrbbc_fiber_resume`, `mrbbc_fiber_transfer`, `mrbbc_fiber_yield`), `alive?` its
  receiver (`mrbbc_fiber_alive`); `Fiber.current` is the zero-argument builtin `current` (`MRBBC_M_CURRENT`, as
  `Thread.current`). The runtime raises NoMethodError for any other receiver, and a program's own method of the name is
  dispatched first as for any send. `Fiber` and `FiberError` (a StandardError) are core classes of the runtime.
- `Fiber.current` and `transfer` are mruby-fiber's: on the root, `Fiber.current` is the root fiber (one object, made by
  the first call and kept, `alive?` and `==` only to itself); in a fiber, that fiber's object. Each context has mruby's
  status (running, resumed, suspended, transferred, terminated) and a resumer (mruby's `prev`). A resume makes the
  running context the fiber's resumer; a transfer does not (the fiber entered has none) and leaves the running context
  transferred, which only a transfer enters again. A transfer to the root passes its arguments to the call the root
  waits in, and a transfer to the running fiber returns them. A yield goes back to the resumer, so in a fiber a transfer
  entered it raises; the end of a block (its value, or the error that ended it) goes to the resumer, or to the root when
  there is none, whatever call (a resume or a transfer) the root waits in. The context entered frees the stack of a
  fiber that ended and raises its error.
- Values: a fiber's first resume passes its arguments to the block (a block's parameter rules: one Array argument splats
  over two parameters); a later resume's arguments are the value of the `Fiber.yield` that suspended it, and a yield's
  arguments the value of the resume (none: nil; one: itself; more: an Array). The block's value is the last resume's.
- Stacks: `MRBBC_FIBER_STACK` bytes (a compile-time `-D`; 1 MiB by default on a hosted Unix, macOS or Windows target,
  16 KiB elsewhere), allocated with `malloc` at the first resume, so a target without an MMU, `mmap` or a page size (a
  microcontroller such as the Wio Terminal's Cortex-M4F, newlib) has fibers. The stack's lowest words are a canary: every
  switch, and the start of `Fiber.yield` and `resume`, checks the running fiber's (its address is kept in a static, outside
  the heap that an overflow writes over) and aborts with `mrbbc: fiber stack overflow` when it changed. The check finds an
  overflow after the fact, and only one that wrote through the canary; size the stack for the program. On a POSIX host
  `-DMRBBC_FIBER_GUARD_PAGE=1` maps the stack with `mmap` instead, with a `PROT_NONE` guard page below it, so an overflow
  faults at once. A stack is freed when its block returns or raises, or when the collector frees a suspended fiber that
  nothing references.
- The switch: `mrbbc_ctx_swap`, a few instructions of top-level asm, on x86-64 ELF (the callee-saved registers, MXCSR and
  the x87 control word are pushed on the stack that is left and popped from the one entered) and on 32-bit Arm compiled
  as Thumb-2 (Armv7-M, Armv7E-M, Armv8-M mainline, Armv7-A/R: r4-r11 and lr, a pad word for 8-byte alignment, and s16-s31
  when the float ABI is hard or softfp); elsewhere, or built with `-DMRBBC_FIBER_UCONTEXT=1`, `swapcontext`. A target with
  neither (Thumb-1 such as the Cortex-M0, or a libc without `<ucontext.h>`) builds without fibers: `Fiber.new` raises
  NotImplementedError. Under AddressSanitizer the switch tells ASan about the stacks (`__sanitizer_start_switch_fiber`).
- Per-stack state: the runtime state that belongs to one stack is saved at each switch and loaded from the context entered
  (`ExecCtx`): the collector's frame chain (`gc_top`), the helpers' protected values (each fiber has its own array), the
  innermost protected region (`runtime_guard`, so a raise longjmps on its own stack only), the pending return or break, `$!`
  and its stack, and the alias owner of the call being made.
- Exceptions: the block runs inside `mrbbc_protect` on the fiber's stack. An error that leaves it ends the fiber (`alive?`
  is false) and the resume raises it again in the resumer (the error's class and message, as every runtime error is
  carried). A `break` out of the block is mruby's `break from proc-closure (LocalJumpError)`; a `return` is a LocalJumpError.
  Errors are CRuby's: `attempt to resume a terminated fiber`, `dead fiber called` (a transfer), `attempt to resume
  the current fiber`, `attempt to resume a resumed fiber (double resume)`, `attempt to resume a resuming fiber`, `attempt
  to resume a transferring fiber`, `attempt to transfer to a resuming fiber`, `attempt to yield on a not resumed
  fiber` (on the root, in a fiber a transfer entered) (FiberError),
  and `tried to create Proc object without a block` (ArgumentError) for `Fiber.new` with none. mruby's `can't cross C function boundary` has no
  counterpart: every switch is stackful.
- The collector: the running context's roots are the globals, as without fibers. The contexts switched out on the way to the
  running one (its resumer, the resumer's resumer, ...) and the root (which a transfer may have left) are always roots:
  their frame chains and saved values, or, under `MRBBC_GC_CONSERVATIVE`, their stacks from the saved stack pointer to the
  top (the switch leaves the callee-saved registers on the stack), and the conservative scan of the running stack ends at
  the running fiber's top. Any other fiber that is switched out (suspended by a yield, a transfer or a resume of another)
  is traced through its `Fiber` object (an instance of `Fiber` whose hidden `fiber` ivar is a foreign value with a mark
  function), its resumer's object with it, so one that nothing references is collected, stack and all.
- Not lowered: `resume` and `transfer` with a splat or keyword arguments, Enumerator's external
  iteration. `Thread.current[]` is one table shared by every fiber (CRuby's is fiber-local), and a yield inside `inspect`
  of a nested Array would share its recursion guard. A fiber's stack does not grow: deep recursion in a fiber past
  `MRBBC_FIBER_STACK` aborts at the next check of the canary (or faults on the guard page).
- Tests: `fiber_basic.rb`, `fiber_nested_yield.rb` (the PPU pattern, a generator through `map`, a yield 30 calls deep),
  `fiber_exception.rb` (rescue and ensure across a yield, an error through resume, nested fibers, the FiberErrors) and
  `fiber_gc.rb` (fibers that allocate while others are suspended, and 200 dropped suspended fibers), `fiber_current.rb`
  (the root and nested fibers, `==` and `equal?`), `fiber_transfer.rb` (arguments and values both ways, to the root and to
  itself, a ping-pong, a chain, a block that ends after a transfer, a yielded fiber transferred to),
  `fiber_transfer_errors.rb` (the FiberErrors, and an error in a transferred fiber raised in the root) and
  `fiber_transfer_gc.rb` (workers that allocate while the root waits in a transfer, a resumer left by a transfer, 150
  dropped transferred fibers), and `rterr/fiber_dead.rb`, `rterr/fiber_yield_root.rb`, `rterr/fiber_raise.rb`,
  `rterr/fiber_resume_transferred.rb`, `rterr/fiber_transfer_resuming.rb`, `rterr/fiber_transfer_raise.rb`. The pinned mruby has mruby-fiber, so they compare with its output.
  They pass in the three layouts, under `MRBBC_GC_THRESHOLD=1`, with `-DMRBBC_GC_CONSERVATIVE=1`, with
  `-DMRBBC_FIBER_UCONTEXT=1` and under `-fsanitize=address`. `tests/mrbbc/runtime/fiber_test.c` drives the same API from C
  (values both ways, a yield 40 C frames down, doubles and integers live across switches, two fibers interleaved, an error
  through resume, 300 dropped suspended fibers, and an overflow that must be reported): `tests/mrbbc/runtime/run.sh` runs
  it with heap stacks, the guard page and `swapcontext`, and `tests/mrbbc/runtime/fiber_arm.sh` (CI's "fibers on 32-bit
  Arm" leg) runs it as Thumb-2 under `qemu-arm` in every layout and compiles `mrbrt.c` for bare-metal Cortex-M4F, M4 and
  M0 with newlib, checking that the M4F object needs no `mmap` or `ucontext`.

### The printed result

The value a program prints is the value its `RETURN` returns, which mruby compiles from the last expression of the
top level. The reference is the pinned mruby on the same file with the last line replaced by `p(<that line>)`, so each
value program ends in one expression on one line. The driver prints the value the way `p` does: nil, true, false, the
decimal integer, a string as its `inspect` (the named escapes, `\#` before `#{`, `#$` and `#@`, and `\xHH` for any other
byte outside printable ASCII), a symbol as `:name`, and an array as `[e1, e2]` with the same rule for each element.

### Runtime errors

An uncaught error exits 1, and the last stderr line is `NAME: MESSAGE (CLASS)`. The suite compares the text after the
last `: ` of that line with the same text from mruby (its last line is `file:line: MESSAGE (CLASS)`, or
`file:line:in OP: MESSAGE (CLASS)`). The messages follow CRuby's, with a method error's receiver named by its
class (probed, not taken from the sources):

| Case | Message |
| --- | --- |
| nil, true or false receiver of `+ - * / < <= > >=` | `undefined method '+' for NilClass` (NoMethodError); the class names are `NilClass`, `TrueClass`, `FalseClass` |
| integer `/` by zero | `divided by 0` (ZeroDivisionError) |
| integer `+ - * /` with nil, true or false | `nil can't be coerced into Integer` (TypeError) |
| integer `+ - * /` with a string, an array or a symbol | `String can't be coerced into Integer` (TypeError); the class name |
| integer `<` (and the other comparisons) with a non-number | `comparison of Integer with nil failed`, `comparison of Integer with String failed` (ArgumentError) |
| Float `+ - * / **` with a non-number | `nil can't be coerced into Float`, `String can't be coerced into Float` (TypeError) |
| Float `< <= > >=` with a non-number | `comparison of Float with nil failed` (ArgumentError); the class name for a string, an array or a symbol |
| Float `to_i` or `round` of NaN or an infinity | `NaN`, `Infinity` or `-Infinity` (FloatDomainError) |
| string `+` with anything but a string | `no implicit conversion of Integer into String` (TypeError); nil, true and false by their names |
| string `*` with a negative integer | `negative argument` (ArgumentError) |
| string `*` with a non-integer | `no implicit conversion from nil to integer`, `no implicit conversion of Array into Integer` (TypeError) |
| string `<` (and the other comparisons) with anything but a string | `comparison of String with nil failed`, `comparison of String with 1 failed` (ArgumentError) |
| string `-` and `/` | `undefined method '-' for String` (NoMethodError) |
| array `+` with anything but an array | `no implicit conversion of Integer into Array` (TypeError) |
| array `/` and the comparisons | `undefined method '/' for Array` (NoMethodError) |
| symbol `+` and the other arithmetic | `undefined method '+' for Symbol` (NoMethodError) |
| symbol `<` (and the other comparisons) with a non-symbol | `comparison of Symbol with 1 failed` (ArgumentError) |
| `[]` on nil, true, false or an integer | `undefined method '[]' for NilClass` (NoMethodError) |
| `[]=` (SETIDX) with a negative index below the start of an array | `index -3 too small for array; minimum: -2` (IndexError) |
| `size` or `length` on nil, true or false, and `length` on an integer | `undefined method 'size' for NilClass` (NoMethodError) |

`==` never raises on these values.

An error with an empty message prints as `NAME: CLASS`, as mruby's error printer does (its `mrb_exc_get_output` gives the
class alone then).

### Explicit errors

`raise` and `fail` of a self call the program does not define lower to an uncaught exception (`mrbbc_raise_call`), with
0-2 positional arguments and no keywords, splat or block. A String raises RuntimeError with its bytes, a class raises
`exception object expected` (Exception: no class of the program can be an exception, since there is no Exception in the
world), and any other first argument is `exception class/object expected` (TypeError), as `mrb_make_exception` gives. The
`.new` is still arity-checked: the instance is made and its initialize counted, but never run, so a wrong count is
mruby's ArgumentError. A program-defined `raise` keeps its normal dispatch for explicit receiver calls; a self call to
one the program also defines is refused, as any redefined Object method is (see "Methods"). On this path there are no
initialize side effects (rescue of the raised object is lowered; see "Rescue, exception objects" below); keyword, splat, block and longer forms are refused, as is
an explicit receiver call (private in mruby). `raise_*.rb` and their refusal cases check these paths.

Messages the runtime does not reproduce as mruby does are not in the table: an integer overflow (see the deviations),
`Array#-` and `Array#*`, indexing or assignment with a range, and `String#[]=`. Those exit with a `NotImplementedError`
whose message says so, never with a value.

### `case` on literals (CASE_LIT) and `x == :name` (SYM_EQ)

mrbc makes a `when` of a literal its load, a `MOVE` of the subject and a `SEND` of `===`. Where that is the core's `===`, the
lowering tests it in place (the word layouts, without `--no-ic`):

| Literal | Test | What still calls `===` |
| --- | --- | --- |
| Symbol, `nil`, `true`, `false` | the subject's word is the literal's; the load, the `MOVE` and the send are left out | nothing |
| small Integer | the subject is a small integer: the words are compared | a Float, a Bignum, any other subject |
| String | `mrbbc_case_str`: the bytes of a String subject, false for any other builtin value; no String is made for the literal | an object (its `==` may run) |

The jump after the `===` tests the answer's bool register (Fused). `x == :name` with the Symbol loaded just before compares the
words too, and a small integer or another Symbol is not equal; the other left operands go on to the operator's call.

**SYM_IC.** The word of a Symbol literal is kept in a cell of the name (`mrbbc_symicN`) after its first load: a Symbol's word
never changes. Before, each load called `mrbbc_sym`.

**When it is off** (`case_eq_is_core`, a closed-world rule): in a module (`--module`), and when a program could give `==` or `===`
to a core class: a top-level def, a def in a module, a singleton or a block, a def in one of the core classes a literal can be
(or their ancestors), an alias, a native, a `define_method` of the name, or a name made at run time. An `==` of the program's own
classes does not turn it off.

Nanoseconds for one `case` of five `when`s (a loop over an Array, 2 to 5 million subjects):

| | Before | Now | CRuby 3.3 |
| --- | ---: | ---: | ---: |
| Integers | 9 | 9 | 30 |
| Symbols | 86 | 10 | 35 |
| Strings | 76 | 21 | 55 |

**CASE_GUARD.** In a large program that proof always fails somewhere (one module with an `==`, one name made at run time), so there the runtime
tells: `mrbbc_rt_case_eq` is 0 while no method table gives a literal's class an `==` or an `===`. Any change of the tables that could (a def
of a name that starts with `=`, a prepend, a removal) sets it to 1, and the next lookup that misses its cell asks the
tables again (`case_eq_settle`: 0, or 2 for a program with its own). The lowering puts the same tests in place behind a load of the flag,
and the call after them for the other values. It is off in module mode, without the inline caches, with `--no-case-guard`, and in a program
with a visible def in one of the literals' classes, whose guard would never pass. In Discourse's pages 59% of the sends that ended in a
builtin were such an `===`. `lower/case_guard.rb` redefines `===` in the middle of a program.

`lower/case_literal.rb` has the values, `case_literal_*_eqq.rb` the programs with an `===` of their own, and `lower/run.sh` checks
that the call is gone in the one and there in the other. A module that is prepended to a core class is not looked up for a
builtin receiver, before this rule or with it (`prepend` in `Symbol` of a module with `===`).

### Regexp and String patterns

A Regexp is a runtime object (`MRBBC_REGEXP`) holding its compiled Onigmo pattern in the Ruby syntax, its source and its
flags (IGNORECASE 1, EXTENDED 2, MULTILINE 4). A regex literal is `compile(str, "letters")` in mruby 4.0's bytecode, lowered
as `Regexp.new` when its receiver is the builtin Regexp (`mrbbc_regexp_compile_check`). Regexp.new's options follow
mruby-onig: an Integer, `true`, or a String with the letters i, x and m. An invalid pattern raises RegexpError with the
message of mruby-onig.

Onigmo 6.2.0 is linked statically: `tests/mrbbc/runtime/onigmo.sh` unpacks the vendored tarball
(`3rd/mruby-onig-regexp/onigmo-6.2.0.tar.gz`) into `build/mrbbc-onigmo` and builds `libonigmo.a` once. Each build path that
compiles `mrbrt.c` passes its include directory and archive, so the runtime needs no shared library on the target.

Lowered: `=~`, `match`, `match?` and `===` of a Regexp (and `"text" =~ /re/`, `"text".match(/re/)`), the MatchData `[]` with
an Integer index, `captures`, `pre_match`, `post_match`, `source`; and `sub`, `gsub` (a Regexp or a String pattern, a String
replacement with `\0`..`\9` and `\\`), `scan` and `split` (a pattern and optional numeric limit). Positive split limits
count fields rather than captured groups; negative limits preserve trailing empty fields, and zero drops them.
A limit of one returns the unsplit receiver (or an empty array for an empty receiver) without inspecting the pattern.
Positions are byte offsets, and an empty match steps
over one UTF-8 character, as mruby-onig does. The string methods follow mruby-onig's loops (the split is MRI's).

The block forms are lowered too (`mrbbc_blk_misc`): `sub`, `gsub`, `sub!` and `gsub!` of a pattern with a block (the block
gets each matched String and its value's `to_s` replaces the match; the bang forms change the receiver and give nil when
nothing matched), and `scan` with a block (each match yields the matched String, or the Array of its groups; the receiver).
`sub!` and `gsub!` with a String replacement are lowered as well (`mrbbc_send_more`). The search runs on a copy of the
receiver, so a block that changes the receiver does not move it; each match's MatchData shares that copy, so a gsub with a
block stays linear in its matches.

The last match: `=~`, `match`, `===` and the block forms above set it (nil when there is no match; `match?` leaves it alone),
and `$~`, `$1`..`$9`, `$&`, `` $` ``, `$'` and `$+` read it (`mrbbc_match_global`; `$+` is the last group that matched, as
CRuby's). The runtime has one last match for the program, where CRuby's `$~` belongs to a method and its blocks, so the
lowering keeps it for the methods that read it (OWN_MATCH, `match_plan`). Such a method has a slot in its frame. Before a call
of a name that is none of the core methods that match, `mrbbc_match_hold` takes the last match into the slot, and before the
next instruction that matches or reads it `mrbbc_match_unhold` puts it back, so nothing a callee matches is seen. In a method
without a loop, that is only done between its first match and its last read. A sub, gsub or scan without a block sets the last
match only after an unhold, because the MatchData copies its subject: where no method can read it, it is not made. What is left
different from CRuby: a callee that matches and then yields to a block that reads `$1` shows the block its own match, and a
call with a literal block that itself matches is not guarded. `own_match.rb` and `regex_block_forms.rb` check these against
CRuby (`.want`: mruby has one last match, and mruby-onig's `$+` is the last group even when it did not match).

Lowered String builtins (one runtime entry per family: `mrbbc_str_one`, `mrbbc_str_any`, `mrbbc_str_chomp`, `mrbbc_str_idx`, ...): `include?`, `start_with?` and `end_with?` (any count of String arguments),
`delete_prefix` and `delete_suffix` (one String), `chomp` (no separator, or one String separator), `strip`, `lstrip` and
`rstrip`, `bytesize`, `ord` (the first byte, `ArgumentError` for an empty string), `valid_encoding?` (the bytes walked as
UTF-8, as the encoding gem's `str_valid_enc_p` gives), `bytes`, `index` and `rindex` (a String and an optional Integer
offset, byte-based), `byteslice` (one or two Integers), `partition` (one String), `getbyte` (one Integer) and `casecmp`
(one String, nil for any other). Also lowered: `Array#join` with a separator (`mrbbc_join`; nil, or a String, as
`mrb_get_args "|S!"` gives, between every element past the first at every level, as `join_ary` does; a block is ignored,
as mruby's does). An Array receiver is required (NoMethodError otherwise); a non-String separator is
`no implicit conversion of X into String` (TypeError). A String receiver is required (NoMethodError otherwise); a non-String argument is
`no implicit conversion of X into String` (TypeError) and a non-Integer index `no implicit conversion of X into Integer`, while a Float
index truncates (RangeError out of range for NaN, infinite and huge ones). `string_*.rb` and their `rterr` cases check
these paths, including a program-defined name (the explicit call still takes the builtin) and dynamic `send` names.

Lowered Hash and Array accessors (`mrbbc_acc_fn`): `Hash#fetch` (a key and an optional default; a missing key without one
is `key not found: ...` (KeyError)) and `Hash#delete` (the value, nil when missing; a frozen
hash cannot be modified, as `hash_modify` gives), each without a block; `Array#fetch` (an index and an optional default,
`index %i outside of array bounds: %i...%i` (IndexError) without one, as `__fetch` gives) and `Array#delete` (the last `==`
element, nil when none; no frozen check, as `mrb_ary_delete` gives), each without a block; and two-argument `Array#[]`
(beg and len, as `mrb_ary_aget` gives). A block form of fetch and delete would run it, so the lowering refuses one; a
block given to `[]` is ignored, as mruby's does. A Hash or Array receiver is required (NoMethodError otherwise); a
non-Integer slice index is `no implicit conversion of X into Integer` (TypeError) and a Float one truncates (RangeError out of
range). `acc_*.rb` and their `rterr`/`err` cases check these paths.

Also lowered: `Array#include?` using the runtime's existing element equality (including a program object's `==` and
its pending nonlocal returns), and zero-argument `Array#pop` (nil when empty, FrozenError on a frozen receiver even
when empty). The counted form `pop(n)` is CRuby's (the last n elements as an Array; the pinned mruby has none, see
`lower/mrbc_rb_builtins.want`). The element being compared by `include?` is rooted independently
so its equality method can mutate the receiver. The existing equality limitations still apply, including Hash equality.

Refused: a block form of split, a Hash replacement, the assignment of `$~`, a `byteslice` with a Range,
`Regexp.escape` and the other class methods, a named group reference (`\k<name>`), and
`split(" ")`. A Hash or a non-String replacement, and `=~`, `match` and `match?` with a String pattern, raise
NotImplementedError at run time (mruby compiles the String as a Regexp there, which is not lowered).

### Builtins of any argument count (`mrbbc_send_more`)

The builtins optcarrot's ROM loading, PPU and option parsing use (`optcarrot_builtins.rb` checks them against mruby):

- `slice!(index)`, `slice!(start, length)` and `slice!(range)` of an Array or a String (the part `[]` gives, removed from the
  receiver; nil and nothing removed when `[]` gives nil). A String's positions are bytes: a UTF-8 String with a non-ASCII
  byte, and a String or Regexp argument, raise NotImplementedError.
- `Array#rotate` and `rotate!` (an optional count, negative or past the length too): `rotate!` works in place by three
  reversals, with no allocation, for the PPU's `@bg_pixels.rotate!(8)` per scanline.
- `unshift` and `prepend` of any number of arguments, and of a splat (`unshift(*args)`: the splat's Array is copied first).
- `tr`, `tr!`, `tr_s` and `tr_s!` of an ASCII set (ranges `a-z`, a leading `^` negates a set of more than one character, a
  backslash escapes; the last character of the replacement stands for the positions past its end, and an empty one
  deletes; a multi-byte character is in a negated set only). The bang forms give nil when nothing changed.
- `Array#zip(*others)` with and without a block (the others must be Arrays), and `Array#transpose` (`element size differs`
  (IndexError) for rows of different lengths).
- `File.extname` and `File.basename` of one path. `File` is a constant without the libuv runtime too (its I/O still raises
  NotImplementedError there).

### Mruby core builtins of the Discourse census (`mrbbc_core_more`)

Builtins the Discourse census named most among the refused mruby core methods, on the receivers they have in mruby (any
other receiver is NoMethodError at run time, as with every builtin here; a name the program defines dispatches first):

- `Exception#backtrace`: an Array of Strings, or nil for an exception from `new` that was not raised yet. The runtime
  keeps no source locations, so a raised exception's Array has one String, the program's
  name: the stand-in for "file:line" that an uncaught error prints too (a deviation, below).
- `Exception#exception`: the exception itself without an argument or with itself; with a message (any object) or nil, a clone of it
  (its instance variables, and so its backtrace) with that message, as CRuby's `exc_exception` (the pinned mruby's clone has
  no backtrace). A class receiver (`ArgumentError.exception`, `Klass.exception("msg")`) is `new` of the same arguments,
  through the class's own `initialize` when it has one (tests/mrbbc/lower/exception_class_exception.rb), of up to 14
  positional arguments or a splat of any number. Keywords at the call are a positional Hash, the last argument, as CRuby's
  (its `exception` is a C function of `*args`: `Klass.exception(1, k: 2)` is ArgumentError for `initialize(a, k: nil)`); an
  empty `**h` is no argument (exception_class_exception_splat.rb). An instance's `exception` of two or more is
  ArgumentError, as CRuby's.
- `reverse_each` without a block, of an Array or a Hash: an Array of the elements (a Hash's `[key, value]` pairs) from the
  last to the first, which the chained call takes (`versions.reverse_each.detect { ... }`), as the other blockless
  iterators here give the Enumerator's `to_a`; a Range's raises NotImplementedError.
- `Comparable#clamp(min, max)` and `clamp(range)` of an Integer, a Float or a String (CRuby's `cmp_clamp`: nil is no bound,
  `min argument must be less than or equal to max argument`, `cannot clamp with an exclusive range`, `wrong argument type
  X (expected Range)`, and `comparison of X with Y failed`, with Y by its inspect for nil, true, false, an Integer, a
  Symbol or a Float, as `rb_cmperr`); the pinned mruby has no clamp, so `clamp_values.want` and `rterr/clamp_*.want` are
  CRuby's. An object's clamp (its `<=>`) raises NotImplementedError.
- `Integer#truncate(ndigits)` and `Float#truncate(ndigits)`: an Integer is itself for ndigits >= 0, and is cut toward zero to
  a multiple of `10 ** -ndigits` (0 past 18 digits) otherwise; a Float is truncated to an Integer and then so for ndigits
  <= 0, and for ndigits > 0 it is CRuby's `rb_float_floor` (positive) or `rb_float_ceil` (negative): the Float itself when it
  has no more digits than ndigits, 0.0 when ndigits cuts them all, else the scaled product's floor (ceil), corrected by one
  unit when the product rounded across it (`0.29.truncate(2)` is 0.29; the pinned mruby's is 0.28, so
  `truncate_digits.want` is CRuby's). A Bignum's to negative digits raises NotImplementedError. truncate takes 0..1
  arguments: more is mruby's ArgumentError (`mrbbc_arity_fail`), as `Hash#key` without its argument and
  `Module#ancestors` with one are.
- `select!`, `keep_if` and `filter!` of an Array or a Hash with a block: the entries the block is falsy for are removed in
  place (a Hash's block gets the key and the value); `select!` and `filter!` give nil when none was removed, `keep_if` the
  receiver. A frozen receiver is FrozenError before the block runs, and a `break` keeps the entries not visited yet, as
  CRuby's (the pinned mruby's select! replaces the receiver only at the end; `keep_if_select_bang.want` is CRuby's).
- `Hash#merge!` with keyword pairs and no positional argument (`h.merge!(db: 1)`, and `merge!(**h)`): the pairs are set into
  the receiver, as `merge` with keyword pairs builds its other Hash.
- `IO#close`, `IO#closed?` and `IO#rewind` of a File.open's IO and the standard streams (`mrbbc_host_send`): see "Rescue,
  exception objects, Struct and File.open".
- `Array#sort!` without a block (`mrbbc_ary_sort_bang`: sort's order, in place; FrozenError for a frozen receiver), and
  `Array#push(*ary)` with a splat among the arguments (`mrbbc_ary_push_splat`: the arguments' Array copied first, so
  `a.push(*a)` doubles a).
- `Array#sample` and `sample(n)`, `rand`, `rand(n)` and `rand(a..b)` of self, and `class_variable_get(name)`,
  `class_variable_set(name, value)` and `class_variable_defined?(name)` of a class or a module: the Random and class
  variable reflection forms (`random_fn`, `core_extra`). `class_variable_defined?` also takes a String name (`mrbbc_cvar_call`:
  CRuby's `'x' is not allowed as a class variable name` (NameError) without the @@).
- `proc.call(args, **kw)` of a block value or a Method: see "class_eval blocks" (`mrbbc_call_kw`).

- `start_with?(*prefixes)` and `end_with?(*suffixes)` with a splat (`mrbbc_str_any_splat`: the splat's Array is the
  prefixes, as `mrbbc_str_any` takes listed ones), and both of a Symbol too (its name, as CRuby's Symbol#start_with?; the
  pinned mruby's Symbol has neither).
- `String#squeeze(*sets)` and `squeeze!(*sets)` (`mrbbc_str_squeeze`): a run of one character in every set (any character
  without a set) becomes one; the sets are `count`'s (ASCII, `^`, ranges; a multi-byte character is one character, in a
  negated set only), so `"ééaa".squeeze` is `"éa"` as CRuby's (the pinned mruby squeezes bytes). `squeeze!` raises
  FrozenError for a frozen receiver before anything else and gives nil when nothing changed. `String#codepoints`
  (`mrbbc_str_codepoints`): a UTF-8 String's code points (CRuby's ArgumentError `invalid byte sequence in UTF-8` for a
  broken one, where the pinned mruby gives -1), a BINARY or US-ASCII String's bytes.
- Kernel `hash` of self (a program that does not define `hash`): the explicit `self.hash`, Object#hash, the one Hash keys and
  `eql?` use (a Struct's or a Data's of its members).

- By the same table (`core_more_method`), as CRuby's: `gcd`, `lcm`, `gcdlcm`, `remainder`, `pred`, `next_float`,
  `prev_float`, `Integer.sqrt`; `hex`, `oct`, `prepend` of several, `upto` of Strings; `assoc`, `rassoc`, `fetch` with a
  block, `repeated_permutation`, `repeated_combination`; `fetch_values`, `store`, `shift`, `replace`, `flatten`,
  `transform_keys` with a Hash, `merge` of several; `Range#overlap?`, `cover?` of a Range (tests/mrbbc/lower/core_*_more.rb).
- `sum` compensates its Floats as CRuby's (Kahan-Babuska from the first Float), so `[0.1, 0.2, 0.3].sum` is 0.6.
- `Class#inherited` runs for a class body and `Class.new`, before the body (inherited_hook.rb).
- `&x` calls `to_proc` of a Hash or of an object once, before the call (`mrbbc_to_block`, block_to_proc.rb).

`core_forms_more.rb`, rterr/ary_sample_negative.rb and rterr/cvar_get_bad_name.rb (CRuby's run and errors: the pinned mruby has
no sample or class_variable_get) cover these.

### CRuby core builtins of the Discourse census (`mrbbc_core_extra`, `mrbbc_random`, catch and throw)

Methods the Discourse census named among the refused CRuby core ones, with CRuby 4.0's semantics (the pinned mruby lacks
them, so their tests have CRuby `.want` files):

- `catch(tag) { }`, `catch { |tag| }` and `throw(tag[, value])` (self calls of a program that defines neither;
  `mrbbc_catch`, `mrbbc_throw`). The catch runs its block in a protected region (`mrbbc_protect`) with a record of its tag
  on the running context's catch chain (each fiber has its own, as CRuby's catch does not take another fiber's throw). A
  throw finds the innermost catch of the same tag object (identity, as CRuby compares tags) and raises an error of the
  internal kind `#<throw>`, which has no exception object: no rescue clause matches it (`rescue Exception` included), each
  ensure clause on the way runs, and the catch takes it and gives the thrown value (nil without one). A tag no catch has is
  `UncaughtThrowError` (an ArgumentError, "uncaught throw :tag", the tag's inspect); its `tag` and `value` readers are not
  lowered. A break, next or return out of the catch's block passes through as out of any block.
- `Exception#cause`: a raise of a new error (`mrbbc_raise`, which every runtime error takes, and Kernel#raise) while `$!` is
  an exception (a rescue clause, an ensure clause during an error, a method either calls) makes its exception object at
  once and records `$!` in its hidden ivar "cause", as CRuby's raise; a raised exception object keeps a cause it has, and
  is never its own cause. `raise X, msg, cause: e` gives the cause (`cause: nil` none; `mrbbc_raise_cause`); a cause with
  no other argument and a cause that is not an exception are CRuby's ArgumentError and TypeError. A re-raise (an unmatched
  rescue, an ensure's RAISEIF, a bare raise) and a throw change no cause; an uncaught error does not print its cause.
- `Exception#set_backtrace` (an Array of Strings, a String as an Array of it, or nil; anything else is CRuby's TypeError)
  sets what `backtrace` gives. `backtrace_locations` is an Array of one Thread::Backtrace::Location, the stand-in that
  `backtrace`'s one String is: path and absolute_path the program's name, lineno 0, label and base_label `"<main>"` (and
  set_backtrace does not change it, as CRuby's does not for Strings). `full_message` (no keywords) is CRuby's text without
  highlighting: `LOCATION: MESSAGE (CLASS)` (the message's first line, the class, then its other lines), `unhandled
  exception` for an empty message, then a `\tfrom LINE` line for each further backtrace entry, each line ending in a
  newline; LOCATION is the backtrace's first entry.
- `caller(start = 1, length = nil)` and `caller_locations` (self calls): the runtime keeps no call frames, so each is an
  Array of the one stand-in frame (a String of the program's name, or the Location above) for any start, and empty for a
  length of 0; a negative level or size is CRuby's ArgumentError, and a Range argument raises NotImplementedError. A program
  can count on the types (`caller_locations(1, 1).first.lineno` is an Integer), not on the entries.
- `class_variable_get`, `class_variable_set` and `class_variable_defined?` of a class or module (and of self in its
  methods), with the class variables GETCV and SETCV use (the class's and its superclasses'); a name that is not `@@` and
  an identifier is CRuby's NameError, neither a Symbol nor a String its TypeError, and a missing one "uninitialized class
  variable @@x in A". `class_variables(inherit = true)`: the names, the class's own first, each in the order it was set.
- `const_set(name, value)` of a class or module: a constant name (CRuby's "wrong constant name" otherwise), set as SETCONST
  sets it (a class value is named by a top-level constant). `remove_instance_variable(name)`: the removed value, or CRuby's
  NameError "instance variable @x not defined" (and a bad name's NameError, as instance_variable_get's).
- `instance_methods(inherit = true)` and `public_instance_methods` of the program's classes and modules: the names of the
  public and protected (public only) methods an instance answers, the class's own first in the order they were defined,
  then its ancestors' up to Object, each once; a private method hides its name. Object's and Kernel's builtin methods are
  not listed for a class of the program, so with inherit the list is the program's methods only. Object and the core
  classes of `mrbbc_core_methods` list the program's methods of the class, then CRuby's names (`core_instance_methods`);
  `private_instance_methods` of them, and a core class without a line, raise NotImplementedError. `Object#methods` is not lowered (route_matcher.rb's `methods` is its own
  attr_reader, which a self call of an Object method name refuses, see "Methods").
- `Kernel#rand` and `srand`, `Random.new(seed)`, `Random.rand`, `Random.srand`, `Random#rand` and `seed`, and
  `Array#shuffle`, `shuffle!` and `sample` with an optional `random:` (`mrbbc_random`): CRuby's MT19937, seeded as CRuby's
  rand_init (a seed of one 32-bit word, its absolute value, by init_genrand; a longer one by init_by_array of its words
  without a top word of 1), so a seeded generator gives CRuby's numbers (`random_seeded.rb` compares them): an Integer
  bound is limited_rand's masked retry, a Float genrand_res53, an Integer Range its start plus a limited value, and
  shuffle and sample draw as array.c does (sample's one, two and three by their formulas, up to ten into a sorted list,
  more by a partial Fisher-Yates). Kernel#rand takes a bound's absolute value and a Float's Integer part, and gives a Float
  for 0 or nil; Random#rand's 0 or negative bound is CRuby's ArgumentError "invalid argument - 0". The default generator
  is seeded from the clock when first used (CRuby reads the system's entropy), so an unseeded program can count only on the
  numbers' ranges (`random_props.rb`). A Random keeps its state in a hidden String ivar. A Bignum seed or bound raises
  NotImplementedError, and a Float Range is the runtime's (it makes no Range of Floats).
- `lazy` of an Array, a Hash or a Range of Integers (an endless one too): an Enumerator::Lazy whose stages are `map`,
  `select`/`filter`, `reject`, `filter_map`, `take_while`, `take(n)` and `each_slice(n)` (each a new Lazy), run by `first`,
  `first(n)`, `to_a`, `force`, `each { }` and `find`/`detect` one element at a time through the stages, as CRuby's: a block
  runs only for the elements that reach it, and the run stops once a take has its count, a take_while's block is falsy, or
  first has what it needs (an each_slice passes its last, shorter slice on at the source's end). A break or a return out of
  a stage's block while first, to_a or force runs it is a LocalJumpError (CRuby's return would leave the block's method).
  `eager`, `next`, `with_index`, `uniq` and the other Lazy methods, and a program object's lazy, are not lowered.
- `Symbol =~ Regexp` matches the Symbol's name (`instance_methods.find_all { |m| m =~ /\Acheck_/ }`), and `sort` of
  Symbols compares their names.
- `respond_to?(name)` and `respond_to?(name, include_all)`, of a receiver or as a self call (the main object's too;
  `mrbbc_respond_to`): as CRuby's, a private or protected method of the program answers true only with a truthy
  include_all (the pinned mruby counts them either way). A builtin name is still the run-time NotImplementedError of
  `mrbbc_reflect`.
  The name may be one the program builds at run time. The lowerer's default (`--no-sym-names`) keeps no string for a name
  the program only defs, so a program keeps every method name's string when it lists its methods (`instance_methods`,
  `methods` and their kin) or passes a name that is not a literal to `respond_to?`, `method_defined?` (and its
  public/private/protected forms), `instance_method`, `public_instance_method` or `method`; a String literal there keeps
  that one name. A name the program gives one of these with `alias` or `alias_method` counts as the method does, and so
  does `instance_method(:respond_to?)` (the UnboundMethod is called with any name). A tested method reached by a send
  whose own name is computed (`obj.send(m, name)`) is not seen: a def-only method answers there as one without a name
  (false). The declarations that look a method up by name count the same way when called plainly with a name operand
  that is neither a literal nor another declaration's value (`private def m`): `remove_method`, `undef_method`,
  `alias_method` (its old name), `private`, `public`, `protected`, `module_function`, `private_class_method`, and
  `define_method` (its name replaces the def of that name). A send of one by a literal name (`send(:remove_method,
  name)`, `send(:private, name)`) counts as the call does. Other programs' symbol tables hold no such strings.
  `--literal-respond-to` says that `respond_to?` is only given names the program wrote (a literal, wherever it came from), so a
  computed operand of it keeps nothing; a name made at run time is then a NotImplementedError. (The flag of the same name of
  `scripts/mrbbc-used-builtins.rb` says it to the runtime's method lists.)
  A method whose name the runtime itself looks up (`to_ary`, `coerce`, `first`: `mrbbc_runtime_names.inc`, written by
  `scripts/mrbbc-runtime-names.rb`) keeps its string in any mode, and so does a private or protected one, for its NoMethodError;
  `--no-private-names` drops those (the error shows `<sym>`).
- `--no-enumerable-mixin` leaves out the forwarding methods a program class that includes Enumerable gets, for a world whose
  classes only call them where the lowering sees it; a call that needs one is then a NoMethodError.
- On a Thumb target, `mrbbc_user_call_kw`'s table holds an `attr_*` method as `(name << 3) | 2` (reader) or `| 6` (writer)
  in place of a function's address (whose bit 0 is set), so an accessor needs no function of its own there.
- `method_defined?(name)` and `method_defined?(name, inherit)` of a class or module (`mrbbc_mod_query`): as CRuby's, true
  for a public or protected instance method only (the pinned mruby counts a private one too), whether the method is the
  class's own, inherited, an included module's, an `attr_*` or a `define_method` one; one made private later (`private
  :name`) or removed by `undef_method` is none, and a falsy `inherit` looks at the class itself. The builtin methods of
  the core classes and modules (and of their subclasses, and of a class that includes the module) answer from
  `mrbbc_core_methods.inc`: CRuby 3.3's public instance methods of each, its own and its ancestors' with a line there
  (each name is stored once, for the class that defines it), generated by
  `scripts/mrbbc-core-methods.rb` (a name there need not be one the runtime runs). `respond_to?` of a value of such a
  class reads the same lists for a name it has no answer of its own for. A core class without a line (the exception
  subclasses' own methods, `Thread::Mutex`, ...) has Object's only. A class's singleton class
  has `new` and `allocate` as public methods and the hooks as private ones. `method_defined_core.rb`,
  `core_method_lists.rb`.
- `Integer(x[, base], exception: flag)` and `Float(x, exception: flag)` (self calls; `mrbbc_kernel_conv_kw`): the one keyword
  is `exception`, true or false (CRuby's `unknown keyword: :k` and `expected true or false as exception: v` otherwise);
  false gives nil for a value that does not convert (an invalid String, nil, a value of no conversion, NaN or an
  infinity for Integer, a base with a non-String), while a bad radix still raises. Without it, both raise CRuby's errors:
  `can't convert X into Integer` (TypeError) for nil, true, false, a Symbol, an Array, a Hash, a Range, a class or a
  program object with no `to_int`/`to_i` (`to_f` for Float), `invalid radix N`, `base specified for non string value`, and a
  base that is not an Integer or a Float is CRuby's TypeError. Float's String is CRuby's grammar (a sign, digits with an
  underscore only between two, a point with digits on either side, an exponent): `"1_000.5"`, `".5"` and `"1."` read, and
  `"Infinity"` or `"1__0"` are invalid; a hexadecimal Float String, a negative base and a program object with a conversion
  method raise NotImplementedError.
- Kernel `putc(c)` (a self call; `mrbbc_kernel_putc`): a String's first character (nothing for an empty one), an Integer's or
  a Float's low byte, to the standard output; the argument is the value. Anything else is CRuby's TypeError; with `$stdout`
  set to another stream it raises NotImplementedError.

`str_affix_splat.rb`, `kernel_conv_exception.rb`, `respond_to_self.rb`, `kernel_putc.rb` and rterr/str_affix_splat_type,
rterr/str_squeeze_type, rterr/str_squeeze_frozen, rterr/str_codepoints_invalid and rterr/kernel_putc_type cover these and
the splat, squeeze and codepoints forms above (CRuby's run and errors where the pinned mruby differs, see run.sh).
### URI (CRuby's uri library, `mrbbc_uri_send`)

Discourse parses and rewrites URLs with CRuby's `URI` (CRuby 4.0's uri 1.1.1). The runtime has it (mrbrt.c, "URI"), made
on first use: the constant `URI` (with no `require`: a closed program's require is a no-op), the self call `URI(x)`
(`mrbbc_kernel_uri`) and the URI builtins below make the module and its classes.

- Classes: the module `URI`; `URI::Error < StandardError` and `InvalidURIError`, `InvalidComponentError`, `BadURIError`
  under it (raised by name, so `rescue URI::Error` and `rescue URI::InvalidURIError => e` match, with CRuby's messages);
  `URI::Generic` (which includes `URI`, so a URI `is_a?(URI)`), `HTTP < Generic`, `HTTPS < HTTP`, `WS`, `WSS < WS`, `File`,
  and `FTP`, `MailTo`, `LDAP`, `LDAPS` for `is_a?` and `===` only; each class's `DEFAULT_PORT` (80, 443, 80, 443, nil, 21,
  ...) and `default_port`. `URI::DEFAULT_PARSER` (and `RFC3986_PARSER`) is an object of `URI::RFC3986_Parser`.
- A URI is an object of its class with CRuby's instance variables (`@scheme`, `@user`, `@password`, `@host`, `@port`,
  `@path`, `@query`, `@opaque`, `@fragment`); `dup`, `is_a?`, `instance_of?` and `class` are the generic object's.
- `URI(str)`, `URI.parse(str)` and `DEFAULT_PARSER.parse`: CRuby's RFC3986_Parser#split, by its own patterns
  (`RFC3986_URI`, `RFC3986_relative_ref`; the group names take `_` for `-`, which the runtime's Onigmo does not take in a
  name), then `URI.for` and `Generic#initialize`: the class by the scheme, the scheme downcased and frozen, the port's
  `to_i` (the default port when none), a `path-rootless` URI's opaque part, the query and fragment escaped as `query=` and
  `fragment=` escape them. `bad URI (is not URI?): <inspect>`, `URI must be ascii only <dump>` and `invalid percent
  escape: %zz` are CRuby's. `URI(uri)` is the URI itself; any other argument is `bad argument (expected URI object or URI
  string)` (ArgumentError). An ftp, mailto, ldap or ldaps URI raises NotImplementedError (their classes parse the path,
  typecode and headers differently).
- Readers: `scheme`, `host`, `hostname` (an IPv6 host without its brackets), `port`, `path`, `query`, `fragment`,
  `opaque`, `password`, `userinfo`, `decoded_user`, `decoded_password`, `request_uri` (HTTP, HTTPS, WS, WSS), `authority`
  and `origin`, `absolute?`/`absolute`, `relative?`, `hierarchical?`, `default_port`, `to_s`/`to_str` (Generic#to_s: the
  port only when it is not the default, `//` for a host or a file URI), `inspect` (`#<URI::HTTP http://...>`).
- Setters, with CRuby's `check_*` (the component patterns of `RFC3986_PARSER.regexp`) and messages: `scheme=`, `host=` and
  `hostname=` (a host clears the userinfo, as CRuby's does; HTTP's host may not be empty), `port=` (a String's `to_i`),
  `path=`, `query=` and `fragment=` (escaping), `user=`, `password=`, `userinfo=` (a String or [user, password]),
  `opaque=`; URI::File's host is "" for nil and "localhost", and it has no port or userinfo.
- `normalize`, `normalize!`, `==` (the same class, and the normalized components of the class's COMPONENT equal),
  `merge`, `+` and `merge!` (RFC 3986 resolution: CRuby's `merge` and `merge_path`, `both URI are relative` as
  BadURIError) and `URI.join(*strs)` (also `DEFAULT_PARSER.join`).
- `URI.encode_www_form(enum)` (a Hash, `key: value` pairs, or an Array of pairs; a nil value gives the key alone, an Array
  value one pair per element; each key and value by its `to_s`), `encode_www_form_component`, `encode_uri_component`,
  `decode_www_form_component`, `decode_uri_component` (`invalid %-encoding (str)`), `decode_www_form(str)` (the &-separated
  fields, scrubbed as UTF-8); an encoding argument other than nil, and `decode_www_form`'s keywords, are not lowered.
- `URI.regexp([schemes])` and `DEFAULT_PARSER.make_regexp`: RFC 2396's X_ABS_URI as CRuby builds it (the schemes as a
  case-insensitive lookahead of their escaped Strings). `DEFAULT_PARSER.escape(str[, unsafe])` (RFC 2396's UNSAFE, a Regexp,
  or a String's characters) and `unescape(str)`.

The lowering (`uri_method`): only a program that reads the constant `URI` or calls `URI(...)` lowers these names
(`Shared::uses_uri`), with any receiver (`mrbbc_uri_send`: another receiver is a NoMethodError at run time, as every
builtin's). A program without URI keeps them refused: Discourse's `host` and `port` of a database configuration or a request
are no URIs. `path`, `to_s`, `==`, `+`, `merge`, `merge!` and a one-argument `join` are the generic builtins', which hand a
URI receiver to the URI code (`uri_hook`). A URI's `user` reader is not lowered (`err/uri_user`): in Discourse's URI files
the name is a User's far more often. Not lowered: `route_to`/`route_from`, `select`, `hash`/`eql?` (a URI as a Hash key),
`URI::HTTP.build`, `URI.split`, `find_proxy`, `URI.decode_www_form`'s keywords. Tests: `uri_parse`, `uri_classes`,
`uri_errors`, `uri_setters`, `uri_merge`, `uri_www_form` and `rterr/uri_*` (CRuby's values and errors).
### Set, Mutex and Monitor (`mrbbc_set_send`)

CRuby core the Discourse census refused that a closed world on one thread can implement as CRuby 4.0 does
(`set_core.rb`, `set_enum.rb`, `mutex_monitor.rb`, `eql_hash_keys.rb` and `rterr/set_*`, `rterr/mutex_*`: CRuby's runs, as
the pinned mruby has none of them):

- `Set` (core in Ruby 4.0): an instance of the builtin class `Set` (a subclass too) whose hidden ivar is a Hash of its
  elements, so its order is the insertion order and its members compare by `hash` and `eql?` (1 and 1.0 are two). `Set.new`,
  `Set.new(enum)` (nil, an Array, a Hash's pairs, a Range, a Set; another value is `value must be enumerable`),
  `Set.new(enum) { |x| }` with a closed block, `Set[...]`, and `to_set` of an Array, a Hash, a Range or a Set (with a block,
  each value mapped). The methods only Set has go through `mrbbc_set_send` by name: `add`, `add?`, `delete?`, `subset?`,
  `superset?`, `proper_subset?`, `proper_superset?` (another argument than a Set is `value must be a set`), `disjoint?`,
  `union`, `intersection`, `difference`, `subtract` and `merge` of several. The shared builtins take a Set receiver:
  `size`/`length`/`count`, `empty?`, `<<`, `delete`, `include?`/`member?`/`===` (so a `when` of a Set), `intersect?`,
  `merge`, `clear`, `|`/`+`, `&`, `-`, `^` (CRuby's order: `&` walks the smaller Set, else the argument; `^` is the receiver's
  values not in the argument, then the argument's not in the receiver), `<=`, `<`, `>=`, `>`, `<=>`, `==`, `eql?` and
  `hash` (a Set is a Hash key and a Set member), `dup`/`clone`, `freeze` (a change of a frozen Set is CRuby's
  `can't modify frozen Set: Set[1, 2]`), `inspect`/`to_s`/`puts` (`Set[1, 2]`, `Set[...]` for a Set in itself), `class`
  and `is_a?`. Enumerable's methods (each, map, select, reject, find, any?, all?, none?, count, sort, sort_by, min, max,
  sum, first, group_by, partition, each_slice, each_with_index, each_with_object, inject, flat_map, filter_map, to_h,
  zip, grep, join, take, tally, ...) run on the elements as an Array (as a Range's do), and `each` gives the Set; the
  mutating ones (`select!`, `filter!`, `reject!` (nil when nothing goes), `keep_if`, `delete_if`, `map!`) run on that
  Array and make the Set again. Not lowered: a Set of a non-closed block's `Set.new`, `classify`, `divide`, `flatten`,
  `compare_by_identity`, `add` of more than one argument, and `Set#each` without a block.
- `Mutex` (`Thread::Mutex`): `lock` (ThreadError `deadlock; recursive locking` when it is held: the one thread would wait
  for itself), `unlock` (`Attempt to unlock a mutex which is not locked`), `try_lock`, `locked?`, `owned?` and
  `synchronize { }`, which holds the lock while the block runs and releases it however the block ends (its value, a
  `next`, a `break` or a `return` out of it, a raise: `mrbbc_protect` around the yield). `Monitor` and an object of a class
  that includes MonitorMixin (`mon_initialize` as a self call, `require "monitor"` is a no-op) count their entries, so
  `synchronize`/`mon_synchronize` re-enter; `mon_enter`, `mon_exit`, `mon_try_enter`, `mon_locked?` and `mon_owned?`.
  `ThreadError` is a core class (rescued by name). Not lowered: `new_cond` and its waits (a wait on one thread never
  ends), `Thread.new`, `Queue` and `ConditionVariable`.
- `eql?` of any value, and `hash` of any value (a String's is mruby's byte hash, another's a value consistent with `eql?`;
  CRuby's differ from run to run, so only their equality is compared). A Hash key, `Array#uniq` (with and without a
  block), `uniq!`, `|`, `&`, `-`, `union`, `difference`, `intersection` (of any number of Arrays) and `intersect?` compare
  by `hash` and `eql?`, as CRuby's: `[1, 1.0].uniq` is `[1, 1.0]`, and a program
  class's `eql?` and `hash` run (both must agree: an `eql?` without a `hash` of its own leaves every instance its own key).
  `|`, `&` and `-` use a Hash of the keys (linear) instead of comparing each pair.

### Optcarrot's native route

`tests/bc2cpp/run_optcarrot.sh` with `SCRIPT_WORLD_BACKEND=mrbbc` compiles optcarrot natively
(`bc2cpp/tools/optcarrot_probe/mrbbc_run.rb`): the bundle `build_bundle.rb` writes with `OPTCARROT_NATIVE=1`, compiled by
mrbbc with the libuv runtime, runs 180 frames of `Lan_Master.nes` headless (the bundle's tail: video, audio and input
`:none`, `print_fps`, `print_video_checksum`), and its checksum must be 59662 and CRuby's on the same bundle. It prints the
hot-path frames per second of both. It is a world of `tests/bc2cpp/worlds-mrbbc.list`, so the mrbc-rb job's native
shards run it on every bc2cpp change. The native bundle is a closed program:

- It has no VM shims. The interpreter's gaps they fill are not the runtime's: `File.binread`, `Process.clock_gettime`,
  `Hash#compare_by_identity`, `String#sum` and `Integer#[]` are the runtime's own (below). The shims would compile too: a
  self call in a method of a reopened core class is the core method of self (`(self >> i) & 1`, `each_byte { }`).
- It inlines the mappers `rom.rb` requires (`lib/optcarrot/mapper/*.rb`, after `rom.rb`), so MMC1, UxROM, CNROM and MMC3
  ROMs load; `require_relative` lines are stripped as before.
- `require` and `require_relative` of a program that defines neither are a no-op whose value is false (`mrbbc_require`;
  TypeError for a name that is not a String). Every source the program runs is compiled in, so a feature is loaded already,
  or, when the program does not have it (`require "zlib"`), the constants it would define are NameErrors where they are read.
- `eval(string[, binding[, file[, line]]])` raises NotImplementedError when it runs (TypeError for a source that is not a
  String), as `class_eval` of a String does. It is a run-time raise rather than a refusal, by the closed-world rule: a
  closed program compiles no code at run time, and the paths that would (optcarrot's `--opt-cpu`, `--opt-ppu`,
  `--load-cpu`, `--load-ppu`) still compile, so the default run works and an option that evals stops the program.
- A send whose receiver is a local variable every assignment of which is a value of a constant the program never defines
  (`zs = Zlib::Inflate.new(-15); zs.inflate(data); zs.close` in `zip_extract`, a `.zip` ROM only), or a nested constant of
  one (GETMCNST), is a run-time refusal as a direct send on the constant is: the constant's NameError comes first. Keyword
  arguments of such a send are allowed (`StackProf.start(mode: ..., out: ..., raw: true)`).

What the run needed of the runtime and the lowering:

- File I/O (the libuv runtime; without it these raise NotImplementedError): `File.binread(path)` (an ASCII-8BIT String),
  `File.binwrite(path, string)`, `File.readable?(path)` and `IO.read`/`IO.write`/`IO.binread`/`IO.binwrite` (IO's class
  methods File inherits). `tests/bc2cpp/mrbbc_uv.rb` compares them with CRuby.
- A class's lookup of an unqualified constant goes on to the superclasses of the innermost class after the lexical scopes
  (`MAPPER_DB[0x04] = self` in `class MMC3 < ROM`), and `class X` in a scope reopens that scope's X (its full name), not
  another scope's class of the plain name (CPU's and PPU's `OptimizedCodeBuilder` are two classes).
- `class Integer` (Float, String, Symbol, Array, Hash, Range, NilClass, TrueClass, FalseClass) at the top level reopens
  the core class: its methods are found for those values after the core methods of the name (a program method extends the
  class and does not replace a core method the runtime has).
- `Integer#[]`, a splat of a Range or a Hash in an Array literal (`[*0..4096]`, their `to_a`), `Hash#compare_by_identity`
  (keys by identity), `String#sum` (16 bits) and `Array#sum` of Integers, and `Integer#step(limit[, step])` and
  `Array#each_slice(n)` without a block (the Array of the values, the Enumerator's `to_a`). `step` with and without a block
  is the Integer builtin also when the program defines a `step` of its own (optcarrot's `NES#step`).
- `send` of a name known at run time (the CPU's `send(mode, ...)`, `send(instr)` per instruction) looks the name up once
  (`mrbbc_find_dyn`) and calls the program method by its number through `mrbbc_user_call`, whose branches split the method
  numbers in halves.

`mrbbc_lower --report-all build/bc2cpp/optcarrot.native.rb` lists what the native bundle would be refused for.

#### Lookup speed

optcarrot reads about two million instance variables a frame, sends as many methods by name, and looks up Array keys
in Hashes of several hundred entries (the CPU's and PPU's tables). The runtime answers them through caches, inline caches
and integer fast paths:

- Each `@ivar` read or write site of the lowered code has an inline cache: a zeroed 48-byte static cell the lowering
  emits beside the site (`(global "mrbbc_ivicN" (array 48 char) 48 8 (static) (init (zero 0 48)))`), passed to
  `mrbbc_getiv_ic` and `mrbbc_setiv_ic`. It holds the object (its value), the node of the name on its list, the ivar
  epoch then and a pointer to the runtime's epoch. An ivar node stays on its list until a collection frees it, and every
  collection bumps the epoch, which the cell must match. In the word layouts a read checks the cell in the lowered code
  itself (`emit_getiv`: self's word, a nonzero epoch equal to the runtime's, then the node's value) and calls only on a
  miss; `mrbrt.c` checks at compile time the offsets that code assumes. A miss first tries the slot the last object had the
  name in (`ivar_ic_slot`), which holds when the object's own class has that name there.
- Each method send site that looks a program method up by name (`mrbbc_find`, `mrbbc_find_send`, `mrbbc_find_any`) has an
  inline cache too (`mrbbc_find_ic`, a 48-byte cell): the receiver it was filled for, and for an object with no
  singleton methods or extended modules its class, with the method found, under the method epoch. A hit checks the
  argument count (and the visibility) as the lookup does.
- The ivar lookups without a site (`instance_variable_get`, attribute methods) and the method lookup (`find_chain`) go
  through two direct-mapped tables keyed by the list's or class's address and the name's pointer: the lowering passes one
  static string per name (`symbol_data`), so a hit compares no bytes. Only a match of the name pointer is cached. The
  method table's epoch is bumped by every change of a method list, include list, superclass or constant, and by a
  collection.
- `mrbbc_getconst_lex` caches a constant by its scope and name strings, under the method epoch.
- A Hash of 16 keys or more is looked up through an index (open addressing over the pairs' positions) built when it is
  first looked up and extended by appends. A key's code is computed from its value for nil, true, false, Integer,
  Symbol, String, Float (`-0.0` as `0.0`) and Arrays of those (eight levels deep); a Hash holding any other key is
  searched in order. A delete, `clear`, `delete_if` or `compare_by_identity` drops the index. As in CRuby and
  mruby, an Array key changed after it was stored is not found by its new value until the Hash is rebuilt.
- In the word layouts `==`, `!=`, `&`, `|`, `^` and `>>` of two small Integers are computed in the lowered code on the
  tagged words (as `+`, `-`, `*` and the orderings are), also when they are sends (`a.&(b)`); anything else calls
  `mrbbc_binop`. `mrbbc_getidx` (`Array#[]` of an Integer) and `mrbbc_bind` (a block's or method's required parameters
  only, as many arguments) take their common case in a small frame before the full function.
- A send with a splat of fewer than eight arguments (`f(*args)`) copies them into a GC-rooted array on the C stack
  instead of a new Array, `*a` of an Array copies its items in one `memcpy`, and `a[i, n] = b` with an Array `b` (other
  than `a`) and `i` within `a` moves the tail and copies `b`'s items in place.
- The splat of `send(*a)`, `__send__(*a)` and `public_send(*a)` (the ARYCAT right before a SEND, or before an SSEND in a
  method or a block, of one of those names the program does not define, with the splat as its only argument) is the
  Array `a` itself, not a copy (`mrbbc_ary_cat_arg`): `mrbbc_send_splat` copies the elements out before the method runs,
  and `mrbbc_splat_shift` only reads them, so nothing keeps or changes the Array. Any other ARYCAT appends an Array's items
  from the Array itself rather than from a copy of it. `send_splat_alias.rb`.
- `String#<<` and the other appends that go through `mrbbc_str_resize` double the String's capacity (`str_reserve`) and
  count only the bytes added towards the collector's threshold.
- A method lookup that misses on a pointer comparison hashes the name for its interned id once per walk of a class
  chain, on the first non-empty method list, not once per class.
- A send site's cell
  also keeps the count and keyword flag its method was last checked for, so a hit of the same count (a site's count is
  constant except with a splat) checks none: `mrbbc_find_ic` tests that hit itself and calls the full lookup
  (`find_ic_from`) for anything else, so the hit saves no registers.
- `mrbbc_method_enter_bind` takes the common case (only required parameters, as many arguments, no keywords) in place:
  self and the arguments written once, the other registers made nil with stores rather than a `memset` call, and the
  frame registered. Anything else is `method_enter_bind_full`, out of line.
- In the word layouts an `@ivar` write checks its cell in the lowered code too (`emit_setiv`) and stores the value's word
  in the node. The hit needs no frozen check: only `mrbbc_setiv_ic` fills a write site's cell, after its own check, and
  freezing an object that has instance variables (`freeze_object`: `Object#freeze`, a Data instance) bumps the ivar
  epoch. `setiv_frozen_cached.rb`.
- `mrbbc_getidx` takes `Integer#[]` of an Integer (a bit) before the full function, and
  `mrbbc_ary_push` appends to a mutable Array with room without `check_mutable` and `ary_reserve`.

  `send_ic_counts.rb`
  checks one site's splats of other counts, a `define_method` body, an alias and an accessor called from cached sites.
- SEND_IC_INLINE: in the word layouts (8-byte pointers) a site whose count is constant and that passes no keywords takes
  its cell's hit in the lowered code (`emit_find_ic`). The cell (`SendIC`, 64 bytes, 80 in the 16-byte layout) also
  holds the method epoch's address, `pending_alias_owner`'s, and a flag and the method's number, set by a fill or a
  checked hit when the method needs nothing of `def_pending` but a cleared alias owner (`def_plain`: no alias, not a
  run-time accessor or a `define_method` body, no keyword parameters; their pending values are read only by those
  bodies, whose own lookups set them). The hit is the flag, the epoch unchanged and the same receiver word; it clears
  the alias owner. Blocks' self sends (finder 0) take it too. `--no-send-ic-inline` calls `mrbbc_find_ic` at every site.
- ATTR_SITE: a send of no argument to an explicit receiver, of a name the program has a reader for (`attr_reader`'s or
  a `Struct.new` member's; with a Struct whose member names are known at run time, any name), has a cell of its own
  (the runtime's `AttrSite`) beside its SendIC. When the lookup answers a public reader for a plain object (no singleton
  methods, no extended module, no variable outside its slots: the object's `iv` is NULL), the branch of that reader
  teaches the cell (`mrbbc_attr_site_learn`): the class, the method epoch and the variable's slot. The site then tests
  that the receiver is an object of that class (the epoch too: ATTR_CLEAR), that `iv` is NULL and that the object has
  that many slots, and takes the slot's word as the value; an unset variable takes the lookup, and an unboxed Float is
  given to a Float operator's site or takes the lookup. Nothing of the closed world is assumed: a method defined,
  removed, made private or included bumps the method epoch (a collection too, which may free the class), and a
  singleton method or an `extend` gives the object an `iv`. A Struct member read went from about 170 instructions to
  about 20 (DOOM Ruby's frame: 146.9M to 114.4M instructions). `attr_site.rb` reads one site through each of those
  changes. `--no-attr-site` turns it off. It needs the 8-byte word layout, RT_DIRECT and inline caches.
  A site whose receivers are refused for their shape (an object with rarer parts, a variable with no slot) 64 times
  since its last success rests: the cell's fifth word jumps, the lowered code counts it down a lookup and makes no
  call, and the site tries again after 1024 lookups (`attr_site_rest.rb`; optcarrot's `CPU#run` has such a site, which
  cost 45 instructions a call).
- ATTR_CLEAR (`--no-attr-clear`): ATTR_SITE's code has no test of the method epoch. The runtime takes a taught cell's
  class away when the epoch moves: a cell learns through `mrbbc_attr_site_learn_clear`, which lists it, and every change of
  `meth_epoch` is `METH_EPOCH_BUMP()`, which gives each listed cell the class 1 (no object's) and empties the list, so the
  work is of the order of the sites taught since the last change. A cell starts at class 1: an object of no class has 0, so a
  zeroed cell would answer for it (the C emitter takes the initializer `(scalar 0 long (const long 1)) (zero 8 32)` for
  this). With `--thread-state` the test stays, a worker's cells being its own. As ATTR_SITE, it assumes nothing of the closed
  world. DOOM Ruby: 53.37M to 52.52M instructions a frame (about 287k reads a frame, 3 instructions each); optcarrot is
  unchanged. `attr_clear.rb`, and `attr_site.rb` for the changes one site must see.
- ATTR_SELF_SITE (`--no-attr-self-site`): a call on self of no argument whose name the program has a reader for
  (`OP_SSEND0`, in a method or a block) has ATTR_SITE's cell and read before its lookup, as a send with a receiver has.
  The lookup's own cache is of one receiver object, so a method that runs on many objects (a Struct's method reading its
  members) looked the reader up at every call. `attr_self_site.rb`.
- FE_SELF_SITE (`--no-fe-self-site`): a method's fast code in place at a call on self (FE_INLINE) tests neither the class
  nor the slot count of its receiver where the body's IVAR_DIRECT guard has tested that object; the body's guard counts the
  slots of those callees too. A receiver given by any other form keeps the tests. `fe_self_site.rb`.
- ENTER_INLINE: in the word layouts a method with only required parameters (and a frame of at most 64 values) binds its
  common call in its prologue (`root_frame`): the count and keyword flag tested, self and the arguments copied, and
  every other register made nil with one store of nil's word (4, not the zero word, which is false:
  `enter_inline_nil.rb`), the frame size being known; `mrbbc_frame_link` registers the frame. Any other call takes
  `mrbbc_method_enter_bind`. `--no-enter-inline` calls it always.

  `send_ic_inline.rb` covers a cached site through a redefinition, a receiver change, a
  singleton method on the cached receiver, and a plain method called after an alias of an accessor. `send_ic_offsets` in
  mrbrt.c checks the cell's offsets the lowering reads.
- A cached hit of an ivar read or write or of a send jumps past the runtime call to a label (`emit_getiv`, `emit_setiv`,
  `emit_find_ic`).
- RT_DIRECT: the runtime's state that the commonest steps touch has names the lowered code uses (`mrbbc_rt_*`, mrbrt.h):
  the innermost registered frame (`gc_top` inside the runtime, through mrbrt_internal.h's macros), the alias owner a
  lookup leaves (`pending_alias_owner`), the pending exit (`unwind_pending`), the ivar and method epochs, and the unboxed
  Float return's request, given flag and double (`mrbbc_fret_*`).
  - ENTER_INLINE writes the frame record (`frame_link_ir`; mrbrt.c checks the record's layout: a pointer-sized word a
    field) and takes the alias owner; every function's exit but an opened frame's unlinks it (`frame_unlink_ir`).
  - With `--gc-split` and a runtime with `-DMRBBC_GC_SPLIT=1` it leaves out the four words that only a heap frame, an open
    closure list or a rescue uses.
  - The check after a call (`emit_unwind_check`, an inline iterator's) loads the pending-exit flag.
  - An ivar cell's hit compares its epoch with `mrbbc_rt_ivar_epoch`. An epoch starts at 1 and only grows, so a zeroed
    cell fails that compare and needs no test of its own (its epoch pointer is null). A send cell's hit reads
    `mrbbc_rt_meth_epoch` and clears `mrbbc_rt_alias_owner` by name.
  - The C emitter takes an `mrbbc_rt_*` data name as the address of mrbrt.h's declaration (its output includes mrbrt.h);
    nfcast-rb finds it with dlsym, as it finds the runtime's functions. Its compiled tier is a shared object, which can
    hold no PC-relative reference to a symbol it does not define: the tier emits with `--extern-data-got`, which sends a
    data name the module does not declare through the GOT (`copy extern $x`).
  - A call that asks for an unboxed Float, the method's entry that takes the request, and a return or an ivar read that
    gives the double store and load the `mrbbc_rt_fret_*` data in place of `mrbbc_fret_ask`, `_take`, `_give` and `_got`.
  - The address is the data name itself, an operand of each load and store: a register made of it (`(offset @name 0)`)
    QBE would compute once at the function's entry and keep live throughout.
  - `--no-rt-direct` keeps the calls (`mrbbc_frame_link`, `mrbbc_gc_leave`, `mrbbc_unwinding`, `mrbbc_fret_*`) and the
    cells' pointers.

#### The hot-path figure and the collector

The hot-path figure is optcarrot's own fps over the last 10 of the 180 frames, so one collection in those frames moves
it by a quarter. The collector's threshold is 16 MiB at least on a hosted target (`GC_MIN_THRESHOLD`).

`String#unpack` and `Array#pack` take the String directives `a`, `A` and `Z` too (a width, or `*`), so a header template such
as `"a4v5V3v2"` unpacks; a counted directive past the end gives nil and leaves the bytes left for the next directive.

The builtins optcarrot's CPU and PPU code generators and its NTSC palette use (CRuby's semantics; the `.want` files are
CRuby's where the pinned mruby differs or has no such method):

- `grep(pattern)` and `grep_v` of an Array, a Hash (its `[key, value]` pairs) or an Integer Range, with and without a block
  (`mrbbc_send_more`, `mrbbc_blk_misc`): `pattern === x` is a program's `===` of an instance, else the builtin one (a
  Regexp of a String or a Symbol, a class of its instances, an Integer Range of an Integer or a Float, `==`); the block
  gets each match (with `$~` set by a Regexp). `grep_forms.rb`.
- `Array#fill(obj)`, `fill(obj, start[, length])`, `fill(obj, range)` and the block forms `fill { |i| }`,
  `fill(start[, length]) { |i| }` and `fill(range) { |i| }`, as `rb_ary_fill`: a negative start counts from the end
  (clamped to 0), a nil start is 0 and a nil length runs to the end, a span past the end grows the Array (nil-padded), a
  negative length fills nothing, and a Range starting before the first element is `a..b out of range` (RangeError).
  `ary_fill.rb`, `rterr/fill_range.rb`.
- `Array#uniq`, `uniq { |x| }`, `uniq!` and `uniq! { |x| }`: the first element of each key (the block's value, or the
  element), keys compared as Hash keys (`hash` and `eql?`, so `1` and `1.0` differ); `uniq!` is nil when nothing was
  removed. `uniq_block.rb`, `eql_hash_keys.rb`.
- `Hash#invert` (a later key wins for a repeated value), and `Hash#sort` (the sort of its pairs); `Array#sort` compares
  Arrays element by element (`<=>`), as optcarrot's `clauses.invert.sort` needs. `hash_invert.rb`.
- Integer shifts. `Integer#<<` and `Integer#>>` of an Integer or a Bignum receiver, as mruby 4.0's `int_lshift` and
  `int_rshift` (`int_shift` in mrbrt.c): a negative count shifts the other way, a result past 64 bits is a Bignum, and `>>`
  floors (a negative number rounds toward minus infinity, to -1 at the most). The count is an Integer or a Float truncated
  (`1 << 1.5` is 2), NaN and the infinities are a FloatDomainError, and any other value converts with `to_int` or is
  `no implicit conversion of X into Integer` (TypeError). A right shift by a Bignum gives 0 or -1. A zero count or a zero
  receiver gives the receiver. A left shift is bounded as mruby's bigint is: past 2^30 bits (the receiver's 32-bit limbs
  and the count) it is `shift width too big` (RangeError), raised before anything is allocated. The same holds for
  `inject(:<<)` and `inject(:>>)`. `int_shift.rb`, `int_shift_floor.rb`, `rterr/int_shift_*.rb`, `rterr/int_rshift_*.rb`.
- Bigint literals. `LOADL` of an Integer constant past 64 bits (decimal, `0x`, `0o` and `0b`, negative ones too) builds the
  runtime's Bignum from the pool's record (the length byte, the base byte, negative for a negative number, then the
  digits; `mrbbc_bigint_lit`, which checks the record). A constant that fits in 64 bits is stored as an Integer at
  lowering time. `bigint.rb`, `bigint_literal.rb`.
- `Integer#[](n)`: the bit n of the two's complement (0 for a negative n, the sign past bit 63); a Bignum receiver and a
  non-Integer index (a Range) raise NotImplementedError. `int_bitref.rb`.
- A blockless `map`, `each`, `select`/`filter`, `reject`, `filter_map` or `flat_map` followed by `with_index(offset)` or
  `each_with_index` with a block (`DISPATCH.map.with_index { |args, opcode| }`). No Enumerator object is made: the lowering
  fuses the two sends (the blockless one emits nothing when the next instruction past the block literal and loads of
  other registers, with no jump landing between, is that with_index on the same register) into one loop,
  `mrbbc_with_index`, which yields each element (a Hash's pairs, a Range's Integers) and its index plus the offset.
  `each` gives the receiver, `select` and `reject` of a Hash give a Hash. Any other use is an Enumerator (below); `each_with_index.map { }` is lowered (the blockless `each_with_index` is the Array of pairs).
  `with_index_fused.rb`.
- A blockless `each`, `each_with_index`, `each_entry` or `map` whose value is kept or stepped is a real Enumerator
  (`kept_enum_site`: the next use of its register is a copy to a local, `e = xs.each`, a return, an argument or a store, or
  a call that asks for an Enumerator, as `next`, `with_object` or `inspect`). A blockless `select`, `reject`, `filter_map` or
  `flat_map` (and their aliases) always is one: `each` with a block gives what the method gives. `mrbbc_enum_kept` makes it, as `to_enum(:name)`
  does, for an Array, a Hash or a Range with no method of the program by that name, with the collection's `size`; any
  other receiver takes the site's ordinary call. Elsewhere (a chained block call) the Array still stands for it.
  `enum_kept_collection.rb`, `blockless_select.rb`.
- The blockless `each_with_index` (of an Array, a Hash or an Integer Range) is the Array of `[element, index]` pairs, and
  `to_enum(:name)` the Array of the values the method yields, but the Enumerator they stand for yields the element and the
  index as two values. CRuby's Enumerable hands those to a block in two ways: `map`, `flat_map`, `each`, `filter_map`,
  `find_index`, `count`, `all?`, `any?`, `none?`, `one?`, `take_while` and `uniq` yield them as several values (a `|x|`
  block gets the element, `|*x|` both, a lambda of one parameter raises ArgumentError), where `select`, `reject`, `find`,
  `sort_by`, `group_by`, `each_with_object`, `inject`, ... pack them into the pair (as an Array's yield does). The Array
  is marked (`GCHdr.multi`: an each_with_index's pairs, or to_enum's values when every yield gave two or more), and the
  first group's iterators on a marked Array (`mrbbc_iter`'s map, each, flat_map, filter_map, any?, all? and take_while,
  `mrbbc_blk_misc`'s count, none? and uniq, `mrbbc_find_index_blk`) wrap the block in a spreading closure
  (`enum_multi_block`; `Clo.spread`), whose yield hands the pair's items to the block as its arguments. `each` gives the
  elements (each_with_index's receiver, an equal Array); `to_a` gives an unmarked copy. `enum_multi_values.rb`, `rterr/enum_multi_lambda.rb` (CRuby's output,
  `.want`). The other blockless forms (`each_slice`, `each_char`, the fused `with_index`) yield one value or yield the two
  already.

The block-taking builtins rpg-maker-clone's engine uses (CRuby's semantics):

- `reduce` and `inject`, of an Array, a Hash (its `[key, value]` pairs, which a block destructures) or an Integer Range:
  `reduce { |acc, x| }`, `reduce(init) { |acc, x| }` and a Symbol block (`reduce(&:+)`) (`mrbbc_blk_misc`), and the
  blockless `reduce(:sym)` and `reduce(init, :sym)` (`mrbbc_send_more`; the operator may be a String too). Without a start
  the first element is the start, and an empty receiver gives nil. A named method is the program's method of an instance,
  else a builtin operator (`+ - * / % ** & | ^ <=> < <= > >= == != >> <<`), else the builtin of one argument a send of a
  run-time name finds (`mrbbc_send1_dyn`: `respond_to?`, `is_a?`, `key?`, `start_with?`, `drop`, `concat`, `merge`,
  `===`, `zip`, `divmod`, ...; `inject_builtin_name.rb`, `sym_name_builtins.rb`); another name raises NotImplementedError,
  or NoMethodError where the value has no such method (an instance of the program, or a core value whose line of
  `mrbbc_core_methods` lacks the name: `[1, 2].inject(:max)`; a send of a run-time name and a Symbol block likewise), and a
  start that is no Symbol or String is CRuby's TypeError. `reduce_forms.rb`, `rterr/reduce_not_symbol.rb`.
- `find_index { |x| }` and `find_index(value)` of an Array, a Hash (its pairs) or an Integer Range (`mrbbc_find_index_blk`,
  `mrbbc_str_idx`); `index { }` and `index(value)` of an Array are lowered too. `reduce_forms.rb`.
- `String#each_line { |line| }`, `each_line(sep) { }` (a String separator; nil yields the whole String; `""` is CRuby's
  paragraph mode, whose run of newlines ends a paragraph keeping two of them) and `chomp: true` (each line without its
  separator; with `"\n"` a `"\r\n"` goes too), as `rb_str_enumerate_lines`; the lines keep their separator otherwise, come
  from a copy of the receiver, and the value is the receiver (`mrbbc_each_line`). A limit argument is a NotImplementedError,
  a separator of another class CRuby's TypeError. With the libuv runtime, `each_line` of a `File.open` block's IO yields the
  lines of the content it has not read yet (then nothing is left to read). `each_line_forms.rb`, `each_line_chomp.rb`
  (CRuby's, as the pinned mruby has no `chomp:` and keeps every newline of a paragraph), `rterr/each_line_sep_type.rb`,
  `tests/bc2cpp/mrbbc_uv.rb`.

### An unboxed body for a loop with indexing (VER_KERNEL)

"Loops versioned on their operands' types" does not take a loop with a `GETIDX`, a `SETIDX` or a send, so the pixel
loops of a renderer (`dst[off + x] = cmap[src[(py - ray * xs[x]).to_i & 63]]`) ran the generic code: each operation
tested its operands' kinds, each Float local was read through its box. `ver_kernel_plan` (`mrb_lower_plans.hpp`) takes
such a loop (up to 96 instructions) when every instruction is one of: the versioned loop's opcodes, `GETIDX`, `SETIDX`,
`to_i` and `truncate` (FLT_CONV's condition: the program defines no method of the name), `& | ^ >> %` (`inline_binary`'s
condition: the name is not the program's, a native's or a top-level method, and not in module mode), and a `GETCONST`
that `--closed-consts` resolves to a small Integer's immediate. The layout must be the plain one (value 8, pointer 8,
no reference counts, not compact, `flt_inline` on, `[]` and `[]=` of an Array not the program's: `ary_index_plain`).

The plan gives each register that is live into the loop a guess (an Array, a small Integer, a Float; a register that
meets a Float in an operator or is truncated is guessed a Float), runs the type facts over a copy of the loop with those
as seeds and with a guess for each read's result (`VerFacts::results`), and repeats until the guesses hold around the
back edge. The guard at the loop's entry tests every guess once (an Array: its kind byte; a Float: a boxed Float or
the function's unboxed local; a register that is no input: that no unboxed local's flag is set). The body
(`emit_ver_kernel`) is emitted by its own emitter with one IR variable per register and form (an untagged Integer, a
double, a word, an Array's pointer), so nothing is boxed and no kind is tested again except where the body cannot know:

- an Array read tests the index against the length (a negative index is added to the length first), then the item: an
  Integer guess needs the tag bit, a Float guess the item word 8 with the double in the Floats' buffer, or a boxed Float;
- an Array write tests the frozen bit and the index, and a Float is stored only into an Array that keeps its Floats in
  the buffer;
- `+ - *` test for leaving the small range (the factors of a `*` must fit 32 bits), `/` and `%` a zero or −1 divisor,
  `to_i` that the Float is inside ±4e18 (so not an infinity and not a NaN).

Whatever fails leaves **before** the instruction: the live registers are written back (Integers tagged, Floats to their
unboxed local or boxed) and control goes to the same instruction of the loop's generic copy, whose facts at that
landing are the original loop's restricted to the live registers. So the generic code raises the errors, makes the
Bignums, calls a subclass's `[]`, grows the Array on a write past its end; the body never does. Nothing in the body
calls, allocates or runs program code, so an Array's length and buffer are read again at each access and no other
state can change under it. `--no-ver-kernel` (`BC2CPP_MRBBC_NO_VER_KERNEL=1` through bc2cpp) turns it off.

`ver_kernel.rb` runs the static path and gives the guard and the middle of the body what they do not expect: Integers
for Floats and Floats for Integers, a Float bound, items that are `nil`, a Bignum, a String, `false`; indices past the
end (read and write), negative ones; Floats outside the Integer range, infinities and NaN; a frozen Array, a subclass
with its own `[]`, another class with `[]` and `[]=`, a Hash, a String, `nil`; the same Array read and written; overflow
of the counter and of a product; `break` and `next`; a Float local unboxed before the loop and used after it; a loop in
a block. `ver_kernel_redef.rb` redefines `Integer#&`, `Integer#%` and `Float#to_i`: the loop gets no body.

Not done: a loop with a send that stays a call, an instance variable or an upvalue.

#### Tests a loop's unboxed body makes once (VER_HOIST, `--no-ver-hoist`)

The body above tests, at every access, the index against the Array's length (with the length and the items' address
read again, and a negative index turned around first), and at every sum and product of Integers the small range. In
`dst[off + x] = cmap[src[ty * 64 + tx]]` most of that is known before the loop runs. `vk_hoist_plan`
(`mrb_lower_plans.hpp`) walks the body once and names what an Integer register holds as
`m * ctr + s * inv + [lo, hi]`:

- `ctr` is the loop's **counter**: the body starts with `MOVE t ctr; MOVE t+1 lim; LE|LT t; JMPNOT t` (out of the
  loop), ends with `ADDI|ADDILV ctr step; JMP` (the header), `step >= 1`, nothing else writes `ctr` or `lim`, and no
  jump goes into the header's four instructions. Between the test and the step `ctr0 <= ctr <= lim` (`lim - 1` for
  `<`), where `ctr0` is the counter's value when the body is entered;
- `inv` is a register no instruction of the body writes (at most one in a value, with `s` of 1 or -1);
- `[lo, hi]` is a range of constants: a literal, a closed constant, `x & mask` (0 .. mask), `x % literal`, `x >> k`
  and `| ^` of ranges that are not negative, and sums and products of those.

`+ -` add values, `*` takes a constant factor (`m <= 2^20`, the constants within 2^40). A jump target forgets the
registers the body writes; the counter, the registers it does not write and the Arrays keep their names (a temporary
that is a `MOVE` of an Array register the body does not write is that Array).

A value with no counter and no register in it (`ty * 64 + tx` after two `& 63`) holds wherever the body runs: its
product and its sum are not tested, and its index is not turned around. Everything else holds in a **second copy** of
the body (labels `vkNh`), which the body's preamble enters when, once:

- the counter, the bound and every register that is part of a value are within +-2^31 (so no value leaves the small
  range, and the tests below cannot overflow);
- each index that is such a value is inside its Array at the counter's first and last value
  (`m * ctr0 + s * inv + lo >= 0`, `m * last + s * inv + hi < length`), or, for a range of constants, `hi < length`;
- an Array that is stored into with such an index is not frozen.

The second copy then reads the item at the index from the items' address read before the loop, with no test of the
index, of the frozen bit or of the sums the values are made of; the item's kind is still tested at each read (a table of
Floats may hold anything). When a test fails at the entry the first copy runs, with every test where it was, so a loop
whose Array is too short still runs unboxed up to the index that leaves it. The tests are made again each time the
body is entered (the guard is at the loop's header, and an exit comes back to it after one iteration of the generic
code).

Why the lengths hold: nothing in a body changes an Array's length, its items' address or its frozen bit. A store is
into an index inside the Array (one past the end leaves the body before it, and the generic code grows the Array; the
tests are then made again, against the new length), and the body calls nothing but `mrbbc_flt_box` (where a Float and
another kind meet in one register): after that call, which may collect, the second copy jumps to the first copy's same
instruction. Two registers that hold the same Array are no problem, as neither's length can change. The address of an
Array's unboxed Floats (`fd`) is not kept: a read loads it each time.

`ver_hoist.rb` runs such loops with Arrays that are too short at the first and at the last index, a bound below the
start, bounds, starts and offsets past 32 bits and past the small range, a negative offset, a frozen destination, a
destination that is the Array read (also one that the loop grows), items of other kinds, Floats no Integer holds, a
step of 3, an index `6 * y + x` and `i - base`, a `next` before the step and a bound the loop writes (no counter).
`run.sh` counts the second copy in the IR of the shapes that have one and of those that do not.

Measured on DOOM Ruby (instructions a frame, callgrind): `draw_span` 8.84M to 5.51M (about 150 to 93 instructions a
pixel), `draw_wall_column_ex` 3.58M to 2.80M, the frame 64.4M to 60.3M.

**What is left a pixel, and why the loops are not vectorized.** Of `draw_span`'s 3461 instructions a call, 84 run once a
pixel (109 with the call's own setup spread over its pixels). Some 30 of them read the three boxed Floats of the tables
(the unboxed-item test, the Float's kind test and the load), 16 the two `to_i & 63` (two compares each, then `cvttsd2si`),
and the rest the texel, `cmap[color]` and the store. The counter-indexed reads of the second copy load from the items
pointer kept in a register; only an index from an item (`cmap[color]`) still loads its Array's length and pointer, two
loads that a register kept for them would mostly trade for spill reloads. A typed Float buffer does not help here: `fd`
items are tagged one by one and boxed for good at the runtime's first read, and these tables are not made of them.
`draw_wall_column_ex` lost 8 of some 76 a pixel to the QBE emitter testing a `%` divisor with one compare. Vector code would
need gathers through the boxed Floats with a kind test a lane, and vector types that the IR, QBE and the three backends do
not have (`vec.cpp` and VEC_LOOPS take loops of Integers without such tests), for loops that are about 7% of the frame
together; it is not expected to pay.

**An inline index** (`open_if_element`: `a[i]`, `a[i] = v`, a String's bytes) tests `i` against the size first and takes
`i + size` only when that fails, so the usual index pays no sign mask. pathb-cg makes a conditional move of it (about one
instruction less an access): DOOM Ruby 54.74M to 54.50M instructions a frame, optcarrot 33.54M to 33.44M.

### DOOM Ruby's render benchmark

`tests/bc2cpp/run_doom.sh` builds [DOOM Ruby](https://github.com/khasinski/doom)'s headless benchmark (`bin/doom --bench`:
E1M1 of Freedoom drawn from the player's start, frame after frame) as a closed program: `bc2cpp/tools/doom_probe` bundles
the eleven files the benchmark requires with a tail that prints the frames per second and a checksum of the pictures, and
the native program's checksum must be CRuby's. The engine (GPL-2.0) and the levels are fetched, not checked in, and the
script is not in CI. What the route needed: a File's `seek`, `tell` and `pos=` in a program that defines no method of
those names (the lowering's host send; before, only a dispatch reached FILE_READ_IO's methods, so a program without the
prelude and without a `seek` of its own was refused), and `MRBBC_LOWER_UNKNOWN_SENDS=1`, since the renderer names
methods of objects the benchmark never gives it. The closed world prelude is left out: its rebinding turns the static
rules off (190M instructions a frame with it, 170M without).

Measured 2026-12-31 (a 4-core container, nothing else running; three interleaved runs of 3000 frames from the start of
the process, the same bundle on every runtime; medians):

| runtime | frames/s, all 3000 | second half |
| --- | --- | --- |
| mrbbc (pathb-cg) | 144.0 | 146.6 |
| Ruby 4.1 `--yjit` | 89.2 | 88.5 |
| Ruby 4.1 `--zjit` | 89.6 | 89.8 |
| Ruby 4.1 interpreter | 39.3 | 38.9 |
| TruffleRuby 40.1.1 (native) | 160.6 | 259.3 |
| monoruby 0.3.0 | 283.3 | 293.3 |

(The day before, with other suites running: mrbbc 68.5, YJIT 79.8. With VER_KERNEL, later the same day on a busier
machine, three interleaved runs of the build before it and the build with it: 117.4 and 134.8 frames a second over the
3000 frames, 118.1 and 143.0 in the second half; the same runs gave YJIT 74.9, ZJIT 82.5, TruffleRuby 131.2 and 238.5
in the second half, monoruby 238.4.) TruffleRuby's picture differs from the others' in
38 of 76,800 pixels (the others agree to the byte), so its checksum is its own. Instructions a frame in the steady state
(callgrind, a 60-frame run less a 20-frame one), by change:

| change | total | lowered | runtime |
| --- | --- | --- | --- |
| before | 146.9M | 62.3M | 84.6M |
| ATTR_SITE (a Struct's reader is a slot read at the site) | 114.4M | 60.7M | 53.7M |
| FLT_CONV (`to_i` of an unboxed Float) | 102.0M | 60.3M | 41.7M |
| LITERAL_SEND, wide Structs static, `__method__`: type flow on | 101.1M | 59.0M | 42.1M |
| short ways for `[a, b].min`, `clamp`, a Range's `each` | 95.2M | 59.0M | 36.2M |
| FLT_CONV in the lowered code | 94.6M | 61.6M | 33.0M |
| VER_KERNEL (`draw_span`'s loop: 24.0M to 10.3M) | 80.9M | 47.9M | 33.0M |
| VER_KERNEL with closed constants in the body (`draw_wall_column_ex`: 7.4M to 3.9M) | 77.5M | 44.5M | 33.0M |
| `reverse_each` as a loop in the caller (iter_inline, `mrbbc_it_rev`) | 71.6M | 44.8M | 26.8M |
| ITER_RANGE_STEP (a Range's `each` steps in the lowered code) | 69.6M | 45.7M | 23.8M |
| the emitter's range facts (`cf2i` without its trap test, exact `i2f` constants) | 67.9M | 44.1M | 23.8M |
| short ways for `[a, b].max` and `clamp` of Floats | 66.1M | 44.1M | 22.0M |

**`reverse_each`.** `a.reverse_each { }` is a kind of iter_inline (`MRBBC_IT_REVERSE_EACH`, an Array only): the step
`mrbbc_it_rev` reads the items from the last down (one the block removed reads as nil, as `mrbbc_reverse_each` has it)
and the block's function is called directly. Before, each item cost a yield (`mrbbc_yield`, `mrbbc_user_yield` and the
block's frame calls, about 260 instructions in the drawseg scans). A Hash, a Set and a class of the program take the
call; a program's own `Array#reverse_each` is asked for first (`MRBBC_IT_GUARD`; `iter_reverse_each.rb`,
`iter_reverse_each_redef.rb`).

**ITER_RANGE_STEP** (`iter_range_step`, `--no-iter-range-step`, `BC2CPP_MRBBC_NO_ITER_RANGE_STEP=1` through bc2cpp).
The loop of `(a..b).each { }` called `mrbbc_it_each` and `mrbbc_it_next` for every value. When the loop's slots say it
is a Range's each (`st[9]` is `MRBBC_IT_RANGE_EACH`) and the value and the last are small Integers with the value below
the last, the lowered code stores the argument and the next value itself; the last value, the end and every other
receiver are the runtime's step. The slots are the runtime's own (written by `mrbbc_it_begin` only), so no program can
break the test; it is off for counting runtimes, the 16-byte layout and the size builds (`iter_range_step.rb`).

The same rule steps `Integer#step` going up (`a.step(b) { }` and `a.step(b, s) { }`; optcarrot's `0.step(248, 8)` in
the PPU's loop): when `st[9]` is the site's `MRBBC_IT_STEP1` or `STEP2`, the value, the limit and the step are small
Integers, the step is positive, the value is not past the limit and the next one is small too (the tagged sum does not
wrap), the loop stores the argument and the next value itself. A step down, the end and every other receiver (a Float
limit, a program's own `step`, which `mrbbc_it_begin` answers 0 for) take the runtime or the call as before. optcarrot:
33.39M to 32.99M instructions a frame with an `always_inline` of SPLICE_SAME's pair copy, about 0.1M of it (`iter_int_step.rb`,
`iter_int_step_redef.rb`).

**Range facts of doubles in `pathb-qbe-emit.rb`.** `to_i` tests the double against ±4e18 and then converts with `cf2i`,
whose own trap test can never fire there. The emitter keeps, within a run of statements without a label, a loop or a
`(set ...)`: the registers that are an exact constant double (`i2f` of a constant, now a copy of the double), the bool
registers that are `lt.f` of a register and such a constant, and the tests that hold in a then-arm or after
`(if c (then) (else ... (goto L)))`. A `cf2i` into a long of a register those keep inside (−2^63, 2^63) is the
conversion alone (`draw_span` 10.3M to 9.2M). Every other `cf2i` keeps its trap. The C emitter needs none of it (the C
compiler does the same).

**optcarrot's `mrb_b64` and VER_KERNEL.** `MRBBC_VER_WHY=1` prints, for each loop that gets no copy, the first
instruction that rules it out. optcarrot has eight backward loops in all and none is in `mrb_b64`: that block is the
body of `main_loop`'s `step` calls, 1957 instructions a call of straight-line code with its callees inlined (46
`mrbbc_getiv_ic` sites, 14 `mrbbc_setiv_ic`, 27 `mrbbc_dyn_attr_call`), run 7680 times a frame by the iterator's loop
in the caller. VER_KERNEL versions loops, so it has nothing to take there. What repeats in the block is the test of
self's class and of the ivar epoch at each instance variable site, and the kind test of each operand; hoisting them
needs a body versioned on self's layout (one class test at entry, the epoch again after each call), which is not done.

What is left, by size:

- `draw_span` is 10.3M and `draw_wall_column_ex` 3.9M after VER_KERNEL: about 190 instructions a pixel of the span
  loop. Its Float tables (`xs[x]`) are Arrays of boxed Floats, so each read tests the item's kind and loads through the
  box; each Array's length is read again at each access; `to_i` tests its range twice (the body's test and `cf2i`'s) with
  the bounds made again each time; and pathb-cg spills several of the body's values. monoruby and TruffleRuby compile
  such a loop from the types they saw, with the invariant tests hoisted.
- The blocks of the seg and column loops (`mrb_b93` 5.1M, `mrb_b77` 3.8M, `mrb_b80` 3.6M, `mrb_b87` 2.8M, `mrb_b95`
  2.3M) and `draw_two_sided_seg_column` 3.3M: Struct readers through ATTR_SITE's cell (a class and an epoch test each) and `mrbbc_getiv_ic` where the object's class is not known.
- The runtime's iteration (`mrbbc_it_next` 2.8M, `mrbbc_yield` 2.7M for `reverse_each`, `mrbbc_user_yield` 1.3M), the
  collector (`sweep` 1.1M, `mark` 1.1M) and `mrbbc_flt_box` 1.0M (Floats passed to a block or stored in an Array).

`MRBBC_LOWER_UNKNOWN_SENDS=1` is needed for 27 sends of 23 names that no class of the bundle defines
(`platform_start`, `door_open`, `wall_depth`, `momx`, `projectiles`, `puffs`, `explosions`, `render_at`, `death_sprite`,
`floor_clip`, ...): they are calls on the game objects (monsters, combat, doors) whose files the render benchmark does
not load. There is nothing to bind: no method of the name exists in the program.


A return kind is not taken from the one method of a name when a builtin row answers the name too (`send_row_name` in
`plain_ret_name`): `Own.from_bytes` returning an Array made `Loud.from_bytes(bytes).name` an Array's `name` for a
`Struct.packed` class (`ret_fact_builtin.rb`; `packed_struct_mixed.rb` met it once its literal `public_send` stopped
turning the facts off).

### Complex

Complex values are a runtime type (tag `MRBBC_CPX`, the class `Complex` < `Numeric`, frozen) of Integer or Float parts,
following CRuby's `complex.c` so that a Float result has CRuby's bits (optcarrot's `nestopia_palette`, `complex_palette.rb`,
gives the same 1536 Floats before rounding as CRuby):

- `Complex(a[, b])` (a Complex argument of an exact-zero imaginary part is its real part, `Complex(c, d)` of Complex values is
  `c + d * i`; nil is TypeError, a String NotImplementedError), `Complex.rect`/`rectangular(re[, im])` and
  `Complex.polar(abs[, arg])` (`not a real` (TypeError) for another argument). `polar` has CRuby's special angles: a zero
  abs or arg gives `(abs, 0.0)`, and an arg of exactly `PI/2`, `PI` or `PI/2 + PI` gives exact parts; otherwise
  `abs * cos(arg)` and `abs * sin(arg)`.
- `+`, `-`, `*` and `/` with an Integer, a Float or a Complex on either side: `f_add`'s exact-zero shortcuts (`0 + y` is y,
  so signed zeros are kept), `comp_mul`'s `safe_mul` (a zero part times an infinite one is a signed zero), and `f_divide`'s
  scaled quotient. A real on the left adds and multiplies as Complex#+ and #* do, and subtracts and divides as
  `Complex(x, 0)`. Integer-only division gives Integers when exact and raises NotImplementedError when CRuby's result has a
  Rational part (a Float division uses the Float quotient for its Integer steps, where CRuby keeps a Rational).
- `==` (with a real: the real part `==` and a zero imaginary part), `<=>` (nil unless both imaginary parts are zero),
  `eql?` and Hash keys, `abs` (an Integer when a part is exactly zero, else `hypot`), `abs2`, `arg`/`angle`/`phase`
  (`Math.atan2` with CRuby's signed-zero cases), `conjugate`/`conj`, `real`, `imaginary`/`imag`, `rectangular`/`rect`,
  `polar`, `real?`, `-@`, `+@`, `zero?`, `nonzero?`, `to_i` and `to_f` (RangeError unless the imaginary part is an exact
  zero), `to_s` and `inspect` (`1+2i`, `(1.0-0.0i)`, `1+NaN*i`), `puts`, `class`. Integer and Float answer `real`, `imag`,
  `conjugate`, `arg`, `abs2`, `rect`, `polar` and `real?` as Numeric does.
- Not lowered: Rational parts, `**`, `Complex("1+2i")`, `fdiv`, `quo`, `finite?`/`infinite?`, and `<`, `%` and the other
  operators Complex does not have (NoMethodError). `complex_ops.rb`, `rterr/complex_not_real.rb`.

### Time

Time values are a runtime type (tag `MRBBC_TIME`, the class `Time`) following CRuby 4.0's `time.c` and `strftime.c`. A Time
is its instant and its zone mode. The instant is whole seconds since the Epoch (floored, 64-bit) and a fraction: an exact
count of nanoseconds (Integer seconds and subseconds), a Float's exact fraction when it is not a whole number of nanoseconds
(the double is a dyadic rational, so `Time.at(1.1).inspect` prints CRuby's `225179981368525/2251799813685248`), or an
approximation where CRuby's exact Rational is neither (a Float's fraction added to nanoseconds: `inspect` and the digits past
the ninth are NotImplementedError there, the rest uses the floored nanoseconds). The zone mode is UTC, a fixed offset (no
zone name, as CRuby's), or local: the C library's `localtime_r` and `mktime` in the process's `TZ`, with the offset and the
abbreviation (`strftime("%Z")` of the C library) read for each instant. UTC and fixed-offset fields are proleptic Gregorian
over 64-bit days. The lowering calls `mrbbc_time_send` with the name for the methods no other builtin lowers
(`time_method`): the runtime answers by the receiver (the class Time, a Time, or Process) and raises NoMethodError for any
other receiver (so ActiveSupport's `1.day` compiles and fails at run time, as any builtin's other receivers).

- Construction: `Time.now(in:)`, `Time.at(time[, subsec[, unit]], in:)` (`:millisecond`, `:usec`/`:microsecond`,
  `:nsec`/`:nanosecond`; a Time copies its zone), `Time.utc`/`gm` and `Time.local`/`mktime` of 1 to 8 arguments (the seventh
  is usec, the eighth ignored) or Time#to_a's 10, and `Time.new` (now, or year to sec with a zone positional or `in:`; both is
  CRuby's ArgumentError; `precision:` is accepted and ignored). Fields take Integers, Strings (`"3"`, month names `"jan"`) and
  a Float second; CRuby's validation (`mon out of range`, `argument out of range` of a field past its bits, `hour 24` as the
  next day, `sec 60` as the next minute, the 30th of February as March) and zone arguments (`"UTC"`, `"Z"`, `"-00:00"` are
  UTC; `"+HH"`, `"+HHMM"`, `"+HH:MM"`, `"+HH:MM:SS"`, military letters and Integer seconds are fixed offsets; anything else is
  CRuby's message). `Time.at(Time.at(0), 1)` and other values are `can't convert X into an exact number`.
- Accessors: `year`, `month`/`mon`, `day`/`mday`, `hour`, `min`, `sec`, `usec`/`tv_usec`, `nsec`/`tv_nsec`, `wday`, `yday`,
  `zone`, `utc_offset`/`gmt_offset`/`gmtoff`, `utc?`/`gmt?`, `dst?`/`isdst`, `sunday?` .. `saturday?`, `to_i`/`tv_sec`,
  `to_f` (CRuby's nanoseconds over 1e9), `to_a`, `hash`, `subsec` and `to_r` (Rationals), `ctime`/`asctime`.
- Conversion: `utc`/`gmtime` and `localtime([zone])` (in place; FrozenError on a frozen Time), `getutc`/`getgm`,
  `getlocal([zone])`, `iso8601`/`xmlschema([digits])`, `to_s`, `inspect` (CRuby 4.0's subseconds), `strftime` (every
  directive of CRuby's strftime.c, with its flags `-`, `_`, `0`, `^`, `#`, widths, `%:z`, `%::z`, `%:::z`, `%E`/`%O`, an
  unknown directive copied as is and CRuby's `invalid format: ...` for a format ending inside one). `to_s`, `inspect` and
  `iso8601` are US-ASCII, `strftime` the format's encoding.
- Arithmetic and order: `+` and `-` of an Integer or a Float (TypeError `time + time?` and `can't convert ...`), `Time - Time`
  (a Float), `<=>` (nil for another class), `==`, `!=`, `<`, `<=`, `>`, `>=` (CRuby's `comparison of Time with 1 failed`),
  `eql?`, `between?`, Hash keys, `sort`, `max` and `min`, `round`, `floor` and `ceil` of digits (a half rounds up; `negative
  ndigits given`), `dup`/`clone`, `respond_to?` of its methods. `eql?` is lowered for the other builtin values too (Hash
  keys' eql?).
- `Process.clock_gettime(id, unit)`: `:float_second`, `:float_millisecond`, `:float_microsecond`, `:second`,
  `:millisecond`, `:microsecond`, `:nanosecond`.
- Not lowered: a Rational offset, the Rational of an inexact fraction, `Time.new` of a String,
  timezone objects and `:dst`/`:std` zones, `Comparable` as a constant, the `time` library (`Time.parse`, `Time.iso8601`,
  `httpdate`) and ActiveSupport's (`Time.current`, `Time.zone`, `ago`, `to_time`). Tests: `time_utc_fields.rb`,
  `time_strftime.rb`, `time_arith.rb` and `time_errors.rb` (CRuby's values: UTC and fixed offsets only),
  `time_local_invariants.rb` (local time prints only what holds in every TZ: tested with several), and
  `rterr/time_*.rb` (CRuby's errors).

### Main-program rescue, exception objects, Struct and File.open

A single `rescue` clause in the main program lowers as a protected region too (the same mechanism as a method's). The
rescued value is an exception object of the rescued class, whose `mesg` instance variable holds the message, so
`e.message` works and `raise e` re-raises it. `Struct.new` of literal member names, `File.open(path[, mode]) { |io| ... }`
with `io.read`, and the Array/Hash primitives `reverse`, `reverse_each`, `each_with_index`, `key?` and `Hash.new { }` with a
closed default proc are lowered here too. A block call's fall-through out of a protected region goes through the region's
exit trampoline, as every other exit does.

Nested rescue regions are lowered (see "Nested rescue" below), and so are an `ensure` with further rescues ("Ensure with
rescues"; a rescue whose body holds an ensure is the ensure's host there), and so are two or more ensures in one function
("Several ensures"). A `retry` out of a rescue clause inside an ensure is lowered too
(tests/mrbbc/lower/retry_ensure.rb). Still refused: catch tables with several
handlers that are neither nested nor disjoint. A `break` or `next` out of an
`ensure` alone is lowered (see "Ensure jumps"). `tests/bc2cpp/mrbbc_rescue_regions.rb` covers what is lowered.

### Ensure jumps

An `ensure` alone (a catch table of one type 1 entry) in a method or the main program lowers a `break` or `next` out of its body
past the clause, as the rescue inside an ensure does: the jump is held in retpend as target + 2 (0 is the normal exit and 1 a
return), the clause runs, and its exit (the instruction after the clause's RAISEIF, a JMP or the code that follows) takes the
held jump. A `return` out of the body holds retpend 1, and the clause's exit goes to the trailing RETURN of the handler, which
returns the value in ret. The same exit check applies to a rescue inside an
ensure in a method. Covered by `ensure_jumps` in `tests/bc2cpp/mrbbc_rescue_regions.rb` (break,
next, return in loops, the main program's loop, and a rescue-in-ensure return in a loop), compared with CRuby in 3 layouts,
default/stress GC. A `retry` out of a rescue clause inside an ensure enters the body's region again
(tests/mrbbc/lower/retry_ensure.rb, retry_ensure_else.rb); any other jump out of the body that `base_exit_ok` does not take is
refused ("refused: a jump out of an ensure-protected body"). A rescue nested in an ensure's body is lowered (see "Ensure with rescues").

A rescue inside an ensure in a block is lowered as in a method (the dispatch of a region goes to the ensure clause, and a
`break` or a return out of a block's ensure clause clears retpend only in the function's code; tests/mrbbc/lower/block_rescue_ensure.rb).
An `else` clause of a rescue inside an ensure (the code between the rescue clause's RAISEIF and the ensure clause, which the
body's exit jump goes to) is a third region, whose raise runs the ensure clause with the error pending as the rescue
clause's does (tests/mrbbc/lower/rescue_ensure_else.rb). A method whose code ends with no RETURN after its ensure clause (a
RETNIL past the loop the ensure is in) has no trailing RETURN: a pending return leaves at the clause's RAISEIF, as a block's
does (tests/mrbbc/lower/ensure_loop_retnil.rb).

### Ensure with rescues

A method, the main program or a block whose catch table has one `ensure` and further `rescue`s (`split_catches`) is lowered in
mixed mode: the ensure, alone or with the rescue of its body (a rescue inside an ensure: the rescue that starts where the
ensure does, when it has that shape; otherwise that rescue is one of the others), gets its regions as above (the base
regions), and every other rescue is a region of nested mode whose parent is the smallest region that holds it, a base region
or another rescue's, or the function's code. Each extra rescue must be inside a base region or outside it, and must not hold
an ensure clause's EXCEPT or RAISEIF. Its handler is the code [its target, the target of the jump at its region's end): its
EXCEPT, RESCUE and RAISEIF are lowered as nested mode's, wherever they are (in the ensure's body, its rescue clause, its
else clause, its ensure clause or outside them), and the ensure clause's RAISEIF is the first one past the clause that no
such handler holds. The extra regions' error record is nerr (rsave with a rescue inside the ensure), not the ensure's rerr: a
rescue in the ensure's body that catches its error must not leave it for the ensure clause, nor one in the ensure clause clear
the error the clause re-raises. Every region's record holds the record's address in its error word (64, 88 in a block), and
the frame roots both records. A jump out of an extra region inside a base one goes through its parent's trampolines and is
checked as the base region's own exits are (held jumps included); the ensure clause's exit check runs before a region that
starts right after the clause is entered. Covered by tests/mrbbc/lower/ensure_mixed_rescue.rb (a rescue in an ensure's body,
one in its clause, rescues in the body and in the clause of a rescue inside an ensure, rescues before and after, `return`,
`next` and `break` across them, in methods and blocks) and rterr/ensure_mixed_uncaught.rb.

A rescue around the whole ensure (`begin; begin b ensure e end; rescue; h; end`, a method's or a block's own rescue around a
`begin ... ensure`, or the main program's) is the ensure's host: the smallest extra rescue whose region holds every base
region and the ensure clause up to the end of its RAISEIF. The base regions become the host's children, so the ensure's
machinery runs in the host's region function instead of the function's own code: the base regions' protect calls and their
dispatch (retpend set on a return, a held break or next, or a block's pending return or break), the ensure clause with its
EXCEPT, RAISEIF and pending-exit checks, and the held jumps (`pend_leave_check`, which with a host runs right after the
clause's RAISEIF, as the clause's exit may be the host's end, in its parent's code). The host and the extra regions around it
(the carriers) reach the function's records through their own record, 120 bytes instead of 96: retpend, rdata and rerr at
96, 104 and 112, and retval and rethome at 72 and 80 as before, which replace the `$"..."` tokens of the region function's
code; the function's frame still roots the error records. A raise in the ensure's body runs the clause in the host, whose
RAISEIF raises out of the host to the outer rescue's handler; a raise in the clause itself does the same; a return leaves the
host with status 1 after the clause (the value already in ret), and a held break or next whose target is outside the host
leaves through the host's trampolines; the outer rescue's `retry` enters the host again (and so the base regions, retpend
cleared). With a host every jump is nested mode's, and a jump out of a base region is still checked by `base_exit_ok`. `$!` in
the clause of an extra rescue of a block's ensure (whose own clause does not track `$!`) is lowered, as that clause pushes and
pops its exception. Covered by tests/mrbbc/lower/rescue_around_ensure.rb (methods and the main program: a raise in the body
caught after the ensure ran once, a raise in the clause, return, break and next through the clause with the rescue around,
held jumps leaving the rescue's region in a loop, retry, an else clause, a rescue inside the ensure with one around both, an
unmatched outer rescue, two rescues around) and rescue_around_ensure_block.rb (the same in blocks, a return from the block
through both, and an ensure inside a rescue inside a block run by a method's ensure). Refused: a rescue that crosses the base
regions without holding them ("a rescue across the regions of an ensure") or that holds only part of the ensure's clauses
("around the clauses of an ensure"), a rescue whose clause end is not known, a bare `raise` in the rescue clause of a rescue
inside an ensure with another rescue in that clause. A function with two or more ensures goes to nested mode instead (next
section).

### Several ensures

Two or more ensures in one method, block or main program (`several_ensures`: sequential ones, one in another's body or
clause, one inside a rescue inside another, with rescues around or inside them) are lowered in nested mode
(`nested_regions`), where each catch is a Region of its own with its own record, so nothing is shared between the ensures.
An ensure's Region (`Region::ens`) protects its body as a rescue's does; its handler is the clause, which the region's caller
runs in the function of the region around it:

- A raise in the body stores status 0 in the region's record, saves the error (`mrbbc_ensure_save`: the record copied into
  the slot `esave_<tag>` and the exception rooted in `eexc_<tag>`, the flag in the clause's EXCEPT register set) and jumps
  to the clause after its EXCEPT. The clause's RAISEIF re-raises the saved error (`mrbbc_ensure_reraise`) when the flag is
  set.
- Any other exit of the body (fall-out, return, a held block return or break, a jump out to pc k: next, break, a loop's
  exit) is in the record's status, as a rescue region's: the dispatch after the region's call runs the clause first (it
  falls into the clause, whose EXCEPT stores nil), and the clause's RAISEIF jumps to the resume block `eq<tag>` after it,
  which acts on the held status (return, or set the outer region's status; release the unwind; jump to pc k; fall-out
  goes on after the clause).
- A raise, return, break or next in the clause replaces the held exit, as CRuby's does.

Refused: `$!` and a bare `raise` in an ensure clause (`ensure_errinfo_unknown`: nested mode does not track the error being
handled; err/ensure_several_errinfo.rb), unless a rescue clause starts inside it, a protected region that crosses an ensure
clause, and an EXCEPT that reuses another ensure's register. `ensure_several.rb` (sequential, nested, in a clause, in loops
with next and break, a rescue inside, block forms with each and return, a raise in the clause, a clause's return replacing
the body's, the main program), `ensure_several_more.rb` (three deep, retry, else, a held return then a raise, a rescue in
a clause, a loop's return, blocks, a GC in the clause), `ensure_rescue_ensure.rb` (an ensure inside a rescue inside an
ensure) and rterr/ensure_several_uncaught.rb (every clause runs, outermost last, before
the error leaves the program) cover these; their order is CRuby's and the pinned mruby's.

### Nested rescue

A method, the main program or a block whose catch table has several `rescue` (type 0) handlers is lowered with one protected
region per handler (`nested_regions` in mrb_lower_plans.hpp). The regions nest as their ranges do: a region inside another is run by the
outer region's own function, with its own record, and its handler (in the outer region's clause, or in the body of the
outer region) reads the shared error record (word 64 of each record; word 88 in a block, whose words 40 to 80 are its argc,
frame, home, disp, retval and rethome). An exit from a nested region goes out through the trampolines of its parent.

Each rescue clause pushes its exception as `$!` when it starts (EXCEPT) and pops on every edge that leaves it, as a single
rescue does. The pops are counted per edge (`pops` in lower_irep): an edge leaves each clause that holds its source and not its
target, so an inner clause's exit inside an outer clause pops one, and a return or a `break` out of both pops both. A raise out
of a region restores the `$!` stack to the value the region started with (mrbbc_protect); a region that completes keeps what its
body left, because a body inside an enclosing clause pops that clause on its own exit edges. A bare `raise` in a nested clause
re-raises `$!`, the innermost exception (`mrbbc_raise_call`), not the single rescue's recorded error.

A block's pending return or break out of a nested region is held by the region's epilogue (status 2 or 3, `mrbbc_unwind_hold`),
and the nested dispatch releases it into the parent (`mrbbc_unwind_release`), as a single block region does. Regions that start at
the same pc nest: a jump from outside to that pc enters the outermost of them, whose protect call is in the code that jumps
(a `break if` in front of a `begin` that opens two of them, for example).

Covered by `tests/bc2cpp/mrbbc_nested_rescue.rb` (tests/mrbbc/nested_rescue/program.rb, compared with CRuby 4.0.6 in 3 layouts,
default/stress GC): a rescue inside a rescue clause (the inner clause's own class, `$!` restored to the outer exception after
it, an exception raised from it reaching the outer region, a `return` and a bare `raise` from it), a rescue in a rescue's body,
the same in a block (including `return` from the block out of a nested region, `break` out of one, `next`), `retry` in a nested
rescue, a `break` out of a loop from nested clauses, and a `$!` read in a method called from a nested clause.

Still refused: a bare `raise` in a clause of a rescue whose end is not known (no jump past the clause), and `$!` in such a clause
("refused: $! in a rescue clause whose end is not known is not lowered yet"); `$!` in a clause of a rescue inside an ensure (above).
A catch table with an `ensure` and several rescues is mixed mode's ("Ensure with rescues" above). A `retry` in a rescue nested in
the rescue clause it retries (the region it jumps to is entered in the code of an ancestor of the jump's region, or of the
function) leaves through the trampolines, and the dispatch at that level enters the region again
(tests/mrbbc/lower/retry_nested_clause.rb).

## The C backend and the Wio Terminal

QBE has no 32-bit Arm target, so a lowered program reaches 32-bit Arm, and any other target a C compiler has, through C:
`scripts/pathb-c-emit.rb` (run by `scripts/mrb.rb`, in the mruby subset the other emitters use) turns the lowering's IR
into C99, which the host's `cc`, `arm-linux-gnueabihf-gcc` or the `arm-none-eabi-gcc` of the Arduino and PlatformIO Wio
toolchains compile.

```
mrbc_rb -o prog.rite prog.rb
mrbbc_lower --value=4 --pointer=4 prog.rite > prog.ir      # --pointer=4: an ILP32 target
scripts/mrb.rb scripts/pathb-c-emit.rb prog.ir > prog.c
arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -std=c99 -Os -DMRBBC_VALUE=4 \
  -Itests/mrbbc/runtime -c prog.c
```

The emitter has a native build of its own (`pathb-c-emit` in `MRB_SCRIPT_LIST`, `bundle exec ruby
scripts/setup-mrbbc-scripts.rb --script=pathb-c-emit`), which `scripts/mrb.rb` runs when it is fresh and which
`tests/mrbbc/lower/run.sh` resolves once for `MRBBC_BACKEND=c` (`c_emit`, as `qbe_emit`). Its world,
`tests/bc2cpp/run_pathb_c_emit.sh` (`worlds-mrbbc.list`), compares it with CRuby on IR lowered from every 8th program of
`tests/mrbbc/lower` (LP64, and ILP32 with `--no-ic --sym-ids` for every 24th), on the IR of the emitter itself and of
`pathb-qbe-emit.rb`, and on the refusal and error paths. Lowering the script needed two forms:
- `Integer#times` without a block (`n_disp.times.all? do |k| ... end`): an Enumerator in CRuby, lowered as the Array
  `0...n` (`mrbbc_int_times_ary`), as the blockless `each_char` and `each_line` are lowered as their Arrays
  (`int_times_enum.rb`).
- `count(obj)` in a program that defines a `count` of its own (`CEmit#count`): the dispatch runs the program's method for
  its receivers and falls through to the builtin `Array#count` / `String#count` for the others (`int_program_count.rb`).

### Compact sites

The lowering writes a site's fast path in place: a send's cache hit, its lookup, a branch per method of the name, the
`method_missing` call and the unwind check after each. That is fast, and in a program of tens of thousands of bodies it is most
of the binary. `mrbbc_lower --compact` (`bc2cpp --mrbbc-compact`) makes a site a call instead:

- a send is `mrbbc_send_ic` (`mrbbc_send_ic_blk` with a block, keywords or a vector of its own): the inline cache, the call
  through `mrbbc_user_call_kw`, `method_missing`, NoMethodError, and the unwind flag as one result. The site keeps its builtins
  for the receivers no program method is for (the result -1). A splat, a `**h`, and a call bound to one method keep their form.
- an instance variable is `mrbbc_getiv_ic` or `mrbbc_setiv_ic`;
- `raise` and the other names of self's own that a class of the program defines are the same call; -1 is the builtin's branch;
- a frozen String literal is `mrbbc_fstr_ic`, which reads its cell itself;
- a Symbol literal is a load from `mrbbc_symcells`, an array of words that `mrbbc_sym_cells` fills once, right after
  `mrbbc_symtab_init` (`sym_cells_fill`). The words are no constants: a name a native part interned before keeps its own id;
- `a[i] = v` is `mrbbc_setidx` with no Array store in place, a send has no entry of its own (`spec_site`), and no instance is
  reused by the escape tracking (`esc_prepare`);
- `--no-enter-inline`, `--no-send-ic-inline`, `--no-inline-calls`, `--no-flt-inline`, `--no-mul-inline` and
  `--no-ivar-direct` are implied.

It is on by default from 20000 bodies (`kCompactIreps`), and `--no-compact` turns it off. It assumes nothing about the program:
the lookup is the one every other site uses. A block record, an array or an object whose place depends on the method found goes
to the heap before the call, as at any site whose branches are not written. A module (`--module`) is never compact, and
`--no-ic` and `--no-sym-names` programs keep their sends.

The calls a compact program makes most have their common case first, with no call inside it (a function that calls
saves registers on every entry):

- `mrbbc_alloc` remembers a class whose instance is a plain object (`MClass.alloc_plain`: no core class or subclass of one,
  no module, Set, Struct.packed class or host handle, and no class `mrbbc_new_kind` builds itself). That is the class's
  ancestry, which never changes; a program with static layouts has `ivl_fam` for the same test.
- `mrbbc_setiv_ic` sets the cell's own object, or an object of the cell's class whose slot is set already or is the next
  one an `initialize` fills, before anything else; `setiv_ic_slow` is the rest (a packed member, a subclass, a frozen
  object, a variable on the list).
- `mrbbc_getiv_i` (an accessor's body, a Struct member's reader) keeps the slot the last read of a name found in a class
  with a learned layout (`getiv_memo`, 256 entries). An entry is used only where the object's class's layout names the
  same symbol in that slot, so nothing has to end one. Not with worker threads, whose layouts are read atomically.
- `mrbbc_block_enter_bind4` binds a yield of exactly the block's required parameters itself, as
  `mrbbc_method_enter_bind4` does a method's plain call.
- `mrbbc_getconst_i`, `mrbbc_getconst_lex_i` and `mrbbc_getmcnst_i` (a program without static constant slots:
  `--no-static-const`, or one that defines `const_missing`) find the constant cache's hit themselves (`cc_hit`), with the
  names read in place; a miss is the read by name, which alone fills the cache.

With source positions, a raise keeps the places it was at as one String of records (`"btraw"`, `raise_bt_set`) and
`exc_bt_force` makes the Array of `"file:line"` when `backtrace`, `backtrace_locations` or `set_backtrace` first asks:
most exceptions are rescued and never asked.

For a binary to keep, link what `scripts/pathb-qbe-split.rb` builds ("Splitting the IL", below) with
`-fuse-ld=lld -Wl,--gc-sections,-z,pack-relative-relocs,-s`.

Two reductions apply without the switch. A test of the method number against more than four numbers (does this method keep its
arguments?) is a search of a shared table (`mrbbc_id_in`) instead of a comparison each. And `mrbbc_mm_try` is
`mrbbc_mm_wanted` and `mrbbc_method_missing` in one call.

A size-bound program also gets smaller functions:

- `--no-rt-direct`: `mrbbc_gc_leave_take` is the one exit of a function whose calls are checked. It does `mrbbc_unwind_check` on the
  record's own frame, then `mrbbc_gc_leave_u`.
- `--no-enter-inline`: `mrbbc_block_enter_bind4` enters and binds a block, as `mrbbc_method_enter_bind4` does a method.
- `--no-ic`: an accessor's function is `mrbbc_attr_get_i` or `mrbbc_attr_set_i`; under `--sym-ids`, a Symbol loaded right before
  `[]` or `==` goes with the call (`mrbbc_getidx_sym_i`, `mrbbc_eq_sym_i`).
- `--int-inline-in=FILE`: the operators test for small integers in place only in the methods that FILE names (as in
  `--recv-guards-in`) and their blocks. Elsewhere `mrbbc_binop` does it, unless both operands are proved small.

In every build, a method copies its block to its frame only where something reads it there (`block_slot_read`). A C compiler
then passes no block to the others.

### Splitting the IL

`scripts/pathb-qbe-split.rb --cg=scripts/mrbbc-codegen FILE.ir DIR` writes the QBE IL as many files and compiles each with
`tools/pathb-cg`, whose own assembler writes the object: no C compiler and no assembler run for the program. One run of the code
generator over a closed world's IL (2.9 GB for the pinned Discourse) needs more memory than a 15 GB machine has; a file of it
needs under 1 GB. The emitter runs in the workers, which the parent forks after it has read the forms that are not functions, so
the IL is written in parallel too (`pathb-qbe-emit.rb --stream` is one process: 550 s for that world, against 300 s here for the
IL and the objects on four CPUs). Every function is exported and the data is defined once, in `data*.ssa`; strings are `b "..."`
items. `DIR/objects.txt` is the response file for the link. The largest functions have files of their own (`--big-bytes`). A
module that needs the driver's work on the assembly (weak references, aliases, x87 thunks, raw assembly) is refused.
`tests/bc2cpp/mrbbc_qbe_split.rb` checks that the result prints what the whole-module IL does.

A host build (`ScriptWorldMrbbcBuild.build`, so `bc2cpp`'s native builds and `scripts/mrbbc-run`) takes this route by itself
from `MRBBC_SPLIT_BYTES` of IR (64 MB), and links such a program with `--gc-sections` and without its symbol table
(`MRBBC_KEEP_SYMBOLS=1` keeps it, for a profiler). There was a route through C for such programs (`scripts/pathb-c-split.rb`
and a C compiler, 1,300 to 1,500 s for that world) and `MRBBC_BACKEND=c` for any host build: both are gone. The C emitter stays
for the targets `tools/pathb-cg` has none for (Thumb-2, WebAssembly) and for the suite that checks it (below).

**Incremental builds.** A file is named after its first function, and where it ends depends on the function there alone (its name's
hash against its size), so a change to the program leaves the files of its unchanged parts as they were. A lowering rule that
changes 1% of the functions still changes many files; a method added or removed renumbers the methods after it, which changes
most of them.

**Dispatch tables.** The lowering writes `mrbbc_user_call_kw` and `mrbbc_user_yield` as a search by halves over the method's or
block's number, which the C emitter turns into a table and a C compiler would too. `pathb-cg` keeps what it is given, seventeen
compares for a hundred thousand methods, so the emitter's `--dispatch-tables` (on in the split tool, `--no-dispatch-tables` there)
writes the two as a table of the functions and one indirect call; a number whose body was pruned goes to `NAME__rest`, the
dispatcher without the table's branches.

**Size.** The code generator's options are `--cg-flags`, by default `-U -z -f -B` (`docs/notes/pathb-cg.md`): no unwind tables
(the code of mrbbc unwinds by the status its calls return; they were 17 MB of that world's 374 MB), a section for each function,
functions aligned to 2 bytes and not 16, no `endbr64`. With them the world's binary is 353 MB against 341 MB through
`clang -Os`, and 281 MB against 274 MB without the symbol table, which was about 70 MB of either.

### WebAssembly

The same route builds a program for the browser: lowered with `--pointer=4` (wasm32 is ILP32), written as C and compiled
with emcc. A wasm module has no libuv, so the runtime's host I/O (`MRBBC_LIBUV=1`, the `mrbrt_uv.h` interface: files,
directories, the environment, the working directory) is `tests/mrbbc/runtime/mrbrt_posix.c` there, the same functions on
POSIX calls, which Emscripten maps to its in-memory file system; spawning a process returns `-ENOSYS`. Onigmo is built
with emcc (`MRBBC_ONIGMO_HOST=wasm32-unknown-emscripten tests/mrbbc/runtime/onigmo.sh`). `scripts/setup-mrbbc-wasm.rb`
builds the wasm explorer's two scripts this way (`docs/notes/pathb-wasm-frontend.md`, "The scripts in the browser"); their
output is byte for byte CRuby's on the explorer's examples and `tests/pathb-ir`.

### The data model

The lowering's default IR is LP64: its `(layout ...)` header says `(long 8) (pointer 8)` and the IR's `long` means
two things, the C `long` of the runtime's prototypes (argument counts, statuses, a method's `argc` and `kw`) and the 64-bit
integer of a value (a word of the 8-byte layout, the int64 of the 16-byte one, and the integer fast paths on them). On
ILP32 those differ. `mrbbc_lower --pointer=4` (`LowerOptions::pointer_bytes`) writes the header
`(long 4) (long_long 8) (pointer 4)` and types the 64-bit integers `long_long` (`i64ty()`: the word type `wty()` of the
8-byte layout, `load_int`/`store_int` and the int64 operations of the 16-byte layout, and the copy of a 16-byte value);
`long` stays the C `long`. The 4-byte layout's word is `int` either way, so on ILP32 it holds a pointer directly (no arena
below 2 GB is needed). The records the IR builds for itself (a protected region's 96-byte record, `retpend`, `rethome`)
keep their 8-byte strides: a 4-byte pointer or `long` in an 8-byte cell is read back from the same offset, and the runtime
writes only through typed pointers it is given (`mrbbc_unwind_hold`'s `long *` and `MV **`). Slots are over-sized on ILP32,
never under-sized (the GC record is 56 bytes; `MrbbcGCFrame` is 28 there). Without `--pointer`, the IR is the LP64 IR.
`mrbbc_user_yield`'s block parameter is `(ptr (const (struct "MV")))`, as
`mrbrt.h` declares it.

### The emitter

The emitter covers the IR the lowering writes, not the whole Path B IR, and refuses (exit 3) any other form, type or
operand. Its choices:

- Types are the IR's: `int`, C `long`, `long long`, `unsigned char`, `_Bool`; a pointer register is `void *`. The C starts
  with compile-time checks (a negative array size) that `sizeof(long)` and `sizeof(void *)` are the header's and that
  `sizeof(MV)` is the `(abi-type "MV" ...)`: LP64 IR built for armhf, or a runtime built with another `MRBBC_VALUE`, does
  not compile. A constant that does not fit its type in the header's layout is refused.
- Calls use the runtime's own prototypes: the C includes `mrbrt.h`, and the compiler converts each argument and result
  (an IR `long` count into an `int` parameter, a `(ptr unsigned_char)` into `const MV *`), so a call has the runtime's ABI on
  every target. The functions the IR defines are declared from their IR signatures, with `MV *` and `const MV *` for the
  pointers to MV; where `mrbrt.h` declares them too (`mrbbc_user_call`, `mrbbc_user_yield`) a disagreement is a compile
  error.
- Memory: every load and store is a `memcpy` of the IR type (inline helpers; a compiler makes one load or store of it), so
  no object is read through a type it does not have and `-fno-strict-aliasing` is not needed. A slot is a union of its
  bytes with `long long`, `double` and `void *` (alignment 8, C99 has no `_Alignas`); the slots other than the frame and the
  GC record start zeroed. The lowering's static globals (`(global NAME TYPE SIZE ALIGN (static) (init (zero 0 SIZE)))`,
  the inline-cache cells) are zeroed static unions of the same kind, and `@"NAME"` is their address.
- Arithmetic: `wadd`, `wsub`, `wmul` and `wshl` are computed in the unsigned type and converted back (the conversion is
  implementation-defined, modulo 2^n on every compiler in use; no signed overflow); `cadd`, `csub` and `cmul` call
  `abort()` on overflow (`__builtin_*_overflow`, or portable checks without GCC or Clang), and `cdiv` and `crem` on a
  zero divisor and on the smallest value divided by -1; `cshr` is an arithmetic shift that never shifts a negative
  number; a shift count must be a constant below the width or is checked at run time. On `double`: `fadd`, `fsub`,
  `fmul`, `fdiv`, the ordered comparisons `lt.f` and `le.f`, and `i2f` from an integer register or constant.
- Registers are locals declared at the top of the function and initialized, so a `goto` skips no initialization. A `let` or
  `set` whose register is never read (transitively) is dropped, but a call is kept for its effect, so the C has no unused
  variables; it compiles with `-std=c99 -Wall -Wextra -Werror` at `-O1`, `-O2` and `-Os` with GCC (host, armhf and
  arm-none-eabi).

### Outlining the Thumb-2 assembly

GCC has no outliner for Arm, so `scripts/thumb-outline.rb` rewrites the assembly it writes (`gcc -S`, then the script, then
`gcc -c`). It moves instruction sequences that repeat within one file into local functions, found with a suffix array and its
LCP intervals (the structure of llvm/llvm-project#256553). A sequence that leaves the function is reached with `b.w`. Any
other is reached with `bl`, only where a liveness pass shows lr dead, and never if it moves sp; a call may end it and
becomes a jump. An IT block, a branch, a label, a literal, a use of lr or pc, inline asm or a directive ends a sequence.
`MRBBC_THUMB_OUTLINE=1` makes the cortex-m4 leg of `tests/mrbbc/lower/run.sh` compile the program and the trimmed runtime
through it; `ruby tests/thumb-outline/test.rb` tests what it moves and what it leaves, and CI runs it with a set of outlined programs
(the "Cortex-M4 (qemu) outlined Thumb-2" leg). It is off by default: it trades time for flash. On four small programs under qemu (`-icount shift=0`, CMSDK
timer; instructions, not Cortex-M4 cycles), the outlined builds ran 2.4% (recursive calls), 2.8% (Strings and a Hash), 4.0%
(object allocation) and 5.3% (Array loops and blocks) more instructions, for linked text 2.4% to 2.5% smaller.

### Running the suite through C

`tests/mrbbc/lower/run.sh` takes:

- `MRBBC_BACKEND=c`: the C backend with the host's `cc` (`-O1`; `MRBBC_C_CFLAGS` replaces it). QBE is not needed.
- `MRBBC_TARGET=armhf`: lowered with `--pointer=4`, the program, the runtime and Onigmo cross-built for 32-bit Arm Linux in
  Thumb-2 (`-march=armv7-a+fp -mfloat-abi=hard`, static) and run under `qemu-arm`.
- `MRBBC_TARGET=cortex-m4`: the Wio Terminal's Cortex-M4F (below), each program linked into the Wio's memory and run on
  `qemu-system-arm -M mps2-an386` (a Cortex-M4 board) with semihosting (`tests/mrbbc/cortex-m4/qemu.sh`).

On the Wio, `sin`, `cos`, `atan2`, `hypot` and `pow` are the runtime's own (`mrbrt_crmath.c`, see "libm on the Wio"
below). CI runs the Wio leg on the fiber, GC, string, array,
hash and runtime-error programs.

### The Wio Terminal

The Wio Terminal's ATSAMD51P19 is a Cortex-M4F (Thumb-2, single-precision FPU) with 512 KiB of flash and 192 KiB of SRAM,
no MMU, and newlib. rpg-maker-clone's `app/wio/mrbbc/build.sh [--elf] PROGRAM.rb OUTDIR` builds a program for it with
`-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -ffunction-sections -fdata-sections`, in the 4-byte layout
by default (`MRBBC_VALUE`; a 32-bit word is half the frames of the 8-byte one): OUTDIR gets `NAME.c`, `NAME.o`, `mrbrt.o`
and `libonigmo.a`. With `--elf` it also links `NAME.elf` for qemu: `startup.c` (vector table, reset handler, FPU on,
newlib's semihosting streams, the runtime's `driver.c` as main) and the linker script, which holds the image to 512 KiB of
flash at 0 and 192 KiB of SRAM at 0x20000000, with the main stack (24 KiB) at its top and the heap below it. This
repository's copy of the two is `tests/mrbbc/cortex-m4/startup.c` and `cortex-m4.ld` (`MRBBC_M4_STACK`), which
`MRBBC_TARGET=cortex-m4` links.

- Regexp: Onigmo cross-builds for `arm-none-eabi` (`onigmo.sh` with `MRBBC_ONIGMO_HOST=arm-none-eabi` and newlib's
  `nosys.specs` for configure's link tests), so nothing is stubbed. Its Unicode property and age tables take about
  270 KiB of flash in a program that uses Regexp, so the Wio build turns them off (`MRBBC_ONIGMO_NO_UNICODE_PROPERTIES=1`: `USE_UNICODE_PROPERTIES` and
  `USE_UNICODE_AGE_PROPERTIES` undefined in the unpacked `regenc.h`); `\p{...}` past the POSIX classes is then a syntax
  error, the rest of the Ruby syntax (classes, `\w`, `[[:alpha:]]`, case folding) is unchanged.
  `build.sh`'s `MRBBC_WIO_UNICODE_PROPERTIES=1` keeps them for a part with more flash.
- The heap: newlib's `_sbrk` (librdimon's, and the usual Arduino ones) refuses to grow the heap past the current stack
  pointer, which is inside the heap while a fiber runs (a fiber's stack is `malloc`'d), so a fiber could not allocate.
  `startup.c` links its own break (`-Wl,--wrap=_sbrk`) whose limit is the bottom of the main stack; a Wio project that uses
  fibers needs the same from its core's `_sbrk`.
- The collector (small, targeted changes in `mrbrt.c`): the threshold is max(3 * live, 16 MiB) on a hosted target (live + 64 MiB once
  more than 32 MiB is live, `GC_GROWTH_FULL`),
  and max(live / 2, 32 KiB) elsewhere, where the heap is not much more than the live data
  (`-DMRBBC_GC_MIN_THRESHOLD=bytes`, `-DMRBBC_GC_GROWTH_PERCENT=n`, and at most `-DMRBBC_GC_MAX_THRESHOLD=bytes`, unset by default); an object allocation that finds no memory collects (at the point where the
  threshold's collection would run) and tries once more; a fiber's stack (16 KiB on a non-hosted target) counts towards
  the next collection, so dropped fibers are collected before the heap runs out.

The runtime's lookup caches are 64 ivar and 64 method entries there (4096 each on a hosted target, 131072 methods on a 64-bit
one, `-DMRBBC_LOOKUP_CACHE=entries`). A program that sends a method
by name reaches the whole dispatch, which reaches Regexp, so Onigmo comes in. RAM at run time is the heap: what is left of
the 192 KiB after the static data and the 24 KiB main stack,
shared by the objects, their buffers and each running fiber's 16 KiB stack (`MRBBC_FIBER_STACK`).

### Tenured objects

With the tracing collector on the walking pool (precise roots, no counts, no MMTk) a frozen object can be left out of later collections
(`GC_TENURE`; `-DMRBBC_GC_TENURE=0` turns it off). A frozen Array or plain object whose references are all to such objects, or to
immediates, can never refer to a new object. The sweep leaves its mark bit set (`listed`), so the next collection neither goes through it nor
frees it. A program that reads a large file into frozen trees pays for them once.

- Dead ones are freed by a full collection: `GC.start`, any other collection that the threshold did not ask for, and the threshold's own
  once the tenured bytes are twice the live bytes of the last full one.
- The runtime itself stores in frozen objects (the singleton class in its owner, a hidden variable). **Every such store says
  `GC_REMEMBER(o)` first**, which makes the object an ordinary one and a root until the next full collection. A new place that stores a
  reference in an object that may be frozen must do the same.
- Not tenured: an object with singleton methods or variables past its slots, an Array of packed doubles, an unboxed Float, a Hash.
- The tenured bytes earn half the garbage of others before the next collection, as they are swept over but not traced.

The sweep also makes the free lists again in the order of the addresses, and a chunk without an object left can be cut for cells of any size
(`pool_empty`) instead of staying with the size that it had. The 2 MiB blocks come in runs of up to 64 MiB as the pool grows: one at a time,
aligned, they took twice their size of the heap. `tests/mrbbc/runtime/gc_test.c` (`frozen_trees`) and `tests/mrbbc/lower/tenured_objects.rb` are the tests.

### The method table of a large program

Measured on Discourse's pages (32 pages, repeated in one process), where the call sites' own cells do not reach: a request looks up
tens of thousands of pairs of a class and a name, misses included.

- `meth_cache` has two places for each hash (`meth_cache_second`), and both belong to one slot (`METH_SLOT`): while the two were each
  other's second place, two lookups with the two as their slots drove each other out at every call. What an entry is keyed by is the class for `find_chain_hit`, the
  address of its `sdefs` for `find_sdef_cached`, of its `defs` for `find_own_cached`, and one byte into the singleton of an extended
  object for `find_ext_cached`; `off` says how far that is into the class.
- An entry holds while its name's epoch does (`METH_CACHE_EPOCH`). A collection used to end them all, as it may free a class; on a
  hosted target with the tracing collector `meth_cache_prune` runs between the marking and the sweep and takes out the entries whose
  class, method or place found is not marked. The call sites' cells still end with each collection (`meth_epoch`).
- `obj.extend(Mod)` changes no lookup kept by a class. A cell that keeps a class tests each object for a singleton (`obj_ext`,
  `obj_sdefs`), and one that keeps the object itself has set `MObj.kept`, so only the first extend of such an object moves
  `meth_epoch`.
- `super_cache` keeps where a `super` goes on (`super_def`) by the class of self, the owner, the kind and the name, for one
  `meth_epoch`: the walk lists all of self's ancestors. An object with singleton methods or modules of its own is not kept.
- `site_answers` (SITE_ANSWERS) has what the send cells were last filled with, by the receiver's class (a class value: itself), the name, the
  finder and the count of arguments (which is in the slot's hash too: `option(a)` and `option(a, b)` do not take each other's place), for
  one `meth_epoch`. A site that sees several classes takes its next answer from there. Only answers that any receiver of the class gets are
  in it: a miss, or a filled cell whose method the finder found too. A fast one (public or a self call, no alias or `define_method` body)
  is taken as it is; any other (an accessor, an alias, a `define_method` body, a call with keywords, a private method) goes through
  `ic_hit`, as the cell of a site that sees its class again does: the visibility for the caller, the count, and what the call has pending.
  A value of a core class keeps the program's method in its cell as a plain object does, except under a builtin's name: while an alias of
  the builtin runs on a value, the program's method is hidden from that value (`alias_skips`), which a cell read in place does not ask.
  Such a method, and an alias of a builtin (`blank?` for `empty?`), is an answer that fills no cell (`cell` 0): the sites ask
  `alias_skips` before they look.
- `yield_symbol` (YIELD_SYMS) keeps what a Symbol block's Symbol was last found to be for a kind of receiver, in a table of 16 by
  the Symbol and the kind: a builtin of `mrbbc_send0` or a case mapping of `mrbbc_str_mut` for a plain value of a core class (its
  tag), or the program's method for the plain instances of a class (no singleton methods, no extend; only a method whose call sets
  no pending value, `def_plain`). An entry holds for a method epoch and is not looked at within a `__core__` call or an alias of a
  builtin, where a lookup may skip the program's method. Before, only the builtins were kept, in one entry, so
  `words.map(&:upcase)` and `users.map(&:name)` searched the name tables for every element (`sym_block_answers.rb`).
- `kw_sym` (KW_NAMES) finds the Symbol of a keyword parameter's name (`mrbbc_key_p`, `mrbbc_karg`) and of a literal Symbol in a run
  of literals (`mrbbc_lit_run`) by the name's address, with its text compared at a hit. The names are the lowered program's
  strings, not the symbol table's own, so the pointer cache of `intern` never had them and every call searched the table. The few
  keys of a call's keywords are compared in place (`kw_index`): a Symbol is its own identity.
- `mrbbc_find_ic` takes a fast cell for another plain object of the cell's class without leaving its frame, as `mrbbc_find_ic_self` does
  (the objects of a list, one after the other).
- `ancestor_answers` keeps `has_ancestor`'s walks by the two classes for one `meth_epoch`: the tests of what a value is (a Mutex, a Queue,
  a Thread, an Enumerable) ask the same pairs at every send, and a Rails model's class has about a hundred modules to walk.
  `-DMRBBC_ANCESTOR_CHECK=1` walks at every hit too and aborts on an answer that differs. Not with `MRBBC_SMALL_SYMBOLS`.
- `core_rows` is the index of `mrbbc_core_methods`' lines by class name; a class of the program, which has no line, read them all.
- A method name given as a String (`public_send("x_#{y}")`) is looked up as its symbol's text (`name_cstr`), which has one address,
  and `sym_text_cache` finds the symbol of a text at another address, or that there is none, without searching the table.
- `super_key` keeps the text of `__super__NAME`, the prelude's methods, so that a lookup of one has the same address each time.
- The compiled patterns (`rx_cache`) are counted by the Regexps that have them; a full table gives up those with none.

### The conservative collector's pool on a 64-bit host

`POOL_RUNS` (`mrbrt.c`): with the live bits (`MRBBC_GC_BITS`), 16-byte granules and no counting, the pool has no free list per size to be
sorted back after a sweep. The sweep goes over each chunk's bits once, frees the dead objects' buffers and turns the gaps between the
live objects into runs: one of `POOL_SMALL` bytes or more goes on `pool_runs`, a shorter one on the list of its length. An allocation
cuts from the current run (`pool_next` to `pool_end`) and sets its bit in the chunk that `pool_base` and `pool_used` name, without a search
for the chunk. Empty chunks are kept up to the bytes that this collection leaves alive, and the rest go back to `malloc`.
`-DPOOL_RUNS=0` gives the lists again. On Discourse's pages a collection takes about 300 ms with it against 470.

The mark phase finds the chunk of an address in `pool_map` (made for each collection) instead of a binary search, and `mark_ahead` holds
the last `MARK_AHEAD` references while the headers they name are fetched from memory. Marking Discourse's 130 MB takes about 90 ms with
the two against 130.

**Maps beside the cells.** Each chunk has four bitmaps after its cells: used, marked, owns a buffer, and covered by a longer cell. The mark
bit is in the map, so an object that is marked already is not read again, and the sweep reads the maps alone: it touches only the dead
objects that own a buffer (`sweep_owner`, 32 at a time, with their headers fetched ahead). Every path that gives an object a buffer must
set its owns bit (`gc_grow`, `gc_list_object`, or a kind in `POOL_KIND_OWNS`); `-DMRBBC_GC_OWNS_CHECK` aborts on a dead object that owns a
buffer nobody listed. On Discourse's pages the sweep went from about 100 ms to about 50.

A Hash keeps its keys and values in one buffer, and one that is made with room for up to `HASH_INLINE_MAX` (8) pairs has them in its own cell
(`hash_room`), so a small Hash owns no buffer. `pattern_regexp` keeps the Regexps of the last short String patterns (`lit_regexps`).

A closure (`Clo`) is as long as its nesting depth needs (`clo_bytes`): the frames it can reach, `nd` of them and their owners, stand
after the fields every closure has, and only a Method or an UnboundMethod has the fields from `mname` on. Read a frame through
`clo_disp`, and none past `nd`.

### libm on the Wio

The suite's expected outputs are mruby's (or CRuby's) on x86-64 glibc, and a Float prints its shortest round-trip digits,
so a last-bit difference shows. newlib's `sin`, `cos`, `atan2`, `hypot` and `pow` (fdlibm's, on a Cortex-M4F) differ from
glibc's in the last bit on some inputs, and its `fma` is not fused (`x * y + z`). So on a target that is not hosted (`MRBBC_CRMATH`, 1 unless
`__unix__`, `__APPLE__` or `_WIN32`; `-DMRBBC_CRMATH=0|1` overrides) `mrbrt.c` includes `tests/mrbbc/runtime/mrbrt_crmath.c`
and calls its functions where a program's value comes from them (`Complex.polar`, `Complex#abs`, `Complex#arg`,
`Float#**`, `Math.sin`, `Math.cos`). A hosted build keeps its C library's, and the build lines are unchanged.

- `sin`, `cos`, `atan2` and `hypot` are CORE-MATH's correctly rounded binary64 functions
  (https://core-math.gitlabpages.inria.fr/; `src/binary64/sincos/sincos.c`, `atan2/atan2.c` and `tint.h`,
  `hypot/hypot.c`, as vendored by the `core-math-sys` 1.4.0 crate). glibc's are not always correctly rounded, so
  the Wio agrees with x86-64 glibc except where glibc is off.
- `pow` is glibc's own: Arm's optimized-routines `pow`, which glibc and musl share (from musl 1.2.5's `pow.c`,
  `pow_data.c` and `exp_data.c`), with the multiply-adds that GCC contracts in glibc's x86-64 FMA build (`e_pow-fma.c`)
  written as `fma`. `crmath_test.c` checks that it gives glibc's bits; on x86-64 without FMA glibc
  runs the build without, which differs on some inputs.
- `fma` is musl's (exact, in 64-bit integers), with the sign of a zero result fixed.

The port: the 128-bit integers of CORE-MATH are pairs of 64-bit words, only round-to-nearest is handled (soft double on
the Cortex-M4F has no other), and errno, the exception flags and atan2's report of an unexpected hard case are left out.
CORE-MATH and musl are MIT licensed; their notices are at the top of `mrbrt_crmath.c`. `tests/mrbbc/runtime/run.sh`
runs `crmath_test.c`: special values (zeros, subnormals, the boundaries of the fast paths, CORE-MATH's known hard cases,
huge arguments, infinities, NaN) and their pairs, and a million random doubles of each of four kinds (any bit pattern,
[-10, 10], exponents in [-30, 30], every exponent) against the host's libm as above; the slow paths (`sin_accurate`,
`cos_accurate`, `atan2_accurate`, `as_hypot_hard`, where the 128-bit arithmetic is) alone against the fast ones on 390,000
arguments; `fma` exactly. With `arm-none-eabi-gcc` and `qemu-system-arm` it also builds the test for the Wio and checks
that a hash of the results over 4,000 random arguments (with the slow paths) is the host's.

Math's other functions (`tan`, `exp`, `log`, ...) are still newlib's.

### An Arduino sketch for the Wio

`build.sh` gives the files a Wio project links. The program's entry is `void mrb_irep_0(MV *ret)`. The hosted drivers run
it with `mrbbc_run(mrb_irep_0, &ret)`, which prints an uncaught Ruby error on stderr and calls `exit(1)` (the lower suite
compares that with mruby). A sketch runs it with

```c
int mrbbc_run_status(void (*entry)(MV *ret), MV *ret, MrbbcCallError *error);
```

instead: the same run under the collector, but an error the program does not rescue returns `MRBBC_RUN_ERROR` (0), prints
nothing, sets `*ret` to nil and leaves the error's class name and message in `error->kind` and `error->message`
(`MrbbcCallError`, `mrbrt.h`; 96 and 256 bytes, truncated past that); a run that ends normally returns `MRBBC_RUN_OK` (1)
with the program's value in `*ret`. It may be called again after either, so `loop()` decides whether to report the error
and go on, run the program again or halt. The runtime's state outlives a run: classes, methods, constants and globals stay,
so a second run of the same program redefines its methods and sees the globals the first one left.

`Kernel#exit` and `exit!` end the run, not the board: under `mrbbc_run_status` they return `MRBBC_RUN_EXIT` (2), with
`*ret` nil, `error->kind` `"SystemExit"` and `error->message` `"exit"`, and `mrbbc_run_exit_status()` gives the status
(`exit(3)` 3; `exit` and `exit(true)` 0; `exit(false)` 1; `exit!` 1 and `exit!(n)` n). A sketch that only tests the result
for truth sees an exit as a normal end with a nil value. `exit` raises `SystemExit` through the program, so every `ensure`
clause it leaves runs, also through the blocks of an iterator, as in Ruby. `SystemExit` is a subclass of `Exception`,
not of `StandardError`: a bare `rescue` does not take it, `rescue Exception` does (the exception object carries no
`status`). `exit!` runs no
`ensure` clause, as in Ruby: each protected region inside the run hands it straight on. `at_exit { ... }` (a literal block
with no `break`, in a program that does not define at_exit) keeps its block (`mrbbc_at_exit`); the blocks run only under
`mrbbc_run`, not inside a `mrbbc_run_status` run, so a sketch has nothing else to run. Under `mrbbc_run` (the hosted drivers and the lower
suite) `exit` flushes stdout, runs the at_exit blocks (the last one first; a block one of them registers runs next) and
calls `exit()`, without the `ensure` clauses; the blocks also run when the program ends, and before an uncaught error is
printed; `exit!` flushes stdout and calls `_Exit()`, without them.

The Arduino API for such a program (`pinMode`, `digitalWrite`, ..., `Serial`, as native methods through
`mrbbc_lower --native-method=NAME` and `MRBBC_NATIVE_ID_BASE`), a sketch that runs it with `mrbbc_run_status`, and the
test that runs both on qemu are rpg-maker-clone's: `app/wio/mrbbc/` (`mrbbc_arduino.c`, `build.sh --arduino`,
`arduino_test.sh`) and its `docs/mrbbc.md`, "Arduino sketches on the Wio".

Limits: the C backend handles the IR the mrbbc lowering writes, not the general Path B IR (the C++ front end's IR still
goes through QBE or wasm). On the Wio, Regexp has no Unicode properties by default, Float formatting and the transcendental
functions are newlib's, `Process.clock_gettime` raises NotImplementedError, and only one program runs per image. The Wio
route is tested on qemu's mps2-an386, not on a board: the SAMD51's own start-up, clocks and USB serial are the Arduino
core's.

### Backtraces of uncaught errors

A closed program that dies with a Ruby error says `program.ir: undefined method '[]' for Class (NoMethodError)` and nothing of
where. A runtime built with `-DMRBBC_SOURCE_POSITIONS=1` and a program lowered with `--source-positions` (`bc2cpp` passes it
when `RT_CFLAGS` has the define, so `RT_CFLAGS=-DMRBBC_SOURCE_POSITIONS=1` is the one switch for compiled programs, and for
nfcast-rb, whose cached build also keys on `RT_CFLAGS`) print, after the first line, which keeps its format, one
`\tfrom Owner#method file:line` line for each live program frame, innermost first: `Owner.method` for a method of a class's
singleton, `block in Owner`, `<main>` and `<class:Name>`, the owner being the class that has the method (found from the
frame's self). The frames are the collector's records (`gc_top`), which keep the file and the line of the last call
(`pos_file`, `pos_line`); a call, an index, an operator or a constant read stores the line, and the lowering puts the
frame's label (an index into the names that follow the file names in the module's blob, one empty name between them) above
the file index in the same register, so no frame record grows. LINE_ONCE (`drop_same_lines`) leaves out a store of the
word that the register holds already on every path. A raise (`raise_new`) copies the frames raw (`bt_capture`: no
formatting, as most raises are rescued), and `uncaught_exit` prints the last copy. `MRBBC_BACKTRACE=1` prints the frames of
every raise as it is raised, rescued or not, with `PROG: raised MESSAGE (CLASS)` before them. Without positions there is
no per-frame data and nothing changes (the lower rterr tests read the last stderr line, which stays the error's). The
files are named as they were given to the compiler: `scripts/mrbbc-eval-units.rb discover --interp` splits a program of
concatenated files marked `# ---- PATH` back into them when `RT_CFLAGS` has the define (or `SPLIT=1`), so a frame names its
file and its own line (`ScriptWorldMrbbcBuild.lower_ir` takes the list). `tests/mrbbc/backtrace/run.sh` is the test (the C
backend, a two-file program, the default and the `MRBBC_BACKTRACE=1` output).

### A fast entry for small methods that only read (`FAST_ENTRY`, `--no-fast-entry`)

On by default (layout 8, `fast_entry_ir`). No bc2cpp counterpart. A method such as `def alive = @present && (@mask & 1) == 0` cost about 80 instructions a
call, nearly all of them the frame: ten registers set to nil, the nine-word record for the collector, the arguments copied in, and every
operation through the frame's memory. Such a method now starts with a second copy of its body that keeps the registers as words in temporaries, with no
frame and no record (only for a method with required parameters alone: a `&block` parameter is a register that the entry fills). Each test the body's own code makes is made there too (a small integer, no overflow, self of the layout `IVAR_DIRECT` knows, a variable that is
no unboxed Float), and one that fails jumps to the method's ordinary start.

That restart is what makes it sound without any fact about the program: the fast code writes nothing, calls nothing and allocates nothing, so the ordinary code
runs as if the call had just arrived, and raises or dispatches as it always did. Only two things of the program are read, both as the body's own code reads them: the names it
defines (`&`, `|`, `^` and `!=` are the fast code's only when the program has no method of the name, as in `lower_send`), and the class layouts of `IVAR_DIRECT`, under the
same guard.

What a body may hold (`fast_body`; at most 200 instructions, required parameters only):

- moves, constants (a closed constant's immediate or its slot of `mrbbc_cslots`), `GETIV`, comparisons, `+ - * /` of small integers, `&`, `|`, `^`, `>>`, `!`, `!=`, jumps and loops;
- a reader called on another object and an item of an Array: the object's kind and its class word are tested as `RECV_GUARD` tests them, the item's index is a small
  integer in range, and anything else leaves (an index out of range, whose answer is nil, too);
- a call of another method that has fast code, on self (`direct_self_target`) or on a receiver whose class word tells the method. The callee's fast code is then a
  function of its own, `mrb_mN_fe(self, arguments)`, that returns the value, or the word 8, which no value is, where it would have left; the caller leaves too.
  That keeps the restart sound: a callee's fast code is as free of effects as the caller's.

A word becomes a pointer by `i2p` (the C backend writes a cast).
A method that takes a request for an unboxed Float result still has fast code: the request is taken before it, and a word returned without a Float given is the
body's own answer for a value that is no Float local. A method that takes an array argument not made, or an object made in its caller's slot, has none.

**Writes.** Fast code may also set a variable of self, call a writer on another object and store an item of an Array (`SETIV`, `name=`, `SETIDX`), under the tests the
body's own inline code has (not frozen, the variable set already, the index in range). Each write is first recorded in an **undo log** (`put`: the address and the word
it held; 16 entries, a slot of the entry function outside the frame, passed to the `_fe` functions that write). Fast code that leaves after a write goes through
`undo`, which puts the words back, last first, and only then starts the body's own code. So the restart is still from what the call found. The fast code allocates
nothing, so no collection can run while an old word is only in the log. A write that would not fit in the log leaves before it is made. `initialize` has no fast code: its
writes are first sets, which are the body's own to do.

**Facts.** The body's type facts are used as its own code uses them (`type_facts`, with `TYPE_FLOW`'s kinds): a small integer is not tested, an Array the facts
prove exact is read with no test of its kind, and a receiver that is an instance of a proven class (or nil, which leaves) runs the one method its classes find with
no test of its class word (`proven_arm`). A variable the type flow proves set and no Float (`flow_ivar`: an Integer, a flag, a String, an Array, an instance) is read
from its slot with no test for an unset variable or an unboxed Float; a site's Array (`ARRAY_ELEMS`) counts as an Array there, and an item of one whose items are
instances or nil is read with no test for an unboxed Float item. The facts hold in the fast code because it keeps each register as the body would, is entered
by the calls the body is, and goes past an instruction only where the body's would have.

| `rpg2k.rb`, battles/s on one core | `--no-fast-entry` | default |
| --- | --- | --- |
| default code generator | 1,620 | 1,990 |
| C backend, gcc -O2 | 2,730 | 3,780 |

**Calls from a body's own code.** Where the lowering binds a call to one method with fast code that writes nothing, the caller tries that code first on the words of the
argument vector (`fe_wrap`) and makes the call it would have made where it leaves. gcc then inlines the callee's fast code into the caller (about 1.5 % on the simulator).

An entry specialized by its arguments' types (`mrb_mN_tK`) has the fast code too when none of those types is a Float, which a caller may pass unboxed; its calls
give the count, so there is no test of it (1.6 % fewer instructions on the simulator).

A tool that must see every method start lowers with `--no-fast-entry` (`mrbbc-world-dump.rb`, `mrbbc-world-image.rb`, as they do with `--no-inline-calls`), and under
`--world-enter` no fast code is called as a function (`g_fe_calls`): the method's own function reports the start, then runs its fast code.

39 of the simulator's entries have fast code and 17 functions of it are called from fast code (`stat`, `attributes`, `restriction`, `skill_usable`, `clamp`, `alive`,
the generator's `step`, `range` and `percent`, ...). gcc inlines the `_fe` functions into each other and gains more than QBE, which calls them.
What is left are the large methods and those with Floats or allocations (`rollout`, `legal`, `skill_worth`, `resolve`).

The tests are `fast_entry.rb`, `fast_entry_calls.rb` and `fast_entry_writes.rb` (each way in and out of the fast code; the last fails when the undo is left out),
`fast_entry_open_ops.rb` and `fast_entry_open_calls.rb` (programs that define the operators, override a callee or a reader in a subclass or on one object, or give an
Array subclass its own `[]`), and the counts in `run.sh`.


### Fast code at the call, and what else optcarrot's frame needed

optcarrot's native build (see "Lookup speed") ran 109 million instructions a frame in the steady state (callgrind, a 60-frame
run less a 20-frame one), about 110 fps on the hot-path figure. The steps below bring it to 55 million with pathb-cg (the default backend, `MRBBC_BACKEND=qbe`: the IL is QBE's, the code generator is `tools/pathb-cg`) and
48 million with the C backend. Measured interleaved on one machine, 600 frames of `Lan_Master.nes`, median of five runs:
native with pathb-cg 206 fps, native with the C backend 251, Ruby 4.1 `--yjit` 175, `--zjit` 210, the interpreter 47, TruffleRuby 34 167 (it
reaches 207 to 232 once warm, at 3000 frames, where the native builds give 197 and 241). Each step was taken from a profile of the one before; none uses a fact of the
program that `FAST_ENTRY` and `IVAR_DIRECT` did not already use, and each has a program that breaks its assumption.

- **A body with an instruction the fast code has not** keeps its fast code: that instruction leaves, as a failed test does,
  so `Fiber.yield if @target <= @clock` is fast on the way that does not yield. A body is refused only when no return is
  reached past such an instruction.
- **A budget per fast body** (`mrbbc_febN`): a leave adds one and a return takes one off; past 256 the fast code is not tried,
  so a body that leaves more often than it returns stops paying for both copies.
- **More instructions**: `%` of small integers, `ary << v` onto an Array with room (not frozen, boxed items; the length is in
  the undo log), `AREF` (an item of the Array of a multiple assignment), and calls from a body's own code of fast code that
  writes (`fe_wrap` passes the caller's undo log, and `mrbbc_fe_undo` takes the writes back before the ordinary call).
- **`FE_INLINE`**: a call of a small method (100 instructions at most, 32 sites a function) from a body's own code has the
  method's fast code in place (`fe_inline`), on the words of the call's vector, with the call as it was where it leaves.
  Where the receiver is the caller's self (the words are compared) and the caller's `IVAR_DIRECT` guard holds for a family
  inside the callee's, the copy tests self no further than its count of slots.
- **`IVAR_DIRECT` in a body `CALL_INLINE` lowers** at a self call: the reads and writes use the caller's guard, whose count of
  slots covers the variables of the methods the caller's sends may inline.
- **`RAW_SLOT`**: fast code keeps a slot's word as it read it (8: a Float kept unboxed, 12: unset) while the uses are tests that
  leave on both anyway (a small integer's, an object's kind) or the truth of a word nothing reads again. Any other use, a
  jump and a label settle the word first (`settle`: 8 leaves, 12 becomes nil); the liveness is `arrs_liveness`'s.
- **`FE_LAST_WRITE`** (`--no-fe-last-write` turns it off): a write of fast code past which no way through it leaves has no
  entry in the undo log, since nothing takes the log back then (`ary << v` at the end of a method is the common one). Only at
  a call site's own copy and in a method's own fast entry: a `mrb_mN_fe` function logs every write, as its caller may leave
  after it returns. `fast_entry_last_write.rb` is the program that needs the entries that stay; the block of optcarrot's
  scanline is 0.65 million instructions a frame shorter.
- **No solid read before the first store**: a variable the flow proves set (`ivar_solid_id`) is read with no test for an
  unset slot, but not in a body an `initialize` runs, at a read that may come before the store (`g_flow.init_read`; any
  reader there too). The fast code once gave the unset slot's raw word there, which crashed
  (`fast_entry_init_unset.rb`).
- **`CONST_SITE`**: a constant read in a lexical scope (`mrbbc_getconst_lex`) has a 32-byte cell that names the entry of the
  runtime's constant cache that answered it and the method epoch then. The lowered code takes the entry's value while the
  epoch is the cell's and the entry still has the cell's keys; `mrbbc_getconst_lex_c` fills the cell. Every definition and
  removal of a constant moves the epoch, which the table itself relies on. (optcarrot's constants were not static
  before CONST_NARROW: the program calls `const_get`.)
- **`DYN_SEND_CACHE`**: `send(*DISPATCH[op])` and `send(mode, ...)` looked the name up through its text at every call. The
  answers are kept by the receiver's class, the Symbol's word and the call, for one method epoch, only for an object with
  no singleton methods and no extended modules whose class's method is the one found and needs no entry state.
- **`DYN_ATTR_IC`**: a reader made at run time (`attr_reader id` in a loop, optcarrot's `@conf.loglevel` at every CPU
  instruction) reads through an inline cache cell of its name (`mrbbc_dyn_attr_call`).
- `rotate!(n)` of an Array of 32 items or fewer goes round by one copy on the stack (the PPU's sixteen pixels a tile).

Tests: `fast_entry_inline.rb`, `const_site.rb`, `dyn_attr_ic.rb`, `dyn_send_cache.rb`, `ary_rotate_short.rb`, and the counts of
`run.sh`'s `fast_entry` check. What is left, by the last profile: the PPU's scanline block is 40 % of a frame (its tests of
tags, kinds and bounds, and pathb-cg's traffic through the frame), the CPU's `send(*DISPATCH[op])` and its handlers about 20 %.

### pathb-cg against the C backend on optcarrot

The default backend ran optcarrot's frame in 55.4 million instructions where the C backend (gcc -O2 on `pathb-c-emit.rb`'s C)
ran it in 48.0 million, 15 % apart. The steps below, each from an instruction profile of the two builds side by side
(callgrind with `--dump-instr=yes`, the instructions of one function counted by kind and by how often they run), leave
48.8 million against 46.4 million, 5 % apart: most of them are in the lowering, so the C backend gains from them too.

In the lowering:

- **The slow ways are marked.** `(unlikely)` as a statement of its own says that what follows it, up to the next label, is
  rarely run: the runtime's read of a variable `IVAR_DIRECT` could not take from its slot, and the call that fast code at a
  call site left for (`fe_wrap`, `fe_inline`). pathb-cg puts those blocks behind the function's others and keeps no
  register for them (the IL's `rare`); the C emitter drops the hint.
- **A slot's read tests unset and an unboxed Float at once** (`(v | 4) == 12`: the words 8 and 12), and both go to the
  runtime's read, which gives nil for the one and the Float for the other.
- **Fast code branches on the comparison itself.** A `JMPIF`/`JMPNOT` right behind `EQ`/`LT`/`LE`/`GT`/`GE` on the same
  register, with no label between, takes the comparison's condition and makes no true or false of it first.
- **`x + 1` and `x - 1` in fast code** test the overflow with one comparison of the result with the operand (the
  immediate is not negative), where the general form takes two exclusive-ors.
- **An index of an Array in fast code** is tested against the length once; only an index that fails is counted from the end
  and tested again.
- **A result of fast code goes behind the call's test for an unwinding** (`Ctx::fe_done`, `fe_place_done`): fast code calls
  nothing that could leave an exit pending, so only the call it left for is followed by the test. The sites that test
  after several arms place the labels themselves (`Ctx::fe_defer`: `lower_send`'s dispatch and the self sends).
- **`IVAR_DIRECT`'s guard and fast code test a class's family with one comparison**: the one number where the family is
  one class, else the unsigned distance from its first number.
- **The word a logged store replaces is read before the log is written**, so the read is the one of the test before it.
- **A run-time accessor's body is made at its call** (`lower_dyn_accessor`'s two calls of the runtime, in the arm of
  `emit_method_branches` that would call its function; `mrbbc_user_call_kw` still calls the function).

In `scripts/pathb-qbe-emit.rb`: `i2f` of a small constant is the Float itself (a typed Float register's first value was
converted at run time).

In `tools/pathb-cg` (`docs/notes/pathb-cg.md`): the `rare` directive; jump threading through one way of a conditional
branch, and of a value that is its own test; and a load of a local's slot that only some of the ways to a block know is
read at the ends of the others (`Opt::forward`, `PartHeld`). The last one is what the registers of a frame need: the
slow way of each site ends in a call, which may have written any register, so every read behind the site was a read of
memory on the fast way too.

**The dispatchers are jump tables.** `mrbbc_user_call_kw` and `mrbbc_user_yield` test the number of a method or a block in
halves down to runs of `eq` tests, which the C emitter makes a table of functions. `pathb-qbe-emit.rb` reads the same
statements (`Fn#dispatch_run`; any dispatch of that form, not those two by name) and writes the IL's `jtab`: the number less
the lowest one indexes a table of the arms, and each arm jumps to its function. It asks that each test's register is read
by its `if` alone, that each arm leaves the function, that the numbers of the low half are below the half's bound and
those of the high half are not, that none is there twice, and that there are eight arms or more over a span of at most
four times their count; any other run stays comparisons. A call through `mrbbc_user_call_kw` is 17 instructions where it
was about 45, and a frame 48.5 million.

Wall time was closer than the counts: interleaved on a quiet machine, 600 frames, medians of five runs, pathb-cg gave
254 fps and the C backend 252 (203 and 248 before these steps), with Ruby 4.1 `--yjit` at 182, `--zjit` at 209 and
TruffleRuby 34 at 209 in the same rounds.

A second round, again from the profiles, is in the lowering and the runtime, so both backends gain: 44.1 million
instructions a frame with pathb-cg and 42.3 million with the C backend.

- **A variable a Float operator reads sets a pair of the site's own** (`getiv_direct_open` with an `Unboxed`): the double
  and its flag are registers of the function, where the slot's read stored `mrbbc_rt_fret_d` and `mrbbc_rt_fret_given`
  and the operator read them back. Only the runtime's read, on the slow way, goes through the two globals.
- **`IVAR_DIRECT`'s guard gives the object its sites read** (`ivar_direct_guard`'s `obj`, `Ctx::ivar_obj`). Where the
  guard holds it is self's object. Where it fails it is the runtime's poison object (`mrbbc_rt_iv_poison`, `mrbrt.c`):
  frozen, with every slot unset, so a read finds an unset slot and a write a frozen object, and each goes to the
  runtime's call with the real self, as a failed guard's site did. The sites test no flag any more, and need no register
  for it. The object has 512 slots and the lowering uses it for a layout of up to 255 (`kIvPoisonSlots`); a body with a
  longer layout, a RAW_SLOT site (which reads a slot's truth without the test for unset) and `--no-rt-direct` keep the
  flag. The closed world is not assumed further than before: the guard still decides by the receiver's class number, and
  a singleton, a class made at run time, a subclass with another order and a frozen self all take the runtime's call.
- **A write of a register that may hold a double** (`@level = @level - @rate`) calls `mrbbc_setiv_flt` for the double and
  otherwise stores in the slot as any other write of `IVAR_DIRECT`; it called `mrbbc_setiv_ic` for every Integer.
- **`FAST_ENTRY`'s budget costs a load and a test where fast code returns.** The cell (`mrbbc_febN`) is 0 until fast code
  leaves; the entry tests it for 0 and nothing is stored on the way that returns. Only an entry that finds the cell
  set, on a rare block, counts it down by one, and a leave adds `kFeLeave` (2): a body that leaves every other time
  stays in fast code, one that leaves more often passes `kFeBudget` (256) and takes its own code, and after `kFeRetry`
  (8192) more entries it tries the fast code again from `kFeAgain` (192).
- **A kept hit that is never fast is answered at the cell's entry** (`mrbbc_find_ic_self`): a run-time accessor, an alias
  or a `define_method` body, for the receiver and the count the cell has checked, took two more calls (`find_ic_from`,
  `ic_hit`) at every send. optcarrot's `@conf.loglevel`, once an instruction of the CPU, is 40 instructions where it was
  134.

A third round took the items that list left, each from its own profile: 37.6 million instructions a frame with pathb-cg
and 37.0 million with the C backend, 1.6 % apart.

- **FE_GATE and the per-site tests of fast code** (lowering; 44.1 to 42.4 million by itself). A body without a loop that
  has call sites with fast code in place reads their budgets as one word at its entry (`mrbbc_fegN`, a bit a site, the
  first 31 sites): a site tests its bit and loads no cell, and the rarely run ways that change a budget to or from 0 keep
  the bit in step. The word is as old as the body's entry, which only decides how soon a site follows its budget; a body
  with a loop keeps the loads, because a reload at the loop's head cost more than it saved. Where the body's guard failed
  the word reads as all ones, so a call on self makes no test of the guard. Three more tests are shorter: fast code's jump
  on an instance variable's word tests its truth first (`v & ~12`) and the unboxed Float's word 8 only where it looks
  false; a body's own read tests unset and unboxed Float as `((v - 8) & ~4) == 0`; and a comparison right before its jump
  sets the branch's register to a constant on each way, so the back end writes one branch. None of this depends on the
  closed world; `--no-fast-entry` removes the word. A static proof that a variable is never unset or never a Float was
  looked for and is not there for optcarrot: its whole-program type flow is off (computed `send`, `const_get`, methods
  defined at run time), and arithmetic can make a Float of any Integer variable.
- **The runtime's short ways** (10.5 to 7.0 million of a frame). Each call the frame makes often has a small function in
  front of the general one, which keeps the frame and the stack check its messages and buffers need. `mrbbc_send_splat`
  (SPLAT_KEPT) runs `send(*DISPATCH[@opcode])` on a vector of the stack when the Array is plain, has a name and up to
  seven arguments of which the last is no Hash, and DYN_SEND_CACHE keeps the name's answer: 147 instructions where the
  call and its probe were 200. `mrbbc_find_dyn_c` (DYN_SEND_CELL) gives `send(instr, x)` a cell of the site with the last
  answer the table kept, by the receiver's class, the Symbol's word, the call and the method epoch, for a receiver with
  no singleton methods and no extended modules: 38 where `mrbbc_find_dyn` was 67. `mrbbc_ary_splice` (SPLICE_SAME)
  copies the words of `@bg_pixels[@scroll_xfine, 8] = lut` when both are plain Arrays of boxed items, the receiver is
  not frozen and not the value, and as many elements come as go; `mrbbc_send_more` (ROTATE_HALF) swaps the halves for
  `rotate!(8)` of sixteen. `mrbbc_getidx` answers `Integer#[]` of two small Integers first, and `mrbbc_it_next` steps
  `341.step(589, 8)` on the words. Anything else (a subclass of Array, unboxed Float items, a frozen receiver, other
  counts, a Hash as the last argument, a name the table does not keep) is the general function, unchanged: a computed
  send stays the dynamic path, and every short answer is one the lookup gave in the same method epoch.
- **pathb-cg's branches, overflow flag and tail calls** (`docs/notes/pathb-cg.md`; 1.8 to 0.7 million apart from the C
  backend by itself). A branch goes past a later branch on the same value (`thread_known`, also through a phi to a
  join); an empty join gives its predecessors to the block behind it, so a guard flag cleared by several tests is
  threaded as constants (`forward_joins`); a branch on a comparison with a number made in another block compares again;
  the general Integer `+`/`-` overflow test (`(a ^ s) & (b ^ s) < 0`) is the instruction's own flag (`add; jo`); and a
  function whose calls are all tail calls has no frame (`mrbbc_user_call` is a jump).
- **FRAME_DEAD** (44.1 to 43.5 million by itself). A function whose frame is a stack slot (no heap frame, no catch
  table, no regions, the 8-byte layout) starts with `(own "frame")`: between two calls nothing reads or writes the frame
  but addresses made from it in this function. After the label of each instruction it says `(dead R 8 4)` for each
  register that is dead there (the liveness of the live roots, `live_clears`) and that an instruction right before it
  read or wrote: nothing reads R before it is stored again, and it may hold nil or any value it held before. Not for the
  registers of instructions right before that wrote no code of their own (a fused pair, whose code is the next
  instruction's), nor where the nil stores of the live roots are left out, nor for register 0 and the registers a block
  can read. `tools/pathb-cg` (`Opt::delay`) then makes a store to a register only where something may read it: on a
  rarely run way's call and not on the way that is taken, or not at all. A marker is dropped with the stores before it
  only where the register holds a value that was stored, so the collector of a callee finds a value the register had.
  The C emitter and nfcast-rb ignore both statements; `--no-frame-dead` says neither. The gain is small because stores
  only move to rarely run code (looser rules cost more in register moves than the stores they saved). Marking the
  remaining slow ways (`mrbbc_binop_at`, `mrbbc_getidx_at`, `mrbbc_flt_box`) rare leaves optcarrot's instructions as
  they were (38.11 against 38.07 million); what it does to the time is under SLOW_RARE.
- **ACCESSOR_CELL** (`accessor_ic`; `--no-accessor-cell`). With `--thread-state` the inlined sites of one accessor share
  one cache cell (IvarIC), where each had its own. A send that the readers of several classes can answer is a chain of
  tests with a site for each reader, so a program has many times more such sites than sends: nfld had 46 447 cells of
  instance variables, 39 305 of them at accessors' sites of 554 names, and they were 2.2 MB of the 3.35 MB that the C
  library clears for every new thread (the first start of three workers: 3.4 ms). A cell answers for itself whatever
  site filled it (the object and the epoch of its short way, the class and slot of the next), so sharing is no
  assumption about the program; what the sites share is which object's read is the shortest. The state is 1.36 MB.
  Without `--thread-state` the cells are the program's and cost nothing to start, and each site keeps its own.
  Measured (2026-12-31, 21 alternating runs): nfld's debug link 66 to 63 ms, its RISC-V link 120 to 113 ms; on one thread
  109 and 109 ms, 190 and 185 ms. Test: `tests/mrbbc/lower/thread_ractor_accessor_cell.rb` (the same names on classes
  with other layouts, objects in turn at one site, subclasses, a variable not yet set, in eight Ractors at once) and
  its count of cells in `run.sh`.
- **SLOW_RARE** (`slow_rare`, `emit_cmp_direct`; `--no-slow-rare`). The runtime's call of an operator that has an inline
  way in front of it (`+ - * / %`, the orderings, `& | ^ >>`: `mrbbc_binop_at` behind the test for small integers, and
  what follows CMP_DIRECT's comparison: the copies of the operands, the call and the jump) starts a block with
  `(unlikely)`. pathb-cg puts the block behind the function's others and makes the stores of FRAME_DEAD there, so the
  copies of the operands into the operator's registers are no longer stored on the way that is taken. The statement is
  written only behind a test (a call that every way runs would make the code before it cold as well), not in the
  16-byte layout, and not for `==` and `!=`: Strings, Symbols and nil are compared as often as Integers. It changes no
  value and no order of effects; the other emitters ignore it.
  Measured (2026-12-31, one thread, medians of alternating runs): nfld's RISC-V link, which is mostly Ruby, 229 to 224 ms
  of CPU time (41 runs; two builds of the same sources differed by 1 ms); optcarrot, 600 frames, 1365 to 1341 ms (15
  runs). The instructions do not change (2.677 to 2.679 billion for the link, 37.04 million a frame for optcarrot): the
  time is the stores and loads that left the way taken (12 million of the link's 404 million writes) and the code that
  is no longer between the instructions that run (callgrind's model of a 32 KiB instruction cache misses 1.9 million
  times, from 2.3 million). nfld's debug and PIE links, whose time is in the C natives, stay as they were.
  What the stores of a frame cost there, counted by instruction on that link (callgrind, `--dump-instr=yes`): the
  functions of Ruby code run 61% of the program's 2.68 billion instructions; 11.2% of theirs are stores to the frame's
  memory and 6.6% loads of it. A third of the stores (3.7% of the functions' instructions, 2.3% of the program's) write
  what no instruction that ran reads before it is written again or the function returns, counting a call as a read of
  every register; of those about a third are the nil fill of the frame and the record of its roots at a function's
  start. Two looser rules for `Opt::delay` were tried and not kept: a phi with a read at the end of a way that made a
  call (not only of a cold way) took 10% of the stores and added 1.2% of instructions, in copies between registers and
  constants kept in them; the same rule only where the store then ends in cold code changed 0.08%. Marking
  `mrbbc_getidx_at` behind the Array's inline read the same way takes another 0.25% of the link's instructions (the
  search loop of `riscv_place` loses a store and a load a turn) with no change of the time that these runs could show;
  it is not done, since `[]` of a Hash or a String is no rare way.
- **The runtime's kept answers, a fourth round** (37.3 to 35.7 million; the runtime 7.0 to 5.5). Each short way is one
  the general function would give, behind the tests the caches already make.
  - SPLAT_SELF: `send(*DISPATCH[op])` of a name alone (half the CPU's instructions) runs the method on the receiver's
    own register, as a send of a literal name does, when SPLAT_KEPT's answer is kept and the answer goes to the
    receiver's place (the lowered site: R[a] of the caller's frame). A call with arguments builds its vector in a
    function of its own, filled before the frame is entered, so the call without them has no array on its stack and no
    stack check. The method sees the Array in neither. 147 instructions a call to 104, and 50 more with arguments.
  - ARYCAT_ARG_INLINE: the splat before such a send moves the Array's word in place (R[a] nil, R[a+1] an Array) and
    calls `mrbbc_ary_cat_arg` for anything else.
  - ACCESSOR_KEPT: `mrbbc_find_ic_self`'s kept hit (this receiver, this method epoch, this call, a public method) on a
    run-time reader (a definition with a variable and no argument, without an alias owner) hands
    `mrbbc_dyn_attr_call` the variable itself when the reader's cell (DYN_ATTR_IC, now by thread) has this object's for
    this ivar epoch; any other lookup clears it (`def_pending`), and the call then reads through the name as before.
    `@conf.loglevel` is 81 instructions where it was 105.
  - ROTATE_HALF and SPLICE_SAME of eight elements move the words in pairs (`rotate!(8)` 92 to 52, the slice 106 to
    80).
  - BIND_INLINE: a block without parameters takes any count without `mrbbc_bind` (the scanline blocks: `mrbbc_bind`'s
    second case, which gives 0 for any count), and a body whose frame `mrbbc_method_enter` makes binds its required
    parameters in place when the count is theirs and no keywords came. `--no-enter-inline` turns both off.
  - pathb-cg threads one way of a predecessor's own conditional branch through a block that only tests a phi, as it
    does a jump (not where the branch's other way already goes there): 0.12 million.

What is left, by the last profile (millions of instructions a frame):

- Between the backends, nothing in the total: 35.70 with pathb-cg against 35.74 with the C emitter and gcc -O2 (37.31
  and 37.21 before the fourth round). gcc still makes `mrbbc_user_call_kw` (0.28) one function with its caller, and
  pathb-cg's lowered code is shorter elsewhere by as much.
- In both, the PPU's scanline block is 15.3 of the 35.7 million (about 2,000 instructions for 8 pixels): about 200
  stores to the frame's registers stay on the way that is taken, the tests of a slot for unset and an unboxed Float
  (which only types checked at run time could spare here), the frozen test of each write (17 a call), and the three
  tests of a receiver for a plain object (26 a call).
- In the runtime (5.5 million): `mrbbc_send_splat` 1.28 with its vector (the tests of the Array, the receiver and the
  kept answer are 90 of its 104 instructions: the 256 names of one site need the table), `mrbbc_find_ic_self` 0.88 (60
  a call at the accessor's site; reading the slot in the lowered code behind the cell's hit would need a second way
  out of the site's dispatch), `mrbbc_ary_splice` 0.63 and `mrbbc_send_more` 0.40 (the tests of two plain Arrays),
  `mrbbc_find_dyn_c` 0.38, `mrbbc_it_next` 0.32, `mrbbc_user_call_kw` 0.28 and `mrbbc_getidx_at` 0.25.

Tests: `tests/mrbbc/lower/fast_entry_edges.rb` and the counts of `run.sh`'s `fast_entry` check;
`tests/pathb-cg/run.sh` ("partial loads and rare blocks"); `tests/mrbbc/lower/dispatch_table.ir`, which `run.sh`'s
"dispatch table" check builds and runs; `tests/mrbbc/lower/ivar_guard_object.rb` (the guard's object where the guard
fails, a frozen self, an unset variable, a Float where an Integer was, and bodies that leave their fast code for a
while, every other time, and always) with `run.sh`'s "ivar guard object" counts; `tests/mrbbc/lower/send_kept_hit.rb`. The third round: `tests/mrbbc/lower/fast_entry_gate.rb`, `send_splat_kept.rb`,
`ary_splice_rotate.rb`, `int_bit_step.rb` and `frame_dead.rb` with their counts in `run.sh`, and
`tests/pathb-cg/run.sh` ("branches decided before, overflow flags, tail calls only", "delayed stores").
The fourth: `tests/mrbbc/lower/send_splat_self.rb` (a method that changes the table and the entry, allocates, raises
and sends again; no Array, a subclass's, a frozen one, a Hash at the end, a redefinition, a singleton method, a private
name), `dyn_attr_kept.rb` (a writer's store, a removed variable, another object, a def, a singleton method, an alias, a
private reader), `bind_any_count.rb`, and `$ja`/`$jb` in `tests/pathb-cg/run.sh` ("partial loads and rare blocks").
SLOW_RARE: `tests/mrbbc/lower/slow_rare.rb` (every operator's slow way taken with values in registers on both sides, in one loop
with small integers, behind allocations and where the call raises) with its counts in `run.sh`.

### Where the compiled code is behind gcc's C++ (the battle simulator)

`tools/battlesim/rpg2k.rb` is `rpg2k.hpp` statement for statement, so the two can be compared method by method (callgrind; the Ruby through the C backend and
gcc -O2, the C++ with `-fno-inline` so that its methods can be told apart). A battle is 4.2 million instructions of compiled Ruby, 0.61 million of C++ without
inlining and 0.30 million with it.

| Method | calls a battle | Ruby, instructions a call | C++, not inlined |
| --- | --- | --- | --- |
| `Unit#alive` | 2,171 | 81 | 4 |
| `clamp` | 1,744 | 82 | 8 |
| `max` | 682 | 61 | 6 |
| `skill_reaches` | 627 | 138 | 10 |
| `skill_cost` | 464 | 143 | 9 |
| `Rng#step` | 509 | 148 | 14 |
| `restriction` | 348 | 148 | 19 |
| `stat` | 1,478 | 387 | 54 |
| `skill_usable` | 221 | 351 | 42 |
| `attributes` | 411 | 233 | 43 |
| `skill_base` | 286 | 457 | 76 |
| `physical_hit` | 137 | 594 | 91 |
| `check_end` | 91 | 955 | 171 |
| `legal` | 69 | 2,397 | 369 |
| `resolve` | 18 | 5,031 | 582 |

No method stands out (the largest share is 10 %), and 83 % of the instructions are in compiled methods, not the runtime. The small methods are 10 to 20 times
behind, the large ones 6 to 9. What the instructions are, by kind: 22 % register operations, 17 % stores to the stack, 15 % conditional branches, 13 % compares,
10 % Float instructions, 7 % loads from objects, 6 % loads from the stack, 6 % globals. The causes, in the order of what they cost:

1. **Values live in the frame's memory.** A method's registers are slots of a frame whose address the collector's record holds, so the C compiler cannot keep them
   in machine registers or fold one operation into the next. Each operation loads its operands and stores its result. (`MRBBC_FRAME_REGS` moves them to temporaries
   for QBE only.)
2. **Every operand is tested.** `a < b` is two loads, the test of both tag bits, the compare, a store of the true or false word, and then the branch tests that word
   again; `+` and `-` add an overflow test. C++ has a compare and a branch. Behind each such operation sits the Float and the runtime path, which is most of the code's size.
3. **Calls.** 16,300 a battle, where gcc inlines every small one of the C++. A call writes its arguments to memory, the callee sets its frame and its record
   (about 45 instructions before the body), and the caller reads `mrbbc_rt_unwind_pending` after it. `CALL_INLINE` takes none of the hot ones: `alive` has a `&`, and the
   calls of `clamp` and `max` are in functions with an escape plan for Floats.
4. **Reads of objects.** An instance variable is a guard of self's layout, the load, and tests for an unboxed Float and an unset variable. An Array item is the object
   test, the kind, the index's tag, the negative index, the bound, the items' pointer and the Float item test: about 15 instructions for one or two.
5. **Things that are one instruction in C++ and a runtime call here** (`!` and the lookup of `Math` were two more: `!` is now in place, and `Math` is a core constant when its gem is in the build). `size` of an Array (`mrbbc_send0`, 1,800 a battle), boxing a Float result (`mrbbc_flt_box`, Later: `-x` of a small integer is in place too, `Math`'s functions are found by their first byte before a `strcmp`, a growing Array starts with room for 8 items, and a reader or writer bound on an instance of a class with no subclass (`class_is_leaf`) reads the slot where it called the site's cache (4 % together).
   2,300 a battle, each an allocation), the escape plan's count (`mrbbc_esc_bump`, 4,100), and a constant read through `mrbbc_getconst_lex` with a `strcmp` (640).
6. **Booleans and nil as words.** `x.present && ...` compares with nil and false; a C++ `bool` is tested directly. An item of an Array may be nil (an index out of range), so its
   receiver is tested at each send.

After the fast code (`FAST_ENTRY`, above), a battle is 2.86 million instructions with gcc, 83 % of them in compiled methods. By kind, in the compiled code: 22 % register
operations, 19 % compares, 18 % conditional branches, 9 % Float instructions, 8 % loads from objects, 7 % stores to the stack, 4 % loads from the stack. So keeping
the frame's registers in machine registers can now save a tenth of the instructions at most, and the tests are more than a third. The fast code of `stat` still runs 186
instructions a call against 54 for the C++: each reader tests that the class has a layout and the object the slot, and that the slot holds no unboxed Float and is set;
each Array read tests the index's tag, adjusts a negative index, tests the bound and the item for an unboxed Float.

After the steps since (fields read with no test, `-x` and `!` in place, readers of leaf classes, fast code in the specialized entries) a battle is 2.71 million
instructions with gcc.

**Unboxed Float pushes: tried, not kept.** `w << x` with x an unboxed Float local was lowered to a call that appends the double to the Array's unboxed items
(with `[]` literals marked as Arrays that may keep them). The programs were right, and `rollout` made 340 fewer boxes a battle, but the doubles' own buffer is
allocated and grown beside the items', and the instruction count did not move (+0.2 %). A Float's box is about 80 instructions through the pooled allocator, so
all 2,300 boxes of a battle are some 3 % of it, not the 5 % first guessed.

**First sets through a site's cache.** `mrbbc_setiv_ic` looked the variable's name up (a string compare in the symbol table) each time the variable was not set
yet, that is in every `initialize`. When the cell's class has the slot it now takes it by the layout's symbol (`obj_ivar_add_at`): 1.5 % fewer instructions on the
simulator, and more for programs that make many objects.

**Frame registers for the C backend: tried, not kept.** A pass in `pathb-c-emit.rb` gave each frame word that a function loads or stores a C local, wrote the
changed words back before each call and loaded the live ones again where ways meet (a forward pass for valid and dirty words, a backward one for liveness). The
programs were right, with a collection at every allocation too, but slower: 22 % with a reload of every word after every call, 4 % with the lazy scheme (3.6 % more
instructions). gcc already forwards a frame word from its store to its loads between two calls and loads it again only where it is read, so a pass can only add
loads at the joins. What `MRBBC_FRAME_REGS` gains under QBE (4.5 %) gcc has by itself.

`FAST_ENTRY` is the first step against 1 to 3 for the small methods. The numbers in this section were taken before the merge with `TYPE_FLOW`, on this branch's own facts (`PARAM_FACTS`, `ELEM_FACTS`, since dropped for `TYPE_FLOW`); the Frame registers pass for QBE (`MRBBC_FRAME_REGS`) was dropped in that merge too. What `TYPE_FLOW` does not have yet is the class of an Array's items (`s.unit[t].hp` has no receiver fact), which was worth about 10 % here.


## Deviations from mruby

- **Integer overflow.** mruby promotes an integer past 64 bits (an overflowing `+ - *`, `INT_MIN / -1`) to a Bignum, and so
  does the runtime: the integer fast paths keep their operands inside a range where the checked IR operations cannot trap
  (2^61 for `+ -`, 2^31 for `*` in the 16-byte layout), and anything outside takes the runtime's bignum path. The runtime
  has a compact Bignum of its own (sign and 32-bit limbs, clean-room, not mruby's mrbgems/mruby-bigint), so it covers the
  operators above without porting that gem's `mrb_state` interface, `<<` and `>>` included, and `LOADL` of a constant past
  64 bits. One difference: `>>` of a negative Bignum floors (`-(2**100) - 1 >> 99` is -3, as in CRuby), where the
  pinned mruby's bigint truncates toward zero when bits are shifted out (-2); a negative Integer within 64 bits floors in
  both (`int_shift_floor.want` is CRuby's run).
- **Refusals in place of silence.** Everything outside the subset is refused at lowering time, never compiled to a
  wrong value. The runtime's own gaps (listed above) are loud: a `NotImplementedError`, not a value.
- **Nested class names.** A constant is read in the lexical scopes, the ancestors of the innermost class and the top
  level, as mruby reads it; a name none of them has is then a nested class of that last name (`class A; class B`,
  `mrbbc_getconst`). mruby finds `B` only inside `A`, so a program that
  names `B` at the top level is an error in mruby and a value here. `inspect` of a nested class prints `A::B`, as mruby.
- **Collector limits.** Strings, arrays, hashes, instances and argument vectors are collected (mark and sweep, see mrbrt.c).
  Classes are never collected (the class table is a root), and neither are symbols (interned names are retained for the process lifetime).
- **Strings are bytes.** This build of mruby has no UTF-8 character handling: `size`, `length` and `[]` count bytes
  (`"é".size` is 2), and `inspect` escapes the bytes of a non-ASCII character as `\xHH`. The runtime does the same
  (`chars`, a blockless `each_char`'s `to_a` and `reverse` keep the bytes of a UTF-8 character together; `each_char` with a
  block yields bytes).
- **Collection forms.** A blockless iterator is not always an Enumerator: `reverse_each`, `each_slice(n)` and
  `Integer#step` give the Array of the values (the Enumerator's `to_a`), as `each` and `each_with_index` do where the value
  is not kept in a local or stepped (`kept_enum_site`). The lowered `<<` builtin covers
  Array, String and Integer receivers (an Integer's is the shift).
- **Fibers.** Stackful, with a fixed stack of `MRBBC_FIBER_STACK` bytes per fiber (see "Fiber"); `Thread.current[]` is
  shared by the fibers, a yield or transfer never raises `can't cross C function boundary`, and `Fiber#inspect` is the
  default `#<Fiber:0x...>`.
- **`class << self` values and constants.** A `class << obj` body's self is obj (the lowering makes no singleton class), so
  what would show the singleton class is refused or takes CRuby's value: `private`, `public` and `protected` with no
  arguments give nil and `alias_method` the new name's Symbol, where the pinned mruby gives the singleton class. A
  constant set in a `class << self` body is read as CRuby reads it (the body and its methods, not `Outer::X` or a class
  method defined outside the body, which mruby's lookup also reaches).
- **Backtraces and blockless reverse_each.** `Exception#backtrace` is an Array of one String, the program's name, where
  mruby and CRuby list the raising method's caller frames as `file:line` entries; a program can count on an Array of
  Strings, not on its entries. `reverse_each` without a block is an Array (the elements from the last), not an Enumerator,
  so its inspect and class differ.
- **Call frames.** The runtime keeps no call frames or source lines: `caller`, `caller_locations` and
  `Exception#backtrace_locations` give one stand-in frame (the program's name, line 0, `<main>`) whatever the depth, and
  `instance_methods` of a program's class lists the program's methods only (see "CRuby core builtins of the Discourse census"). The default
  random generator is seeded from the clock, not from the system's entropy.
- **Recursion.** An array that contains itself inspects as `[...]`, as mruby does, and a Hash reached again while it is
  being inspected (as a value, as a key, or through an Array) as `{...}`. `==` of two such arrays terminates (see
  "Operators, to_s and inspect").

## Tests

- Reader (`tests/mrbbc/reader/run.sh`): the corpus programs and one generated program with registers past 255 (EXT1),
  each compiled four ways (default, `-g`, `--remove-lv`, `-g --remove-lv`), are read by `mrbbc_dump` (every
  instruction decodes, no bytes after END) and run to status 0 by the pinned mruby. Malformed files (truncations,
  an extra byte, a wrong magic, format 03.00, an unknown section, an opcode out of range) are refused with status 1.
- Lowering (`tests/mrbbc/lower/run.sh`): the value programs (`tests/mrbbc/lower/*.rb`, and some that `run.sh` generates)
  match mruby's `p`, or their `.want` file where the pinned mruby differs or lacks the method (tests/mrbbc/lower/WANT.md).
  The runtime errors (`rterr/`) match mruby's last stderr line and status 1. The programs of `err/` are refused with
  status 3, a `refused:` message and no stdout.

- Measurement (`tests/mrbbc/lower/measure.sh`): one row per value program with the IR bytes, the `.text` bytes of the
  program's object, the peak RSS and the runtime's malloc bytes (total and peak, `tests/mrbbc/runtime/count_alloc.c`, linked with
  `--wrap`). `LOWER_FLAGS` and `RT_FLAGS` select a variant. The `gc_*.rb` programs allocate in loops (string building,
  array churn, objects, blocks) and `int_big.rb` crosses the small-integer ranges of the word layouts.

## Final constants (on by default; `--no-const-final`)

A closed-world program calls `mrbbc_consts_final` first: reassigning or removing a constant that exists, a class or module
included, raises `FrozenError` and changes nothing. New constants, classes and modules, reopening one, and removing an autoload
that has not loaded stay allowed. `--module` images never make the call. The lowering proves nothing more from it.

The Discourse world does not boot under it as it is: ActiveSupport moves `Enumerable::SoleItemExpectedError` with `remove_const`
(core_ext/enumerable.rb), and ActionView replaces `ActionView::Template::Types` the same way (template.rb,
`mime_types_implementation=`). A patch that logged instead of raising found no other site over boot and one round of the 32
probed pages. Build that world with `BC2CPP_MRBBC_NO_CONST_FINAL=1` (`--no-const-final`); the same goes for any program that loads ActiveSupport's Enumerable.

## End of boot (`Object.__end_boot`)

A program that calls `Object.__end_boot` marks the point where it has booted. The lowering then leaves out the first-thing
`mrbbc_consts_final`, so boot redefines and removes constants as ever; from the call on, reassigning or removing a constant
raises `FrozenError`, and so does redefining, removing or undefining a method (`--no-const-final` leaves the methods rule in
place). A redefinition is a second definition on the same method table, or a definition on a core class of a name it has a
builtin for. New methods, overrides in a program's subclass, `include`, `prepend`, `extend` and changes of visibility still work.
Discourse as it is would not serve under this: a probe after boot counted about 60 to 130 run-time definition events a round
(per-object extend, class_attribute writers, a few defs and aliases).

## Constant freeze (`Object.__freeze_constants`)

The closed world's rule that a booted program redefines no constant, as an opt-in call: after it, setting, reassigning or removing a
constant, `private_constant`, `autoload`, a `class << self` constant and a new class or module (a new constant, which may shadow an
outer one) raise `FrozenError`. Reopening a class, `Class.new`, `Module.new` and the runtime's own lazy set-up of built-in classes
work. The lowering proves nothing more from it: static constant slots need the values at build time.

On the Discourse world (measured with the freeze turned on by a patch, 96 requests over the 32 probed pages): frozen after one
warm-up round, no constant is touched and the pages are unchanged; frozen at the end of boot, requests fail, because files are still
required at first use (`Scheduler`, `http_accept_language` and more, about 150 constant events in the first round). A server has to
warm up every path before it freezes, and a path it missed raises.

## What the build refuses

A refusal stops the build before there is a program: nothing refused is ever miscompiled or silently dropped. There are two
places that refuse.

- **The lowerer** (`mrbbc_lower`, `tools/mrbbc`) writes `refused: ...` on stderr, writes no IR and exits 3; bc2cpp's build fails
  with it. It stops at the first refusal. `mrbbc_lower --report-all program.rite` lists them instead, one per line as
  `<function> (<method>): refused: ...`.
- **The script builds' checks of `Ractor` and `ThreadRactor`** (`bc2cpp/tools/script_world/`, on the Ruby sources, not in
  `mrbbc_lower`) print `refused: path:line: why` and exit 1.

### Rules about the program as a whole

| Refused | Why | Message (after `refused: `) | Switch |
|---|---|---|---|
| Only with `--refuse-core-redef`: a method the core has, defined again in a reopened core class or module (`CORE_REDEF`, below) | for a build that wants core methods to stay the core's | `the closed world refuses the redefinition of a core method: Array#[] (...)` | off by default |
| `initialize` defined in Array, Hash or String themselves | the runtime's `new` and literals would not run it | `a redefinition of initialize of a core value class is not lowered yet (...)` | none |
| `each` defined in Set, Enumerator, Enumerator::Lazy, IO, File or Dir | their builtins would not run it | `a redefinition of each of this core class is not lowered yet (...)` | none |
| `attr_reader`, `attr_writer` or `attr_accessor` in Array, Hash, String, Integer, Float, Symbol, Range, NilClass, TrueClass or FalseClass | these values hold no instance variable here (it crashed at run time) | `an attr_reader, attr_writer or attr_accessor of a core value class is not lowered yet (...)` | none |
| A `to_proc` method of `Symbol` of the program's own | the block of `&:name` is lowered as the call of `name`, which would pass it over | `a program's Symbol#to_proc is not lowered yet (...)` | none |
| A `Ractor` block that uses an outer local, a global other than the standard streams and the match's, an instance or class variable, or sets a constant; `Ractor.new` with no block written at the call; `Ractor` used other than as `Ractor.name`, `Ractor::Name` or `defined?(Ractor)` | a ractor sees its arguments only, as in CRuby | `path:line: a ractor ...` | none; checked only in a program that calls `Ractor.new` or `Ractor::Port.new` and has no `Ractor` of its own |
| A `ThreadRactor.new` block that assigns an outer local or a global, or reads a variable that the `while`, `until` or `for` around it assigns | the variable would change under a thread that reads it | `path:line: the block of ThreadRactor.new ...` | none |
| A global variable aliased to two others, or in a cycle | an alias is resolved at build time to one global | `$a is aliased to two global variables`, `global variables aliased in a cycle (...)` | none |

### Calls

- **A self call of a name the program defines nowhere** is a `NoMethodError` when it runs, not a refusal. It is refused
  (`SSEND of method 'x' is not defined by the program (only the program's methods are lowered)`) when the name is one of
  `Object`'s, `Kernel`'s or the runtime's builtins in a form the lowering does not have (`binding`, `gets`,
  `local_variables`; `send` in the main program), when the program loads code the build
  did not compile (`require`, `load`, `autoload` of it), in a `--module`, and for a bare name in a method with keyword
  parameters.
- **A builtin in a form the lowering does not take** (arity, block, keywords, splat): `SEND of method 'x' is not lowered yet`,
  `... with a block is not lowered yet`, `... with keyword arguments is not lowered yet`, `... with a splat of arguments is
  not lowered yet`. The same for a few calls with their own text: `raise` with more than three arguments, a block or
  keywords; `proc` with a `break` in its block; `lambda` with a `break` or a block that is not a literal; `send` with no name;
  `alias_method` with the wrong number of arguments; `private` without names outside a class body or the main program;
  `define_method` in a block of a class body that runs a bare `private` on some paths only.
- **`Struct.packed`** with anything but literal `member: :type` keywords on the constant `Struct`, or an unknown type.

No switch turns these off. Two environment variables of `scripts/mrbbc-eval-units.rb discover --interp`, which runs a program
that is not complete yet, move refusals to run time: `MRBBC_LOWER_UNKNOWN_SENDS=1` (a send of an unknown name is looked up
when it runs) and `MRBBC_LOWER_LENIENT=1` (a refused instruction raises `NotImplementedError` when reached). A build that
ships uses neither.

### Code shapes not lowered yet

These are limits of the lowering, not rules of the closed world. None has a switch.

- Globals: a special global the runtime does not have (`global '$,' is not lowered yet`).
- `class << obj` bodies: they take defs, `attr_*` of symbols, `alias`, `alias_method` of symbols, `private`, `public` and
  `protected` with no arguments, constants of a `class << self`, and code that does not use `self`.
- Definitions in odd places: `class` or `module` in a method or in a block of a `class << self` body; `alias` and `undef`
  outside a class body or the main program; a constant set in a method or a block; an alias of a global outside the main
  program.
- Control flow through `ensure` and `rescue`: jumps into or out of protected regions, regions that are neither nested nor
  disjoint, `return` or `break` forms in them, and `$!` in some `ensure` and `rescue` clauses.
- Blocks and frames: `yield`, `super`, block pass-through and outer variables across frames beyond the shapes the lowering
  has; a `&b` or `&nil` parameter in a form it does not take; a lambda with `return` or `break`.
- Sizes: more methods than the first native method id (`mrbrt.h`), a `def` of too many registers, and the other limits the
  messages name.
- `--entry-point` and `--export-i64`: a method that is missing, ambiguous, duplicated or whose signature they cannot take.

### What is not refused

No rule refuses a dynamic feature by itself. `method_missing`, `send` with a computed name in a method or on a receiver,
`const_get`, `const_set`, `remove_const`, `autoload`, `eval`, `define_method`, `alias`, the ivar reflection methods and
`rescue` modifiers are left to a run-time path or turn off, for the program, the static path that assumed otherwise (some
print a line such as `closed_consts: off (the program calls const_get)`). A form of one that the lowering does not take is
refused as any other call or shape above is (`send` and `public_send` in the main program are). A redefinition of a
constant, of a method of the program's own or of a core method is not refused at build time: final constants have `--no-const-final`, and
`Object.__end_boot` and `Object.__freeze_constants` (above) are run-time calls. What a redefined core method does is below.

## Redefining a core method (`CORE_REDEF_LOWER`)

A program may define a core method again, and its method is the one that runs. Before anything is lowered the program is
scanned (`mrb_lower_redef.hpp`) for the names that reach a core class or module: a `def`, `alias`, `alias_method`,
`define_method` of a literal name or `attr_*` in its body; a method of a module that the program includes or prepends into
it, transitively; and a definition in a `class_eval` or `module_eval` block whose receiver is not another constant. When the
name is not known (a computed `define_method` on a core class, a mixin of something that is no constant), every name the
program defines counts, and every operator. A program that redefines nothing of the core is lowered as before, and `--module`
does none of this.

What each rule gives up, for the whole program, by name (not by class):

- **An operator** (`+ - * / == < <= > >= [] []=`): mrbc compiles it as an instruction, which the VM does not dispatch for a
  core value. Each such instruction becomes a send (`redef_expand`), and `a != b` becomes `==` and `!`. No type fact takes
  the result for the core's, and the in-place arithmetic, comparison and index paths of that operator are gone. A program
  that gives any core class an `[]` therefore pays for a method lookup at every `a[i]`.
- **An iterator's name** (`map`, `times`, ...): no loop is inlined for it unless the site looks the method up when it runs.
- **`each` of Array, Hash or Range**: Enumerable's names count as the program's; no loop over a collection is inlined (only
  `times` and `upto`); a call of one of those names asks `mrbbc_each_wrap` first, which runs it on an Enumerator of the
  receiver's `each`, unless the class has the method of its own in CRuby (`Array#map`). `send` of the name and a splat go the
  same way.
- **A method of Enumerable**: the runtime is told the names (`mrbbc_redef_enum`), and a Hash or a Range runs the program's
  method instead of its builtin; an Array does for the names it has from Enumerable. A self call in Enumerable's own
  bodies is not bound direct, as `self` may then be a collection.
- **Any other name**: the rules that test for the program's own method (`sh.defined`, `iter_core_overridden`,
  `core_methods_changed`, the literal, character, join, word load and vector rules) give way as they do for a method of the
  program's.

Where a redefinition is still not seen (different from CRuby, and not refused):

- The runtime's builtins call core values' arithmetic and comparison natively: `sort`, `min` and `max` of Integers do not call
  a program's `Integer#<=>`, and `inject(:+)` and `sum` do not call its `Integer#+`. `join` does not call a program's
  `Integer#to_s`, and interpolation calls `to_s` only for the classes listed with `to_s_core_own.rb` above.
- `case`/`when` with a String literal calls the program's `String#==`, as mruby does; CRuby's `String#===` does not.
- mrbc folds constant arithmetic when it compiles (`1 + 2`, `x + 0`, `"a" + "b"`), and compiles `x - -1` as `x + 1`.
- A subclass of Array, Hash or Range: the builtins do not run its `each`.

Raising at run time rather than running (unchanged): a singleton method on a core value, `extend` of one, `refine`,
reopening Comparable, and an instance variable in a method of a core value class.

**`--refuse-core-redef`** (`BC2CPP_MRBBC_REFUSE_CORE_REDEF=1` through bc2cpp's backend, `refuse_core_redef:` of
`ScriptWorldMrbbcBuild.build`) keeps the refusal of the earlier rule. The lowering exits 3 with

    refused: the closed world refuses the redefinition of a core method: Array#[] (the core already has it; --refuse-core-redef refuses it)

naming every redefinition once, in the program's order (eight at most, then a count). `--module` never refuses.

**What is a redefinition** (`core_redefinitions`, mrb_lower.cpp): in the body of a class or module whose lexical scope is
exactly a core name,

- a `def`, or a `define_method` of a literal name with a literal block (`static_dm_body`),
- an `alias`, or an `alias_method` of two literal names, by its new name,
- an `attr_reader`, `attr_writer` or `attr_accessor` of literal names, by the methods it makes,

of a name that class has in CRuby 4.0. The names are per class: the tables of `mrbbc_core_shapes.inc` (the public methods and
`initialize` of Symbol, Integer, Float, Rational, Complex, Range, Regexp, MatchData, Set, Struct, Enumerator,
Enumerator::Lazy, Random, Encoding, Fiber, Thread::Mutex, Thread::Queue, NilClass, TrueClass, FalseClass, Exception and
eight of its subclasses, IO, File, File::Stat, Dir, Time, Proc, Method, UnboundMethod, Array, Hash, String, Module and Class,
with what they inherit from Comparable and Enumerable); Exception's for the other exception classes of the core
(StandardError, RuntimeError, ArgumentError and the like); their own methods for Numeric, Comparable and Enumerable; and
`mrbbc_object_names.inc` for Object, Kernel and BasicObject (every object's methods, Kernel's private functions and
`method_missing` included).

**What is not one**, and is taken with the switch too (`lower/core_redef_new.rb`):

- a method of a name the class does not have (`Array#second`, `Enumerable#index_with`), and an alias to a new name;
- a subclass's method (`class Stack < Array; def first`): an override;
- a class of a core name inside the program's own module (`module Own; class Array`, `class Own::Array`): another class;
- a `def` or an `alias` of the main program. It is a method of Object, but it reopens nothing, and Kernel's functions have the
  names a program gives its own methods (`test`, `load`, `select`, `open`, `format`). Eight programs of the suite have one
  (`def ==`, `def to_s`, `def itself`, `def fork`, `def load`, `def test`, `def Array`).

**Not seen by the refusal** (they are lowered, as above): a singleton method of a core class (`def self.name`,
`class << self`), `define_method`, `alias_method` and `attr_*` of a computed name (and `attr`), `define_method` or
`alias_method` sent to a constant (`String.define_method(...)`), a mixin into a core class (`include`, `prepend`, `extend`,
`refine`), `class_eval` and `instance_eval` blocks, `remove_method` and `undef`.

**The runtime's own Ruby is the core.** `closed_world_prelude.rb` defines 314 of these names (it is where the closed world
has `Enumerable#to_a`, `Array#assoc`, `Hash#store`), and `json_prelude.rb`, `ractor_prelude.rb`, `closed_world_pathname.rb`
and `closed_world_bundler.rb` sit next to it. A body whose file the RITE's DBG table places under `tests/mrbbc/runtime/` is not
looked at, by the scan and by the refusal; bc2cpp's builds carry that table. A build without it that compiles the prelude would take the prelude's methods for the
program's: slower, and refused with `--refuse-core-redef`.


## A faster runtime: profile-guided build and huge pages for the code

Both are off by default, and neither changes what a program does.

- `BC2CPP_MRBBC_PGO=generate:DIR` builds the runtime's objects (gcc) to write their counts into `DIR` when the program exits;
  run it on a typical load, then build again with `BC2CPP_MRBBC_PGO=use:DIR`. The same `DIR` and runtime sources are needed for
  both. The program's own C is not part of it.
- `-DMRBBC_HUGE_TEXT=1` (in `RT_CFLAGS`, Linux) moves the program's code onto transparent huge pages before `main`, when the
  kernel allows `madvise`. It copies the code at each start and stops sharing it between processes, and `perf` no longer
  resolves it by file. `MRBBC_HUGE_TEXT=0` in the environment turns it off at run time.

On the Discourse world (32 pages, two processes run side by side, medians of 16 warm rounds, one machine): PGO 249, 252, 255 and
254 ms to 244, 229, 245 and 245 ms (trained on the same pages, so an upper estimate); huge pages 258 and 305 ms to 248 and 270
(the second pair was noisy; means 2 to 3% lower); both together 264 and 252 ms to 257 and 245. With huge pages, 192 MB of the
code was on them and the resident size was 73 MB higher.
