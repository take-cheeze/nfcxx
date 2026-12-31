- `lean/` builds with Lean 4.37.1 (was 4.14.0): the proof libraries, and the exporter of the Lean front end against the new
  compiler (`lean/LeanPathB/Compat.lean`). The library's own code now reaches the exporter inlined and specialized as Lean
  saved it, and its C functions (`String.Internal.*`) are helpers of the runtime.
