- nfcpoly's Ruby runs on nfcast-rb instead of an embedded upstream mruby: `lib/poly/nfcpoly_rb.cpp` (with `nfcpoly_rb.hpp`,
  which keeps `mruby_state` and `mruby_raw`) replaces `nfcpoly_mruby.cpp`, and `scripts/setup-poly-rb.sh` builds the engine
  once for both back ends as `build/poly-rb/libnfcrb.so` (the mrbbc runtime, nfcast-rb's World and its new C interface
  `lib/ast/rb/nfcast_rb_capi.h`, built by the host's cc and c++) plus `mrbbc_lower`. Each new snippet is compiled by mrbc_rb
  (Prism 1.9.0) and the lowering; the World reruns the module of a snippet it already ran. `scripts/setup-poly.sh`,
  `scripts/mruby-rt-config.rb`, the Ruby part of `scripts/setup-poly-host.sh` and the `build/poly/<backend>` CI cache are gone;
  `tests/poly`, `tests/ffi` and `tests/uop/run_poly.sh` link the new backend (128 + 27 Ruby checks per back end, as before).
  Differences: one runtime per process (script classes, methods and globals are shared by every `Context`; top-level locals stay
  per `Context`; a closed `Context`'s globals are cleared and collected), a conservative collector, and `GC.start` defined by the
  backend. The mruby API layer (`tests/mrbbc/runtime/mruby_compat`) gains `NFCX_MRUBY_CXX_EXCEPTION`, in which a raise in C++
  code is a C++ exception and the runtime's longjmp never crosses a C++ frame; the lowering fixes a `def` inside a top-level
  `begin`/`ensure` or `rescue` (the region read the main program's visibility slot it had no access to:
  `tests/mrbbc/lower/main_def_in_region.rb`); the runtime's `x.call(...)` of a value that is not a block runs a `call` method
  defined at run time (a native method, as nfcffi's `FfiLibrary#call`) instead of raising `NoMethodError`; nfcast-rb's
  trampoline count is `NFCAST_RB_TRAMPOLINES` (2048 by default, 8192 in nfcpoly's engine: about 2000 distinct snippets).
