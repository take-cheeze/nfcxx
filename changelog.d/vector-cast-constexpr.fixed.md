- A cast between GNU vector types with different element types keeps the bits of the whole vector when the front end
  folds it. `__m128i m = (__m128i)(v16qu){10, 1};` was converted element by element (both backends).
  `tests/cases/vector_ops.cpp`.
