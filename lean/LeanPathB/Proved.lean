/-
The link between the exporter (`LeanPathB/Export.lean`) and the proved lowering (`lean/PathBProved`, see
docs/notes/lean-pathb.md, "A proved lowering").

`reifyDecl` reads a compiled declaration (LCNF) into `PathBProved.Src.Fun` when it lies in the fragment (numbers,
constructors and their fields, `cases`, calls and partial applications), and refuses it otherwise. `viaProved` is
called by the exporter with the text it made for a function: for a function of the fragment the text that is written
is the one of `PathBProved.compileFun`, and it is an error if the exporter's own differs.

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
  /-- Binders that hold no value: an erased `let`, a `Nat` arithmetic instance. As an argument each is `-1`. -/
  erased : Std.HashSet FVarId := {}
  /-- Parameters whose type the exporter treats as a monad dictionary: a projection of one is not a field load. -/
  dicts : Std.HashSet FVarId := {}
  /-- Whether the exporter still marks the function `(unboxed)`: until it meets a constructor with fields, a
  projection, a partial application, a `cases` that reads the constructor index, or a call of an `Except` wrapper. -/
  allNat : Bool := true
  /-- The join points met so far: the number of each (the label the exporter gives it: they are numbered in the
  order they are met) and how many parameters it has. -/
  jps : Std.HashMap FVarId (Nat × Nat) := {}
  next : Nat := 0

abbrev ReifyM := StateT ReifySt (Except String)

private def bind (f : FVarId) : ReifyM Nat := do
  let s ← get
  if s.vars.contains f || s.erased.contains f then throw "a binder bound twice"
  set { s with vars := s.vars.insert f s.next, next := s.next + 1 }
  return s.next

private def use (f : FVarId) : ReifyM Nat := do
  match (← get).vars[f]? with
  | some x => return x
  | none => throw "a use of something that is no value of the fragment"

/-- An argument of a call: a variable, or `none` for an erased one (a type, a proof, an erased binder). -/
private def useArg : Arg → ReifyM (Option Nat)
  | .fvar f => do
    if (← get).erased.contains f then return none
    return some (← use f)
  | _ => return none

private def notNat : ReifyM Unit := modify fun s => { s with allNat := false }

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

/-- Other instances that are no value: the operation they stand for is picked where they are applied. -/
private def isOpInst (n : Name) : Bool :=
  n == ``String.instAppend || n == ``List.instAppend || n == ``Int.instAdd || n == ``Int.instSub ||
    n == ``Int.instMul || n == ``Int.instDiv || n == ``Int.instMod || n == ``instDecidableEqChar

/-- `instHAdd _ inst a b` and the like at an `Int` instance: the helper of the runtime. -/
private def intInstHelper : Name → Name → Option String
  | ``instHAdd, ``Int.instAdd => some "leanrt_int_add"
  | ``instHSub, ``Int.instSub => some "leanrt_int_sub"
  | ``instHMul, ``Int.instMul => some "leanrt_int_mul"
  | ``instHDiv, ``Int.instDiv => some "leanrt_int_ediv"
  | ``instHMod, ``Int.instMod => some "leanrt_int_emod"
  | _, _ => none

/-- Functions that are one helper of the runtime on all their arguments: the number of arguments, the helper, and
whether the exporter then stops marking the function `(unboxed)`. Each helper is a function of the values it is
given (numbers, strings, lists): none of them updates an argument that can still be read. -/
private def helperOf : Name → Option (Nat × String × Bool)
  | ``Int.add => some (2, "leanrt_int_add", true)
  | ``Int.sub => some (2, "leanrt_int_sub", true)
  | ``Int.mul => some (2, "leanrt_int_mul", true)
  | ``Int.neg => some (1, "leanrt_int_neg", true)
  | ``Int.toNat => some (1, "leanrt_int_tonat", true)
  | ``Int.natAbs => some (1, "leanrt_int_natabs", true)
  | ``Int.instNegInt => some (1, "leanrt_int_neg", true)
  | ``Int.decLt => some (2, "leanrt_int_lt", true)
  | ``Int.decLe => some (2, "leanrt_int_le", true)
  | ``Int.decEq => some (2, "leanrt_int_eq", true)
  | ``Int.instDecidableEq => some (2, "leanrt_int_eq", true)
  | ``Nat.decLe => some (2, "leanrt_nat_decle", false)
  | ``Nat.decEq => some (2, "leanrt_nat_deceq", false)
  | ``Nat.beq => some (2, "leanrt_nat_deceq", false)
  | ``Nat.blt => some (2, "leanrt_nat_declt", false)
  | ``instDecidableEqNat => some (2, "leanrt_nat_deceq", false)
  | ``String.decEq => some (2, "leanrt_string_eq", true)
  | ``String.decLt => some (2, "leanrt_string_lt", true)
  | ``instToStringNat => some (1, "leanrt_usize_repr", true)
  | ``instToStringInt => some (1, "leanrt_int_tostring", true)
  | _ => none

