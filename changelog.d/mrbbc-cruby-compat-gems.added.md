mrbbc: the CRuby C API layer (`tests/mrbbc/runtime/cruby_compat`) runs the C extensions of ten released gems, compiled
unmodified: fast_blank, cgi/escape, puma's HTTP parser, redcarpet, msgpack, json's parser and generator, yajl-ruby, oj,
cbor and bigdecimal. Their output matches CRuby's, also with a collection at every allocation. The test fetches each gem at a pinned version
and checks its SHA-256. New in the layer:

- blocks and procs made of C functions (`rb_block_call`, `rb_iterate`, `rb_proc_new`), with `rb_iter_break`, `rb_catch`
  and `rb_throw`;
- singleton classes (`rb_singleton_class` and `CLASS_OF` of a class);
- Structs (`rb_struct_define`, and the values of a Struct the program made);
- `rb_gc_mark_maybe` and `rb_gc_mark_locations`, `rb_enc_raise`, `rb_obj_call_init`, `rb_ivar_foreach`, the Mutex calls;
- `ruby/re.h`, `ruby/io.h`, `ruby/util.h`, `ruby/version.h` and `ruby/st.h` (its types), and more of the number, string,
  encoding and time API;
- an extension's `require` of its own feature runs its `Init_` (the runtime's `mrbbc_require_hook`);
- the integer packing (`rb_integer_pack`, `rb_integer_unpack`, `rb_big_pack`), `rb_num_coerce_relop`/`_cmp`,
  `rb_thread_local_aref`/`_aset`, `rb_memhash`, `rb_opts_exception_p`, the Rational and Complex accessors, `rb_category_warn`,
  and the size and print-format macros CRuby's config provides.

The runtime gains `mrbbc_cblock` (a block whose body is a C function), `mrbbc_gc_mark_maybe`, a require hook, and string
capacity (`mrbbc_str_reserve`, `mrbbc_str_set_len`: a string whose bytes a C function writes before it sets the length).
The lowering takes `Array#last(n)`. The runtime also resolves `NilClass`, `TrueClass` and `FalseClass` as constants, and
`Thread`'s constant reads as defined (`Thread.current` through the layer's `rb_thread_current`).
