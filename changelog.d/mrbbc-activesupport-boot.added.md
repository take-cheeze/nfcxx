- mrbbc runs more of ActiveSupport's boot (`require 'active_support'` as a closed program in nfcast-rb): `::Object` and
  `Object::Object`, the `RUBY_*` constants, `Module#<` and the other ancestor comparisons, `undef` of an inherited builtin,
  reopening `Module` and `Class`, `deprecate_constant`, and `autoload` as a no-op. `MRBBC_LOWER_LENIENT=1` turns a refused
  instruction into a run-time NotImplementedError, for discovery. The audit note lists where the boot stops now.
