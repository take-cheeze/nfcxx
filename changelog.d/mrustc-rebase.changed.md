- Rebase mrustc on upstream `a183c7b4` for associated type bounds with `impl Trait` and hexadecimal debug formatting.
  The native Rust route now supports `round_ties_even` and passes integer exponents correctly to `powi` for both float widths.
  Serde JSON serialization now uses the correct field offsets in single-variant enums and element sizes in imported lookup tables.
  Borrow checking now catches partial moves from Drop types, expired RefMut reborrows and conflicting IndexMut reads, and distinguishes explicit and implicit mutable receivers in straight-line calls.
  Set `NFCXX_CACHE` or pass `--cache=DIR` to reuse Rust objects on repeat builds. The driver still links against the current crate objects.
  Native Rust loops can inline integer range and numeric slice iteration. The driver supports `NFCXX_LD` for linker selection.
