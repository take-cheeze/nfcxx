- mrbbc runtime: `[a, b].min`/`.max` of a literal pair, `clamp(lo, hi)` and the step of a Range's `each`, `upto` and
  `each_index` take a short way on small Integers. DOOM Ruby's frame takes 95M instructions instead of 101M.
