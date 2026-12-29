/-
The link between the exporter (`LeanPathB/Export.lean`) and the proved lowering (`lean/PathBProved`, see
docs/notes/lean-pathb.md, "A proved lowering").

`reifyDecl` reads a compiled declaration (LCNF) into `PathBProved.Src.Fun` when it lies in the first-order
`Nat`/`Bool` fragment, and refuses it otherwise. `viaProved` is called by the exporter with the text it made for a
function: for a function of the fragment the text that is written is the one of `PathBProved.compileFun`, and it is
an error if the exporter's own differs.

This file is not proved. What it is trusted for is said in the note; the short of it is that `reifyDecl` must give a
`Src.Fun` that means what the LCNF means.
-/
import Lean.Compiler.LCNF.Main
import PathBProved

namespace LeanPathB
namespace Proved

open Lean Compiler LCNF
open PathBProved

structure ReifySt where
  /-- The variable of each binder met so far. -/
  vars : Std.HashMap FVarId Nat := {}
  /-- Binders of a constant with no arguments that is no value here (`instAddNat` and the like), or a closure
  (`instDecidableEqNat`): by its name. -/
  consts : Std.HashMap FVarId Name := {}
  next : Nat := 0

abbrev ReifyM := StateT ReifySt (Except String)

private def bind (f : FVarId) : ReifyM Nat := do
  let s ← get
  if s.vars.contains f then throw "a binder bound twice"
  set { s with vars := s.vars.insert f s.next, next := s.next + 1 }
  return s.next

private def use (f : FVarId) : ReifyM Nat := do
  match (← get).vars[f]? with
  | some x => return x
  | none => throw "a use of something that is no value of the fragment"

/-- `Nat` or `Bool`, as LCNF writes the type of a parameter or a result. -/
private def scalarType (t : Expr) : Bool := t.isConstOf ``Nat || t.isConstOf ``Bool

/-- Every parameter and the result are `Nat` or `Bool`. -/
def scalarSig (d : Decl) : Bool :=
  d.params.all (fun p => scalarType p.type) && scalarType d.type.getForallBody

private def natInstOp : Name → Name → Option BinOp
  | ``instHAdd, ``instAddNat => some .add
  | ``instHSub, ``instSubNat => some .sub
  | ``instHMul, ``instMulNat => some .mul
  | ``instHDiv, ``Nat.instDiv => some .div
  | ``instHMod, ``Nat.instMod => some .mod
  | _, _ => none

private def natFnOp : Name → Option BinOp
  | ``Nat.add => some .add
  | ``Nat.sub => some .sub
  | ``Nat.mul => some .mul
  | ``Nat.div => some .div
  | ``Nat.mod => some .mod
  | ``Nat.decLt => some .lt
  | ``instDecidableEqBool => some .eq
  | _ => none

private def isNatInst (n : Name) : Bool :=
  n == ``instAddNat || n == ``instSubNat || n == ``instMulNat || n == ``Nat.instDiv || n == ``Nat.instMod

/-- The value of a `let`, or `none` for a `let` that binds no value (an erased instance). -/
private def reifyLet (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) (fvar : FVarId) :
    LetValue → ReifyM (Option Src.Val)
  | .value (.natVal n) =>
    if n > (1 : Nat) <<< 62 then throw "a literal wider than 62 bits" else return some (.lit n)
  | .value (.strVal _) => throw "a string"
  | .erased => return none
  | .proj .. => throw "a projection"
  | .fvar f args =>
    if args.isEmpty then return some (.alias (← use f)) else throw "an application of a variable"
  | .const n _ args => do
    let allFVars := args.all fun | .fvar _ => true | _ => false
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    if args.isEmpty then
      if n == ``Nat.zero then return some (.lit 0)
      if n == ``Bool.false then return some (.boolLit false)
      if n == ``Bool.true then return some (.boolLit true)
      if isNatInst n then
        modify fun s => { s with consts := s.consts.insert fvar n }
        return none
      if n == ``instDecidableEqNat then
        modify fun s => { s with consts := s.consts.insert fvar n }
        match calls n with
        | some (wi, wa) => return some (.closure wi wa)
        | none => throw "no wrapper for instDecidableEqNat"
    if n == ``Nat.succ && allFVars then
      if let #[a] := fv then return some (.succ (← use a))
    if (n == ``instOfNatNat && allFVars) || (n == ``Decidable.decide && args.size == 2) then
      if let #[a] := fv then return some (.alias (← use a))
    if args.size == 4 && fv.size == 3 then
      -- `instHAdd ◾ inst a b` with `inst` bound to the `Nat` instance of the same operation
      if let some iname := (← get).consts[fv[0]!]? then
        if let some op := natInstOp n iname then
          return some (.bin op (← use fv[1]!) (← use fv[2]!))
        if n == ``instBEqOfDecidableEq && iname == ``instDecidableEqNat then
          return some (.bin .eq (← use fv[1]!) (← use fv[2]!))
    if args.size == 2 && allFVars then
      if let some op := natFnOp n then
        return some (.bin op (← use fv[0]!) (← use fv[1]!))
    -- A function of the module with `Nat`/`Bool` parameters and result, on all its arguments.
    match decls n, calls n with
    | some d, some (idx, arity) =>
      if !scalarSig d then throw s!"a call of {n}, which takes or returns more than Nat and Bool"
      if args.size != arity || !allFVars then throw s!"a call of {n} that is not on all its arguments"
      return some (.call idx (← fv.toList.mapM use))
    | _, _ => throw s!"{n}"

