import Lake
open Lake DSL

package nfcxx_lean where
  -- Lean side of nfcxx: the mid-level IR (docs/notes/pathb-stage2.md) read from its text form.

@[default_target]
lean_lib NfcxxIR where
  roots := #[`NfcxxIR]

-- The proved lowering of a fragment of the Lean front end (docs/notes/lean-pathb.md, "A proved lowering"): no
-- meta code. LeanPathB imports it, so Lake builds its modules as shared libraries too.
lean_lib PathBProved where
  roots := #[`PathBProved]

lean_lib LeanPathB where
  roots := #[`LeanPathB]
  precompileModules := true

-- What the Rust programs translated by scripts/mrustc-to-lean.rb import (docs/notes/mrustc-lean.md).
lean_lib RustModel where
  roots := #[`RustModel]

lean_exe nfcxx_ir where
  root := `Main

lean_exe lean_pathb where
  root := `LeanPathB.Main
  supportInterpreter := true  -- the exporter runs Lean's LCNF compiler, which interprets Init code

lean_lib Autograd where
  roots := #[`Autograd]

lean_lib Arith where
  roots := #[`Arith]

lean_lib Vision where
  roots := #[`Vision]

lean_exe onnx_autograd where
  root := `AutogradMain

lean_exe proved_arith where
  root := `ArithMain

lean_exe vision_onnx where
  root := `VisionMain

-- The emitted ONNX nodes against the proved gradient, by running both (AutogradCheck.lean; a test, not in any answer).
lean_exe onnx_autograd_check where
  root := `AutogradCheck
