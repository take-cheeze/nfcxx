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
- A symbol is `(index << 2) | 2`.
- Any other word is the address of a runtime object.
- Floats are objects: there are no flonums.

An `ID` is the symbol's index plus 1, so 0 is no ID.

Extensions keep VALUEs in C local variables. The collector must therefore scan the C stack, so the runtime is built with
`-DMRBBC_GC_CONSERVATIVE=1`; `cruby_rt.c` refuses to compile without it. The layer marks these as roots:
- addresses registered with `rb_gc_register_address`;
- objects registered with `rb_gc_register_mark_object`;
- C data, through its `dmark` function.

## Building a program with an extension

1. Write the native names: `ruby gen_names.rb ext/*.c`. These are the methods the extension defines (`rb_define_method`
   and its siblings, `rb_define_attr`, `rb_define_alias`). The lowerer takes them as `--native-method` names
   (`BC2CPP_MRBBC_NATIVE` for bc2cpp), so a call of one in the program reaches the C function.
2. Write the dispatcher: `ruby gen_send.rb MRBC LOWER WORKDIR ext/*.c > send.rb`, and put `send.rb` before the program.
   - `rb_funcall` reaches a program method or an extension's method through the runtime's lookup, and many builtins
     through their runtime codes.
   - Other builtins have no lookup by name at run time. The dispatcher calls each name the extension interns as a
     literal, and the core methods C code usually calls, at the argument counts the lowerer accepts. It finds those
     counts by lowering every candidate once with `--report-all`.
3. Compile the extension's sources with `-I` this directory, `cruby_rt.c`, the runtime, and `driver.c` with
   `-DCX_INITS='X(name) ...'`. The driver calls `rb_cx_init` and each `Init_name` before the program's top level.

`test/run.sh` does all three. It builds each test extension once with CRuby's `mkmf` and once against this layer. It runs
the program under CRuby and lowered, and the two outputs must match. The extensions are:
- `test/cxtest`, which exercises the API;
- erb's `escape.c` (erb 6.0.2, unmodified, in `test/erb_escape/ext`).

`MRBBC_GC_THRESHOLD=1` collects at every allocation in the lowered run.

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
- **Allocators.** `rb_define_alloc_func` works with `Klass.new`. The runtime's `new` makes a plain instance and calls
  `initialize`. The allocator's object then gives that instance its C data, at the first native call or `DATA_PTR` that
  needs it.

## Not supported

These raise `NotImplementedError` or do not link:
- blocks and procs made of C functions (`rb_block_call`, `rb_iterate`, `rb_proc_new`);
- `rb_call_super`;
- `rb_eval_string`;
- `RBASIC` and `RHASH_TBL`;
- encodings other than UTF-8, ASCII-8BIT and US-ASCII;
- Ranges other than ones of Integers or nil.

`rb_stdout`, `rb_stderr`, `rb_stdin`, `rb_cIO` and `rb_cFile` are nil: looking up the runtime's host I/O raises unless it
is built with `MRBBC_LIBUV=1`, so the layer does not look them up.