private partial def reifyCode (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) :
    Code → ReifyM Src.Code
  | .let decl k => do
    match ← reifyLet calls decls decl.fvarId decl.value with
    | some v =>
      let x ← bind decl.fvarId
      return .let_ x v (← reifyCode calls decls k)
    | none => reifyCode calls decls k
  | .cases c => do
    let x ← use c.discr
    match c.alts with
    | #[.alt c0 #[] k0, .alt c1 #[] k1] =>
      if c0 == ``Bool.false && c1 == ``Bool.true then
        let f ← reifyCode calls decls k0
        let t ← reifyCode calls decls k1
        return .casesBool x f t
      else throw "a cases that is not on Bool or Nat"
    | #[.alt c0 #[] k0, .alt c1 #[p] k1] =>
      if c0 == ``Nat.zero && c1 == ``Nat.succ then
        let z ← reifyCode calls decls k0
        let y ← bind p.fvarId
        let s ← reifyCode calls decls k1
        return .casesNat x z y s
      else throw "a cases that is not on Bool or Nat"
    | _ => throw "a cases that is not on Bool or Nat"
  | .return f => return .ret (← use f)
  | .jp .. | .jmp .. => throw "a join point"
  | .fun .. => throw "a local function"
  | .unreach .. => throw "unreachable code"

/-- A compiled declaration as a function of the fragment, or why it is not one. -/
def reifyDecl (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) (d : Decl) : Except String Src.Fun := do
  if !scalarSig d then throw "a parameter or a result that is not Nat or Bool"
  let go : ReifyM Src.Code := do
    for p in d.params do
      let _ ← bind p.fvarId
    reifyCode calls decls d.value
  let (body, _) ← go.run {}
  return { name := toString d.name, nparams := d.params.size, body }

/-- The functions the last exports took from the proved lowering: index in the dump, and the function. -/
initialize provedLog : IO.Ref (Array (Nat × Src.Fun)) ← IO.mkRef #[]

/--
The text of function `d` to write, given the text `own` that the exporter made.

For a function of the fragment it is the text of `PathBProved.compileFun`, and `own` must be the same text: a
difference is an error, since one of the two is then wrong. Any other function is written as `own`.

`LEANPATHB_PROVED=off` turns this off. `LEANPATHB_PROVED_REPORT=FILE` appends one line a function to FILE:
`proved INDEX NAME`, or `own INDEX NAME: what is outside the fragment`.
-/
def viaProved (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) (d : Decl) (own : String) :
    CoreM String := do
  if (← IO.getEnv "LEANPATHB_PROVED") == some "off" then return own
  let idx := (calls d.name).map (·.1) |>.getD 0
  let report (line : String) : CoreM Unit := do
    if let some file ← IO.getEnv "LEANPATHB_PROVED_REPORT" then
      let h ← IO.FS.Handle.mk file .append
      h.putStrLn line
  match reifyDecl calls decls d with
  | .error why =>
    report s!"own {idx} {d.name}: {why}"
    return own
  | .ok src =>
    match compileFun src with
    | none =>
      report s!"own {idx} {d.name}: not lowered by the proved function"
      return own
    | some g =>
      let text := g.text
      if text != own then
        throwError "internal error: the proved lowering and the exporter disagree on {d.name} (LEANPATHB_PROVED=off writes the exporter's text)\nproved:\n{text}\nexporter:\n{own}"
      provedLog.modify (·.push (idx, src))
      report s!"proved {idx} {d.name}"
      return text

end Proved
end LeanPathB
