# cext2mrbgem: CRuby C extension to mrbgem converter

`convert_mrbgem.rb [--name GEM] <cext_dir> <out_dir>` reads a CRuby extension directory
(`ext/<name>/*.c`, `*.h`, `extconf.rb`) as text and writes an mruby mrbgem directory:
`mrbgem.rake`, `src/*.c`, `src/gem_init.c`, `include/*.h`, plus `REFUSALS.txt`,
`WARNINGS.txt` and `conversion_log.json`.

The input is never compiled, loaded or executed. Nothing the converter writes has been
compiled either: the output is text for review, and a directory with refusals is marked
`NOT_BUILDABLE`.

## Run

The converter is CRuby code and needs only the standard library (`json`, `fileutils`, `set`, and `fiddle` for the
libclang scanner). It was tested with Ruby 3.3 and Ruby 4.0:

```
ruby tools/cext2mrbgem/convert_mrbgem.rb [--name GEM] [--scanner auto|libclang|regex] [--define NAME[=VALUE]]... <cext_dir> <out_dir>
```

`--name` sets the gem name (default: the name of `<cext_dir>`). Exit status: 0 converted with no refusals;
2 refusals recorded (the output is marked `NOT_BUILDABLE`); 1 usage or input error.

## Declaration scanner

The function declarations and definitions are found by one of two scanners, recorded as `"scanner"` in
`conversion_log.json`:

- `regex`: the `DEF_RE` regex over the text (the original scan).
- `libclang`: `decl_scan.rb` loads `libclang-edg.so` (`lib/libclang-edg`, built by `scripts/build-libclang-edg.rb`)
  through Fiddle and walks each file's declarations with `clang_visitChildren`. The library gives each function's
  name position; storage, return type, parameters and braces are read from the text with the regex scan's rules.
  C sources go through `libclang-cursors-c` (`LIBCLANG_EDG_RUNNER`), which runs `scripts/libclang-cursors.rb --c`.
- `auto` (the default) uses libclang when the library loads, and the regex otherwise.

Environment: `CEXT_LIBCLANG` (the library; relative paths are from the repository root, default
`build/libclang-edg/libclang-edg.so`), `CEXT_RUBY_INCLUDE` (colon-separated Ruby header directories for a file that
includes `ruby.h`; default: this Ruby's own), `CEXT_LIBCLANG_LOG` (a file for the front end's diagnostics; they are
discarded otherwise). The input is never compiled or run: the front end only parses it.

What differs from the regex scan, and why:

- A file the front end cannot parse is read by the regex scan, and listed in `scanner_fallback`. Headers that are
  not self-contained (`date_tmx.h`, `crypt.h`) and sources that need extconf's `HAVE_*` results are such files.
  `--define` passes `-D` to the front end; the converter never runs `extconf.rb`, so it does not know those results.
- The front end honours `#if`: code the configuration excludes is not a declaration. A registration (`rb_define_method`)
  is still found by text, so one whose function is excluded is refused with "no active definition" instead of being
  converted.
- A prototype with a definition later in the same file is listed by the library only at the definition; the
  prototype is taken from the text.
- Declarations inside function bodies are not listed (the library gives statements no cursors).

## Behaviour

- `--header ../NAME.h` (corpus_flags.json: json-parser and json-generator, `../json.h`) reads one header of the gem that lies
  directly above the extension directory, and only that one: the path must be exactly `../NAME.h`, the file must exist, and a
  source of the extension must include it by that path. The header is written to the output root (`NAME.h` next to `src/`),
  where the sources' `"../NAME.h"` includes resolve. Other quoted includes outside the extension directory stay refused (json's
  `../vendor/` and `../simd/` headers are still refused).
- Calls and macros are mapped through `api_map.json`. Any CRuby-looking identifier without
  an entry is refused: a marker comment is left in the output and the item is listed in
  `REFUSALS.txt`. Exit status 2 means refusals were recorded.
- Some mappings are lossy. Those carry a `caveat`, logged with each rewrite (for example
  `StringValuePtr` assumes an existing String).
