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
import LeanPathB.Compat
import PathBProved

namespace LeanPathB
namespace Proved

open Lean Compiler LCNF
open PathBProved

/-- What the exporter takes a parameter for, by its type (`emitFun`). -/
inductive PKind where
  | plain
  /-- `Bind.bind` of `Except ε`: applied, it is a call of the `Except.bind` wrapper. -/
  | exceptBind
  /-- `Pure.pure` of `Except ε`: applied, it is the constructor `ok`. -/
  | exceptPure
  /-- A `MonadExcept` dictionary: its field 0 is `throw`. -/
  | monadExcept
  /-- A `StateT`/`StateM` dictionary: the exporter lowers its uses in ways that are not read here. -/
  | stateT
  deriving Inhabited, BEq

/-- A binder that stands for a part of the `Except` (or `Option`) monad dictionary. None of them is a value: where
one is applied, the exporter writes what the method does. -/
inductive DictKind where
  | monad | app | functor | map | bind | pure | monadExcept | throw
  deriving Inhabited, BEq

structure ReifySt where
  /-- The variable of each binder met so far. -/
  vars : Std.HashMap FVarId Nat := {}
  /-- Binders of a constant with no arguments that is no value here (`instAddNat` and the like), or a closure
  (`instDecidableEqNat`): by its name. -/
  consts : Std.HashMap FVarId Name := {}
  /-- Binders that hold no value: an erased `let`, a `Nat` arithmetic instance. As an argument each is `-1`. -/
  erased : Std.HashSet FVarId := {}
  /-- Binders of a constant on no value at all, by its name, and parameters that every call gives the same
  instance (the exporter's `constNames`): how `instBEqOfDecidableEq` knows the instance it wraps. -/
  cnames : Std.HashMap FVarId Name := {}
  /-- Binders of an instance that is no value, by its name (the exporter's `instNames`). -/
  inames : Std.HashMap FVarId Name := {}
  /-- Binders of `instBEqOfDecidableEq inst` for a known `inst`, by its name. -/
  beqInsts : Std.HashMap FVarId Name := {}
  /-- Binders of a `Nat` instance (arithmetic, `instDecidableEqNat`): `decEq` on one is the equality of numbers. -/
  natInsts : Std.HashSet FVarId := {}
  /-- Binders of a `Nat` literal, with its value. -/
  lits : Std.HashMap FVarId Nat := {}
  /-- Binders that are a part of the `Except` monad dictionary. -/
  kinds : Std.HashMap FVarId DictKind := {}
  /-- Parameters that are a `StateT` dictionary: any use is refused. -/
  stateT : Std.HashSet FVarId := {}
  /-- Binders of `instGetElem?OfGetElemOfDecidable` (the instance behind `a[i]?` and `a[i]!`), which is no value:
  the collection it reads, `array` or `list`. -/
  getElem : Std.HashMap FVarId String := {}
  /-- Binders of a field of such an instance: the collection, and whether it is `getElem!` (else `getElem?`). -/
  getElemFns : Std.HashMap FVarId (String × Bool) := {}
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
  if (← get).stateT.contains f then throw "a StateT dictionary"
  match (← get).vars[f]? with
  | some x => return x
  | none => throw "a use of something that is no value of the fragment"

/-- An argument of a call: a variable, or `none` for an erased one (a type, a proof, an erased binder). -/
private def useArg : Arg → ReifyM (Option Nat)
  | .fvar f => do
    if (← get).stateT.contains f then throw "a StateT dictionary"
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

private def natOpName : Name → Option String
  | ``instAddNat => some "add"
  | ``instSubNat => some "sub"
  | ``instMulNat => some "mul"
  | ``Nat.instDiv => some "div"
  | ``Nat.instMod => some "mod"
  | _ => none

private def intOpHelper : Name → Option String
  | ``Int.instAdd => some "leanrt_int_add"
  | ``Int.instSub => some "leanrt_int_sub"
  | ``Int.instMul => some "leanrt_int_mul"
  | ``Int.instDiv => some "leanrt_int_ediv"
  | ``Int.instMod => some "leanrt_int_emod"
  | _ => none

/-- More instances that are no value (the exporter's `isErasedInstance`, the part of it that is read here). -/
private def isErasedInst (n : Name) : Bool :=
  n == ``instNatCastInt || n == ``instNatPowNat || n == ``Int.instNatPow || n == ``Option.instOrElse ||
    n == ``Nat.instShiftLeft || n == ``Nat.instShiftRight || n == ``Nat.instAndOp || n == ``Nat.instOrOp ||
    n == ``Nat.instXorOp

/-- The wrappers of the exporter that decide an equality or a bounded quantifier: called on all their arguments. -/
private def isDecWrapper (n : Name) : Bool :=
  n == ``Option.instDecidableEq || n == ``Nat.decidableBallLT || n == ``Nat.decidableExistsLT ||
    n == ``Nat.decidableBallLE || n == ``Nat.decidableExistsLE || n == ``Nat.decidableForallFin ||
    n == ``instDecidableEqProd || n == ``instDecidableEqList

/-- Other instances that are no value: the operation they stand for is picked where they are applied. -/
private def isOpInst (n : Name) : Bool :=
  n == ``instAppendString || n == ``List.instAppend || n == ``Int.instAdd || n == ``Int.instSub ||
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
  | ``String.decidableLT => some (2, "leanrt_string_lt", true)
  | ``instToStringNat => some (1, "leanrt_usize_repr", true)
  | ``instToStringInt => some (1, "leanrt_int_tostring", true)
  | ``instToStringChar => some (1, "leanrt_char_tostring", true)
  | ``String.toNat? => some (1, "leanrt_string_tonat", true)
  | ``String.toInt? => some (1, "leanrt_string_toint", true)
  | ``String.Internal.drop => some (2, "leanrt_string_drop", true)
  | ``String.length => some (1, "leanrt_string_length", false)
  | ``String.utf8ByteSize => some (1, "leanrt_string_bytesize", false)
  | ``String.toList => some (1, "leanrt_string_data", true)
  | ``String.Pos.Raw.atEnd => some (2, "leanrt_string_atend", false)
  | ``String.Pos.Raw.get => some (2, "leanrt_string_get", false)
  | ``String.Pos.Raw.next => some (2, "leanrt_string_next", false)
  | ``String.Pos.Raw.prev => some (2, "leanrt_string_prev", false)
  | ``String.Pos.Raw.extract => some (3, "leanrt_string_extract", true)
  | ``String.intercalate => some (2, "leanrt_string_intercalate", true)
  | ``USize.repr => some (1, "leanrt_usize_repr", true)
  | ``Nat.gcd => some (2, "leanrt_nat_gcd", true)
  | _ => none

/-- Functions with erased arguments (a type, a proof) that are one helper of the runtime on their values: the
number of values, the helper, the order it takes them in, and whether the exporter then stops marking the function
`(unboxed)`. The array helpers are functions of values in the model (`Val.arr`, the elements): the runtime updates
an array nothing else holds in place, and that this is never seen is trusted (the note, "What the meaning leaves
out"). `String.push` is the same for a string. -/
private def valueHelperOf : Name → Option (Nat × String × List Nat × Bool)
  | ``Array.mkEmpty => some (1, "leanrt_array_mk_empty", [0], true)
  | ``Array.replicate => some (2, "leanrt_array_mk", [0, 1], true)
  | ``Array.push => some (2, "leanrt_array_push", [0, 1], true)
  | ``Array.get!Internal => some (3, "leanrt_array_get_bang", [1, 2, 0], true)
  | ``Array.pop => some (1, "leanrt_array_pop", [0], true)
  | ``Array.size => some (1, "leanrt_array_size", [0], false)
  | ``Array.getInternal => some (2, "leanrt_array_get", [0, 1], true)
  | ``Array.getD => some (3, "leanrt_array_getd", [0, 1, 2], true)
  | ``Array.set => some (3, "leanrt_array_set", [0, 1, 2], true)
  | ``Array.set! => some (3, "leanrt_array_set", [0, 1, 2], true)
  | ``Array.swap => some (3, "leanrt_array_swap", [0, 1, 2], true)
  | ``Array.toList => some (1, "leanrt_array_tolist", [0], true)
  | ``String.push => some (2, "leanrt_string_push", [0, 1], true)
  | ``UInt8.ofNat | ``UInt8.instOfNat => some (1, "leanrt_u8_ofnat", [0], true)
  | ``UInt16.ofNat | ``UInt16.instOfNat => some (1, "leanrt_u16_ofnat", [0], true)
  | ``UInt32.ofNat | ``UInt32.instOfNat => some (1, "leanrt_u32_ofnat", [0], true)
  | _ => none

/-- The comparisons of `UIntN`, numbers below 2^N: `lt`, `eq`, or the helper for `≤`. -/
private def uintCmp : Name → Option (Option BinOp)
  | ``UInt8.decLt | ``UInt16.decLt | ``UInt32.decLt => some (some .lt)
  | ``UInt8.decLe | ``UInt16.decLe | ``UInt32.decLe => some none
  | ``instDecidableEqUInt8 | ``instDecidableEqUInt16 | ``instDecidableEqUInt32
  | ``UInt8.decEq | ``UInt16.decEq | ``UInt32.decEq => some (some .eq)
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

/-- A number literal (a `Nat`, or a `UIntN`, which is its number): refused beyond 62 bits. -/
private def litNat (fvar : FVarId) (n : Nat) : ReifyM (Option Src.LetVal) := do
  if n > (1 : Nat) <<< 62 then throw "a literal wider than 62 bits"
  modify fun s => { s with lits := s.lits.insert fvar n }
  return some (.lit n)

/-- The value of a `let`, or `none` for a `let` that binds no value (an erased instance). -/
private def reifyLet (env : Environment) (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl)
    (fvar : FVarId) : LetValue → ReifyM (Option Src.LetVal)
  | .lit (.nat n) => litNat fvar n
  | .lit (.str str) => do
    notNat
    return some (.str str)
  | .lit (.uint8 v) => litNat fvar v.toNat
  | .lit (.uint16 v) => litNat fvar v.toNat
  | .lit (.uint32 v) => litNat fvar v.toNat
  | .lit (.uint64 v) => litNat fvar v.toNat
  | .lit (.usize v) => litNat fvar v.toNat
  | .erased => do
    modify fun s => { s with erased := s.erased.insert fvar }
    return none
  | .proj _ i x => do
    let st ← get
    if st.stateT.contains x then throw "a StateT dictionary"
    -- A field of the `Except` dictionary is no value: it is remembered for where it is applied.
    let dict (k : DictKind) : ReifyM (Option Src.LetVal) := do
      modify fun s => { s with kinds := s.kinds.insert fvar k, erased := s.erased.insert fvar }
      return none
    if let some kind := st.getElem[x]? then
      if i != 1 && i != 2 then throw "a field of the a[i]! instance other than getElem? and getElem!"
      modify fun s => { s with getElemFns := s.getElemFns.insert fvar (kind, i == 2), erased := s.erased.insert fvar }
      return none
    match st.kinds[x]?, i with
    | some .monadExcept, 0 => dict .throw
    | some .monadExcept, _ => throw "a field of MonadExcept other than throw"
    | some .monad, 0 => dict .app
    | some .monad, 1 => dict .bind
    | some .monad, _ => throw "a field of the Except monad other than bind"
    | some .app, 0 => dict .functor
    | some .app, 1 => dict .pure
    | some .app, _ => throw "a field of the Except applicative other than pure"
    | some .functor, 0 => dict .map
    | some .functor, _ => throw "a field of the Except functor other than map"
    | _, _ =>
      notNat
      return some (.proj i (← use x))
  | .fvar f args => do
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    let st ← get
    -- `a[i]?` and `a[i]!` through the instance: the helper of the runtime on the collection and the index (and,
    -- for `a[i]!`, the default).
    if let some (kind, bang) := st.getElemFns[f]? then
      match bang, fv with
      | false, #[a, i] => notNat; return some (.extern s!"leanrt_{kind}_get_opt" [← use a, ← use i])
      | true, #[inh, a, i] => notNat; return some (.extern s!"leanrt_{kind}_get_bang" [← use a, ← use i, ← use inh])
      | _, _ => throw "a[i]? or a[i]! on an unexpected number of values"
    if fv.isEmpty then return some (.alias (← use f))
    if st.stateT.contains f then throw "a StateT dictionary"
    let wrapper (w : Name) (as : List FVarId) : ReifyM (Option Src.LetVal) := do
      match calls w with
      | some (wi, _) => notNat; return some (.call wi (← as.mapM fun a => some <$> use a))
      | none => throw s!"no wrapper for {w}"
    -- A method of the `Except` dictionary applied here: `throw e` and `pure a` are the constructors `error`
    -- (index 0) and `ok` (index 1), `bind` and `map` are calls of the exporter's wrappers.
    match st.kinds[f]?, fv with
    | some .throw, #[e] => notNat; return some (.ctor 0 [← use e])
    | some .throw, _ => throw "throw that is not on one value"
    | some .map, #[g, ma] => wrapper ``Except.map [g, ma]
    | some .map, _ => throw "Except.map that is not on two values"
    | some .bind, #[ma, g] => wrapper ``Except.bind [ma, g]
    | some .bind, _ => throw "Except.bind that is not on two values"
    | some .pure, #[a] => notNat; return some (.ctor 1 [← use a])
    | some .pure, _ => throw "pure that is not on one value"
    | _, _ =>
      -- A closure that is called, on every argument position (an erased one is `-1`).
      let as ← args.toList.mapM fun
        | .fvar x => some <$> use x
        | _ => pure none
      let fx ← use f
      notNat
      return some (.apply fx as)
  | .const n _ args => do
    let allFVars := args.all fun | .fvar _ => true | _ => false
    let fv := args.filterMap fun | .fvar f => some f | _ => none
    if fv.isEmpty then modify fun s => { s with cnames := s.cnames.insert fvar n }
    let st ← get
    let erase : ReifyM (Option Src.LetVal) := do
      modify fun s => { s with erased := s.erased.insert fvar }
      return none
    let dict (k : DictKind) : ReifyM (Option Src.LetVal) := do
      modify fun s => { s with kinds := s.kinds.insert fvar k, erased := s.erased.insert fvar }
      return none
    let alias (a : FVarId) : ReifyM (Option Src.LetVal) := do return some (.alias (← use a))
    /- A closure of a wrapper of the exporter, with nothing captured. -/
    let closureOf (w : Name) : ReifyM (Option Src.LetVal) := do
      match calls w with
      | some (wi, wa) => notNat; return some (.closure wi wa)
      | none => throw s!"no wrapper for {w}"
    let wrapper (w : Name) (as : List FVarId) : ReifyM (Option Src.LetVal) := do
      match calls w with
      | some (wi, _) => notNat; return some (.call wi (← as.mapM fun a => some <$> use a))
      | none => throw s!"no wrapper for {w}"
    let extern (helper : String) (boxed : Bool) (as : List FVarId) : ReifyM (Option Src.LetVal) := do
      if boxed then notNat
      return some (.extern helper (← as.mapM use))
    if args.isEmpty then
      if isNatInst n then
        modify fun s => { s with
          consts := s.consts.insert fvar n, erased := s.erased.insert fvar, inames := s.inames.insert fvar n,
          natInsts := s.natInsts.insert fvar }
        return none
      if n == ``instDecidableEqNat then
        modify fun s => { s with consts := s.consts.insert fvar n, natInsts := s.natInsts.insert fvar }
        match calls n with
        | some (wi, wa) => return some (.closure wi wa)
        | none => throw "no wrapper for instDecidableEqNat"
    if isOpInst n && fv.isEmpty then
      modify fun s => { s with
        consts := s.consts.insert fvar n, erased := s.erased.insert fvar, inames := s.inames.insert fvar n }
      return none
    if isErasedInst n && fv.isEmpty then
      modify fun s => { s with
        consts := s.consts.insert fvar n, erased := s.erased.insert fvar, inames := s.inames.insert fvar n }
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
    -- `String.Internal.isPrefixOf p s` (what `String.startsWith s p` was): the helper takes the string first.
    if n == ``String.Internal.isPrefixOf && allFVars then
      if let #[p, s] := fv then return some (.extern "leanrt_string_startswith" [← use s, ← use p])
    if let some (arity, helper, order, boxed) := valueHelperOf n then
      if fv.size != arity then throw s!"{n} that is not on {arity} values"
      if boxed then notNat
      return some (.extern helper (← order.mapM fun i => use fv[i]!))
    if let some cmp := uintCmp n then
      if let #[a, b] := fv then
        notNat
        match cmp with
        | some op => return some (.bin op (← use a) (← use b))
        | none => return some (.extern "leanrt_nat_decle" [← use a, ← use b])
      throw s!"{n} that is not on two values"
    if n == ``USize.ofNatLT || n == ``UInt8.ofNatLT || n == ``UInt16.ofNatLT || n == ``UInt32.ofNatLT then
      if fv.size == 1 || fv.size == 2 then return some (.alias (← use fv[0]!))
      throw s!"{n} that is not on one value"
    if (n == ``instDecidableEqChar || n == ``Char.instDecidableLt) && fv.size == 2 then
      return some (.bin (if n == ``instDecidableEqChar then .eq else .lt) (← use fv[0]!) (← use fv[1]!))
    if let some (cidx, nfields, _, _) := ctorOf env n then
      -- As the exporter: with no value among the arguments it is the index; otherwise every field must be a value.
      if fv.isEmpty then return some (.lit cidx)
      if fv.size != nfields then throw s!"{n} with erased fields"
      notNat
      return some (.ctor cidx (← fv.toList.mapM use))
    -- `==` through `instBEqOfDecidableEq`. On both operands: the comparison of the instance when the instance is
    -- known here (numbers, `Bool`, `Char` and `String.Pos` are numbers; a `String` and an `Int` have a helper), and
    -- otherwise the instance, a value, on the two (`leanrt_beq_via`). On the instance alone it is the `BEq`
    -- dictionary: a closure of the comparison for a known instance, the instance itself for any other.
    if n == ``instBEqOfDecidableEq then
      let isNum (k : Name) : Bool :=
        k == ``instDecidableEqNat || k == ``instDecidableEqBool || k == ``instDecidableEqChar
      match fv with
      | #[inst] =>
        match st.cnames[inst]? with
        | some kind =>
          modify fun s => { s with beqInsts := s.beqInsts.insert fvar kind }
          if isNum kind || kind == ``instDecidableEqRaw then return ← closureOf ``instDecidableEqNat
          if kind == ``instDecidableEqString then return ← closureOf ``instDecidableEqString
          if kind == ``Int.instDecidableEq then return ← closureOf ``Int.instDecidableEq
          return ← erase
        | none => return ← alias inst
      | #[inst, a, b] =>
        let kind := st.cnames[inst]?
        if kind == some ``instDecidableEqString then return ← extern "leanrt_string_eq" true [a, b]
        if kind == some ``Int.instDecidableEq then return ← extern "leanrt_int_eq" true [a, b]
        if kind == some ``instDecidableEqRaw then return ← extern "leanrt_nat_deceq" false [a, b]
        if (kind.map isNum).getD false then return some (.bin .eq (← use a) (← use b))
        let xa ← use a
        let xb ← use b
        let xi ← use inst
        notNat
        return some (.beqVia xi xa xb)
      | _ => throw "instBEqOfDecidableEq that is not on an instance, or on one and two values"
    -- `a == b` through a `BEq` dictionary: as above when the dictionary was made here from a known instance,
    -- otherwise the dictionary, a value, on the two. `a != b` is 1 minus that.
    if n == ``BEq.beq || n == ``bne then
      match fv with
      | #[inst, a, b] =>
        let eq : Src.LetVal ← match st.beqInsts[inst]? with
          | some ``instDecidableEqString => notNat; pure (.extern "leanrt_string_eq" [← use a, ← use b])
          | some ``Int.instDecidableEq => notNat; pure (.extern "leanrt_int_eq" [← use a, ← use b])
          | some ``instDecidableEqRaw => pure (.extern "leanrt_nat_deceq" [← use a, ← use b])
          | some ``instDecidableEqNat | some ``instDecidableEqBool | some ``instDecidableEqChar =>
            pure (.bin .eq (← use a) (← use b))
          | _ =>
            if st.inames[inst]? == some ``instBEqFloat then throw "== on Float"
            let xa ← use a
            let xb ← use b
            let xi ← use inst
            notNat
            pure (.beqVia xi xa xb)
        return some (if n == ``bne then .neg eq else eq)
      | _ => throw s!"{n} that is not on a dictionary and two values"
    -- `¬p` is decided by its instance being 0.
    if n == ``instDecidableNot then
      if let #[a] := fv then
        notNat
        return some (.isZero (← use a))
      throw "instDecidableNot that is not on one value"
    -- The instance behind `a[i]?` and `a[i]!`: no value; what it reads is known by the `GetElem` instance it wraps.
    if n == ``instGetElem?OfGetElemOfDecidable then
      let kind? := fv.findSome? fun a => match st.cnames[a]? with
        | some ``Array.instGetElemNatLtSize => some "array"
        | some ``List.instGetElemNatLtLength => some "list"
        | _ => none
      match kind? with
      | some kind =>
        modify fun s => { s with getElem := s.getElem.insert fvar kind, erased := s.erased.insert fvar }
        return none
      | none => throw "a[i]? or a[i]! of a collection other than Array and List"
    -- The bit operations on `Nat`: a helper of the runtime on the two numbers.
    if n == ``instHShiftLeftOfShiftLeft || n == ``instHShiftRightOfShiftRight || n == ``instHAndOfAndOp ||
        n == ``instHOrOfOrOp || n == ``instHXorOfXorOp then
      if let #[inst, a, b] := fv then
        let helper? := match n, st.inames[inst]? with
          | ``instHShiftLeftOfShiftLeft, some ``Nat.instShiftLeft => some "leanrt_nat_shl"
          | ``instHShiftRightOfShiftRight, some ``Nat.instShiftRight => some "leanrt_nat_shr"
          | ``instHAndOfAndOp, some ``Nat.instAndOp => some "leanrt_nat_land"
          | ``instHOrOfOrOp, some ``Nat.instOrOp => some "leanrt_nat_lor"
          | ``instHXorOfXorOp, some ``Nat.instXorOp => some "leanrt_nat_xor"
          | _, _ => none
        if let some helper := helper? then return ← extern helper true [a, b]
      throw s!"{n} at an instance other than Nat's"
    -- `a <|> b` on `Option`: a call of the exporter's wrapper on the two.
    if n == ``instHOrElseOfOrElse then
      if let #[inst, a, th] := fv then
        if st.inames[inst]? == some ``Option.instOrElse then return ← wrapper ``instHOrElseOfOrElse [a, th]
      throw "instHOrElseOfOrElse at an instance other than Option's"
    if n == ``Unit.unit then
      notNat
      return some .unit
    -- Instances and functions kept as values: a closure of the exporter's wrapper.
    if fv.isEmpty && (n == ``Int.instDecidableEq || n == ``instDecidableEqBool || n == ``instToStringString ||
        n == ``instToStringNat || n == ``instToStringInt || n == ``instToStringChar) then
      return ← closureOf n
    -- Identities: a `String` is its own `toString`, a `Char` and a `UIntN` are their number, a quotient its value.
    if n == ``instToStringString || n == ``Quot.mk || n == ``Quot.lcInv ||
        n == ``Char.ofNatAux || n == ``Char.toNat || n == ``UInt8.toNat || n == ``UInt16.toNat ||
        n == ``UInt32.toNat then
      if let #[a] := fv then return ← alias a
      throw s!"{n} that is not on one value"
    if n == ``inferInstance || n == ``List.instMembership then return ← erase
    -- `Char.ofNat n`: of a literal the code point, or 0 for one that is none; of anything else the runtime's check.
    if n == ``Char.ofNat then
      if let #[a] := fv then
        match st.lits[a]? with
        | some v =>
          let valid := v < 0xd800 || (0xdfff < v && v < 0x110000)
          return some (.lit (if valid then v else 0))
        | none => return ← extern "leanrt_char_of_nat" true [a]
      throw "Char.ofNat that is not on one value"
    -- `(n : Int)` for a `Nat`: the number.
    if n == ``Nat.cast then
      if let #[inst, a] := fv then
        if st.inames[inst]? == some ``instNatCastInt then return ← alias a
      throw "Nat.cast at an instance other than Int"
    if n == ``instPowNat then
      if let #[inst] := fv then
        if let some iname := st.inames[inst]? then
          modify fun s => { s with inames := s.inames.insert fvar iname, erased := s.erased.insert fvar }
          return none
      throw "instPowNat at an unknown instance"
    if n == ``instHPow then
      if let #[inst, a, b] := fv then
        match st.inames[inst]? with
        | some ``instNatPowNat => return ← extern "leanrt_nat_pow" true [a, b]
        | some ``Int.instNatPow => return ← extern "leanrt_int_pow" true [a, b]
        | _ => pure ()
      throw "instHPow at an unknown instance"
    if n == ``decEq then
      if let #[inst, a, b] := fv then
        if st.natInsts.contains inst then return ← extern "leanrt_nat_deceq" false [a, b]
      throw "decEq at an instance other than Nat"
    -- The `Except` (or `Option`) monad dictionary and its parts: no values, remembered for their uses.
    if n == ``Except.instMonad || n == ``instMonadOption || n == ``instAlternativeOption then return ← dict .monad
    if n == Name.mkSimple "__except_applicative" then return ← dict .app
    if n == Name.mkSimple "__except_functor" then return ← dict .functor
    if n == ``instMonadExceptOfExcept || n == ``instMonadExceptOfMonadExceptOf then return ← dict .monadExcept
    if n == ``Except.map then
      if fv.isEmpty then return ← dict .map
      if let #[g, ma] := fv then return ← wrapper ``Except.map [g, ma]
      throw "Except.map that is not on two values"
    -- Loops over a list that the exporter has a wrapper for.
    if n == ``List.foldl then
      if let #[g, init, xs] := fv then return ← wrapper ``List.foldl [g, init, xs]
      throw "List.foldl that is not on three values"
    if n == ``List.mapM then
      if let #[m, g, xs] := fv then
        if st.kinds[m]? == some .monad then return ← wrapper ``List.mapM [g, xs]
      throw "List.mapM outside Except"
    if isDecWrapper n then
      match calls n with
      | some (_, wa) =>
        if fv.size != wa then throw s!"{n} that is not on all its arguments"
        return ← wrapper n fv.toList
      | none => throw s!"no wrapper for {n}"
    if n == ``instBEqOption || n == ``List.instBEq then
      let w := if n == ``instBEqOption then ``Option.instDecidableEq else ``instDecidableEqList
      match calls w, fv with
      | some (wi, wa), #[inst] => notNat; return some (.pap wi wa [some (← use inst)])
      | some _, #[inst, a, b] => return ← wrapper w [inst, a, b]
      | _, _ => throw s!"{n} that is not on an instance, or on one and two values"
    -- `instHAdd inst` and the like alone: the operation as a closure of the exporter's wrapper.
    if n == ``instHAdd || n == ``instHSub || n == ``instHMul || n == ``instHDiv || n == ``instHMod then
      if let #[inst] := fv then
        let some iname := st.consts[inst]? | throw s!"{n} at an unknown instance"
        let some helper := ((natOpName iname).map fun op => s!"leanrt_nat_{op}_w") <|> intOpHelper iname
          | throw s!"{n} at an unknown instance"
        match calls (Name.mkSimple s!"__wrap_{helper}") with
        | some (wi, wa) =>
          if (natOpName iname).isNone then notNat
          return some (.pap wi wa [])
        | none => throw s!"no wrapper for {helper}"
    if args.size == 4 && fv.size == 3 then
      -- `instHAdd ◾ inst a b` with `inst` bound to the `Nat` instance of the same operation
      if let some iname := (← get).consts[fv[0]!]? then
        if let some op := natInstOp n iname then
          return some (.bin op (← use fv[1]!) (← use fv[2]!))
        if let some helper := intInstHelper n iname then
          notNat
          return some (.extern helper [← use fv[1]!, ← use fv[2]!])
        if n == ``instHAppendOfAppend && (iname == ``instAppendString || iname == ``List.instAppend) then
          notNat
          let helper := if iname == ``instAppendString then "leanrt_string_append" else "leanrt_list_append"
          return some (.extern helper [← use fv[1]!, ← use fv[2]!])
    -- `a ++ b` at any other instance that is a value: `Append` has one field, so the instance is its function.
    if n == ``instHAppendOfAppend then
      match args.toList with
      | [.erased, .fvar inst, .fvar a, .fvar b] =>
        if !st.erased.contains inst then
          let xa ← use a
          let xb ← use b
          let xi ← use inst
          notNat
          return some (.apply xi [some xa, some xb])
      | _ => pure ()
      throw "++ at an instance that is no value"
    if args.size == 2 && allFVars then
      if let some op := natFnOp n then
        return some (.bin op (← use fv[0]!) (← use fv[1]!))
    -- `Except.pure a` and `Except.error e` are the constructors `ok` (index 1) and `error` (index 0); `Except.bind` on
    -- both its arguments is a call of the exporter's wrapper, a function outside the fragment.
    if (n == ``Except.pure || n == ``Except.error || n == ``Except.bind) && fv.isEmpty then
      return ← dict (if n == ``Except.pure then .pure else if n == ``Except.error then .throw else .bind)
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
    -- `a - b` on `String.Pos`, a number: the exporter writes the subtraction. (`p + c` it writes as two
    -- operations, which is left to it.)
    if (n == ``String.Pos.Raw.unoffsetBy || n == ``String.instHAddRawChar) && args.size == 2 && fv.size == 2 &&
        !st.erased.contains fv[0]! && !st.erased.contains fv[1]! then
      if n == ``String.Pos.Raw.unoffsetBy then return some (.bin .sub (← use fv[0]!) (← use fv[1]!))
      if let some (_, 1) := calls ``Char.utf8Size then throw "instHAddPosChar on a position and a character"
    -- A function of the module: on all its arguments a call, on the first of them a closure, on more than it
    -- takes the closure of it applied to the rest.
    match decls n, calls n with
    | some _, some (idx, arity) =>
      let as ← args.toList.mapM useArg
      if args.size > arity then
        notNat
        return some (.over idx arity (as.take arity) (as.drop arity))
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
      -- The two arms in either order; a `default` arm stands for the constructor that is not named.
      let arm (ctor : Name) : Option Code := Id.run do
        let mut dflt : Option Code := none
        for a in c.alts do
          match a with
          | .alt n #[] k => if n == ctor then return some k
          | .default k => dflt := some k
          | _ => pure ()
        return dflt
      match decide (c.alts.size ≤ 2), arm ``Bool.false, arm ``Bool.true with
      | true, some k0, some k1 =>
        let f ← reifyCode env calls decls k0
        let t ← reifyCode env calls decls k1
        return .casesBool x f t
      | _, _, _ => throw "a cases on Bool that is not false, true"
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

/-- Is this the type of an IO action: a function that ends in an `EStateM.Result` (it takes the world)? -/
private partial def resultIsIO : Expr → Bool
  | .forallE _ _ b _ => resultIsIO b
  | t => t.getAppFn.isConstOf ``EStateM.Result

/-- A compiled declaration as a function of the fragment, or why it is not one. `known i` is the instance every call
gives parameter `i`, when there is one such (the exporter's `instParams`); `pkinds` is what the exporter takes each
parameter for by its type. -/
def reifyDecl (env : Environment) (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl)
    (known : Nat → Option Name) (pkinds : Array PKind) (d : Decl) : Except String Src.Fun := do
  -- The fragment is of pure functions: an IO action that is only calls of others would fit its syntax, but the
  -- exporter never marks one `(unboxed)` (the raw twin would run its calls twice).
  if resultIsIO d.type then throw "an IO action"
  let go : ReifyM Src.Code := do
    for h : i in [0:d.params.size] do
      let p := d.params[i]
      let _ ← bind p.fvarId
      if let some n := known i then
        modify fun s => { s with
          consts := s.consts.insert p.fvarId n, inames := s.inames.insert p.fvarId n,
          cnames := s.cnames.insert p.fvarId n,
          natInsts := if isNatInst n then s.natInsts.insert p.fvarId else s.natInsts }
      match pkinds[i]?.getD .plain with
      | .plain => pure ()
      | .exceptBind => modify fun s => { s with kinds := s.kinds.insert p.fvarId .bind }
      | .exceptPure => modify fun s => { s with kinds := s.kinds.insert p.fvarId .pure }
      | .monadExcept => modify fun s => { s with kinds := s.kinds.insert p.fvarId .monadExcept }
      | .stateT => modify fun s => { s with stateT := s.stateT.insert p.fvarId }
    reifyCode env calls decls d.code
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
def viaProved (calls : Name → Option (Nat × Nat)) (decls : Name → Option Decl) (known : Nat → Option Name)
    (pkinds : Array PKind) (d : Decl) (own : String) : CoreM String := do
  if (← IO.getEnv "LEANPATHB_PROVED") == some "off" then return own
  let idx := (calls d.name).map (·.1) |>.getD 0
  let report (line : String) : CoreM Unit := do
    if let some file ← IO.getEnv "LEANPATHB_PROVED_REPORT" then
      let h ← IO.FS.Handle.mk file .append
      h.putStrLn line
  match reifyDecl (← getEnv) calls decls known pkinds d with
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
