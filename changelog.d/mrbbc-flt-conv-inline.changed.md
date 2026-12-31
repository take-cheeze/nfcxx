- mrbbc: `to_i` and `truncate` of an operator's unboxed Float are done in the lowered code when the value fits a small
  Integer; the C emitter has `cf2i` into a long.
