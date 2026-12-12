- mrbbc compatibility layer (`tests/mrbbc/runtime/mruby_compat/mruby_native.h`, C++ only): `NFCX_TYPED_NATIVE(name, (int64_t a, double b, bool c)) { ... }`
  defines a native as a typed body and the boxed `mrb_value name(mrb_state *M, mrb_value self)` wrapper, whose `mrb_get_args` format is derived from the
  parameter types (`i`, `f`, `b`); `nfcx::direct<&nfcx_typed_name>(M, self, a, b, c)` calls the same body on native values. Other parameter types are a
  compile error.
