- Borrow checker: virtual calls are resolved from the module's vtables and type_infos (`Devirtualizer` in `scripts/pathb-borrowck.rb`)
  instead of refused as `contracted calls require direct function symbols`. A call on a local object of known class (a reference or a
  pointer bound once to a local) is a direct call of its class's override; a call on a class of an anonymous namespace (closed: no
  other translation unit can derive from it) reaches the overrides of the classes derived from it, and takes the join of their
  summaries, which are required to be equal except for the receiver's class and a read/write mode. Open classes, function pointers,
  `std::function`, multiple and virtual inheritance stay refused. See `tests/pathb-borrow/indirect/`.
  `nfcpoly::detail::FnCallable` is `final` (nothing derives from it), so its `min_arity` → `arity()` call is direct.
