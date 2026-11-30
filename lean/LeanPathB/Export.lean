/-
Lean LCNF exporter to Path-B IR text (see docs/notes/lean-pathb.md).

v0 scaffold: the dump format and the refusal contract only. The real walk of
`Lean.Compiler.LCNF Decl/FunDecl/Code` (post-`Phase.mono`, pre-C) lands in `exportLcnf`;
`dumpModule` writes the `(lcnf <toolchain> ...)` text that `tools/lean/lean_lower`
reads. Mirror of `tools/cpython/cpy_marshal` + `cpy_lower` split: this file owns the
Lean side, the C++ side owns the IR text.
-/

/-- The toolchain this exporter was built with (must match `lean/lean-toolchain`). -/
def leanPathBToolchain : String := "leanprover--lean4---v4.14.0"

/-- A refused LCNF construct: the CLI reports it as `refused: <reason>` (exit 3). -/
inductive LeanPathBRefusal where
  | externDecl : String → LeanPathBRefusal
  | ioOutsideAllowlist : String → LeanPathBRefusal
  | quotOrSorry : LeanPathBRefusal
  | leftoverPoly : String → LeanPathBRefusal
  | unstructurizable : String → LeanPathBRefusal
  deriving Repr

/-- The v0 dump header that `tools/lean/lean_lower` accepts. -/
def leanPathBDumpHeader : String := s!"(lcnf {leanPathBToolchain}\n"