- A function address passed as `c ? &f : NULL` (rinku's `RTEST(block) ? &autolink_callback : NULL`) is a plain argument
  of its call, and a pointer tested in a condition (`if (cb)`) is not kept. Either way the callee decides, as for `&f`
  alone: a callee that only calls or tests the pointer lets a helper that needs the mruby state use the file-scope state
  (the global path); a callee that keeps it is still refused. Fixtures: `api_cb_ternary` (converted) and
  `api_cb_ternary_kept` (refused).
- A function address in either arm of a conditional argument (`c ? f : g`, raindrops' `st_foreach(t, c ? st_to_hash : st_AND_hash, rv)`)
  is judged as a plain argument. `st_foreach` calls its callback synchronously and does not keep it, so a callback that needs the
  mruby state reads the file-scope state through the global path (fixture `api_cb_st_foreach`).
- `(VALUE)n` of an integer parameter `n` (st_data_t, uintptr_t, long, ...) is refused: CRuby's st_foreach callbacks carry a VALUE's
  word that way, and the fork's VALUE is a struct, so the cast has no form. Before this change the output had such a cast
  (`(mrb_value)arg`), which does not compile; the control fixture is `api_st_foreach_mrb`.
- `rb_enc_str_coderange` is computed by `nfcx_enc.h` (written only for a gem that uses it): CRuby's coderange codes on the fork's
  three encodings, with UTF-8 checked per RFC 3629. `rb_enc_name` reads the fork's `rb_encoding` name. The harness
  `tests/cext2mrbgem/nfcx_enc_test.c` runs the converted code against the built fork (fixture `api_enc_coderange`).
- Mapped to the fork's IO and error API (mruby-io, mrb_sys_fail): `T_FILE` (MRB_TT_FILE), `rb_io_descriptor` (mrb_io_fileno),
  `rb_io_flush`, `rb_io_close`, `rb_io_getbyte` (calls of the Ruby methods), `rb_io_get_write_io` (the IO itself, as the fork
  has one object per IO), `rb_syserr_fail` (mrb_sys_fail: the errno argument is not passed), `rb_ary_includes`.
  `rb_io_t` (the CRuby struct, field access through `GetOpenFile`) stays refused: the fork's `struct mrb_io` has no `pathv`.
- `--header ../DIR/NAME.h` reads a header of a sibling directory of the extension (json's `../fbuffer/fbuffer.h`,
  `../vendor/jeaiii-ltoa.h`, `../simd/simd.h`). `--header ../DIR/NAME.c` reads a C file the same way: a file the extension
  includes by that path (json's `../vendor/fpconv.c`, libev's `../libev/ev.c`). A C file that a read file includes by its bare
  name (libev's `ev_vars.h` from `ev.c`) is read when it is named by a `--header` flag too. The files are converted as headers
  (not compiled as sources), so a file the build compiles separately needs its own entry. Test: `include_flag_c`.
- `--replace OLD=>NEW`: when the argument has `=>`, it splits there, so OLD may contain `=` (a C assignment). The `OLD=NEW`
  form (split at the first `=`) is unchanged. nio4r's `add_interest` and `remove_interest` use it to keep the integer bitmask in
  its own local, not in the VALUE parameter `interest` (fixture `api_replace_arrow`).
- A function address passed to rb_ensure as a parameter, or as a file-scope function that needs no state, runs through
  `rb_ensure` as C-shaped callbacks (nio4r's NIO_Selector_synchronize passes its callback). `rb_ensure` runs its body and
  ensure callback synchronously and keeps neither, so `non_retaining?` accepts rb_ensure's arguments 0 and 2, and a
  helper that needs the state reaches it through the global state path. The converted call is `nfcx_rb_ensure_x(mrb,
  body_c, body_m, body_arg, ensure_c, ensure_m, ensure_arg)` (nfcx_ensure.h, written for a gem that uses it): each callback
  goes in the slot of the shape it has after conversion, C `VALUE f(VALUE)` or threaded `mrb_value f(mrb_state *, mrb_value)`,
  and the other slot is 0. The frame lives on the caller's stack for the call, and mrb_ensure runs the ensure callback
  before an exception is re-raised. A defined callback must be `static` (as the static ensure path requires), a data argument
  must be a VALUE (a plain name in scope, an identity `(VALUE)name`, or a Q constant), and anything else is still refused.
  Fixtures: `api_ensure_param` (both callbacks C-shaped) and `api_ensure_mixed` (one threaded, one C-shaped); the
  `api_ensure_param` harness (`tests/cext2mrbgem/nfcx_ensure_test.c`) runs against the fork's libmruby when it is built.
  nio4r: 19 -> 8 refusals with the global-path non-retaining rule and this path together; what remains is libev retaining the
  monitor callback (`ev_io_init`, correctly refused), `rb_thread_call_without_gvl` at file scope, `RUBY_UBF_IO`,
  `rb_io_set_nonblock`, `rb_ivar_set`'s return value, `xrealloc` and `rb_class_new_instance`.
- nio4r's platform and configuration includes (`config.h` under EV_STANDALONE, `ev_win32.c`, `ev_iocp.c`, `ev_port.c`,
  `ev_kqueue.c`, `ev_linuxaio.c`, `ev_iouring.c`) are replaced by comments in corpus_flags.json: each is inside an `#if` the
  configuration does not select. nio4r's output compiles except for `uv.h` (mruby-uv, which the gem depends on) and the
  NOT BUILDABLE marker. Corpus `--replace` rules in corpus_flags.json (nio4r) rewrite three source spots so the converter can
  take them: `rb_ivar_set`'s value (`Monitor#value=`, the value is returned after the set), `rb_class_new_instance`'s class
  argument (a `Mutex` looked up into a local), and `rb_ary_includes` under `!` (wrapped in `RTEST`). The last one is a gap in
  the converter: a VALUE used as a truth value through `!` is not refused (only `RB_(UN)LIKELY` and `?:` are checked), so
  the compile check is what catches it. nio4r's `NIO_Selector_monitor_callback` (the libev watcher callback, stored by
  `ev_io_init`) is accepted with `--method-scope-fn`: the assertion holds because ev_run is called only from
  `NIO_Selector_select`, a method call, so the callback runs inside a call that sets the state global. libev's poll is
  `rb_thread_call_without_gvl(ev_backend_poll, ...)` inside ev_run, which has no state in scope; under the direct-call model
  (`--thread-sync`, no GVL to release) that call is a corpus `--replace` to a direct call of ev_backend_poll. nio4r's
  compile check then has no errors. The `--header` fragments libev's ev_vars.h and ev_wrap.h get no global-state
  declaration (it does not compile inside a struct body). `xrealloc` as libev's allocator (`ev_set_allocator`, a function
  pointer with no state argument) is a corpus `--replace`: `nfcx_libev_realloc` calls `mrb_realloc` on the state that
  gem_init recorded (CRuby's `xrealloc` raises NoMemoryError, mruby's raises RuntimeError), and the C library's realloc when no
  state is recorded. nio4r has no refusals and no compile errors; its NOT BUILDABLE marker is gone.
- cbor (msgpack-shaped sources) compile errors, from 7 to 0 compile errors and the NOT BUILDABLE marker only: (a) a bare `mrb`
  argument of a mapped exception class (`mrb_exc_get(mrb, "StandardError")`) is rewritten to the state of the context (the
  `mrb->` form was the only one rewritten), which fixes Init's references; (b) `msgpack_unpacker_stack_pop` is a size_t
  (a corpus `--replace` of its declared VALUE return, its callers compare it with a size_t); (c) the `rb_rescue2` callback
  `read_until_eof_rescue` reads its data as a VALUE array, a stuck point: a corpus `--replace` stubs it with a
  NotImplementedError raise and keeps the original body under an `#ifdef` that is never defined. The NOT BUILDABLE marker
  stays for the 135 refusals (stubbed with NotImplementedError: mruby state needed at file scope, rb_gc_mark outside a mark
  callback, rb_hash_foreach with a pointer as data, and others).
- Refusal-fixing round (oj): oj's dump functions are stored in per-mode dispatch tables (`custom_funcs`, `dump_compat`, ...) and
  reached only through oj's dump entry methods, which set the state global on entry, so they take `--method-scope-fn` (the
  same assertion as nio4r's monitor callback; the table initializers run no code). oj's refusals go from 162 to 2 (the two
  `fill_indent` stubs: a pure static `fill_indent` in trace.c shares its name with an inline one in dump.h, so the name flag
  threads state into the pure one too, which its callers cannot supply). `rb_hash_start` maps to its argument (a deterministic
  hash seed; CRuby's is random per process). The converter's generated class-check raises used a bare `E_TYPE_ERROR`, which
  needs a literal `mrb` in scope; they now use `mrb_exc_get(state, "TypeError")` like the rest of the converter.
- cbor's msgpack helpers (`MessagePack_pack`, `msgpack_packer_write_value`, `msgpack_buffer_*`, ...) are reached only from
  registered methods, allocators, Init and callbacks run inside them, so the same assertion would apply (checked by listing their
  callers; the `_mark` and `_free` functions are GC callbacks and are excluded). It is not committed: with it, cbor's refusals
  fall from 135 to 73, but two compile errors appear: a VALUE compared with a constant (`buffer.c`, `NO_MAPPED_STRING`, which
  the converter does not refuse, as it does not refuse VALUE truth tests either), and `READ_VAL`/`READ_CAST_BLOCK_OR_RETURN_EOF`,
  nested macros whose expansion needs the global state, which the macro-acceptance rule does not accept.
- Refusal-resolving round 2: (a) a macro whose body is a call of a mapped VALUE-returning API (racc's
  `vFINAL_TOKEN = INT2FIX(FINAL_TOKEN)`) is a VALUE operand, so the identity pass (`mrb_value_identical`) applies to its
  comparisons; (b) a refusal stub of a function returning `ID` returns 0 (the stub had `(ID){0}`, which the fork has no type for);
  (c) racc's `RACC_VERSION` (`STRINGIZE` of an unquoted version, which the fork does not define) is a corpus `--replace`. racc's
  compile errors go from 13 to 6: the rest is CRuby's block machinery (`rb_block_call`, `RB_BLOCK_CALL_FUNC_ARGLIST`,
  `rb_iter_break`, `rb_catch`: a C block for the fork's procs is not modelled) and `SHIFT(v, act, ERROR_TOKEN, val)`, an integer
  passed as a VALUE.
- Inactive text is not code (raindrops): (a) the text of an `#error` or `#warning` directive is masked, so a word of a message
  (`#  error unable to detect page size`) is no reference to a function named `size`; the spurious reference had replaced the
  `#error` line with a dropped-in-Init comment. (b) A definition in a branch the build excludes is no definition of this build,
  for any name (raindrops_atomic.h's `__sync_add_and_fetch` wrapper, under `#ifndef HAVE_GCC_ATOMIC_BUILTINS`, was treated as a
  gem helper, so its calls got the state argument). (c) A reference in such a branch is not a use of a registered method
  (the same header names a parameter `incr`). raindrops is configured for the `rb_thread_call_without_gvl` branch
  (`HAVE_RB_THREAD_CALL_WITHOUT_GVL`, `HAVE_RUBY_THREAD_H=1`, direct-call model as for nio4r): refusals 28 -> 27 and compile
  errors 3 -> 0 (only the NOT BUILDABLE marker). io-console's definitions of `console_input_events`,
  `console_check_winsize_changed` and `console_key_pressed_p` are in a branch this build excludes (the `#else` aliases them to
  `rb_f_notimplement`), so their registrations are now stubbed as having no definition: refusals 71 -> 74, the three new ones
  being the registrations of the same names (each listed twice), and the NotImplementedError stubs are the behaviour of
  `rb_f_notimplement`.
- VALUE truth tests are `mrb_test` of the value (refusal round 3). CRuby's word test on a VALUE (nil and false are false) is
  mrb_test's exactly: `RB_(UN)LIKELY(v)` on a VALUE becomes `(mrb_test(v))`, `v ? a : b` on a VALUE wraps the condition, and
  `!v` on a plain VALUE becomes `!mrb_test(v)`, each with the TRUTH_TEST_CAVEAT (the calls already did this). json-generator's
  refusals go from 29 to 5 (4 PRIsVALUE outside a format string, 1 T_STRUCT, which the fork has no tag for). Mapped:
  rb_proc_arity (mrb_proc_arity), RB_BUILTIN_TYPE (mrb_type, as TYPE), RB_FLONUM_P (the float type: the fork boxes no
  floats). Fixtures api_value_truth and api_value_not_decimal now check the rewrites.
- ffi round: `rb_ary_dup` is `mrb_ary_new_from_values` over RARRAY_LEN and RARRAY_PTR; `ruby_native_thread_p` and
  `ruby_thread_has_gvl_p` are true (one thread, no GVL: the direct-call model); `rb_require` takes the state of its context
  (it hard-coded `mrb`, which a function without a state parameter does not have: ffi's bigdecimal_load). ffi is configured for the
  direct-call thread model (`--thread-sync`). Refusals 107 -> 103. Its remaining compile errors are its `extconf.h` (written by
  running extconf.rb, not run here) and the NOT BUILDABLE marker. The big family is the macro-generated registrations
  (AbstractMemory.c's `INT(type)` with `memory_put_##type`), which needs macro expansion.
  `api_init_drop` now uses rb_eFatal as its refused Init statement.
- `extconf.h` (the build's configuration header, written by running the gem's extconf.rb, not in the gem): a quoted include of it
  is a comment, and its defines are corpus flags. ffi's extconf.rb was read and run in a scratch copy (its checks are
  mkmf's: libffi, rb_gc_mark_movable, -pthread); its extconf.h defines HAVE_FFI_PREP_CIF_VAR, HAVE_FFI_RAW_CALL,
  HAVE_FFI_PREP_RAW_CLOSURE, HAVE_RAW_API and HAVE_RB_GC_MARK_MOVABLE, which are ffi's corpus defines. Fixture
  `api_extconf_header`. Once the header is no longer masking them, ffi's real compile errors show (12: VALUE struct
  comparisons, conditionals and an initializer in Struct.c, StructLayout.c and AbstractMemory.c).
- Macro expansion of token-pasting macros was tried and reverted. A pre-pass that expands a function-like macro whose body uses
  `##` (ffi's INT(type) and NUM_OP) at each invocation produced good registrations, but: the expansion joins a macro body onto one
  line, which breaks a `//` comment in the body; the generated functions' registrations refer to definitions a nested macro
  would generate, which the expansion does not produce (119 "registered function has no definition"); and ffi went from 103 to
  531 refusals. It needs comment-safe joining and nested expansion before it can be enabled. Two existing fixtures
  (api_paste_macro, fn_macro) depend on the converter's current handling of ## macros, so the pass would be opt-in.
- An `extern VALUE name;` in a header, where `name` is a tracked class variable, is `extern struct RClass *name;` (ffi's Type.h
  declares rbffi_TypeClass that its .c files define and use as a class). A file-scope definition of such a variable is left to
  its owner (owns_class_var?): making it uniform broke value uses (`mrb_value x = SymbolClass`), which need the class-as-value
  wrap first, so that stays open. ffi: compile errors 11 -> 9; refusals unchanged.
- A refused function whose body has CRuby code left in it (refusals other than its own threading refusal) and no mruby state
  to raise with is replaced by `#error "BC2CPP-MRBGEM refused NAME: REASON"` at its opening brace. Before, the CRuby text stayed
  and failed to compile with a cascade of errors. Fixture `api_unbalanced_if` checks it.
- A body whose braces do not balance (each `#if` branch opens its own `if (...) {` and they share one closing brace, cbor's
  `msgpack_packer_write_bignum_value`) cannot be matched while the converter does not know which branch the build compiles.
  It gets an `#error` at its opening brace giving the reason. The CRuby text after it is still in the file, so the build still
  reports errors there: this is partial. The next step is a branch-aware brace match (with the `--define` results) and the
  macro bodies in cbor's compat.h, which still keep their CRuby text.
- A macro (`#define`) whose body has a refused use keeps no CRuby text: its replacement is an undefined identifier named for the
  macro, with the reason in a comment (`nfcx_refused_NAME`), so each expansion fails with that name (`refused_macro_bodies_pass`,
  fixture `api_refused_macro`). Refusals in stubbed functions are not changed.
- Branch-aware brace match: a function body whose braces do not balance on the full text (each `#if` branch opens its own
  block) is matched on the text the build compiles, with the inactive branches blanked (`active_masked`). Only those bodies;
  a body that balances as it is keeps its end. Fixture `api_unbalanced_if` with `--define HAVE_UB_FAST`.
- cbor's extconf results (`have_header`/`have_func` on this host, run in a scratch copy) are the `--define`s in
  corpus_flags.json: HAVE_RUBY_ST_H, HAVE_RB_STR_REPLACE, HAVE_RB_BIG_NEW, HAVE_RB_INTERN_STR, HAVE_RB_SYM2STR, HAVE_RB_STR_INTERN,
  HAVE_RB_INTEGER_UNPACK. With them cbor has 135 refusals and 7 compile errors (was 168 and 80).
- Previously not done: the branch-aware brace match. It needs the gem's real `extconf` results (`--define`), and running a downloaded gem's
  `extconf.rb` to get them was not allowed in this environment.
- The converter does not evaluate `#if`: an include of a file the build does not select (libev's `ev_win32.c`, `config.h`
  under EV_STANDALONE) is still reported, so such a configuration needs a text edit (`--replace`) in corpus_flags.json.
- A VALUE as a C truth value is refused: `RB_LIKELY(x)` / `RB_UNLIKELY(x)` with a VALUE operand (a local, parameter or struct
  member, by `value_operand?`), and `v ? a : b` with a VALUE condition (`value_ternary_operand_pass`). CRuby tests the word; the
  fork's VALUE is a struct, so `!!(x)` does not compile. Integer operands still convert. Fixture `api_value_truth`.
- A file that calls a C string function (memcpy, strlen, ...) without `string.h` gets the include: CRuby's ruby.h declared it.
  This is a change to the output of every gem that calls one without including it (msgpack, oj and redcarpet, in the corpus).
- `ruby/io.h` is no longer refused. `rb_io_t` is the fork's `struct mrb_io`, and `GetOpenFile(obj, fptr)` calls
  `nfcx_io_fptr`, which reads the object through the fork's `mrb_io_type` (mrbgems/mruby-io). `nfcx_io.h` is written for a gem
  that uses either name, and it declares the fork's data type and errno. The fork's struct has `fd`, `fd2`, `pid` and the
  readable/writable/sync/is_socket bits, but no `pathv` or `mode`: an access to one of those through an `rb_io_t` variable is
  refused (`io_field_stuck_pass`, fixture `api_io_field`; io-console's `fptr->pathv`).
  `RFILE(io)->fptr` stays refused (no entry).
- Mapped with the fork's API: `RB_ENC_CODERANGE` (nfcx_enc.h), `RUBY_ENC_CODERANGE_*`, `RB_ENCODING_GET_INLINED`
  (rb_enc_get_index), `RB_SPECIAL_CONST_P` (mrb_immediate_p), `rb_convert_type` (mrb_convert_type).
- `rb_enc_asciicompat` is always true: the fork's three encodings (ASCII-8BIT, UTF-8, US-ASCII) are all ASCII-compatible.
  `rb_enc_name` and `rb_enc_str_coderange` (the broken-byte check) stay refused: the fork's encoding header is not in this
  tree (this repository has no mruby submodule), so their mappings cannot be checked here.
- `rb_ext_ractor_safe` and the `ruby/util.h` include are dropped with a warning
  (`WARNINGS.txt`, printed to stderr). Dropped items never make the output buildable by
  themselves.
- CRuby's st_table API (`st_init_numtable`, `st_init_strtable`, `st_init_strcasetable` and their `_with_size` forms,
  `st_init_table`, `st_insert`, `st_add_direct`, `st_lookup`, `st_delete`, `st_foreach`, `st_free_table`, `st_strcasecmp`,
  `st_strncasecmp`) is served by a plain C table, `include/nfcx_st.h` and `src/nfcx_st.c` (libc only, no mruby state; the
  implementation is in the converter). A file that uses one of those names or the `st_table`, `st_data_t` and `st_hash_type`
  types includes `nfcx_st.h`; the two support files are written only when some file uses them. Number and pointer keys compare
  by value, string keys by content (case-insensitively for the strcase table). `st_foreach` passes its callback as is, so a
  callback that needs the mruby state is still refused. The `ST_DELETE` and `ST_CHECK` results are mapped for `st_foreach`; a
  `rb_hash_foreach` callback that returns one of them is refused, since mrb_hash_foreach stops on any non-zero result.
- `rb_thread_call_without_gvl` is modelled on mruby-uv: `include/nfcx_uv_thread.h` runs the
  function on the libuv thread pool and runs the loop until it finishes. The gem then
  depends on `mruby-uv`.
- A variadic method (`rb_define_method(..., -1)`, C signature `(int argc, VALUE *argv, VALUE self)`) is
  defined with `MRB_ARGS_ANY()`. The converted function takes `(mrb_state *mrb, mrb_value self)` and reads the
  arguments back with `mrb_get_args(mrb, "*", ...)` into locals named as in the original. The array form
  (`argc -2`) is refused.
- `rb_scan_args(argc, argv, "<lead><optional>", &v...)` inside a variadic method becomes
  `mrb_get_args(mrb, "o|o", &v...)`, with optional outputs set to nil first. Only as a statement and only on the
  method's own argc and argv. Rest (`*`), keyword (`:`), block and fixed-arity forms are refused.
- A function-defining macro (ffi's `NUM_OP(name, type, toNative, fromNative, swap)`, whose body defines
  `memory_put_##name` and its siblings) is expanded at each of its file-scope statement invocations, so the functions
  it defines are ordinary definitions and can be registered. The expansion is textual (parameters replaced, `##`
  pastes joined) and is done once per file before the scan. Its top-level items go on their own lines, so the line
  numbers after an expanded invocation in that file are the expanded text's. A macro with two `#define`s, a string
  literal or a stringification in its body, or an expansion that defines no function is left as it is.
- A decorator macro (json's `ALWAYS_INLINE(x)` and `NOINLINE(x)`, whose body is the parameter with an attribute and
  `inline` in front) is expanded like the function-defining macros: at each invocation at the start of a line outside any
  braces, `ALWAYS_INLINE(static) int f(...) {` becomes `static int f(...) {` (the argument is a storage class or a whole
  declaration). The attribute and `inline` are dropped, as they are hints; a kept `inline` on an external function would
  have no external definition. Without `--header ../json.h` (below) the two names are known without their `#define`, since
  json's `json.h` lies outside the extension directory and is not read; a `#define` of the name in the gem replaces that
  and must have the same form.
  `NORETURN(...)` and `MAYBE_UNUSED(...)` are not expanded: their wrappers are removed by `noreturn_mask`, as before.
  json-parser is converted with `--define HAVE_RB_HASH_BULK_INSERT` (`corpus_flags.json`): the fork provides that function,
  and the file's own static fallback of it, under `#ifndef`, would otherwise collide with its api_map mapping. A definition
  whose name is a CRuby API name (api_map.json) in a branch the build excludes (`text_inactive_spans`) is not a declaration
  of the gem, in the regex scan as in the libclang one. Without that define, the gem's helper of that name takes the mruby
  state inside the call that the api_map mapping rewrites whole; the two edits overlap, so that call is refused with a
  reason (REFUSALS.txt, "the call overlaps a rewritten span"), not converted.
- `rb_define_module_function(mod, "name", fn, argc)` becomes `mrb_define_module_function`, which defines the
  singleton and private instance method as CRuby does. `rb_define_const(klass, "NAME", v)` becomes
  `mrb_define_const(mrb, klass, "NAME", v)`. Both need the receiver to be a tracked class or module variable (a
  `struct RClass *`) or `rb_cObject`; a `VALUE` parameter or local is refused, since it would need an unchecked
  `mrb_class_ptr`.
- `rb_const_get(klass, id)` becomes `mrb_const_get(mrb, klass, id)`. A module receiver does not fall back to
  `Object` in mruby, and there is no autoload; both are recorded as caveats. `rb_const_get_at` is refused: no mruby
  function looks up only the receiver.
- A registered method that is also called directly from C is split. Its body becomes `<name>_impl` with the original C
  parameters, direct calls go to the impl, and the registration keeps `<name>` for a generated wrapper with the mruby
  signature (`mrb_value <name>(mrb_state *mrb, mrb_value self)`), which unpacks the arguments with `mrb_get_args` and calls
  the impl. The impl takes `mrb` first only when its body needs the state and every direct caller has it in scope (a
  method, Init or threaded helper); otherwise the method is refused, with the reason. Refused too: a variadic method whose
  body calls `rb_scan_args` (its arguments would come from the mruby call frame), a name defined more than once, a use
  through its address, and a direct call in a header. The wrapper is not compiled, so the split is text only. A use of the
  name that is not a call does not count as a use of the function: a parameter or a local of that name (in scope at the
  use), a file-scope variable of the file, or a `#include` name. A call where a local hides the name (before its
  declaration, or outside its block) is still a call.
- A helper that needs the mruby state gets an `mrb_state *mrb` parameter in its definition, in every prototype (the
  `.c` and `.h` files are both scanned) and at every call site. This needs a unique definition, and every use must be
  a direct call inside a function body whose name is not shadowed there. A use as a value (a function pointer) or at
  file scope is refused. A non-static helper is threaded with a caveat, since its signature changes. Any function
  that calls a helper which is not threaded is refused, so no call is left passing an `mrb` that is not in scope.
  A use through the address is refused with the reason (assigned or stored, passed to a call that may keep it, or
  part of an expression). A member access (`x.name`, `x->name`) is not a use. The refusals that remain for helpers
  are sound and were not threaded: a call in a function body in a header (header bodies are not converted), a call
  in a macro body (only the global-state path expands macro bodies), a prototype the scanner does not recognise
  (`NORETURN(...)`), and a function under `#ifndef NDEBUG`: `ruby.h` defines NDEBUG in a non-debug CRuby build, so
  that code is dead there, and the front end excludes it while the regex scan does not.
- `RB_GC_GUARD(x)` becomes `mrb_gc_protect(mrb, x)` inside a function that has an mrb_state.
  Values that must outlive a call need `mrb_gc_register`, which is not converted.
- `RB_LIKELY(x)` and `RB_UNLIKELY(x)` become `!!(x)`: the branch hint is dropped and the 0 or 1 value is kept.
- `RB_TYPE_P(obj, T_X)` becomes `(mrb_type(obj) == MRB_TT_X)` when `T_X` maps exactly to an `MRB_TT_` type with no
  caveat, and `obj` is a plain local. `T_DATA` (TypedData is not RData), `T_NIL`, `T_FIXNUM` and nested objects are refused.
- `rb_gc_register_mark_object(v)` becomes `mrb_gc_register(mrb, v)`: mruby keeps the value in its root table
  (`src/gc.c`) until the state is closed, as CRuby keeps it. `rb_gc_start()` as a statement becomes
  `mrb_full_gc(mrb)`; CRuby's nil return value is not produced, so a used value is refused. `rb_gc_writebarrier(a, b)`
  as a statement on plain locals becomes an immediate-guarded `mrb_field_write_barrier_value`. These stay refused:
  address registration (`rb_gc_register_address`, `rb_global_variable`: mruby roots values, not variables),
  `rb_gc_enable` and `rb_gc_disable` (no mruby function; the flag is `gc.disabled`), and `rb_gc_mark` and
  `rb_gc_mark_movable` (`mrb_data_type` has no mark callback, so a mark function would never run).
- Refusals are written in a stable order. Registered-method checks visit the function names in sorted order; the
  former Python converter iterated a set there, so its refusal order changed between runs.
- The Init entry is the `Init_<name>` that `extconf.rb` passes to `create_makefile`. Other
  `Init_` functions are kept under `#if 0`, because CRuby never calls them.
- `RB_GC_GUARD` outside a function with an mrb_state, `NUM2ULONG`-style signedness, and
  similar cases are refused or noted in the caveat; see `api_map.json`.

## Tests

`tests/cext2mrbgem/run.sh` runs the converter (`RUBY` selects the interpreter, default `ruby`) on the in-repo fixtures and checks the exit
status and key output, once with `--scanner regex` and once with `--scanner libclang` (printed as SKIP when the library does
not load). It also converts `bcrypt-ruby` at a pinned commit (fetched to
`build/cext2mrbgem/`; set `BCRYPT_DIR` to use an existing checkout) and checks that the
conversion has no refusals, the entry function is `mrb_bcrypt_gem_init`, and the two
expected warnings are recorded. None of the outputs are compiled by the test.

## Global state and exceptions

Helpers that need the mruby state but cannot take it as an argument (the global-state path) read a file-scope
global `<funcname>_bc2_mrb`. A registered method of such a gem is wrapped:

- The wrapper saves the value the global held, aborts if that value is another state (a nested state is not
  supported), sets the global to its `mrb`, and runs the method body as the callback of `mrb_ensure`, with a frame
  (`struct nfcx_bc2_frame`: the method's `self` and the saved value) as the callback's data.
- `mrb_ensure` runs the restore (`nfcx_bc2_restore`, which puts the saved value back) when the body returns and when
  an exception leaves it, then re-raises. mruby raises by longjmp, so a restore after the body alone would be skipped
  on the exception path; the global is therefore restored on every exit.
- The body keeps its own restores before each `return` (wrap_returns and the macro return plans), which are now
  redundant but harmless, since they run before the `mrb_ensure` restore.
- Init sets the global and does not restore the previous value: it leaves the gem's state set for the life of the gem
  (its saved value is its own `mrb`, so its returns put that back). The generated `mrb_<fn>_gem_final` clears the global
  (`<fn>_bc2_mrb = NULL;`, with `extern struct mrb_state *<fn>_bc2_mrb;` in `src/gem_init.c`). mruby has no close hook
  other than gem_final, so this clearing is the only protection against a dangling pointer after `mrb_close`. gem_final
  clears the global whatever state it holds; it does not check that the state is the one being closed.
- A coder callback passed to `pg_define_coder` (a function of the input that the registration stores in the coder
  table) is on the global path, not refused. The table keeps the pointer for the life of the gem, and the coder runs only
  from a call a registered method makes, so the global is set when it runs. Its address in any other call stays refused.
  The C-API callbacks (the functions given to rb_ensure and rb_rescue, and a dcompact callback) are not on this path:
  they keep their refusals.

Split methods (an impl and a wrapper) get the same form: the wrapper's argument reads and impl call are the
`mrb_ensure` body. In a gem with a global-state user every registered method is wrapped, as before, so each of
their functions changes; the rest of the output (helpers, Init, other gems) does not, and the refusals are the same
kinds as before.

The fix is tested by `tools/cext2mrbgem/fixtures/global_escape`: a macro that uses the global, expanded in a
registered method, raises through the method (`BasicObject#to_s` is missing). `tests/cext2mrbgem/run.sh` checks the
generated wrapper and body, and, when `MRUBY_BUILD` names a built libmruby tree (`build/host/lib/libmruby.a` and its
headers), compiles the gem with `harness.c`, which requires that the global holds no state after the escaped
exception and after a normal return, and that a second state can be initialised and called. Without `MRUBY_BUILD`
the run test prints SKIP.

With the gem's Init, a use in a function that has no mruby state argument reads the same global (`mrb_tok`), so three
refusals of missing state are not made. Each is a use whose state is the global, not an argument:

- a split registered method whose direct caller has no state: the impl is split and the call passes the global (the
  two refusals "its direct caller ... has no mruby state in scope" in corpus pg);
- a macro expanded only in functions with no state argument: the macro is a global macro (corpus racc, PUSH);
- a helper whose only refused use is such a macro expansion: the helper is a global-state helper (corpus bigdecimal,
  check_allocation_count_nonzero).

Limits of the init-time state:

- One state per process: a second `mrb_state` that enters a wrapped method or Init while the global is set aborts (the
  nested-state abort). Init leaves the global set, so a second state is not supported while the first is open.
- The global is cleared only by `mrb_<fn>_gem_final`. A use after that (a pointer the C library keeps past `mrb_close`)
  would read NULL.
- Without an Init there is no state outside a method: these uses keep their refusals. The fixture
  `method_direct_noinit` checks the split case (the direct caller has no state, and the method keeps its refusal), and a
  helper use with no state and no Init is `CTX_REASON`.

What remains:

- Init is not under `mrb_ensure` (it is void). An exception that leaves Init keeps the global set to the gem's state
  (it is set for the life of the gem, as described above).
- The global is one per process. The nested-state abort still fires when a different `mrb_state` enters a wrapped
  method or Init while the global is set, and with Init leaving the global set this is now the usual case for a second
  state in the same process, not only a nested call. A second state is therefore not supported while the first is open.
- The coder path is checked by the fixture `stored_coder` (generated text and the gem_final clearing), not by running
  pg: no Ruby-level pg test runs in this environment.
- The generated C is compiled by `check_mruby_compile.sh` (compile and link only). The runtime behaviour above is
  checked on one fixture, not on the corpus.
- A nested state (a method on one state that runs a method on another) still aborts, as before.
