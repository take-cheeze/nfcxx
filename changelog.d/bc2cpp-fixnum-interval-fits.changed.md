- bc2cpp drops the overflow arm of a Fixnum `+`, `-` or `*` whose operands have
  known intervals (literals, integer constants, joins of those and arithmetic on
  them) that keep the result in the 31-bit Fixnum range, e.g. `W * 3 + H`
  (FIXNUM_INTERVAL_FITS; `BC2CPP_FIXNUM_INTERVAL_FITS=0` keeps every check).