/-- A constructor: its index, the number of its fields, the number of constructors of its type and whether one of
them has fields. -/
private def ctorOf (env : Environment) (n : Name) : Option (Nat × Nat × Nat × Bool) :=
  match env.find? n with
  | some (.ctorInfo v) =>
    match env.find? v.induct with
    | some (.inductInfo iv) =>
      let fields := iv.ctors.any fun c => match env.find? c with
        | some (.ctorInfo cv) => cv.numFields > 0
        | _ => false
      some (v.cidx, v.numFields, iv.numCtors, fields)
    | _ => none
  | _ => none

/-- Constructors the exporter does not build as constructors (an `Int` is a runtime number). -/
private def specialCtor (n : Name) : Bool :=
  n == ``Int.ofNat || n == ``Int.negSucc || n == ``Nat.succ

/-- The value of a `let`, or `none` for a `let` that binds no value (an erased instance). -/
private def reifyLet (env : Environment) (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl)
    (fvar : FVarId) : LetValue → ReifyM (Option Src.LetVal)
  | .value (.natVal n) =>
    if n > (1 : Nat) <<< 62 then throw "a literal wider than 62 bits" else return some (.lit n)
  | .value (.strVal str) => do
    notNat
    return some (.str str)
  | .erased => do
    modify fun s => { s with erased := s.erased.insert fvar }
    return none
  | .proj _ i x => do
    if (← get).dicts.contains x then throw "a projection of a monad dictionary"
    notNat
    return some (.proj i (← use x))
  | .fvar f args => do
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    if fv.isEmpty then return some (.alias (← use f))
    -- `Except.pure`, `Except.error` and `Except.bind` bound without arguments and applied here.
    match (← get).consts[f]?, fv with
    | some ``Except.pure, #[a] => notNat; return some (.ctor 1 [← use a])
    | some ``Except.error, #[a] => notNat; return some (.ctor 0 [← use a])
    | some ``Except.bind, #[ma, g] =>
      match calls ``Except.bind with
      | some (wi, _) => notNat; return some (.call wi [some (← use ma), some (← use g)])
      | none => throw "no wrapper for Except.bind"
    | _, _ => throw "an application of a variable"
  | .const n _ args => do
    let allFVars := args.all fun | .fvar _ => true | _ => false
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    if args.isEmpty then
      if isNatInst n then
        modify fun s => { s with consts := s.consts.insert fvar n, erased := s.erased.insert fvar }
        return none
      if n == ``instDecidableEqNat then
        modify fun s => { s with consts := s.consts.insert fvar n }
        match calls n with
        | some (wi, wa) => return some (.closure wi wa)
        | none => throw "no wrapper for instDecidableEqNat"
    if isOpInst n && fv.isEmpty then
      modify fun s => { s with consts := s.consts.insert fvar n, erased := s.erased.insert fvar }
      return none
    if n == ``Nat.succ && allFVars then
      if let #[a] := fv then return some (.succ (← use a))
    if (n == ``instOfNatNat && allFVars) || (n == ``Decidable.decide && args.size == 2) then
      if let #[a] := fv then return some (.alias (← use a))
    -- An `Int` that is not negative is the number: `Int.ofNat a` and the literal `instOfNat a` are `a`.
    if (n == ``Int.ofNat || n == ``instOfNat) && fv.size == 1 then
      return some (.alias (← use fv[0]!))
    if specialCtor n then throw s!"{n}"
    if let some (arity, helper, boxed) := helperOf n then
      if fv.size == arity && allFVars then
        if boxed then notNat
        return some (.extern helper (← fv.toList.mapM use))
    if let some (cidx, nfields, _, _) := ctorOf env n then
      -- As the exporter: with no value among the arguments it is the index; otherwise every field must be a value.
      if fv.isEmpty then return some (.lit cidx)
      if fv.size != nfields then throw s!"{n} with erased fields"
      notNat
      return some (.ctor cidx (← fv.toList.mapM use))
    if args.size == 4 && fv.size == 3 then
      -- `instHAdd ◾ inst a b` with `inst` bound to the `Nat` instance of the same operation
      if let some iname := (← get).consts[fv[0]!]? then
        if let some op := natInstOp n iname then
          return some (.bin op (← use fv[1]!) (← use fv[2]!))
        if let some helper := intInstHelper n iname then
          notNat
          return some (.extern helper [← use fv[1]!, ← use fv[2]!])
        if n == ``instHAppendOfAppend && (iname == ``String.instAppend || iname == ``List.instAppend) then
          notNat
          let helper := if iname == ``String.instAppend then "leanrt_string_append" else "leanrt_list_append"
          return some (.extern helper [← use fv[1]!, ← use fv[2]!])
        -- A `Char` is its code point, a number.
        if n == ``instBEqOfDecidableEq && (iname == ``instDecidableEqNat || iname == ``instDecidableEqChar) then
          return some (.bin .eq (← use fv[1]!) (← use fv[2]!))
    if args.size == 2 && allFVars then
      if let some op := natFnOp n then
        return some (.bin op (← use fv[0]!) (← use fv[1]!))
    -- `Except.pure a` and `Except.error e` are the constructors `ok` (index 1) and `error` (index 0); `Except.bind` on
    -- both its arguments is a call of the exporter's wrapper, a function outside the fragment.
    if (n == ``Except.pure || n == ``Except.error || n == ``Except.bind) && fv.isEmpty then
      modify fun s => { s with consts := s.consts.insert fvar n, erased := s.erased.insert fvar }
      return none
    if n == ``Except.pure || n == ``Except.error then
      if let #[a] := fv then
        notNat
        return some (.ctor (if n == ``Except.pure then 1 else 0) [← use a])
      throw s!"{n} that is not on one value"
    if n == ``Except.bind then
      if let #[ma, f] := fv then
        match calls n with
        | some (wi, _) =>
          notNat
          return some (.call wi [some (← use ma), some (← use f)])
        | none => throw "no wrapper for Except.bind"
      throw s!"{n} that is not on two values"
    -- A function of the module: on all its arguments a call, on the first of them a closure.
    match decls n, calls n with
    | some _, some (idx, arity) =>
      if args.size > arity then throw s!"{n} on more arguments than it takes"
      let as ← args.toList.mapM useArg
      if args.size == arity then return some (.call idx as)
      notNat
      return some (.pap idx arity as)
    | _, _ => throw s!"{n}"

