
-- Appended to the translation of arrays_index.rs by tests/pathb-lean/run.sh.
#eval Arrays_index.pick 0
#eval Arrays_index.pick 2
#eval Arrays_index.pick 3

namespace Arrays_index
open Rust in
theorem pick_out_of_range : pick 4 = fail .explicit := by rfl
end Arrays_index
