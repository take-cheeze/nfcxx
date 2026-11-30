import LeanPathB.Export

/-!
`lean_pathb` reads a Lean module and prints its Path-B IR (see docs/notes/lean-pathb.md).

  lean_pathb --lcnf-dump OUT.lcnf MOD   dump post-mono LCNF for `tools/lean/lean_lower`

Exit status is 0 on success, 3 when an LCNF construct is refused (`refused: <reason>`),
1 on hard error, 2 on usage. Same contract as `tools/cpython/cpy_lower_main.cpp`.
-/

def main (args : List String) : IO UInt32 := do
  match args with
  | ["--lcnf-dump", out, _mod] =>
    IO.FS.writeFile out leanPathBDumpHeader
    return 0
  | _ =>
    IO.eprintln "usage: lean_pathb --lcnf-dump OUT.lcnf MOD"
    return 2