private partial def reifyCode (env : Environment) (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) :
    Code → ReifyM Src.Code
  | .let decl k => do
    match ← reifyLet env calls decls decl.fvarId decl.value with
    | some v =>
      let x ← bind decl.fvarId
      return .let_ x v (← reifyCode env calls decls k)
    | none => reifyCode env calls decls k
  | .cases c => do
    let x ← use c.discr
    let names := c.alts.toList.map fun | .alt n _ _ => some n | .default _ => none
    if names.any (fun | some n => n == ``Int.ofNat || n == ``Int.negSucc | none => false) then
      throw "a cases on Int"
    let isNat := names.all fun | some n => n == ``Nat.zero || n == ``Nat.succ | none => true
    let isBool := names.all fun | some n => n == ``Bool.false || n == ``Bool.true | none => true
    if isBool && !isNat then
      match c.alts with
      | #[.alt c0 #[] k0, .alt c1 #[] k1] =>
        if c0 == ``Bool.false && c1 == ``Bool.true then
          let f ← reifyCode env calls decls k0
          let t ← reifyCode env calls decls k1
          return .casesBool x f t
        else throw "a cases on Bool that is not false, true"
      | _ => throw "a cases on Bool that is not false, true"
    if isNat && !isBool then
      match c.alts with
      | #[.alt c0 #[] k0, .alt c1 #[p] k1] =>
        if c0 == ``Nat.zero && c1 == ``Nat.succ then
          let z ← reifyCode env calls decls k0
          let y ← bind p.fvarId
          let s ← reifyCode env calls decls k1
          return .casesNat x z y s
        else throw "a cases on Nat that is not zero, succ"
      | _ => throw "a cases on Nat that is not zero, succ"
    -- An inductive type: the arms in their order, then the default if there is one.
    let first ← match names.head? with
      | some (some n) => pure n
      | _ => throw "a cases without a constructor arm"
    let some (_, _, need, typeHasFields) := ctorOf env first | throw "a cases on something that is no constructor"
    let mut arms : Array (Nat × List Nat × Src.Code) := #[]
    let mut dflt : Option Src.Code := none
    for alt in c.alts do
      if dflt.isSome then throw "a cases with an arm after its default"
      match alt with
      | .alt n ps k =>
        let some (cidx, nfields, _, _) := ctorOf env n | throw "a cases on something that is no constructor"
        if ps.size != nfields then throw "an arm that does not bind every field"
        let mut ys := #[]
        for p in ps do
          ys := ys.push (← bind p.fvarId)
        arms := arms.push (cidx, ys.toList, ← reifyCode env calls decls k)
      | .default k => dflt := some (← reifyCode env calls decls k)
    let exhaustive := (List.range need).all fun i => arms.any (·.1 == i)
    let tagged := typeHasFields || arms.any (fun a => !a.2.1.isEmpty)
    if tagged then notNat
    let last ← match dflt with
      | some k =>
        -- The exporter lowers a default it then drops when the arms cover the type: left to it.
        if exhaustive then throw "a cases with a default its arms make dead"
        pure (Src.Code.altDefault k)
      | none =>
        if !exhaustive then throw "a cases that does not cover its type"
        pure Src.Code.altEnd
    return .cases x tagged (arms.foldr (fun (tag, ps, body) rest => .alt tag ps body rest) last)
  | .return f => return .ret (← use f)
  | .jp d k => do
    -- As the exporter: the label, the parameters, the code the join point is in scope of, then its body.
    let j := (← get).jps.size
    let mut ps := #[]
    for p in d.params do
      ps := ps.push (← bind p.fvarId)
    modify fun s => { s with jps := s.jps.insert d.fvarId (j, ps.size) }
    let kc ← reifyCode env calls decls k
    let body ← reifyCode env calls decls d.value
    return .jp j ps.toList body kc
  | .jmp f args => do
    let some (j, n) := (← get).jps[f]? | throw "a jump to an unknown join point"
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    if fv.size != n then throw "a jump with erased arguments"
    return .jmp j (← fv.toList.mapM use)
  | .fun .. => throw "a local function"
  | .unreach .. => throw "unreachable code"

