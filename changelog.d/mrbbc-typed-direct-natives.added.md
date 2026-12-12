- mrbbc lowering: `--typed-direct-natives` (off by default) calls a typed native's C entry point directly at a send the type facts
  prove: the receiver is an instance of the owner the `--typed-natives` table names, the name is the table's alone in the program,
  and each argument is proved int64_t (a small Integer), double (a Float) or bool. Other sends keep dispatch, so a wrong type still
  raises from the boxed wrapper. `gen_typed_natives.rb --shims` writes the C prototypes (`nfcx_typed_shims.h`) and the
  `extern "C"` entry points (`nfcx_shim_<symbol>`) the call needs.
