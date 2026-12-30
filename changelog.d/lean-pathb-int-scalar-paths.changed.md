- Lean frontend runtime: `Int` addition, subtraction, multiplication, comparison, division and remainder of two
  small non-negative values are done on the words directly, `Nat` powers square in 64 bits instead of 128, and
  `String.get`/`String.next` take an ASCII byte without decoding. The requests of `tests/lean-pathb/vision`, whose
  kernel check is `Int` arithmetic, take 61% fewer instructions (20 rounds: 29.35 to 11.47 billion); a call into the
  proved arithmetic 7-8% fewer (100,000 varied requests: 8.08 to 7.45 billion); the autograd cases 1% fewer. The
  answers are the same. The exporter was scanned for more instances applied as closures (the `String.Pos` shape):
  the autograd and vision libraries have none that runs often. docs/notes/lean-pathb.md, "Where a call into the
  libraries spends its instructions".