/-- The head of a parameter type that makes the exporter read projections of the parameter as methods. -/
private def isDictType (t : Expr) : Bool :=
  let h := t.getAppFn
  h.isConstOf ``MonadExcept || h.isConstOf ``MonadExceptOf || h.isConstOf ``MonadState || h.isConstOf ``MonadStateOf ||
    h.isConstOf ``Monad || h.isConstOf ``Applicative || h.isConstOf ``Functor

/-- Is this the type of an IO action: a function that ends in an `EStateM.Result` (it takes the world)? -/
private partial def resultIsIO : Expr → Bool
  | .forallE _ _ b _ => resultIsIO b
  | t => t.getAppFn.isConstOf ``EStateM.Result

/-- A compiled declaration as a function of the fragment, or why it is not one. -/
def reifyDecl (env : Environment) (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) (d : Decl) :
    Except String Src.Fun := do
  -- The fragment is of pure functions: an IO action that is only calls of others would fit its syntax, but the
  -- exporter never marks one `(unboxed)` (the raw twin would run its calls twice).
  if resultIsIO d.type then throw "an IO action"
  let go : ReifyM Src.Code := do
    for p in d.params do
      let _ ← bind p.fvarId
      if isDictType p.type then modify fun s => { s with dicts := s.dicts.insert p.fvarId }
    reifyCode env calls decls d.value
  let (body, st) ← go.run {}
  return { name := toString d.name, nparams := d.params.size, unboxed := st.allNat, body }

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
  match reifyDecl (← getEnv) calls decls d with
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
