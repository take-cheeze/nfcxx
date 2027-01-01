
-- Appended to the translation of enums.rs by tests/pathb-lean/run.sh, which compares what the `#eval` lines print
-- with the program's own output.
#eval Enums.run 4
#eval Enums.run 5

namespace Enums
open Rust in
theorem area_empty : Holds (area ⟨2, 0, 0⟩) (fun r => r = 0) := by
  exact ⟨0, rfl, rfl⟩
end Enums
