- mrbbc: `reverse_each` of an Array runs as a loop in the caller, a Range's `each` steps in the lowered code
  (`--no-iter-range-step`), `[a, b].max` and `clamp` of Floats have short ways, and the QBE emitter drops the trap test
  of a `cf2i` whose operand the tests around it keep inside a long. A reopened `Array#[]` is called for an index that
  is no Integer. `MRBBC_VER_WHY=1` says why a loop gets no versioned copy.
