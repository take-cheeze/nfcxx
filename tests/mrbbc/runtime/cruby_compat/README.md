# CRuby's C API over the mrbbc runtime

A CRuby C extension compiles **unmodified** against these headers (`ruby.h`, `ruby/ruby.h`, `ruby/encoding.h`,
`ruby/thread.h`) and runs in a program lowered by mrbbc. The extension's source is not converted. `cruby_rt.c` implements
the API on the runtime's public functions (`../mrbrt.h`).

## Values

A `VALUE` is the runtime's value word (`MV.w`), so only the default 8-byte layout works (`MRBBC_VALUE` 8, on a 64-bit
host). The word encodes values the way CRuby's does:

- Small integers are `(i << 1) | 1`.
- `false`, `nil` and `true` are the words `0x00`, `0x04` and `0x14`.
- A zero-filled `VALUE` is `false`, as under CRuby.
- `RTEST`, `NIL_P`, `FIXNUM_P`, `INT2FIX` and `FIX2LONG` are the usual bit tests.
- A symbol is `(index << 3) | 2`.
- Any other word is the address of a runtime object.
- Most Floats are the word itself (bits `110`, not CRuby's flonum encoding; `FLONUM_P` is true for them); the rest are objects.
  With `-DMRBBC_FLONUM=0` every Float is an object and a symbol is `(index << 2) | 2`.

An `ID` is the symbol's index plus 129, so 0 is no ID and no name's ID is below 129. A one-character punctuation name's ID
is its char code, as under CRuby: `rb_funcall(x, '-', ...)` and `rb_intern("-")` are the same ID (45).

Extensions keep VALUEs in C local variables. The collector must therefore scan the C stack, so the runtime is built with
`-DMRBBC_GC_CONSERVATIVE=1`; `cruby_rt.c` refuses to compile without it. The layer marks these as roots:
- addresses registered with `rb_gc_register_address`;
- objects registered with `rb_gc_register_mark_object`;
- C data, through its `dmark` function.

## Building a program with an extension

1. Write the native names: `ruby gen_names.rb ext/*.c`. These are the methods the extension defines (`rb_define_method`
   and its siblings, `rb_define_attr`, `rb_define_alias`, and a `rb_struct_define` Struct's members and methods). The
   lowerer takes them as `--native-method` names
   (`BC2CPP_MRBBC_NATIVE` for bc2cpp), so a call of one in the program reaches the C function.
2. Write the dispatcher: `ruby gen_send.rb MRBC LOWER WORKDIR ext/*.c > send.rb`, and put `send.rb` before the program.
   - `rb_funcall` reaches a program method or an extension's method through the runtime's lookup, and many builtins
     through their runtime codes.
   - Other builtins have no lookup by name at run time. The dispatcher calls each name the extension interns as a
     literal, and the core methods C code usually calls, at the argument counts the lowerer accepts. It finds those
     counts by lowering every candidate once with `--report-all`. Each count is probed with and without the block the C
     code passes (`rb_block_call`, `rb_funcall_with_block`), which the dispatcher passes on as `&blk`.
3. Compile the extension's sources with `-I` this directory, `cruby_rt.c`, the runtime, and `driver.c` with
   `-DCX_INITS='X(name) ...'`. The driver calls `rb_cx_init` and each `Init_name` before the program's top level.

`test/run.sh` does all three. It builds each test extension once with CRuby's `mkmf` and once against this layer. It runs
the program (`test/NAME/app.rb`) under CRuby and lowered, and the two outputs must match. The extensions are:
- `test/cxtest`, which exercises the API;
- `test/regmatch`, which reads a dead String's bytes across an ALLOCV buffer (under MRBBC_GC_THRESHOLD=1 a collection
  would free them; a small buffer is on the C stack, as CRuby's is, so none runs there);
- erb's `escape.c` (erb 6.0.2, unmodified, in `test/erb_escape/ext`);
- the C extensions of released gems, unmodified: fast_blank, cgi's `cgi/escape`, puma's HTTP parser (without its OpenSSL
  part), redcarpet, msgpack, json's parser and generator (two tests), yajl-ruby, oj, cbor, bigdecimal, unf_ext (C++: its
  `unf.cc` is compiled by the C++ compiler, and the program is linked by it; the gem's own normalization), date (`date_core`, with the stand-ins below), bcrypt (its own
  crypt_blowfish, no libcrypt), nio4r (the ByteBuffer and a Selector with no Monitor: the runtime has no descriptors to
  select on), strscan and racc (its `cparse`; the program is a racc-generated parser run through the C core, with the Ruby
  side of `Racc::Parser` as a stub in the program), and ffi (its `ffi_c`, against the system libffi: the program calls libc's
  functions through `FFI::Function`, a real libffi call), and raindrops (its core `Raindrops` class only: the Linux-only Init,
  which is inet_diag and tcp_info, needs `Socket` and real sockets, so `-U__linux__` leaves it out), and nokogiri (against the system libxml2 and libxslt, with the gem's own Gumbo parser), and google-protobuf
  (its single `protobuf.c` with the bundled upb and utf8_range), psych (its C half, against the system libyaml), landlock (its
  constants and the calls that change nothing), and mini_racer (with the static V8 of the libv8-node gem; its test runs only
  where that gem lies beside it; `mini_racer_loader.c` stands for the gem's loader, which opens a shared library). `test/gems.txt` pins each gem's version and the SHA-256 of its `.gem`;
  `run.sh` fetches it from rubygems.org once (into `build/cruby_compat/gems`, or `CRUBY_COMPAT_GEMS`). Neither side runs
  the gem's `extconf.rb`: CRuby's build is a generated `create_makefile`, and the configuration results are `gems.txt`'s
  flags. A flag `-DNAME[=VALUE]` also goes into an `extconf.h` the extension includes (mkmf's `create_header`), and a
  `-l` or `-Wl,` flag is a link flag of both sides.
  Only the extension is loaded, not the gem's Ruby part, so the programs call the C methods. Where an extension's Init
  reads constants its Ruby part defines (json's `JSON::NaN`, oj's `Oj::ParseError`), the test's `app.rb` defines them,
  and the features the Init requires are empty files in the test's `lib/` (CRuby's `-I` finds them; the layer's `require`
  is a no-op for them).
  date (date 3.6.0's `ext/date`, the `date_core` feature, unmodified) is the test with stand-ins for what the runtime lacks,
  all in `test/date/app.rb`, each guarded by `unless defined?(...)` so that CRuby's own is used there: a `Rational` class
  and `Kernel#Rational`, which the layer's `rb_rational_new` and `rb_Rational` call (its arithmetic, comparison, `coerce`,
  `to_s` as CRuby's `n/d`; normalized by the gcd); and Date's `< > <= >= == between?` (the runtime has no `Comparable`
  value, so the layer's `rb_include_module` skips the nil module that date includes). The program prints only what both
  give alike: no Rational is printed.

A test directory may also hold (see `test/run.sh`): `inline`, the gem's own Ruby files (relative to the gem's root) that go before
`app.rb` in the lowered program and are on CRuby's load path (`date_rb`, `bigdecimal_rb`, `digest`: `require 'date'` runs date.rb, whose
`require 'date_core'` loads the extension); `natives`, more method names the lowering takes as dynamic sends; `features`, `FEATURE INIT`
lines for the extension's other `require` features (`CX_FEATURE_MAP`: `digest/md5` is `Init_md5`); `allow_core_redef`, which lowers
the program with `--allow-core-redef` (`date`: its `app.rb` has a Rational stand-in); and `system`, which runs the CRuby
side on the system's copy of the extension. `scripts/mrbbc-cx-ext.rb --build` links the same extensions into a closed program.

An extension's source is compiled with `-Werror=implicit-function-declaration`: a function or macro the layer lacks is
an error there, not a wrong call at run time. `MRBBC_GC_THRESHOLD=1` collects at every allocation in the lowered run;
`CRUBY_COMPAT_ONLY=a,b` runs only the tests named.

## Calls, blocks and errors

- **Method arities.** A method's C function takes arity 0 to 8, -1 (`argc, argv, self`) or -2 (`self, args`).
  `rb_scan_args` takes CRuby's format (`"12*:&"`).
- **Raising.** `rb_raise` and the other raises unwind with the runtime's `longjmp`, which skips C frames as CRuby's does.
  - `rb_protect`, `rb_rescue`, `rb_rescue2` and `rb_ensure` run their body under `mrbbc_protect`.
  - `rb_raise`'s format takes `PRIsVALUE` (with `+` for inspect).
- **break, next and return out of a block.** In the runtime these are not jumps: an unwind is left pending and the
  lowered code checks for it. So after every call back into Ruby, the layer jumps out to its innermost boundary when an
  unwind is pending. That boundary is either the native call (the runtime then finishes the unwind) or the body of an
  `rb_protect`, `rb_ensure` or `rb_rescue`. As under CRuby, a `break` ends a C loop that yields, and `rb_ensure` runs its
  ensure function first.
- **Blocks made of C functions.** `rb_block_call`, `rb_iterate` and `rb_proc_new` make a runtime block whose body is the
  C function (`mrbbc_cblock`). The function's data is often a C pointer cast to a VALUE, so it is marked only when it is
  the address of an object (`rb_gc_mark_maybe`, `mrbbc_gc_mark_maybe`). The block's function is a boundary of its own:
  a `break` out of a Ruby block it yields to ends the function, and the iterator that called it finishes the unwind.
  `rb_iter_break` throws to a catch that `rb_block_call` sets around its call (the runtime's catch and throw, which
  `rb_catch` and `rb_throw` use too).
- **Singleton classes.** The runtime has no singleton class as a value, so `rb_singleton_class(obj)` and `CLASS_OF` of a
  class or a module are a proxy of the layer's. Defining a method, an alias or an attribute on it defines a singleton
  method of `obj`; including a module into it extends `obj`; a class variable of it is `obj`'s.
- **Structs.** `rb_struct_define` and `rb_struct_define_under` make a class of the layer's (the runtime's Struct takes
  lowered accessors): its members are C methods, its values a hidden Array of the instance. `inspect` is CRuby's.
- **Allocators.** `rb_define_alloc_func` works with `Klass.new`. The runtime's `new` makes a plain instance and calls
  `initialize`. The allocator's object then gives that instance its C data, at the first native call or `DATA_PTR` that
  needs it.

- **Aliases of builtins.** The runtime cannot alias a builtin method (its lowering has no body for it). `rb_define_alias`
  of such a method defines a method that sends the original's name, with the call's arguments and block. Redefining the
  original later changes the alias, unlike CRuby's alias.
- **Threads.** The runtime has one thread, which holds the GVL: `ruby_thread_has_gvl_p` is true, and `rb_thread_create`
  raises NotImplementedError. `rb_apply` sends a method with an Array of arguments.

## Not supported

`st_table` (ruby/st.h) is implemented as a chained table with CRuby's insertion order, numtable and strtable semantics, and the
table's entries are malloc'd: they are not collector roots, and the struct is opaque (`num_entries` is not exposed).

These raise `NotImplementedError` or do not link:
- `rb_call_super_kw` passes no keywords (`rb_call_super` calls the next method after the class that has the C method, with its block);
- a Regexp's struct `RRegexp` (`RREGEXP(re)->usecnt`): an extension uses the `rb_reg_onig_match` path (strscan's
  HAVE_RB_REG_ONIG_MATCH) instead. A match's registers are Onigmo's `struct re_registers`, and a Regexp's pattern is
  compiled by the layer from its source (`RREGEXP_PTR`, cached);
- Rational: the runtime has no Rational class, so `rb_rational_new` and `rb_Rational` call the program's `Kernel#Rational`
  (raise NoMethodError when it has none); `rb_rational_num` and `rb_rational_den` call its `numerator` and `denominator`.
  Marshal (`rb_marshal_load`) is not supported;
- `String#[]=` (through `rb_funcall`) takes an Integer start and length of an ASCII String only (date's parse and strptime
  remove a matched part with it); a Range index or a non-ASCII String raises NotImplementedError;
- an IO's C struct beyond its descriptor: `rb_io_t` has only `fd`, and `GetOpenFile` makes it from the object's `fileno`;
  a runtime IO has no descriptor a selector can wait on;
- `rb_eval_string`, and `rb_obj_instance_eval` (the runtime has no `instance_eval`);
- `rb_hash_set_ifnone` (the runtime has no `Hash#default=`);
- ffi's Ruby block as a C function pointer (`FFI::Function.new(ret, params) { ... }`, a libffi closure): ffi's
  `DEFER_ASYNC_CALLBACK` creates a callback dispatcher Thread (`rb_thread_create`, and its `name=` and
  `thread_variable_set`), which the runtime cannot provide; the closure raises NotImplementedError;
- Integer accessors of an ffi Memory (`put_int32` and its kin): their names are built by macros, which `gen_names.rb`
  does not read, so they are not native methods of the lowered program (the test uses `put_bytes` with `Array#pack`);
- `RBASIC` and `RHASH_TBL`;
- encodings other than UTF-8, ASCII-8BIT and US-ASCII;
- Ranges other than ones of Integers or nil.

`rb_stdout`, `rb_stderr`, `rb_stdin`, `rb_cIO` and `rb_cFile` are nil: looking up the runtime's host I/O raises unless it
is built with `MRBBC_LIBUV=1`, so the layer does not look them up.
