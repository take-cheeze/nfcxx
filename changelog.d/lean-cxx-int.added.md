- `lean/NfcxxIR/CxxInt.lean`: the Path B IR's integer operators proved to agree with the C++ working draft (conversion,
  `+ - *`, `/ %`, shifts, unary `-` and `~`, bitwise operators, comparisons), and their results proved to stay in their
  type (`lean/README.md`). `cneg` on an unsigned type is stuck in the Lean semantics; it used to give a value outside the type.
