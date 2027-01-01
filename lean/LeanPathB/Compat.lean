/-
The LCNF types as this exporter reads them: the pure phases (base and mono) of Lean's compiler. Since Lean 4.26 every
LCNF type carries its purity (`Code pu`); the exporter stops before the impure phase, so it names the pure ones.
Inside `namespace LeanPathB` these names come before the opened `Lean.Compiler.LCNF` ones.
-/
import Lean.Compiler.LCNF.Main
import Lean.Elab.Command

namespace Lean.Compiler.LCNF

/-- The body of a declaration; an `extern` one has none (`unreach`, which the exporter refuses or never reads). -/
def Decl.code (d : Decl .pure) : Code .pure :=
  match d.value with
  | .code c => c
  | .extern _ => .unreach (.const ``Unit [])

def Decl.withCode (d : Decl .pure) (c : Code .pure) : Decl .pure := { d with value := .code c }

def FunDecl.withValue : FunDecl .pure → Code .pure → FunDecl .pure
  | .mk f b ps t _, v => .mk f b ps t v

def Cases.withAlts : Cases .pure → Array (Alt .pure) → Cases .pure
  | .mk n t d _, alts => .mk n t d alts

end Lean.Compiler.LCNF

namespace LeanPathB

open Lean Compiler

abbrev Code := LCNF.Code .pure
abbrev Decl := LCNF.Decl .pure
abbrev DeclValue := LCNF.DeclValue .pure
abbrev LetDecl := LCNF.LetDecl .pure
abbrev FunDecl := LCNF.FunDecl .pure
abbrev Param := LCNF.Param .pure
abbrev Alt := LCNF.Alt .pure
abbrev Cases := LCNF.Cases .pure
abbrev LetValue := LCNF.LetValue .pure
abbrev Arg := LCNF.Arg .pure

/-- The passes of Lean's compiler that end at the mono phase, on `decls`: what `LCNF.compile` was before the compiler
went on to the impure phase and the IR. Left out are the passes that only decide what a module exports
(`checkTemplateVisibility`, `inferVisibility`), what follows `saveMono` (`extractClosed`, `toImpure`), and
`structProjCases`, which turns the projections of a structure into a `cases` on it: the exporter reads projections
(and groups them itself, `hoistProjs`).
`keepInst` runs `toMono` on each declaration without deleting the ones that take instance arguments. -/
def runMonoPasses (decls : Array Decl) (keepInst : Bool := false) : LCNF.CompilerM (Array Decl) := do
  let manager ← LCNF.getPassManager
  let skip (n : Name) : Bool :=
    n == `checkTemplateVisibility || n == `inferVisibility || n == `extractClosed || n == `toImpure ||
      n == `structProjCases
  let mut cur : Array (LCNF.Decl .pure) := decls
  for pass in manager.basePasses ++ manager.monoPasses ++ manager.monoPassesNoLambda do
    if skip pass.name then continue
    if keepInst && pass.name == `toMono then
      cur ← LCNF.withPhase .base <| cur.mapM (·.toMono)
    else
      cur ← LCNF.withPhase pass.phase do
        LCNF.Purity.pure.withAssertPurity pass.phase.toPurity fun h => do
          let out ← pass.run (h ▸ cur)
          pass.phaseOut.toPurity.withAssertPurity .pure fun h' => pure (h' ▸ out)
  return cur

/-- The specializer's cache (`Lean.Compiler.LCNF.Specialize.specCacheExt`, private to its module). -/
elab "specCacheExt%" : term =>
  return mkConst (mkPrivateNameCore `Lean.Compiler.LCNF.Specialize `Lean.Compiler.LCNF.Specialize.specCacheExt)

/-- Hide from the compiler the code that was saved before this export, by the imported modules and by this file as
Lean compiled it: the base and mono declarations, the specializations and the lifted lambdas.

Lean's compiler inlines and specializes across modules from what each module saved (since 4.22, when the standard
library began to be compiled by it). The exporter compiles every declaration again from its definition and lowers the
library's primitives by name (`IO.println`, `Array.push`, `String.append`): a caller that came with a primitive inlined
into it, or with a call of another module's specialization of one, would go around that. With nothing saved, each
batch is compiled as on its own, and a declaration is seen by later batches as this export saved it. -/
def hideSavedCode (hidden : Name → Bool) : CoreM Unit := do
  let mods := (← getEnv).header.moduleNames
  let library (i : Nat) : Bool :=
    match mods[i]? with
    | some m => let r := m.getRoot; r == `Init || r == `Std || r == `Lean
    | none => false
  let clear (s : PersistentEnvExtensionState (LCNF.Decl .pure) (LCNF.DeclExtState .pure)) :
      PersistentEnvExtensionState (LCNF.Decl .pure) (LCNF.DeclExtState .pure) :=
    { importedEntries := s.importedEntries.mapIdx fun i ds =>
        if library i then ds.filter fun d => !hidden d.name else #[]
      state := PersistentHashMap.empty }
  modifyEnv fun env =>
    let env := LCNF.baseExt.toEnvExtension.modifyState env clear
    let env := LCNF.monoExt.toEnvExtension.modifyState env clear
    -- lifted lambdas: one that was lifted before is reused by name, and not returned again
    let env := LCNF.auxDeclCacheExt.toEnvExtension.setState env ([], {})
    (specCacheExt%).setState env {}

/-- Compile `names` to their mono-phase declarations (with the lambdas lifted out of them). -/
def compileMono (names : Array Name) (keepInst : Bool := false) : CoreM (Array Decl) := do
  -- A name with no definition is an auxiliary declaration of a library module that an inlined body calls (a
  -- specialization, a lifted lambda): its mono-phase declaration is taken as that module saved it.
  let mut defined : Array Name := #[]
  let mut out : Array Decl := #[]
  for n in names do
    if (← LCNF.getDeclInfo? n).isSome then defined := defined.push n
    else match ← LCNF.getMonoDecl? n with
      | some d => out := out.push d
      | none => throwError "refused: {n} has no definition and no saved code"
  if !defined.isEmpty then
    out := out ++ (← LCNF.CompilerM.run do
      let decls ← defined.mapM LCNF.toDecl
      runMonoPasses (LCNF.markRecDecls decls) keepInst)
  -- An `extern` declaration has no body here: left out, and the exporter refuses its name unless it lowers it itself.
  out := out.filter fun d => d.value matches .code _
  -- LEAN_PATHB_PP=1: what the compiler returned for each batch, as Lean prints it (stderr).
  if (← IO.getEnv "LEAN_PATHB_PP").isSome then
    IO.eprintln s!"-- batch {names}{if keepInst then " (instances kept)" else ""}"
    for d in out do
      IO.eprintln s!"{← LCNF.ppDecl' d .mono}"
      if (← IO.getEnv "LEAN_PATHB_PP") == some "types" then
        IO.eprintln s!"-- params of {d.name}: {d.params.map fun p => toString p.type}"
  return out

end LeanPathB
