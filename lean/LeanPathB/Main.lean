import LeanPathB.Export
import Lean

/-!
`lean_pathb` reads a Lean module and writes the Path-B LCNF dump of the named declarations
(see docs/notes/lean-pathb.md).

  lean_pathb --lcnf-dump OUT MODULE DECL...

MODULE is imported (it must be built to an .olean on LEAN_PATH). Exit status: 0 on success,
3 when an LCNF construct is refused (`refused: <reason>` on stderr), 1 on a hard error, 2 on usage.
Same contract as `tools/cpython/cpy_lower_main.cpp`.
-/

open Lean in
def runDump (out : System.FilePath) (modName : Name) (decls : Array Name) : IO UInt32 := do
  initSearchPath (← findSysroot)
  let env ← importModules #[{ module := modName }] {} 0
  let ctx : Core.Context := { fileName := "", fileMap := default }
  try
    let _ ← (LeanPathB.Export.exportLeanPathB decls out).toIO ctx { env }
    return 0
  catch e =>
    let msg := toString e
    IO.eprintln msg
    return if msg.startsWith "refused:" then 3 else 1

def main (args : List String) : IO UInt32 := do
  match args with
  | "--lcnf-dump" :: out :: modName :: decls@(_ :: _) =>
    runDump out modName.toName (decls.map String.toName).toArray
  | _ =>
    IO.eprintln "usage: lean_pathb --lcnf-dump OUT MODULE DECL..."
    return 2
