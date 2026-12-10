mrbbc: the CRuby C API layer (`tests/mrbbc/runtime/cruby_compat`) runs the C extensions of five released gems, compiled
unmodified: fast_blank, cgi/escape, puma's HTTP parser, redcarpet and msgpack. Their output matches CRuby's, also with a
collection at every allocation. The test fetches each gem at a pinned version and checks its SHA-256. New in the layer:

- blocks and procs made of C functions (`rb_block_call`, `rb_iterate`, `rb_proc_new`), with `rb_iter_break`, `rb_catch`
  and `rb_throw`;
- singleton classes (`rb_singleton_class` and `CLASS_OF` of a class);
- Structs (`rb_struct_define`);
- `rb_gc_mark_maybe` and `rb_gc_mark_locations`;
- `ruby/re.h`, `ruby/io.h`, `ruby/util.h` and `ruby/version.h`, and more of the number, string and encoding API.

The runtime gains `mrbbc_cblock` (a block whose body is a C function) and `mrbbc_gc_mark_maybe`. The lowering takes
`Array#last(n)`.
