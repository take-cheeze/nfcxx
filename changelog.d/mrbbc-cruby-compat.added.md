mrbbc: CRuby C extensions compile unmodified against a CRuby C API layer over the runtime
(`tests/mrbbc/runtime/cruby_compat`) and run in a lowered program. The layer covers:

- method definition in every arity form, and `rb_scan_args`;
- typed and untyped data with mark and free functions, and allocators;
- `rb_funcall`, `rb_yield`, `rb_protect`, `rb_rescue2` and `rb_ensure`, with CRuby's `break` semantics;
- strings, arrays, hashes, numbers, symbols and encodings.

A test extension and erb's `escape.c` match CRuby's output, also with a collection at every allocation.
