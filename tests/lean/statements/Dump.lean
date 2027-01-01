import Lean
import NfcxxIR
import Autograd
import Arith
import Vision
import PathBProved

/-!
Prints, for each name in the file `NFCXX_SPEC_LIST`, the statement of that theorem as Lean has it now, the axioms its
proof rests on, and a hash of the statement with nothing left implicit. `tests/lean/statements/run.sh` compares the
output with `lean/Spec/statements.txt`.
-/

open Lean Elab Command Meta

private def hex (n : UInt64) : String :=
  let s := String.ofList (Nat.toDigits 16 n.toNat)
  String.ofList (List.replicate (16 - s.length) '0') ++ s

private def entry (name : Name) : CommandElabM String := do
  let env ← getEnv
  let some info := env.find? name | return s!"missing {name}\n"
  let kind := match info with
    | .thmInfo _ => "theorem"
    | .axiomInfo _ => "AXIOM"
    | .opaqueInfo _ => "OPAQUE"
    | _ => "NOT-A-THEOREM"
  let readable ← liftTermElabM do
    let f ← withOptions (fun o => (o.setBool `pp.fullNames true).set `format.width (118 : Nat)) do
      PrettyPrinter.ppSignature name
    return (f.fmt.pretty 118)
  let exact ← liftTermElabM do
    let f ← withOptions (fun o => ((o.setBool `pp.explicit true).setBool `pp.universes true).setBool `pp.fullNames true
        |>.setBool `pp.proofs true |>.setBool `pp.numericTypes true |>.set `pp.maxSteps (1000000 : Nat)
        |>.set `pp.deepTerms.threshold (100000 : Nat) |>.setBool `pp.deepTerms true) do
      ppExpr info.type
    return f.pretty 100000
  let axioms := (← liftCoreM (collectAxioms name)).qsort Name.lt
  let axs := if axioms.isEmpty then "none" else ", ".intercalate (axioms.toList.map toString)
  return s!"{kind} {readable}\n  axioms: {axs}\n  statement hash: {hex (hash (toString info.levelParams ++ exact))}\n"

elab "#dump_statements" : command => do
  let some list ← IO.getEnv "NFCXX_SPEC_LIST" | throwError "NFCXX_SPEC_LIST is not set"
  let some out ← IO.getEnv "NFCXX_SPEC_OUT" | throwError "NFCXX_SPEC_OUT is not set"
  let mut text := ""
  for line in (← IO.FS.lines list) do
    let line := line.trimAscii.copy
    if line.isEmpty || line.startsWith "#" then continue
    text := text ++ (← entry line.toName) ++ "\n"
  IO.FS.writeFile out text

#dump_statements
