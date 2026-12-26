- `render_coreml` / `CoreMLModule`: Float16 maxima along rows of 256, 512, ... elements were wrong when Core ML ran them on the CPU, and
  programs with four reductions or more could get one's values for another on the Neural Engine (still possible, but rare, on Core ML;
  fixed for `ANEModule`). Float16 programs now have Float16 inputs and outputs, which also makes them faster. `ANEModule` no longer
  refuses programs with `sqrt(v * v + 1)` and a reduction of `v` (`docs/notes/uop-coreml.md`).
