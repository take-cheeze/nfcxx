/-
Lean LCNF exporter to the Path-B dump S-expr (see docs/notes/lean-pathb.md and
`tools/lean/lean_lower.hpp` for the dump contract).

Usage (in any package that can see the target declarations):

  import LeanPathB
  open LeanPathB in
  run_cmd exportLeanPathB #[`MyModule.myFun] "out.lcnf"

`exportLeanPathB` runs `Lean.Compiler.LCNF.compile` on the names plus every
auxiliary they reference (worklist), walks post-pass `Code`, and writes one
`(lcnf TOOLCHAIN)` header plus one `(fun ...)` form per declaration. Anything
outside the lowered subset throws `refused: <reason>`.

Lowering map (first verified against `ppDecl'` on 4.14.0; `lean/` is on 4.37.1):
- `LitValue.natVal v` (small) as the value of a `let` is `(const SLOT v)`; a
  bigger literal is refused (bignum consts).
- `instOfNatNat [n]` is an alias (same slot, OfNat is identity at runtime).
- `instHAdd [_, instAddNat, a, b]` and friends map to `add`/`sub`/`mul`/`div`/`mod`, picked by the
  instance constant (any other instance refuses); `Nat.decLt [a, b]` to `lt`;
  `instBEqOfDecidableEq`/`instDecidableEqBool` to `eq`.
- `String.Pos`: `instHSubPos [a, b]` is `sub` and `instHAddPosChar [p, c]` is `add` of `Char.utf8Size c` (a
  position is its `byteIdx`); unapplied, either is compiled like any other definition.
- Int: `instHAdd [_, Int.instAdd, a, b]` (also sub/mul), `Int.neg`/`Int.instNegInt`, `Int.decLt`,
  `Int.decEq`/`Int.instDecidableEq` become runtime helpers (`leanrt_int_*`); `Int.ofNat n` and
  `instOfNat n` (literals) are the Nat word; `Int.negSucc` and `cases` on Int refuse; `Int` div/mod refuse.
- `Decidable.decide p inst` is an alias of the instance (a Decidable is its Bool word).
- `String.decEq`/`String.decLt` are the runtime's byte compares; Char `=`/`<` are `eq`/`lt`.
- `Nat.succ [x]` is `x + 1`, `Nat.pred [x]` is `x - 1` (saturating, like Nat),
  `Nat.ble [a, b]` is `a - b == 0`; each synthesizes fresh slots.
- `Bool.true`/`Bool.false` (no args) are `(const SLOT 1/0)`;
  `Unit.unit`/`PUnit.unit` are `(const SLOT 0 unit)`;
  `Nat.zero` is `(const SLOT 0)`.
- Instance markers with no value args are skipped (consumed structurally, never
  read; a read is refused).
- A saturated application of a declaration in the unit is `(call DST F ARGS...)`
  (type/erased args are skipped; partial application is refused as pap).
- `cases` on `Nat` (`Nat.zero`/`Nat.succ p`) is `(switch D (case 0 ZERO) (default
  (sub P D 1) SUCC...))`; on `Bool` (`Bool.false`/`Bool.true`) it is
  `(switch D (case 0 F) (case 1 T))`.
- `.jp f params body` in `k` is `(label L)` with param slots; `.jmp f args` copies
  the value args into those slots and `(goto L)`.
- `.return f` is `(return SLOT)`.
- A local `.fun` (closure) is refused, as is `.proj`, `.unreach`, `strVal`, an
  unknown constant, an extern/noncomputable reference, and a use of an
  erased/skipped value.
- A function is `(unboxed)` when every value is a small Nat literal, a Nat op,
  a Nat/Bool case, or a call: the lowering emits the `leanf_K_ub` twin, and the
  box is only a fallback, so usage-based inference is sound by construction.
-/
import LeanPathB.Compat
import Lean.Compiler.CSimpAttr
import Lean.CoreM
import Lean.Elab.Command
import LeanPathB.Proved

namespace LeanPathB

open Lean Compiler LCNF Elab Command

/-- The toolchain this exporter was built with (must match `lean/lean-toolchain`). -/
def leanPathBToolchain : String := "leanprover--lean4---v4.37.1"

/-- A refused LCNF construct: reported as `refused: <reason>`. -/
inductive LeanPathBRefusal where
  | externDecl : String → LeanPathBRefusal
  | ioOutsideAllowlist : String → LeanPathBRefusal
  | quotOrSorry : LeanPathBRefusal
  | leftoverPoly : String → LeanPathBRefusal
  | unstructurizable : String → LeanPathBRefusal
  deriving Repr

/-- The v0 dump header that `tools/lean/lean_lower` accepts. -/
def leanPathBDumpHeader : String := s!"(lcnf {leanPathBToolchain}\n"

namespace Export

/-- Per-function lowering state. -/
structure FunSt where
  slots : Std.HashMap FVarId Nat := {}
  /-- FVars bound to a Nat literal, with its value (`Char.ofNat` of a literal folds to a constant). -/
  natLits : Std.HashMap FVarId Nat := {}
  erased : Std.HashSet FVarId := {}
  /-- jp fvar to (label id, param slots in order). -/
  jps : Std.HashMap FVarId (Nat × Array Nat) := {}
  /-- FVars known to hold the `String.append` or `List.append` instance (for `++` dispatch). -/
  strAppends : Std.HashSet FVarId := {}
  listAppends : Std.HashSet FVarId := {}
  /-- FVars holding a Nat arithmetic instance (`instAddNat` and friends): only these may feed `instHAdd`-style ops. -/
  natInsts : Std.HashSet FVarId := {}
  /-- FVars holding `Fin.instAdd`/`Fin.instMul` (the bound fvar, and the op): `a op b` is `(a op b) % bound`. -/
  finOps : Std.HashMap FVarId (FVarId × String) := {}
  /-- FVars bound to a constant with no value args, mapped to its name: how `instBEqOfDecidableEq` learns
  which `DecidableEq` instance it wraps (String needs a byte compare; the others compare small scalars). -/
  constNames : Std.HashMap FVarId Name := {}
  /-- FVars holding `instBEqOfDecidableEq inst` (1-arg BEq dictionary), mapped to the underlying `DecidableEq` name. -/
  beqInsts : Std.HashMap FVarId Name := {}
  /-- FVars holding `instGetElem?OfGetElemOfDecidable` (the instance behind `a[i]!` / `a[i]?`), and the FVars of its
  `getElem?` (`proj 1`) and `getElem!` (`proj 2`) fields; each with the kind of the collection (`array` or `list`),
  which names the runtime helper. -/
  getElemBang : Std.HashMap FVarId String := {}
  getElemOptFns : Std.HashMap FVarId String := {}
  getElemBangFns : Std.HashMap FVarId String := {}
  /-- FVars bound to an erased instance constant, by its name: arithmetic picks Nat or Int by it. -/
  instNames : Std.HashMap FVarId Name := {}
  /-- FVars holding `Except.instMonad` and its projected `Applicative`/`bind`/`pure` fields, plus `ForIn`/`MonadExcept`. -/
  exceptMonads : Std.HashSet FVarId := {}
  exceptApplicatives : Std.HashSet FVarId := {}
  exceptFunctors : Std.HashSet FVarId := {}
  exceptMaps : Std.HashSet FVarId := {}
  exceptBinds : Std.HashSet FVarId := {}
  exceptPures : Std.HashSet FVarId := {}
  listForInPrimes : Std.HashSet FVarId := {}
  arrayForInPrimes : Std.HashSet FVarId := {}
  /-- The Monad instance a `ForIn'` instance of List/Array was made with (`forIn` itself no longer takes it). -/
  forInMonad : Std.HashMap FVarId FVarId := {}
  exceptMonadExcepts : Std.HashSet FVarId := {}
  exceptThrows : Std.HashSet FVarId := {}
  stateTMonads : Std.HashSet FVarId := {}
  stateTApplicatives : Std.HashSet FVarId := {}
  stateTFunctors : Std.HashSet FVarId := {}
  stateTBinds : Std.HashSet FVarId := {}
  stateTPures : Std.HashSet FVarId := {}
  stateTMaps : Std.HashSet FVarId := {}
  stateTMonadStates : Std.HashSet FVarId := {}
  /-- Does the callee `n` keep its `i`-th parameter as a `StateT`/`StateM` dictionary it never reads (`emitFun`
  tracks it by its type)? `none` where the callee is not a function of the unit. -/
  paramTracked : Name → Nat → Option Bool := fun _ _ => none
  /-- FVars holding `Id.instMonad`: erased like the others, and built as a value where one is needed (`idDictSlot`). -/
  idMonads : Std.HashSet FVarId := {}
  /-- Does the callee `n` read its `i`-th parameter at run time (`paramRead`), as an `Id` dictionary and as an
  `Except`/`Option` one (which a callee can track by the type of the parameter)? `none` where the callee is not a
  function of the unit. -/
  paramReadId : Name → Nat → Option Bool := fun _ _ => none
  paramReadExcept : Name → Nat → Option Bool := fun _ _ => none
  nextSlot : Nat := 0
  nextLabel : Nat := 0
  /-- False once anything outside the unboxed subset is seen. -/
  allNat : Bool := true

abbrev ExportM := StateRefT FunSt CoreM

private def freshSlot : ExportM Nat := do
  let s ← get
  set { s with nextSlot := s.nextSlot + 1 }
  return s.nextSlot

private def freshLabel : ExportM Nat := do
  let s ← get
  set { s with nextLabel := s.nextLabel + 1 }
  return s.nextLabel

private def slotOf (f : FVarId) : ExportM Nat := do
  let s ← get
  match s.slots[f]? with
  | some n => return n
  | none =>
    let n := s.nextSlot
    set { s with slots := s.slots.insert f n, nextSlot := n + 1 }
    return n

private def markErased (f : FVarId) : ExportM Unit := do
  modify fun s => { s with erased := s.erased.insert f }

private def notNat : ExportM Unit :=
  modify fun s => { s with allNat := false }

private def useSlot (f : FVarId) (what : String) : ExportM Nat := do
  let s ← get
  if s.erased.contains f then
    throwError "refused: use of an erased or skipped value ({f.name}, {what})"
  match s.slots[f]? with
  | some n => return n
  | none => throwError "refused: use of an unbound variable ({f.name}, {what})"

/-- The String that `IO.print`/`IO.println`/`IO.eprintln` write for the message `msg` with the `ToString` instance
`inst`: the ops that make it and its slot. The instance is a function `α → String` and is applied; the runtime never
guesses a type from a value (a `Bool`, a `Unit` and a small `Nat` are the same word). Only the String instance, when
the instance is known here, is skipped: its message is the String already. -/
private def shownSlot (inst msg : FVarId) (what : String) : ExportM (Array String × Nat) := do
  let sm ← useSlot msg s!"{what} message"
  if (← get).constNames[inst]? == some ``instToStringString then
    return (#[], sm)
  let si ← useSlot inst s!"{what} ToString instance"
  let tmp ← freshSlot
  return (#[s!"(apply {tmp} {si} {sm})"], tmp)

/-- Slot for a call/pap argument: erased instances become -1 dummies (the C++
fills small-0, the callee never reads them — instances are only passed through
or ignored in our subset). Real values must have slots. -/
private def argSlot (f : FVarId) (what : String) : ExportM Int := do
  let s ← get
  if s.erased.contains f then
    return -1
  match s.slots[f]? with
  | some n => return n
  | none => throwError "refused: use of an unbound variable ({f.name}, {what})"

/-- The `Monad (StateT σ Id)` dictionary as a value, and the functions it holds. -/
def stateTDictName : Name := `__dict.StateT.instMonad
def stateTDictBindName : Name := `__dict.StateT.bind
def stateTDictPureName : Name := `__dict.StateT.pure

/-- The `Monad Id` dictionary as a value (`customWrappers`). -/
def idDictName : Name := `__dict.Id.instMonad

/-- `Id.instMonad` where it is needed as a value (a projection of it, an argument a callee reads): the ops that build
it and its slot; `none` when `f` is not that dictionary. Where the monad is known nothing reads it, so it is built at
each such use and nowhere else. -/
private def idDictSlot (calls : Name → Option (Nat × Nat)) (f : FVarId) : ExportM (Option (Array String × Nat)) := do
  if !(← get).idMonads.contains f then return none
  match calls idDictName with
  | none => throwError "refused: internal error (missing Id dictionary)"
  | some (wi, _) =>
    modify fun t => { t with allNat := false }
    let d ← freshSlot
    return some (#[s!"(call {d} {wi} )"], d)

/-- What kind of `Except`/`Option` dictionary `f` is, if it is one: these have no value at run time (their uses are
lowered directly where the monad is known), and no function of the dump builds one. -/
private def exceptDictKind (s : FunSt) (f : FVarId) : Option String :=
  if s.exceptMonads.contains f then some "Monad"
  else if s.exceptApplicatives.contains f then some "Applicative"
  else if s.exceptFunctors.contains f then some "Functor"
  else if s.exceptMaps.contains f then some "Functor.map"
  else if s.exceptBinds.contains f then some "Bind"
  else if s.exceptPures.contains f then some "Pure"
  else if s.exceptMonadExcepts.contains f then some "MonadExcept"
  else if s.exceptThrows.contains f then some "throw"
  else none

/--
The argument `f` of a call or partial application of `callee`, at position `i`.

`Id.instMonad` is built as a value for a callee that reads the parameter (`idDictSlot`). An `Except`/`Option`
dictionary has no value to give, so such a call is refused here: lowered, the callee would project out of a dummy
and the program would stop with "projection of a non-constructor".

A `StateT`/`StateM` dictionary (the `Monad` instance, or its `Applicative`, `Functor`, `bind`, `pure`) has no value
in a function that knows its monad: its uses are lowered directly and the slot is never written. A callee whose
parameter has the same type does the same, and gets the dummy. A callee that is generic in its monad
(`Std.Format.be`: `[Monad m] [MonadPrettyFormat m]`) reads the dictionary, so it is built here: the structure
`__dict.StateT.instMonad` returns, or the field of it that `f` is.
-/
private def callArg (calls : Name → Option (Nat × Nat)) (callee : Name) (i : Nat) (f : FVarId) (what : String) :
    ExportM (Array String × Int) := do
  let s ← get
  -- (Is it such a dictionary is asked first: the other question walks the callee.)
  if s.idMonads.contains f && s.paramReadId callee i == some true then
    if let some (ops, d) ← idDictSlot calls f then
      return (ops, d)
  if let some kind := exceptDictKind s f then
    if s.paramReadExcept callee i == some true then
      throwError "refused: the {kind} dictionary of Except/Option is passed to {callee}, which reads it (parameter {i}): it has no value at run time, not lowered yet"
  let isDict := s.stateTMonads.contains f || s.stateTApplicatives.contains f || s.stateTFunctors.contains f ||
    s.stateTBinds.contains f || s.stateTPures.contains f
  if isDict && s.paramTracked callee i == some false then
    modify fun t => { t with allNat := false }
    let d ← freshSlot
    if s.stateTBinds.contains f then
      match calls stateTDictBindName with
      | some (wi, wa) => return (#[s!"(pap {d} {wi} {wa} )"], d)
      | none => throwError "refused: internal error (missing StateT dictionary bind)"
    if s.stateTPures.contains f then
      match calls stateTDictPureName with
      | some (wi, wa) => return (#[s!"(pap {d} {wi} {wa} )"], d)
      | none => throwError "refused: internal error (missing StateT dictionary pure)"
    match calls stateTDictName with
    | none => throwError "refused: internal error (missing StateT dictionary)"
    | some (wi, _) =>
      if s.stateTMonads.contains f then
        return (#[s!"(call {d} {wi} )"], d)
      let a ← freshSlot
      if s.stateTApplicatives.contains f then
        return (#[s!"(call {d} {wi} )", s!"(proj {a} {d} 0)"], a)
      let b ← freshSlot
      return (#[s!"(call {d} {wi} )", s!"(proj {a} {d} 0)", s!"(proj {b} {a} 0)"], b)
  if s.erased.contains f then
    return (#[], -1)
  match s.slots[f]? with
  | some n => return (#[], n)
  | none => throwError "refused: use of an unbound variable ({f.name}, {what})"

/-- Value args only: drops `.erased` and `.type` (compile-time) arguments. -/
private def valueArgs (args : Array Arg) : Array FVarId :=
  args.filterMap fun
    | .fvar f => some f
    | _ => none

/-- The extra names a `Code` references (saturated or not; filtered later). -/
private partial def codeRefs : Code → Array Name
  | .let decl k =>
    (match decl.value with
      | .const n _ _ => #[n]
      | _ => #[]) ++ codeRefs k
  | .fun d k | .jp d k => codeRefs d.value ++ codeRefs k
  | .jmp .. => #[]
  | .cases c => c.alts.flatMap fun
    | .alt _ _ k => codeRefs k
    | .default k => codeRefs k
  | .return .. | .unreach .. => #[]

/-- Names the Nat-op set covers (never unit references). -/
private def natOpNames : Std.HashSet Name :=
  ({} : Std.HashSet Name)
    |>.insert ``instHAdd |>.insert ``instHMul |>.insert ``instHSub |>.insert ``instHDiv
    |>.insert ``instHMod |>.insert ``Nat.decLt |>.insert ``instBEqOfDecidableEq
    |>.insert ``instDecidableEqBool |>.insert ``instOfNatNat |>.insert ``Nat.succ
    |>.insert ``Nat.pred |>.insert ``Nat.ble |>.insert ``Nat.zero |>.insert ``Bool.true
    |>.insert ``Bool.false |>.insert ``Unit.unit |>.insert ``PUnit.unit
    |>.insert ``instAddNat |>.insert ``instMulNat |>.insert ``instSubNat
    |>.insert ``Nat.instDiv |>.insert ``Nat.instMod |>.insert ``instDecidableEqNat

/-- Int primitives lowered to runtime helpers (tests/lean-pathb/runtime/leanrt.c, Int section): the value arity
and the extern helper. `Int.instNegInt` is `Int.neg` (Neg is a one-field class, so the instance is the function). -/
private def intPrimOf : Name → Option (Nat × String)
  | ``Int.add => some (2, "leanrt_int_add")
  | ``Int.sub => some (2, "leanrt_int_sub")
  | ``Int.mul => some (2, "leanrt_int_mul")
  | ``Int.neg => some (1, "leanrt_int_neg")
  | ``Int.toNat => some (1, "leanrt_int_tonat")
  | ``Int.natAbs => some (1, "leanrt_int_natabs")
  | ``Int.instNegInt => some (1, "leanrt_int_neg")
  | ``Int.decLt => some (2, "leanrt_int_lt")
  | ``Int.decLe => some (2, "leanrt_int_le")
  | ``Int.decEq => some (2, "leanrt_int_eq")
  | ``Int.instDecidableEq => some (2, "leanrt_int_eq")
  | _ => none

private def floatPrimOf : Name → Option (Nat × String)
  | ``Float.add => some (2, "leanrt_float_add")
  | ``Float.sub => some (2, "leanrt_float_sub")
  | ``Float.mul => some (2, "leanrt_float_mul")
  | ``Float.div => some (2, "leanrt_float_div")
  | ``Float.neg => some (1, "leanrt_float_neg")
  | ``Float.floor => some (1, "leanrt_float_floor")
  | ``Float.pow => some (2, "leanrt_float_pow")
  | ``Float.ofInt => some (1, "leanrt_float_ofint")
  | ``Float.ofNat => some (1, "leanrt_float_ofnat")
  | ``Float.ofScientific | ``instOfScientificFloat => some (3, "leanrt_float_ofscientific")
  | ``Float.beq | ``instBEqFloat => some (2, "leanrt_float_beq")
  | ``Float.decLt => some (2, "leanrt_float_lt")
  | ``Float.decLe => some (2, "leanrt_float_le")
  | ``Float.toString => some (1, "leanrt_float_tostring")
  -- `UInt64.toFloat` (in `Repr Float`: `n < UInt64.toFloat 0`): a `UInt64` the route has is a literal, the Nat word.
  | ``UInt64.toFloat => some (1, "leanrt_float_ofnat")
  | n => if n == `Nfcxx.JitTyped.fmod then some (2, "leanrt_float_fmod") else none

/-- Arithmetic instance constants: the Nat op (`add`/`sub`/`mul`/`div`/`mod`), or the Int helper. -/
private def natArithOp : Name → Option String
  | ``instAddNat => some "add"
  | ``instSubNat => some "sub"
  | ``instMulNat => some "mul"
  | ``Nat.instDiv => some "div"
  | ``Nat.instMod => some "mod"
  | _ => none

private def intArithHelper : Name → Option String
  | ``Int.instAdd => some "leanrt_int_add"
  | ``Int.instSub => some "leanrt_int_sub"
  | ``Int.instMul => some "leanrt_int_mul"
  | ``Int.instDiv => some "leanrt_int_ediv"
  | ``Int.instMod => some "leanrt_int_emod"
  | _ => none

private def uintArithHelper : Name → Option String
  | ``instAddUInt8 => some "leanrt_u8_add"
  | ``instSubUInt8 => some "leanrt_u8_sub"
  | ``instMulUInt8 => some "leanrt_u8_mul"
  | ``instDivUInt8 => some "leanrt_u8_div"
  | ``instModUInt8 => some "leanrt_u8_mod"
  | ``instAddUInt16 => some "leanrt_u16_add"
  | ``instSubUInt16 => some "leanrt_u16_sub"
  | ``instMulUInt16 => some "leanrt_u16_mul"
  | ``instDivUInt16 => some "leanrt_u16_div"
  | ``instModUInt16 => some "leanrt_u16_mod"
  | ``instAddUInt32 => some "leanrt_u32_add"
  | ``instSubUInt32 => some "leanrt_u32_sub"
  | ``instMulUInt32 => some "leanrt_u32_mul"
  | ``instDivUInt32 => some "leanrt_u32_div"
  | ``instModUInt32 => some "leanrt_u32_mod"
  | _ => none

private def floatArithHelper : Name → Option String
  | ``instAddFloat => some "leanrt_float_add"
  | ``instSubFloat => some "leanrt_float_sub"
  | ``instMulFloat => some "leanrt_float_mul"
  | ``instDivFloat => some "leanrt_float_div"
  | _ => none

private def natBitwiseHelper : Name → Name → Option String
  | ``instHShiftLeftOfShiftLeft, ``Nat.instShiftLeft => some "leanrt_nat_shl"
  | ``instHShiftRightOfShiftRight, ``Nat.instShiftRight => some "leanrt_nat_shr"
  | ``instHAndOfAndOp, ``Nat.instAndOp => some "leanrt_nat_land"
  | ``instHOrOfOrOp, ``Nat.instOrOp => some "leanrt_nat_lor"
  | ``instHXorOfXorOp, ``Nat.instXorOp => some "leanrt_nat_xor"
  | _, _ => none

private def uintOfNatHelper : Name → Option String
  | ``UInt8.ofNat | ``UInt8.instOfNat => some "leanrt_u8_ofnat"
  | ``UInt16.ofNat | ``UInt16.instOfNat => some "leanrt_u16_ofnat"
  | ``UInt32.ofNat | ``UInt32.instOfNat => some "leanrt_u32_ofnat"
  | _ => none

private def uintCmpKind : Name → Option String
  | ``UInt8.decLt | ``UInt16.decLt | ``UInt32.decLt => some "lt"
  | ``UInt8.decLe | ``UInt16.decLe | ``UInt32.decLe => some "le"
  | ``instDecidableEqUInt8 | ``instDecidableEqUInt16 | ``instDecidableEqUInt32
  | ``UInt8.decEq | ``UInt16.decEq | ``UInt32.decEq => some "eq"
  | _ => none

/-- Int names that are lowered at emission, never compiled as units: the primitives above, the literal
instance `instOfNat` (`OfNat Int n` is `Int.ofNat n`) and `Int.ofNat` (a constructor, but the same word as Nat). -/
private def isIntName (n : Name) : Bool :=
  (intPrimOf n).isSome || n == ``instOfNat || n == ``Int.ofNat || n == ``Int.negSucc

/-- IO actions (needs World threading + EStateM bind; refused with a named reason).
`EStateM.bind` itself is pure Lean code (fvar apply + cases) and compiles
normally; `IO.println`/`IO.print`/`IO.getEnv` are extern primitives mapped
below. Monad instances compile normally via the worklist
(when applied) or erase when used bare (see `isErasedInstance`). `liftM` on
recognized BaseIO/IO lifts aliases through (handled at emission, never
compiled); anything else refuses. -/
private def isIOAction (n : Name) : Bool :=
  n == ``IO.print || n == ``IO.println || n == ``IO.eprintln || n == ``IO.getEnv ||
  n == ``IO.monoMsNow || n == ``IO.monoNanosNow || n == ``IO.sleep || n == ``IO.FS.readFile || n == ``IO.FS.writeFile

/-- `Nat.repr` (its `implemented_by` target, private in Lean): the decimal String of a Nat, emitted as `USize.repr`. -/
private def natReprFast : Name := ``Nat.reprFast

private def exceptAppName : Name := Name.mkSimple "__except_applicative"

private def exceptFunName : Name := Name.mkSimple "__except_functor"

/-- Functions of the library that are C functions of Lean's runtime (`@[extern]`, no body to compile), and the helper
of this runtime that stands for each: the helper takes the value arguments in order (erased ones, proofs, are left
out) and borrows them. The count is that of the value arguments. -/
private def rtExternOf : Name → Option (String × Nat)
  | ``String.Internal.isEmpty => some ("leanrt_string_isempty", 1)
  | ``String.Internal.pushn => some ("leanrt_string_pushn", 3)
  | ``String.Internal.posOf => some ("leanrt_string_posof", 2)
  | ``String.Internal.offsetOfPos => some ("leanrt_string_offsetofpos", 2)
  | ``String.Internal.any => some ("leanrt_string_any", 2)
  | ``String.Internal.foldl => some ("leanrt_string_foldl", 3)
  | ``String.Internal.contains => some ("leanrt_string_contains", 2)
  | ``String.ofList => some ("leanrt_string_oflist", 1)
  -- a valid position and the character there: the string, the byte offset (the proof is erased)
  | ``String.Pos.next => some ("leanrt_string_next", 2)
  | ``String.decodeChar => some ("leanrt_string_get", 2)
  -- the bytes of a string: both strings, both byte offsets, the length (the proofs are erased)
  | ``String.Slice.Pattern.Internal.memcmpStr => some ("leanrt_string_memcmp", 5)
  | ``String.getUTF8Byte => some ("leanrt_string_getbyte", 2)
  | ``UInt8.land => some ("leanrt_u8_land", 2)
  | _ => none

/-- Names mapped to runtime primitives at emission (never compiled, so the
worklist must not try to compile them and must not refuse them as IO). -/
private def isMappedPrimitive (n : Name) : Bool :=
  n == natReprFast ||
  n == ``IO.println || n == ``IO.eprintln || n == ``IO.print || n == ``IO.getEnv || n == ``IO.sleep || n == ``IO.FS.readFile || n == ``IO.FS.writeFile ||
  n == ``Std.HashMap.emptyWithCapacity || n == ``Std.HashMap.insert || n == ``Std.HashMap.get? || n == ``Std.HashMap.getD || n == ``Std.HashMap.contains || n == ``Std.HashMap.size || n == ``Std.HashMap.fold || n == ``Std.HashMap.toList || n == ``Std.HashMap.instEmptyCollection || n == ``Std.HashMap.instGetElem?Mem ||
  n == ``Std.HashSet.emptyWithCapacity || n == ``Std.HashSet.insert || n == ``Std.HashSet.contains || n == ``Std.HashSet.size || n == ``Std.HashSet.toList || n == ``Std.HashSet.instEmptyCollection ||
  n == ``Id.instMonad || n == ``StateT.instMonad || n == ``instMonadStateOfStateTOfMonad || n == ``instMonadStateOfMonadStateOf || n == ``modify || n == ``get || n == ``set || n == ``StateT.run ||
  n == ``String.intercalate || n == ``Array.filter || n == ``Array.any || n == ``Array.findIdx? ||
  n == ``instHashableString || n == ``instHashableNat || n == ``instHashableInt || n == ``instHashableBool || n == ``instHashableChar || n == ``instHashableName ||
  n == ``Lean.Name.mkSimple || n == ``Lean.Name.str._override || n == ``Lean.Name.num._override || n == ``Lean.Name.beq || n == ``Lean.Name.instBEq || n == ``Lean.Name.getPrefix || n == ``Lean.Name.toString ||
  n == ``String.append || n == ``String.push || n == ``String.toList || n == ``String.Internal.drop || n == ``String.toNat? || n == ``String.toInt? || n == ``panicCore || n == ``String.Internal.isPrefixOf || n == ``String.length || n == ``String.utf8ByteSize || n == ``USize.repr || n == ``String.Pos.Raw.extract || n == ``String.Pos.Raw.atEnd || n == ``USize.ofNatLT || n == ``UInt8.ofNatLT || n == ``UInt16.ofNatLT || n == ``UInt32.ofNatLT || n == ``String.Pos.Raw.get || n == ``String.Pos.Raw.next || n == ``String.Pos.Raw.prev || n == ``Char.ofNatAux || n == ``Char.ofNat || n == ``Char.toNat || n == ``instHAppendOfAppend || n == ``liftM ||
  n == ``instToStringString || n == ``instToStringNat || n == ``instToStringInt || n == ``instToStringChar || n == ``instMonadLiftTOfMonadLift ||
  n == ``Decidable.decide || n == ``instDecidableNot || n == ``String.decEq || n == ``String.decidableLT || n == ``Char.instDecidableLt ||
  n == ``Array.mkEmpty || n == ``Array.replicate || n == ``Array.push || n == ``Array.size || n == ``Array.getInternal || n == ``Array.toList ||
  n == ``Array.getD || n == ``Array.set || n == ``Array.set! || n == ``Array.get!Internal || n == ``Array.pop || n == ``Array.swap || n == ``instGetElem?OfGetElemOfDecidable ||
  n == ``Decidable.decide || n == ``instDecidableEqNat || n == ``Fin.instOfNat || n == ``Fin.instAdd || n == ``Fin.instMul || n == ``Fin.instSub || n == ``Fin.instDiv || n == ``Fin.instMod || n == ``decEq || n == ``Nat.decLt || n == ``Nat.decLe || n == ``Nat.decEq ||
  n == ``Nat.add || n == ``Nat.sub || n == ``Nat.mul || n == ``Nat.div || n == ``Nat.mod ||
  n == ``Nat.beq || n == ``Nat.blt || n == ``Nat.gcd || n == ``Nat.cast || n == ``instPowNat || n == ``instHPow ||
  n == ``instHShiftLeftOfShiftLeft || n == ``instHShiftRightOfShiftRight || n == ``instHAndOfAndOp || n == ``instHOrOfOrOp || n == ``instHXorOfXorOp ||
  n == ``UInt8.toNat || n == ``UInt16.toNat || n == ``UInt32.toNat ||
  (uintOfNatHelper n).isSome || (uintCmpKind n).isSome || n == ``UInt64.ofNat || n == ``UInt64.instOfNat ||
  n == ``instDecidableNot || n == ``instDecidableIff ||
  n == ``Quot.mk || n == ``Quot.lcInv ||
  n == ``Subtype.instDecidableEq || n == ``Option.instDecidableEq || n == ``instBEqOption || n == ``List.instBEq || n == ``instDecidableEqProd || n == ``instDecidableEqList ||
  n == ``Except.instMonad || n == ``instMonadOption || n == ``instAlternativeOption || n == exceptAppName || n == exceptFunName || n == ``Except.bind || n == ``Except.pure || n == ``Except.error || n == ``Except.map || n == ``List.mapM || n == ``List.foldl ||
  n == ``Option.instOrElse || n == ``instHOrElseOfOrElse || n == ``bne || n == ``BEq.beq ||
  n == ``List.instMembership || n == ``inferInstance || n == ``List.instForIn'InferInstanceMembershipOfMonad || n == ``Array.instForIn'InferInstanceMembershipOfMonad ||
  n == ``instMonadExceptOfExcept || n == ``instMonadExceptOfMonadExceptOf || n == ``instForInOfForIn' ||
  n == ``Array.forIn'Unsafe ||
  n == ``Nat.decidableBallLT || n == ``Nat.decidableExistsLT || n == ``Nat.decidableBallLE || n == ``Nat.decidableExistsLE || n == ``Nat.decidableForallFin ||
    isIntName n || (floatPrimOf n).isSome || (rtExternOf n).isSome || n == ``getObjTagNat

/-- The runtime helper of an arithmetic instance constant (Nat: `leanrt_nat_<op>_w`; Int/UInt: its helper), if it has one. -/
private def arithWrapperHelper (iname : Name) : Option String :=
  match natArithOp iname with
  | some op => some s!"leanrt_nat_{op}_w"
  | none => (intArithHelper iname).orElse (fun _ => (uintArithHelper iname).orElse (fun _ => floatArithHelper iname))

/-- The wrapper fun name for a runtime helper (a pap target standing for the operation as a closure). -/
private def arithWrapperName (helper : String) : Name := Name.mkSimple s!"__wrap_{helper}"

/-- Arithmetic wrappers: arity 2, each calls its helper with the two operands (the closure of `instHOp inst`). -/
private def arithWrappers : Array (Name × String) :=
  (#["leanrt_nat_add_w", "leanrt_nat_sub_w", "leanrt_nat_mul_w", "leanrt_nat_div_w", "leanrt_nat_mod_w",
    "leanrt_int_add", "leanrt_int_sub", "leanrt_int_mul", "leanrt_int_ediv", "leanrt_int_emod"].map
    fun h => (arithWrapperName h, h)) ++ #[(``Int.instDecidableEq, "leanrt_int_eq"), (``instDecidableEqString, "leanrt_string_eq"), (``Float.beq, "leanrt_float_beq"), (``Lean.Name.instBEq, "leanrt_name_eq")]

/-- Synthetic wrapper funs for unsaturated IO primitives (pap targets).
Each takes [payload, world] and calls the extern. Fixed order = fixed suffix. -/
private def ioWrappers : Array (Name × String) :=
  #[(``IO.println, "leanrt_io_println"), (``IO.print, "leanrt_io_print"),
    (``IO.getEnv, "leanrt_io_getenv"), (``IO.sleep, "leanrt_io_sleep"),
    -- DecidableEq Nat as a function value (pap target); appended, so the indices above stay.
    (``instDecidableEqNat, "leanrt_nat_deceq"),
    (``IO.eprintln, "leanrt_io_eprintln"),
    (``IO.FS.readFile, "leanrt_io_read_file")]

/-- Every synthetic wrapper: the IO ones (fixed indices) then the arithmetic ones. -/
private def allWrappers : Array (Name × String) := ioWrappers ++ arithWrappers

/-- Custom synthetic wrapper functions (with arbitrary arity and IR body), appended after `allWrappers`. -/
private def customWrappers : Array (Name × Nat × String) := #[
  (``Option.instDecidableEq, 3,
    "(fun __wrap_Option.instDecidableEq (params 0 1 2) (locals 9)\n" ++
    "(ctag 3 1)\n(ctag 4 2)\n(const 5 0)\n(const 6 1)\n" ++
    "(switch 3 (body\n" ++
    "  (case (const long 0) (switch 4 (body (case (const long 0) (return 6)) (default (return 5)))))\n" ++
    "  (case (const long 1) (switch 4 (body (case (const long 1) (proj 7 1 0) (proj 8 2 0) (apply 5 0 7 8) (return 5)) (default (return 5)))))\n" ++
    "  (default (unreachable)))))"),
  (``Float.ofScientific, 3,
    "(fun __wrap_Float.ofScientific (params 0 1 2) (locals 4)\n" ++
    "(extern 3 \"leanrt_float_ofscientific\" 0 1 2)\n(return 3))"),
  (``instDecidableEqBool, 2,
    "(fun __wrap_instDecidableEqBool (params 0 1) (locals 3)\n(eq 2 0 1)\n(return 2))"),
  (``IO.FS.writeFile, 3,
    "(fun __wrap_IO.FS.writeFile (params 0 1 2) (locals 4)\n(extern 3 \"leanrt_io_write_file\" 0 1 2)\n(return 3))"),
  (``StateT.bind, 3,
    "(fun __wrap_StateT.bind (params 0 1 2) (locals 7)\n(apply 3 0 2)\n(proj 4 3 0)\n(proj 5 3 1)\n(apply 6 1 4 5)\n(return 6))"),
  (``StateT.pure, 2,
    "(fun __wrap_StateT.pure (params 0 1) (locals 3)\n(ctor 2 0 0 1)\n(return 2))"),
  -- `Monad (StateT σ Id)` as a value, for a callee that is generic in its monad (`callArg`). The structure has the
  -- shape the compiler gives it: `Monad` is (toApplicative, toBind), `Applicative` is (toFunctor, toPure, toSeq,
  -- toSeqLeft, toSeqRight), `Functor` is (map, mapConst), and `Pure`, `Bind`, `Seq`, `SeqLeft`, `SeqRight` are
  -- their one function. Each function takes its erased type arguments first, then what `StateT.map`, `StateT.pure`
  -- and `StateT.bind` take over `Id`, the state last; `seq`, `seqLeft` and `seqRight` are the defaults of
  -- `Applicative` (`f <*> x` is `bind f fun y => y <$> x ()`), and their second argument is a thunk.
  (stateTDictName, 0,
    "(fun __dict.StateT.instMonad (params ) (locals 10)\n(pap 0 @SELF+1 5 )\n(pap 1 @SELF+2 5 )\n(ctor 2 0 0 1)\n" ++
    "(pap 3 @SELF+3 3 )\n(pap 4 @SELF+4 5 )\n(pap 5 @SELF+5 5 )\n(pap 6 @SELF+6 5 )\n(ctor 7 0 2 3 4 5 6)\n" ++
    "(pap 8 @SELF+7 5 )\n(ctor 9 0 7 8)\n(return 9))"),
  (`__dict.StateT.map, 5,
    "(fun __dict.StateT.map (params 0 1 2 3 4) (locals 10)\n(apply 5 3 4)\n(proj 6 5 0)\n(proj 7 5 1)\n(apply 8 2 6)\n(ctor 9 0 8 7)\n(return 9))"),
  (`__dict.StateT.mapConst, 5,
    "(fun __dict.StateT.mapConst (params 0 1 2 3 4) (locals 8)\n(apply 5 3 4)\n(proj 6 5 1)\n(ctor 7 0 2 6)\n(return 7))"),
  (stateTDictPureName, 3,
    "(fun __dict.StateT.pure (params 0 1 2) (locals 4)\n(ctor 3 0 1 2)\n(return 3))"),
  (`__dict.StateT.seq, 5,
    "(fun __dict.StateT.seq (params 0 1 2 3 4) (locals 15)\n(apply 5 2 4)\n(proj 6 5 0)\n(proj 7 5 1)\n(const 8 0 unit)\n" ++
    "(apply 9 3 8)\n(apply 10 9 7)\n(proj 11 10 0)\n(proj 12 10 1)\n(apply 13 6 11)\n(ctor 14 0 13 12)\n(return 14))"),
  (`__dict.StateT.seqLeft, 5,
    "(fun __dict.StateT.seqLeft (params 0 1 2 3 4) (locals 13)\n(apply 5 2 4)\n(proj 6 5 0)\n(proj 7 5 1)\n(const 8 0 unit)\n" ++
    "(apply 9 3 8)\n(apply 10 9 7)\n(proj 11 10 1)\n(ctor 12 0 6 11)\n(return 12))"),
  (`__dict.StateT.seqRight, 5,
    "(fun __dict.StateT.seqRight (params 0 1 2 3 4) (locals 11)\n(apply 5 2 4)\n(proj 6 5 1)\n(const 7 0 unit)\n" ++
    "(apply 8 3 7)\n(apply 9 8 6)\n(return 9))"),
  (stateTDictBindName, 5,
    "(fun __dict.StateT.bind (params 0 1 2 3 4) (locals 9)\n(apply 5 2 4)\n(proj 6 5 0)\n(proj 7 5 1)\n(apply 8 3 6 7)\n(return 8))"),
  (``StateT.map, 3,
    "(fun __wrap_StateT.map (params 0 1 2) (locals 8)\n(apply 3 1 2)\n(proj 4 3 0)\n(proj 5 3 1)\n(apply 6 0 4)\n(ctor 7 0 6 5)\n(return 7))"),
  (``modify, 2,
    "(fun __wrap_StateT.modify (params 0 1) (locals 5)\n(apply 2 0 1)\n(const 3 0)\n(ctor 4 0 3 2)\n(return 4))"),
  (``get, 1,
    "(fun __wrap_StateT.get (params 0) (locals 2)\n(ctor 1 0 0 0)\n(return 1))"),
  (``set, 2,
    "(fun __wrap_StateT.set (params 0 1) (locals 4)\n(const 2 0)\n(ctor 3 0 2 0)\n(return 3))"),
  (``Nat.decidableBallLT, 2,
    "(fun __wrap_Nat.decidableBallLT (params 0 1) (locals 8)\n" ++
    "(const 2 0)\n(const 3 1)\n(const 7 0)\n" ++
    "(loop (body\n" ++
    "  (lt 4 2 0)\n  (if 4 (then) (else (return 3)))\n" ++
    "  (apply 5 1 2 -1)\n  (if 5 (then) (else (return 7)))\n" ++
    "  (add 6 2 3)\n  (copy 2 6)\n" ++
    ") (step)))"),
  (``Nat.decidableExistsLT, 2,
    "(fun __wrap_Nat.decidableExistsLT (params 0 1) (locals 8)\n" ++
    "(const 2 0)\n(const 3 1)\n(const 7 0)\n" ++
    "(loop (body\n" ++
    "  (lt 4 2 1)\n  (if 4 (then) (else (return 7)))\n" ++
    "  (apply 5 0 2)\n  (if 5 (then (return 3)) (else))\n" ++
    "  (add 6 2 3)\n  (copy 2 6)\n" ++
    ") (step)))"),
  (``Nat.decidableBallLE, 2,
    "(fun __wrap_Nat.decidableBallLE (params 0 1) (locals 8)\n" ++
    "(const 2 0)\n(const 3 1)\n(const 7 0)\n" ++
    "(loop (body\n" ++
    "  (extern 4 \"leanrt_nat_decle\" 2 0)\n  (if 4 (then) (else (return 3)))\n" ++
    "  (apply 5 1 2 -1)\n  (if 5 (then) (else (return 7)))\n" ++
    "  (add 6 2 3)\n  (copy 2 6)\n" ++
    ") (step)))"),
  (``Nat.decidableExistsLE, 2,
    "(fun __wrap_Nat.decidableExistsLE (params 0 1) (locals 8)\n" ++
    "(const 2 0)\n(const 3 1)\n(const 7 0)\n" ++
    "(loop (body\n" ++
    "  (extern 4 \"leanrt_nat_decle\" 2 1)\n  (if 4 (then) (else (return 7)))\n" ++
    "  (apply 5 0 2)\n  (if 5 (then (return 3)) (else))\n" ++
    "  (add 6 2 3)\n  (copy 2 6)\n" ++
    ") (step)))"),
  (``Nat.decidableForallFin, 2,
    "(fun __wrap_Nat.decidableForallFin (params 0 1) (locals 8)\n" ++
    "(const 2 0)\n(const 3 1)\n(const 7 0)\n" ++
    "(loop (body\n" ++
    "  (lt 4 2 0)\n  (if 4 (then) (else (return 3)))\n" ++
    "  (apply 5 1 2)\n  (if 5 (then) (else (return 7)))\n" ++
    "  (add 6 2 3)\n  (copy 2 6)\n" ++
    ") (step)))"),
  (``instDecidableEqProd, 4,
    "(fun __wrap_instDecidableEqProd (params 0 1 2 3) (locals 11)\n" ++
    "(proj 4 2 0)\n(proj 5 3 0)\n(apply 6 0 4 5)\n(const 7 0)\n" ++
    "(if 6 (then) (else (return 7)))\n" ++
    "(proj 8 2 1)\n(proj 9 3 1)\n(apply 10 1 8 9)\n(return 10))"),
  (``instDecidableEqList, 3,
    "(fun __wrap_instDecidableEqList (params 0 1 2) (locals 15)\n" ++
    "(copy 3 1)\n(copy 4 2)\n(const 5 0)\n(const 6 1)\n" ++
    "(loop (body\n" ++
    "  (ctag 7 3)\n  (ctag 8 4)\n  (eq 9 7 8)\n" ++
    "  (if 9 (then) (else (return 5)))\n" ++
    "  (if 7 (then\n" ++
    "    (proj 10 3 0)\n    (proj 11 4 0)\n    (apply 12 0 10 11)\n" ++
    "    (if 12 (then) (else (return 5)))\n" ++
    "    (proj 13 3 1)\n    (proj 14 4 1)\n" ++
    "    (copy 3 13)\n    (copy 4 14)\n" ++
    "  ) (else (return 6)))\n" ++
    ") (step)))"),
  (``instHOrElseOfOrElse, 2,
    "(fun __wrap_Option.orElse (params 0 1) (locals 5)\n" ++
    "(ctag 2 0)\n" ++
    "(if 2 (then (return 0)) (else\n  (const 3 0 unit)\n  (apply 4 1 3)\n  (return 4))))"),
  (``instToStringNat, 1,
    "(fun __wrap_instToStringNat (params 0) (locals 2)\n" ++
    "(extern 1 \"leanrt_usize_repr\" 0)\n(return 1))"),
  (``instToStringInt, 1,
    "(fun __wrap_instToStringInt (params 0) (locals 2)\n" ++
    "(extern 1 \"leanrt_int_tostring\" 0)\n(return 1))"),
  -- `ToString String` and `ToString Char` as function values: an instance that is passed on (to `IO.println`, to a
  -- polymorphic function) is applied there, so it must be a real closure.
  (``instHAppendOfAppend, 2,
    "(fun __wrap_String.hAppend (params 0 1) (locals 3)\n" ++
    "(extern 2 \"leanrt_string_append\" 0 1)\n(return 2))"),
  (``instToStringString, 1,
    "(fun __wrap_instToStringString (params 0) (locals 1)\n(return 0))"),
  (``instToStringChar, 1,
    "(fun __wrap_instToStringChar (params 0) (locals 2)\n" ++
    "(extern 1 \"leanrt_char_tostring\" 0)\n(return 1))"),
  (``Except.bind, 2,
    "(fun __wrap_Except.bind (params 0 1) (locals 5)\n" ++
    "(ctag 2 0)\n" ++
    "(if 2 (then\n  (proj 3 0 0)\n  (apply 4 1 3)\n  (return 4)\n) (else (return 0))))"),
  (``Except.map, 2,
    "(fun __wrap_Except.map (params 0 1) (locals 6)\n" ++
    "(ctag 2 1)\n" ++
    "(if 2 (then\n  (proj 3 1 0)\n  (apply 4 0 3)\n  (ctor 5 1 4)\n  (return 5)\n) (else (return 1))))"),
  (``List.mapM, 2,
    "(fun __wrap_List.mapM_Except (params 0 1) (locals 11)\n" ++
    "(copy 2 1)\n(const 3 0)\n" ++
    "(loop (body\n" ++
    "  (ctag 4 2)\n" ++
    "  (if 4 (then) (else\n    (extern 9 \"leanrt_list_reverse\" 3)\n    (ctor 10 1 9)\n    (return 10)))\n" ++
    "  (proj 5 2 0)\n  (apply 6 0 5)\n  (ctag 7 6)\n" ++
    "  (if 7 (then) (else (return 6)))\n" ++
    "  (proj 8 6 0)\n  (ctor 9 1 8 3)\n  (copy 3 9)\n" ++
    "  (proj 10 2 1)\n  (copy 2 10)\n" ++
    ") (step)))"),
  (``List.foldl, 3,
    -- A call of itself in tail position (`@SELF` is its own index, filled in when the dump is written), not a
    -- `loop`, and a `switch` whose arms all end, not an `if` with code after it: the lowering turns the call into a
    -- jump and, in a body of that shape only, releases by liveness, so it sees that the accumulator dies at the
    -- `apply` and hands it to the closure without a second reference. The closure may then update an Array or a
    -- String in place. As a loop, every step of a fold over an array copied the array.
    "(fun __wrap_List.foldl (params 0 1 2) (locals 8)\n" ++
    "(ctag 3 2)\n" ++
    "(switch 3 (body\n(case (const long 0)\n(return 1)\n)\n(case (const long 1)\n" ++
    "(proj 4 2 0)\n(proj 5 2 1)\n(apply 6 0 1 4)\n" ++
    "(call 7 @SELF 0 6 5)\n(return 7)\n)\n(default (unreachable))\n)))"),
  (``instForInOfForIn', 3,
    "(fun __wrap_List.forIn_Except (params 0 1 2) (locals 11)\n" ++
    "(copy 3 0)\n(copy 4 1)\n" ++
    "(loop (body\n" ++
    "  (ctag 5 3)\n" ++
    "  (if 5 (then) (else\n    (ctor 10 1 4)\n    (return 10)))\n" ++
    "  (proj 6 3 0)\n  (apply 7 2 6 4)\n  (ctag 8 7)\n" ++
    "  (if 8 (then) (else (return 7)))\n" ++
    "  (proj 9 7 0)\n  (ctag 8 9)\n  (proj 4 9 0)\n" ++
    "  (if 8 (then\n    (proj 10 3 1)\n    (copy 3 10)\n  ) (else\n    (ctor 10 1 4)\n    (return 10)))\n" ++
    ") (step)))"),
  (Name.mkSimple "__list_forIn_IO", 4,
    "(fun __wrap_List.forIn_IO (params 0 1 2 3) (locals 13)\n" ++
    "(copy 4 0)\n(copy 5 1)\n(copy 6 3)\n" ++
    "(loop (body\n" ++
    "  (ctag 7 4)\n" ++
    "  (if 7 (then) (else\n    (ctor 12 0 5 6)\n    (return 12)))\n" ++
    "  (proj 8 4 0)\n  (apply 9 2 8 5 6)\n  (ctag 10 9)\n" ++
    "  (if 10 (then (return 9)) (else))\n" ++
    "  (proj 11 9 0)\n  (proj 6 9 1)\n  (ctag 10 11)\n  (proj 5 11 0)\n" ++
    "  (if 10 (then\n    (proj 12 4 1)\n    (copy 4 12)\n  ) (else\n    (ctor 12 0 5 6)\n    (return 12)))\n" ++
    ") (step)))"),
  (``Array.forIn'Unsafe, 4,
    "(fun __wrap_Array.forIn_IO (params 0 1 2 3) (locals 13)\n" ++
    "(extern 4 \"leanrt_array_tolist\" 0)\n" ++
    "(copy 5 1)\n(copy 6 3)\n" ++
    "(loop (body\n" ++
    "  (ctag 7 4)\n" ++
    "  (if 7 (then) (else\n    (ctor 12 0 5 6)\n    (return 12)))\n" ++
    "  (proj 8 4 0)\n  (apply 9 2 8 5 6)\n  (ctag 10 9)\n" ++
    "  (if 10 (then (return 9)) (else))\n" ++
    "  (proj 11 9 0)\n  (proj 6 9 1)\n  (ctag 10 11)\n  (proj 5 11 0)\n" ++
    "  (if 10 (then\n    (proj 12 4 1)\n    (copy 4 12)\n  ) (else\n    (ctor 12 0 5 6)\n    (return 12)))\n" ++
    ") (step)))"),
  -- `Monad Id` as a value (`idDictSlot`), in the shape of `__dict.StateT.instMonad` above. Over `Id` an action is its
  -- value: `bind x f` is `f x`, `pure x` is `x`, `f <$> x` is `f x`; the second argument of `seq`, `seqLeft` and
  -- `seqRight` is a thunk, and it is run even where its value is dropped. These are last in the list, so that the
  -- indices of the wrappers above stay what they were.
  (idDictName, 0,
    "(fun __dict.Id.instMonad (params ) (locals 10)\n(pap 0 @SELF+1 4 )\n(pap 1 @SELF+2 4 )\n(ctor 2 0 0 1)\n" ++
    "(pap 3 @SELF+3 2 )\n(pap 4 @SELF+4 4 )\n(pap 5 @SELF+5 4 )\n(pap 6 @SELF+6 4 )\n(ctor 7 0 2 3 4 5 6)\n" ++
    "(pap 8 @SELF+7 4 )\n(ctor 9 0 7 8)\n(return 9))"),
  (`__dict.Id.map, 4,
    "(fun __dict.Id.map (params 0 1 2 3) (locals 5)\n(apply 4 2 3)\n(return 4))"),
  (`__dict.Id.mapConst, 4,
    "(fun __dict.Id.mapConst (params 0 1 2 3) (locals 4)\n(return 2))"),
  (`__dict.Id.pure, 2,
    "(fun __dict.Id.pure (params 0 1) (locals 2)\n(return 1))"),
  (`__dict.Id.seq, 4,
    "(fun __dict.Id.seq (params 0 1 2 3) (locals 7)\n(const 4 0 unit)\n(apply 5 3 4)\n(apply 6 2 5)\n(return 6))"),
  (`__dict.Id.seqLeft, 4,
    "(fun __dict.Id.seqLeft (params 0 1 2 3) (locals 6)\n(const 4 0 unit)\n(apply 5 3 4)\n(return 2))"),
  (`__dict.Id.seqRight, 4,
    "(fun __dict.Id.seqRight (params 0 1 2 3) (locals 6)\n(const 4 0 unit)\n(apply 5 3 4)\n(return 5))"),
  (`__dict.Id.bind, 4,
    "(fun __dict.Id.bind (params 0 1 2 3) (locals 5)\n(apply 4 3 2)\n(return 4))"),
  -- `Float.toString` as a value (`instToStringFloat` is it: the `ToString` instance that `repr` and `toString` apply).
  (``Float.toString, 1,
    "(fun __wrap_Float.toString (params 0) (locals 2)\n(extern 1 \"leanrt_float_tostring\" 0)\n(return 1))"),
  -- `Float.neg` as a value (`instNegFloat` is it).
  (``Float.neg, 1,
    "(fun __wrap_Float.neg (params 0) (locals 2)\n(extern 1 \"leanrt_float_neg\" 0)\n(return 1))")
]

/-- Full value-arity including the trailing world (for pap arity checks). -/
private def ioPrimitiveArity (n : Name) : Option Nat :=
  if n == ``IO.println || n == ``IO.print then some 2  -- [msg, world] (instance erased)
  else if n == ``IO.getEnv then some 2  -- [name, world]
  else none

/-- Instance values erased at emission (0-arg consts only; applied uses refuse).
The worklist skips these entirely (never compiled). Only instances that are
never used as values (Nat arithmetic, String append) qualify; monad instances
flow as values and compile normally (marked for liftM when recognized). -/
private def isErasedInstance (n : Name) : Bool :=
  n == ``instAddNat || n == ``instMulNat || n == ``instSubNat || n == ``Nat.instDiv ||
  n == ``Nat.instMod || n == ``instDecidableEqNat || n == ``instAppendString || n == ``List.instAppend || n == ``instDecidableEqChar ||
  n == ``Int.instAdd || n == ``Int.instSub || n == ``Int.instMul || n == ``Int.instDiv || n == ``Int.instMod ||
  n == ``Nat.instShiftLeft || n == ``Nat.instShiftRight || n == ``Nat.instAndOp || n == ``Nat.instOrOp || n == ``Nat.instXorOp ||
  n == ``instNatCastInt || n == ``Option.instOrElse || n == ``instNatPowNat || n == ``Int.instNatPow ||
  n == ``instHashableString || n == ``instHashableNat || n == ``instHashableInt || n == ``instHashableBool || n == ``instHashableChar || n == ``instHashableName ||
  n == ``Std.HashMap.instGetElem?Mem ||
  (uintArithHelper n).isSome || (floatArithHelper n).isSome

/-- Constructor info: (cidx, numFields), or none when `n` is not a constructor. -/
private def ctorInfoOf (n : Name) : CoreM (Option (Nat × Nat)) := do
  let env ← getEnv
  match env.find? n with
  | some (.ctorInfo v) => return some (v.cidx, v.numFields)
  | _ => return none

/-- Number of constructors of the inductive `n`, or none. -/
private def numCtorsOf (n : Name) : CoreM (Option Nat) := do
  let env ← getEnv
  match env.find? n with
  | some (.inductInfo v) => return some v.numCtors
  | _ => return none

/-- Escape a string for the `(str ...)` dump form, byte by byte over its UTF-8 encoding (the runtime's string is
its bytes): printable ASCII passes through; `"` and `\` get C escapes; every other byte becomes 3-digit octal
(`\OOO`), which the C++ lowering decodes. (Escaping the codepoints instead wrote non-ASCII characters as one byte each.) -/
private def escapeStr (s : String) : String :=
  "".intercalate (s.toUTF8.toList.map fun b =>
    let c := b.toNat
    if c == '"'.toNat then "\\\""
    else if c == '\\'.toNat then "\\\\"
    else if 0x20 <= c && c < 0x7f then (Char.ofNat c).toString
    else
      let d := Nat.toDigits 8 c
      let pad := List.replicate (3 - d.length) '0'
      s!"\\{(pad ++ d).asString}")

set_option maxRecDepth 2048 in
mutual

/-- Emit one `let` value; returns the dump lines for it. `calls` resolves a
saturated unit reference to `(call ...)`, else `none` (driver refuses). -/
private partial def emitLet (calls : Name → Option (Nat × Nat)) (fvar : FVarId)
    (v : LetValue) : ExportM (Array String) := do
  match v with
  | .lit (.nat n) =>
    if n > (1 : Nat) <<< 62 then
      throwError "refused: integer constant wider than 62 bits not lowered yet (bignum const)"
    let d ← slotOf fvar
    modify fun t => { t with natLits := t.natLits.insert fvar n }
    return #[s!"(const {d} {n})"]
  -- A `UIntN` literal is its number.
  | .lit (.uint8 n) => emitLet calls fvar (.lit (.nat n.toNat))
  | .lit (.uint16 n) => emitLet calls fvar (.lit (.nat n.toNat))
  | .lit (.uint32 n) => emitLet calls fvar (.lit (.nat n.toNat))
  | .lit (.uint64 n) => emitLet calls fvar (.lit (.nat n.toNat))
  | .lit (.usize n) => emitLet calls fvar (.lit (.nat n.toNat))
  | .lit (.str s) =>
    -- String literal: bytes go through the module string table (`(str ...)`).
    notNat
    let d ← slotOf fvar
    return #[s!"(str {d} \"{escapeStr s}\")"]
  | .erased =>
    markErased fvar
    return #[]
  | .proj _ i s =>
    -- Flat field load: our heap layout stores constructor fields in order,
    -- matching LCNF's 0-based field index for the matched constructor.
    if let some (ops, sd) ← idDictSlot calls s then
      -- A field of `Id.instMonad`: of the value, so that what is projected is a value too (a structure or a closure).
      let d ← slotOf fvar
      return ops.push s!"(proj {d} {sd} {i})"
    if (← get).exceptMonadExcepts.contains s then
      if i == 0 then
        modify fun t => { t with exceptThrows := t.exceptThrows.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of MonadExcept not lowered yet"
    if (← get).exceptMonads.contains s then
      if i == 0 then
        modify fun t => { t with exceptApplicatives := t.exceptApplicatives.insert fvar }
        markErased fvar
        return #[]
      else if i == 1 then
        modify fun t => { t with exceptBinds := t.exceptBinds.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of Except.instMonad not lowered yet"
    if (← get).exceptApplicatives.contains s then
      if i == 0 then
        modify fun t => { t with exceptFunctors := t.exceptFunctors.insert fvar }
        markErased fvar
        return #[]
      else if i == 1 then
        modify fun t => { t with exceptPures := t.exceptPures.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of Except Applicative not lowered yet"
    if (← get).exceptFunctors.contains s then
      if i == 0 then
        modify fun t => { t with exceptMaps := t.exceptMaps.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of Except Functor not lowered yet"
    if let some kind := (← get).getElemBang[s]? then
      if i == 1 then
        modify fun t => { t with getElemOptFns := t.getElemOptFns.insert fvar kind }
        return #[]
      else if i == 2 then
        modify fun t => { t with getElemBangFns := t.getElemBangFns.insert fvar kind }
        return #[]
      throwError s!"refused: field {i} of the a[i]! instance not lowered yet"
    if (← get).stateTMonads.contains s then
      if i == 0 then
        modify fun t => { t with stateTApplicatives := t.stateTApplicatives.insert fvar }
        markErased fvar
        return #[]
      else if i == 1 then
        modify fun t => { t with stateTBinds := t.stateTBinds.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of StateT.instMonad not lowered yet"
    if (← get).stateTApplicatives.contains s then
      if i == 0 then
        modify fun t => { t with stateTFunctors := t.stateTFunctors.insert fvar }
        markErased fvar
        return #[]
      else if i == 1 then
        modify fun t => { t with stateTPures := t.stateTPures.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of StateT Applicative not lowered yet"
    if (← get).stateTFunctors.contains s then
      if i == 0 then
        modify fun t => { t with stateTMaps := t.stateTMaps.insert fvar }
        markErased fvar
        return #[]
      throwError s!"refused: field {i} of StateT Functor not lowered yet"
    if (← get).stateTMonadStates.contains s then
      if i == 0 then
        let d ← slotOf fvar
        notNat
        match calls ``get with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
        | none => throwError "refused: internal error (missing StateT.get wrapper)"
      else if i == 1 then
        let d ← slotOf fvar
        notNat
        match calls ``set with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
        | none => throwError "refused: internal error (missing StateT.set wrapper)"
      throwError s!"refused: field {i} of MonadStateOf not lowered yet"
    notNat
    let src ← useSlot s "projection base"
    let d ← slotOf fvar
    return #[s!"(proj {d} {src} {i})"]
  | .const n _ args => emitConst calls fvar n args
  | .fvar f args =>
    if (valueArgs args).isEmpty then
      -- Alias (same slot; OfNat-style identity, or a bare forwarding).
      let s ← useSlot f "alias"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    else if (← get).exceptThrows.contains f then
      match valueArgs args with
      | #[e] =>
        let se ← useSlot e "MonadExcept.throw error"
        let d ← slotOf fvar
        notNat
        return #[s!"(ctor {d} 0 {se})"]
      | _ => throwError "refused: MonadExcept.throw with an unexpected argument count not lowered yet"
    else if (← get).exceptMaps.contains f then
      match valueArgs args with
      | #[fn, ma] =>
        let sfn ← useSlot fn "Except.map fn"
        let sma ← useSlot ma "Except.map arg"
        let d ← slotOf fvar
        notNat
        match calls ``Except.map with
        | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sma})"]
        | none => throwError "refused: internal error (missing Except.map wrapper)"
      | _ => throwError "refused: Except.map with an unexpected argument count not lowered yet"
    else if (← get).stateTBinds.contains f then
      match valueArgs args with
      | #[ma, fn] =>
        let sma ← useSlot ma "StateT.bind lhs"
        let sfn ← useSlot fn "StateT.bind rhs"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.bind with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sma} {sfn})"]
        | none => throwError "refused: internal error (missing StateT.bind wrapper)"
      | #[ma, fn, st] =>
        let sma ← useSlot ma "StateT.bind lhs"
        let sfn ← useSlot fn "StateT.bind rhs"
        let sst ← useSlot st "StateT.bind state"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.bind with
        | some (wi, _) => return #[s!"(call {d} {wi} {sma} {sfn} {sst})"]
        | none => throwError "refused: internal error (missing StateT.bind wrapper)"
      | _ => throwError "refused: StateT.bind with an unexpected argument count not lowered yet"
    else if (← get).stateTPures.contains f then
      match valueArgs args with
      | #[v] =>
        let sv ← useSlot v "StateT.pure value"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.pure with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sv})"]
        | none => throwError "refused: internal error (missing StateT.pure wrapper)"
      | #[v, st] =>
        let sv ← useSlot v "StateT.pure value"
        let sst ← useSlot st "StateT.pure state"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.pure with
        | some (wi, _) => return #[s!"(call {d} {wi} {sv} {sst})"]
        | none => throwError "refused: internal error (missing StateT.pure wrapper)"
      | _ => throwError "refused: StateT.pure with an unexpected argument count not lowered yet"
    else if (← get).stateTMaps.contains f then
      match valueArgs args with
      | #[fn, ma] =>
        let sfn ← useSlot fn "StateT.map fn"
        let sma ← useSlot ma "StateT.map arg"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.map with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sfn} {sma})"]
        | none => throwError "refused: internal error (missing StateT.map wrapper)"
      | #[fn, ma, st] =>
        let sfn ← useSlot fn "StateT.map fn"
        let sma ← useSlot ma "StateT.map arg"
        let sst ← useSlot st "StateT.map state"
        let d ← slotOf fvar
        notNat
        match calls ``StateT.map with
        | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sma} {sst})"]
        | none => throwError "refused: internal error (missing StateT.map wrapper)"
      | _ => throwError "refused: StateT.map with an unexpected argument count not lowered yet"
    else if (← get).exceptBinds.contains f then
      match valueArgs args with
      | #[ma, fn] =>
        let sma ← useSlot ma "Except.bind lhs"
        let sfn ← useSlot fn "Except.bind rhs"
        let d ← slotOf fvar
        notNat
        match calls ``Except.bind with
        | some (wi, _) => return #[s!"(call {d} {wi} {sma} {sfn})"]
        | none => throwError "refused: internal error (missing Except.bind wrapper)"
      | _ => throwError "refused: Except.bind with an unexpected argument count not lowered yet"
    else if (← get).exceptPures.contains f then
      match valueArgs args with
      | #[a] =>
        let sa ← useSlot a "Except.pure value"
        let d ← slotOf fvar
        notNat
        return #[s!"(ctor {d} 1 {sa})"]
      | _ => throwError "refused: Except.pure with an unexpected argument count not lowered yet"
    else if let some kind := (← get).getElemOptFns[f]? then
      -- `a[i]?` (`getElem?` of the instance): (array or list, index).
      match valueArgs args with
      | #[a, i] =>
        let sa ← useSlot a "a[i]? array"
        let si ← useSlot i "a[i]? index"
        let d ← slotOf fvar
        notNat
        return #[s!"(extern {d} \"leanrt_{kind}_get_opt\" {sa} {si})"]
      | _ => throwError "refused: a[i]? with an unexpected argument count not lowered yet"
    else if let some kind := (← get).getElemBangFns[f]? then
      -- `a[i]!` (`getElem!` of the instance): (default, array, index), as Array.get!.
      match valueArgs args with
      | #[inh, a, i] =>
        let si ← useSlot i "a[i]! index"
        let sa ← useSlot a "a[i]! array"
        let sv ← useSlot inh "a[i]! default"
        let d ← slotOf fvar
        notNat
        return #[s!"(extern {d} \"leanrt_{kind}_get_bang\" {sa} {si} {sv})"]
      | _ => throwError "refused: a[i]! with an unexpected argument count not lowered yet"
    else
      -- Unknown-function application through the runtime apply switch. Every argument position is passed: an
      -- erased one (a type or proof argument) is a placeholder (-1), since a closure's arity counts those too.
      let mut slots : Array Int := #[]
      let mut pre : Array String := #[]
      for a in args do
        match a with
        | .fvar x =>
          -- `Id.instMonad` handed to a closure: nothing says whether it reads it, so it gets the value.
          if let some (ops, sd) ← idDictSlot calls x then
            pre := pre ++ ops
            slots := slots.push (Int.ofNat sd)
          else
            slots := slots.push (Int.ofNat (← useSlot x "apply argument"))
        | _ => slots := slots.push (-1)
      let fn ← useSlot f "applied function"
      let d ← slotOf fvar
      notNat
        return pre.push s!"(apply {d} {fn} {" ".intercalate (slots.toList.map toString)})"

/-- Emit a `.const` let value. -/
private partial def emitConst (calls : Name → Option (Nat × Nat)) (fvar : FVarId)
    (n : Name) (args : Array Arg) : ExportM (Array String) := do
  let fvarArgs := valueArgs args
  if fvarArgs.isEmpty then
    modify fun s => { s with constNames := s.constNames.insert fvar n }
  if let some (helper, arity) := rtExternOf n then
    let st ← get
    let vals := fvarArgs.filter fun f => !st.erased.contains f
    if vals.size != arity then
      throwError s!"refused: {n} on {vals.size} of its {arity} arguments not lowered yet"
    let mut sl : Array Nat := #[]
    for a in vals do
      sl := sl.push (← useSlot a s!"{n} argument")
    let d ← slotOf fvar
    notNat
    return #[s!"(extern {d} \"{helper}\" {" ".intercalate (sl.toList.map toString)})"]
  -- `getObjTagNat x` (what `T.ctorIdx` compiles to): the constructor's number.
  if n == ``getObjTagNat then
    match fvarArgs with
    | #[x] =>
      let sx ← useSlot x "getObjTagNat argument"
      let d ← slotOf fvar
      return #[s!"(ctag {d} {sx})"]
    | _ => throwError "refused: malformed getObjTagNat application not lowered yet"
  -- Nat primitives first: Nat.succ/pred/ble stay small-Nat arithmetic even though
  -- `Nat.succ` is technically a constructor (the generic path below would heap it).
  if n == ``Nat.succ then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "operand"
      let one ← freshSlot
      let d ← slotOf fvar
      return #[s!"(const {one} 1)", s!"(add {d} {sa} {one})"]
    | _ => throwError "refused: malformed Nat.succ application not lowered yet"
  else if n == ``Nat.pred then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "operand"
      let one ← freshSlot
      let d ← slotOf fvar
      return #[s!"(const {one} 1)", s!"(sub {d} {sa} {one})"]
    | _ => throwError "refused: malformed Nat.pred application not lowered yet"
  else if n == ``Nat.ble then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "operand"
      let sb ← useSlot b "operand"
      let t ← freshSlot
      let z ← freshSlot
      let d ← slotOf fvar
      -- a ≤ b iff a - b == 0 (Nat subtraction saturates).
      return #[s!"(sub {t} {sa} {sb})", s!"(const {z} 0)", s!"(eq {d} {t} {z})"]
    | _ => throwError "refused: malformed Nat.ble application not lowered yet"
  -- `decide p inst` (the Decidable instance as a value): Decidable is its Bool word, so this is an alias.
  if n == ``Decidable.decide then
    match fvarArgs with
    | #[inst] =>
      let s ← useSlot inst "decide instance"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError "refused: malformed Decidable.decide application not lowered yet"
  -- Int (representation in leanrt.h): `Int.ofNat n` and the literal instance `instOfNat n` are the Nat word
  -- itself; `Int.negSucc` (a negative literal constructor) is refused, not built as a heap ctor.
  if n == ``Int.ofNat || n == ``instOfNat then
    match fvarArgs with
    | #[a] =>
      let s ← useSlot a "Int literal"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  if n == ``Int.negSucc then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "Int.negSucc operand"
      let one ← freshSlot
      let t ← freshSlot
      let d ← slotOf fvar
      notNat
      return #[s!"(const {one} 1)", s!"(add {t} {sa} {one})", s!"(extern {d} \"leanrt_int_neg\" {t})"]
    | _ => throwError "refused: malformed Int.negSucc application not lowered yet"
  if let some (arity, helper) := intPrimOf n then
    if n == ``Int.instDecidableEq && fvarArgs.isEmpty then
      let d ← slotOf fvar
      notNat
      match calls ``Int.instDecidableEq with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError "refused: internal error (missing Int.instDecidableEq wrapper)"
    if fvarArgs.size != arity then
      throwError s!"refused: malformed {n} application not lowered yet"
    let mut sl : Array Nat := #[]
    for a in fvarArgs do
      sl := sl.push (← useSlot a "Int operand")
    let d ← slotOf fvar
    notNat
    return #[s!"(extern {d} \"{helper}\" {" ".intercalate (sl.toList.map toString)})"]
  if let some (arity, helper) := floatPrimOf n then
    if (n == ``Float.beq || n == ``Float.ofScientific || n == ``Float.toString || n == ``Float.neg) && fvarArgs.isEmpty then
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    if fvarArgs.size != arity then
      throwError s!"refused: malformed {n} application not lowered yet"
    let mut sl : Array Nat := #[]
    for a in fvarArgs do
      sl := sl.push (← useSlot a "Float operand")
    let d ← slotOf fvar
    notNat
    return #[s!"(extern {d} \"{helper}\" {" ".intercalate (sl.toList.map toString)})"]
  -- General constructors (verified against 4.14.0 LCNF: `.const C args`,
  -- `.proj` for fields, `cases` arms naming ctors). Nat.zero is cidx 0 (same as
  -- the old explicit form); fieldful ctors become heap objects.
  match ← ctorInfoOf n with
  | some (cidx, nfields) =>
    if fvarArgs.isEmpty then
      -- Nullary ctor (or all-erased-fields structure like Setoid.mk): a small payload (enum tag).
      let d ← slotOf fvar
      return #[s!"(const {d} {cidx})"]
    else if fvarArgs.size != nfields then
      -- Some fields are erased (proofs, as in `String.Slice.mk` and `String.Pos.mk`): the object keeps every field,
      -- as in Lean's own code, so that projections and `cases` index it as declared; an erased one holds 0.
      let nparams := match (← getEnv).find? n with
        | some (.ctorInfo v) => v.numParams
        | _ => 0
      if args.size != nparams + nfields then
        throwError s!"refused: constructor {n} on {args.size - nparams} of its {nfields} fields not lowered yet"
      notNat
      let st ← get
      let mut ops : Array String := #[]
      let mut slots : Array Nat := #[]
      for a in args.extract nparams args.size do
        match a with
        | .fvar f =>
          if st.erased.contains f then
            let z ← freshSlot
            ops := ops.push s!"(const {z} 0)"
            slots := slots.push z
          else slots := slots.push (← useSlot f "constructor argument")
        | _ =>
          let z ← freshSlot
          ops := ops.push s!"(const {z} 0)"
          slots := slots.push z
      let d ← slotOf fvar
      return ops.push s!"(ctor {d} {cidx} {" ".intercalate (slots.toList.map toString)})"
    else
      notNat
      let mut slots := #[]
      for a in fvarArgs do
        slots := slots.push (← useSlot a "constructor argument")
      let d ← slotOf fvar
      return #[s!"(ctor {d} {cidx} {" ".intercalate (slots.toList.map toString)})"]
  | none => pure ()
  -- Arithmetic on `String.Pos`, applied to both operands (every string scan of the library steps this way:
  -- `String.splitOnAux` takes `i - j` for each character, `String.substrEq.loop` `p + c` twice). A `String.Pos` is
  -- its `byteIdx`, a Nat, so `instHSubPos a b` is the truncated Nat subtraction and `instHAddPosChar p c` is
  -- `p + c.utf8Size`: the same operations the instances' own compiled bodies reach, without building the closure
  -- of the instance and applying it. Any other use (the instance as a value, an erased operand) takes the generic
  -- path below, as before.
  if (n == ``String.Pos.Raw.unoffsetBy || n == ``String.instHAddRawChar) && args.size == 2 && fvarArgs.size == 2 &&
      !(← get).erased.contains fvarArgs[0]! && !(← get).erased.contains fvarArgs[1]! then
    if n == ``String.Pos.Raw.unoffsetBy then
      let sa ← useSlot fvarArgs[0]! "operand"
      let sb ← useSlot fvarArgs[1]! "operand"
      let d ← slotOf fvar
      return #[s!"(sub {d} {sa} {sb})"]
    else if let some (ui, 1) := calls ``Char.utf8Size then
      let sa ← useSlot fvarArgs[0]! "operand"
      let sc ← useSlot fvarArgs[1]! "operand"
      let t ← freshSlot
      let d ← slotOf fvar
      notNat  -- as the applied closure was: the scan reads strings, it has no small-Nat form
      return #[s!"(call {t} {ui} {sc})", s!"(add {d} {sa} {t})"]
  -- Binary arithmetic `instHOp ◾ inst a b`: the instance constant (an FVar bound by its erased const) picks
  -- the Nat op or the Int helper. Any other instance refuses, so no type is lowered as another.
  if n == ``instHAdd || n == ``instHSub || n == ``instHMul || n == ``instHDiv || n == ``instHMod then
    match fvarArgs with
    | #[inst, a, b] =>
      if let some (nb, fop) := (← get).finOps[inst]? then
        -- Fin arithmetic: the Nat operation modulo the bound (the operands are below it); Fin.sub is (bound - b + a).
        let want := if n == ``instHAdd then "add" else if n == ``instHMul then "mul" else if n == ``instHSub then "sub" else if n == ``instHDiv then "div" else "mod"
        if fop != want then throwError s!"refused: {n} with a Fin instance of another operator not lowered yet"
        let sn ← useSlot nb "Fin bound"
        let sa ← useSlot a "Fin operand"
        let sb ← useSlot b "Fin operand"
        let d ← slotOf fvar
        if fop == "div" || fop == "mod" then
          return #[s!"({fop} {d} {sa} {sb})"]
        if fop == "sub" then
          let t1 ← freshSlot
          let t2 ← freshSlot
          return #[s!"(sub {t1} {sn} {sb})", s!"(add {t2} {t1} {sa})", s!"(mod {d} {t2} {sn})"]
        let t ← freshSlot
        return #[s!"({fop} {t} {sa} {sb})", s!"(mod {d} {t} {sn})"]
      let some iname := (← get).instNames[inst]?
        | throwError s!"refused: {n} with an instance that is not a known constant not lowered yet"
      let sa ← useSlot a "operand"
      let sb ← useSlot b "operand"
      let d ← slotOf fvar
      if let some op := natArithOp iname then
        return #[s!"({op} {d} {sa} {sb})"]
      if let some helper := intArithHelper iname then
        notNat
        return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
      if let some helper := uintArithHelper iname <|> floatArithHelper iname then
        notNat
        return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
      throwError s!"refused: {n} at instance {iname} not lowered yet"
    | #[inst] =>
      -- `instHOp inst` alone is the one-field class value: a closure over the instance's operation, a 2-ary wrapper.
      let some iname := (← get).instNames[inst]?
        | throwError s!"refused: {n} as a value with an instance that is not a known constant not lowered yet"
      let some helper := arithWrapperHelper iname
        | throwError s!"refused: {n} as a value at instance {iname} not lowered yet"
      let some (wi, wa) := calls (arithWrapperName helper)
        | throwError s!"refused: internal error (missing wrapper {helper})"
      let d ← slotOf fvar
      if (natArithOp iname).isNone then notNat
      return #[s!"(pap {d} {wi} {wa} )"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Nat.add || n == ``Nat.sub || n == ``Nat.mul || n == ``Nat.div || n == ``Nat.mod then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "Nat operand"
      let sb ← useSlot b "Nat operand"
      let d ← slotOf fvar
      let op := if n == ``Nat.add then "add" else if n == ``Nat.sub then "sub" else if n == ``Nat.mul then "mul" else if n == ``Nat.div then "div" else "mod"
      return #[s!"({op} {d} {sa} {sb})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Nat.decLt then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "operand"
      let sb ← useSlot b "operand"
      let d ← slotOf fvar
      return #[s!"(lt {d} {sa} {sb})"]
    | _ => throwError "refused: malformed Nat.decLt application not lowered yet"
  else if n == ``instBEqOfDecidableEq then
    -- valueArgs drops the leading `.erased`: [instance, a, b], or [instance] as a BEq dictionary.
    match fvarArgs with
    | #[inst] =>
      if let some kind := (← get).constNames[inst]? then
        modify fun t => { t with beqInsts := t.beqInsts.insert fvar kind }
        if kind == ``instDecidableEqNat || kind == ``instDecidableEqBool || kind == ``instDecidableEqChar ||
            kind == ``instDecidableEqRaw then
          let d ← slotOf fvar
          notNat
          match calls ``instDecidableEqNat with
          | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
          | none => throwError "refused: internal error (missing instDecidableEqNat wrapper)"
        if kind == ``instDecidableEqString then
          let d ← slotOf fvar
          notNat
          match calls ``instDecidableEqString with
          | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
          | none => throwError "refused: internal error (missing instDecidableEqString wrapper)"
        if kind == ``Int.instDecidableEq then
          let d ← slotOf fvar
          notNat
          match calls ``Int.instDecidableEq with
          | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
          | none => throwError "refused: internal error (missing Int.instDecidableEq wrapper)"
        markErased fvar
        return #[]
      else
        -- Fallback: treat unknown DecidableEq as its closure directly (`BEq.mk` is 1-field, erased at LCNF).
        let s ← useSlot inst "instBEqOfDecidableEq instance"
        modify fun t => { t with slots := t.slots.insert fvar s }
        return #[]
    | #[inst, a, b] =>
      let kind := (← get).constNames[inst]?
      let sa ← useSlot a "operand"
      let sb ← useSlot b "operand"
      let d ← slotOf fvar
      if kind == some ``instDecidableEqString then
        notNat
        return #[s!"(extern {d} \"leanrt_string_eq\" {sa} {sb})"]
      else if kind == some ``Int.instDecidableEq then
        notNat
        return #[s!"(extern {d} \"leanrt_int_eq\" {sa} {sb})"]
      else if kind == some ``instDecidableEqRaw then
        -- A `String.Pos` is its `byteIdx`, a Nat.
        return #[s!"(extern {d} \"leanrt_nat_deceq\" {sa} {sb})"]
      else if kind == some ``instDecidableEqNat || kind == some ``instDecidableEqBool || kind == some ``instDecidableEqChar then
        return #[s!"(eq {d} {sa} {sb})"]
      else
        let si ← useSlot inst "DecidableEq instance"
        notNat
        return #[s!"(extern {d} \"leanrt_beq_via\" {si} {sa} {sb})"]
    | _ => throwError "refused: malformed instBEqOfDecidableEq application not lowered yet"
  else if n == ``BEq.beq || n == ``bne then
    match fvarArgs with
    | #[inst, a, b] =>
      let sa ← useSlot a s!"{n} lhs"
      let sb ← useSlot b s!"{n} rhs"
      let t ← if n == ``bne then freshSlot else slotOf fvar
      let eqOps ← match (← get).beqInsts[inst]? with
        | some ``instDecidableEqString =>
          notNat
          pure #[s!"(extern {t} \"leanrt_string_eq\" {sa} {sb})"]
        | some ``Int.instDecidableEq =>
          notNat
          pure #[s!"(extern {t} \"leanrt_int_eq\" {sa} {sb})"]
        | some ``instDecidableEqRaw =>
          pure #[s!"(extern {t} \"leanrt_nat_deceq\" {sa} {sb})"]
        | some ``instDecidableEqNat | some ``instDecidableEqBool | some ``instDecidableEqChar =>
          pure #[s!"(eq {t} {sa} {sb})"]
        | _ =>
          if (← get).instNames[inst]? == some ``instBEqFloat then
            notNat
            pure #[s!"(extern {t} \"leanrt_float_beq\" {sa} {sb})"]
          else
            -- An instance this function cannot name. A real one (a derived `DecidableEq`) is a closure to call. One
            -- that was a constant where it was bound (`instDecidableEqNat`, hoisted out of a lambda that was then
            -- lifted) was never a value: the runtime tells the two apart, and compares numbers and strings itself.
            let si ← useSlot inst s!"{n} instance"
            notNat
            pure #[s!"(extern {t} \"leanrt_beq_via\" {si} {sa} {sb})"]
      if n == ``bne then
        let one ← freshSlot
        let d ← slotOf fvar
        return eqOps ++ #[s!"(const {one} 1)", s!"(sub {d} {one} {t})"]
      else
        return eqOps
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``instDecidableEqBool then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "operand"
      let sb ← useSlot b "operand"
      let d ← slotOf fvar
      return #[s!"(eq {d} {sa} {sb})"]
    | #[] =>
      let d ← slotOf fvar
      notNat
      match calls ``instDecidableEqBool with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError "refused: internal error (missing instDecidableEqBool wrapper)"
    | _ => throwError "refused: malformed instDecidableEqBool application not lowered yet"
  else if n == ``instOfNatNat then
    match fvarArgs with
    | #[a] =>
      let s ← useSlot a "OfNat argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError "refused: malformed instOfNatNat application not lowered yet"
  else if n == ``Nat.zero then
    let d ← slotOf fvar
    return #[s!"(const {d} 0)"]
  else if n == ``Bool.true then
    notNat
    let d ← slotOf fvar
    return #[s!"(const {d} 1)"]
  else if n == ``Bool.false then
    notNat
    let d ← slotOf fvar
    return #[s!"(const {d} 0)"]
  else if n == ``Unit.unit || n == ``PUnit.unit then
    notNat
    let d ← slotOf fvar
    return #[s!"(const {d} 0 unit)"]
  else if n == ``instDecidableNot then
    -- `¬p` is decidable by the negation of its instance: a Decidable value is its Bool, so the result is `x == 0`.
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "Decidable operand"
      let z ← freshSlot
      let d ← slotOf fvar
      notNat
      return #[s!"(const {z} 0)", s!"(eq {d} {sa} {z})"]
    | _ => throwError "refused: malformed instDecidableNot application not lowered yet"
  else if n == ``Decidable.decide then
    -- A Decidable value is its Bool (isFalse 0, isTrue 1): decide is the identity on the instance.
    match fvarArgs with
    | #[inst] =>
      let s ← useSlot inst "decide instance"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError "refused: malformed Decidable.decide application not lowered yet"
  -- `Fin.instAdd bound` / `Fin.instMul bound`: the Fin instances; their operator is modular (see use2).
  else if n == ``Fin.instAdd || n == ``Fin.instMul || n == ``Fin.instSub || n == ``Fin.instDiv || n == ``Fin.instMod then
    match fvarArgs with
    | #[nb] =>
      let op := if n == ``Fin.instAdd then "add" else if n == ``Fin.instMul then "mul" else if n == ``Fin.instSub then "sub" else if n == ``Fin.instDiv then "div" else "mod"
      modify fun s => { s with finOps := s.finOps.insert fvar (nb, op) }
      return #[]
    | _ => throwError s!"refused: malformed {n} not lowered yet"
  -- `Fin.instOfNat` (the OfNat instance behind a Fin literal): the value modulo the bound (NeZero makes it > 0).
  else if n == ``Fin.instOfNat then
    match fvarArgs with
    | #[nb, i] =>
      let sn ← useSlot nb "Fin literal bound"
      let si ← useSlot i "Fin literal value"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_fin_ofnat\" {sn} {si})"]
    | _ => throwError "refused: malformed Fin.instOfNat application not lowered yet"
  -- Nat decisions on two Nats (the instances behind `decide (a < b)`, `decide (a ≤ b)`, `a = b`): Bool values.
  else if n == ``Nat.decLt || n == ``Nat.decLe || n == ``Nat.decEq || n == ``Nat.beq || n == ``Nat.blt then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "Nat comparison lhs"
      let sb ← useSlot b "Nat comparison rhs"
      let d ← slotOf fvar
      let helper := if n == ``Nat.decLt || n == ``Nat.blt then "leanrt_nat_declt" else if n == ``Nat.decLe then "leanrt_nat_decle" else "leanrt_nat_deceq"
      return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
    | _ => throwError "refused: malformed Nat comparison not lowered yet"
  -- Decidable combinators: not (`1 - h`), iff (`a == b`), Subtype equality (`apply inst a b`),
  -- Quotient identity (`Quot.mk`/`Quot.lcInv` are aliases), and custom wrappers (Option eq, bounded quantifiers).
  else if n == ``instDecidableNot then
    match fvarArgs with
    | #[h] =>
      let sh ← useSlot h "instDecidableNot argument"
      let one ← freshSlot
      let d ← slotOf fvar
      return #[s!"(const {one} 1)", s!"(sub {d} {one} {sh})"]
    | _ => throwError "refused: malformed instDecidableNot application not lowered yet"
  else if n == ``instDecidableIff then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "instDecidableIff lhs"
      let sb ← useSlot b "instDecidableIff rhs"
      let d ← slotOf fvar
      return #[s!"(eq {d} {sa} {sb})"]
    | _ => throwError "refused: malformed instDecidableIff application not lowered yet"
  else if n == ``Quot.mk || n == ``Quot.lcInv then
    match fvarArgs with
    | #[a] =>
      let s ← useSlot a s!"{n} argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Subtype.instDecidableEq then
    match fvarArgs with
    | #[inst, a, b] =>
      let si ← useSlot inst "Subtype.instDecidableEq instance"
      let sa ← useSlot a "Subtype.instDecidableEq lhs"
      let sb ← useSlot b "Subtype.instDecidableEq rhs"
      let d ← slotOf fvar
      notNat
      return #[s!"(apply {d} {si} {sa} {sb})"]
    | _ => throwError "refused: malformed Subtype.instDecidableEq application not lowered yet"
  else if n == ``List.instMembership || n == ``inferInstance then
    markErased fvar
    return #[]
  else if n == ``List.instForIn'InferInstanceMembershipOfMonad then
    modify fun s => { s with listForInPrimes := s.listForInPrimes.insert fvar }
    if let some m := fvarArgs.back? then modify fun s => { s with forInMonad := s.forInMonad.insert fvar m }
    markErased fvar
    return #[]
  else if n == ``Array.instForIn'InferInstanceMembershipOfMonad then
    modify fun s => { s with arrayForInPrimes := s.arrayForInPrimes.insert fvar }
    if let some m := fvarArgs.back? then modify fun s => { s with forInMonad := s.forInMonad.insert fvar m }
    markErased fvar
    return #[]
  else if n == ``instMonadExceptOfExcept || n == ``instMonadExceptOfMonadExceptOf then
    modify fun s => { s with exceptMonadExcepts := s.exceptMonadExcepts.insert fvar }
    markErased fvar
    return #[]
  else if n == ``instForInOfForIn' then
    match fvarArgs with
    | #[_mem, fi, xs, init, step] =>
      let m := (← get).forInMonad.getD fi fi
      let isArr := (← get).arrayForInPrimes.contains fi
      if !(← get).listForInPrimes.contains fi && !isArr then
        throwError "refused: instForInOfForIn' outside List/Array not lowered yet"
      let sxs ← useSlot xs "forIn collection"
      let sinit ← useSlot init "forIn init"
      let sstep ← useSlot step "forIn step"
      let d ← slotOf fvar
      notNat
      if !isArr && (← get).exceptMonads.contains m then
        match calls ``instForInOfForIn' with
        | some (wi, _) => return #[s!"(call {d} {wi} {sxs} {sinit} {sstep})"]
        | none => throwError "refused: internal error (missing instForInOfForIn' wrapper)"
      else
        let wn := if isArr then ``Array.forIn'Unsafe else Name.mkSimple "__list_forIn_IO"
        match calls wn with
        | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sxs} {sinit} {sstep})"]
        | none => throwError s!"refused: internal error (missing {wn} wrapper)"
    | #[_mem, fi, xs, init, step, world] =>
      let isArr := (← get).arrayForInPrimes.contains fi
      if !(← get).listForInPrimes.contains fi && !isArr then
        throwError "refused: instForInOfForIn' in IO with unexpected instance not lowered yet"
      let sxs ← useSlot xs "forIn collection"
      let sinit ← useSlot init "forIn init"
      let sstep ← useSlot step "forIn step"
      let sw ← useSlot world "forIn world"
      let d ← slotOf fvar
      notNat
      let wn := if isArr then ``Array.forIn'Unsafe else Name.mkSimple "__list_forIn_IO"
      match calls wn with
      | some (wi, _) => return #[s!"(call {d} {wi} {sxs} {sinit} {sstep} {sw})"]
      | none => throwError s!"refused: internal error (missing {wn} wrapper)"
    | _ => throwError "refused: malformed instForInOfForIn' application not lowered yet"
  else if n == ``Array.forIn'Unsafe then
    match fvarArgs with
    | #[_m, arr, init, step, world] =>
      let sarr ← useSlot arr "Array.forIn array"
      let sinit ← useSlot init "Array.forIn init"
      let sstep ← useSlot step "Array.forIn step"
      let sw ← useSlot world "Array.forIn world"
      let d ← slotOf fvar
      notNat
      match calls ``Array.forIn'Unsafe with
      | some (wi, _) => return #[s!"(call {d} {wi} {sarr} {sinit} {sstep} {sw})"]
      | none => throwError "refused: internal error (missing Array.forIn'Unsafe wrapper)"
    | _ => throwError "refused: malformed Array.forIn'Unsafe application not lowered yet"
  else if n == ``Except.instMonad || n == ``instMonadOption || n == ``instAlternativeOption then
    modify fun s => { s with exceptMonads := s.exceptMonads.insert fvar }
    markErased fvar
    return #[]
  else if n == exceptAppName then
    modify fun s => { s with exceptApplicatives := s.exceptApplicatives.insert fvar }
    markErased fvar
    return #[]
  else if n == exceptFunName then
    modify fun s => { s with exceptFunctors := s.exceptFunctors.insert fvar }
    markErased fvar
    return #[]
  else if n == ``Except.bind then
    if fvarArgs.isEmpty then
      modify fun s => { s with exceptBinds := s.exceptBinds.insert fvar }
      markErased fvar
      return #[]
    match fvarArgs with
    | #[ma, fn] =>
      let sma ← useSlot ma "Except.bind lhs"
      let sfn ← useSlot fn "Except.bind rhs"
      let d ← slotOf fvar
      notNat
      match calls ``Except.bind with
      | some (wi, _) => return #[s!"(call {d} {wi} {sma} {sfn})"]
      | none => throwError "refused: internal error (missing Except.bind wrapper)"
    | _ => throwError "refused: Except.bind with an unexpected argument count not lowered yet"
  else if n == ``Except.pure then
    if fvarArgs.isEmpty then
      modify fun s => { s with exceptPures := s.exceptPures.insert fvar }
      markErased fvar
      return #[]
    match fvarArgs with
    | #[v] =>
      let sv ← useSlot v "Except.pure value"
      let d ← slotOf fvar
      notNat
      return #[s!"(ctor {d} 1 {sv})"]
    | _ => throwError "refused: Except.pure with an unexpected argument count not lowered yet"
  else if n == ``Except.error then
    if fvarArgs.isEmpty then
      modify fun s => { s with exceptThrows := s.exceptThrows.insert fvar }
      markErased fvar
      return #[]
    match fvarArgs with
    | #[e] =>
      let se ← useSlot e "Except.error value"
      let d ← slotOf fvar
      notNat
      return #[s!"(ctor {d} 0 {se})"]
    | _ => throwError "refused: Except.error with an unexpected argument count not lowered yet"
  else if n == ``Except.map then
    if fvarArgs.isEmpty then
      modify fun s => { s with exceptMaps := s.exceptMaps.insert fvar }
      markErased fvar
      return #[]
    match fvarArgs with
    | #[fn, ma] =>
      let sfn ← useSlot fn "Except.map fn"
      let sma ← useSlot ma "Except.map arg"
      let d ← slotOf fvar
      notNat
      match calls ``Except.map with
      | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sma})"]
      | none => throwError "refused: internal error (missing Except.map wrapper)"
    | _ => throwError "refused: Except.map with an unexpected argument count not lowered yet"
  else if n == ``List.mapM then
    match fvarArgs with
    | #[m, fn, xs] =>
      if !(← get).exceptMonads.contains m then
        throwError "refused: List.mapM with a non-Except Monad not lowered yet"
      let sfn ← useSlot fn "List.mapM fn"
      let sxs ← useSlot xs "List.mapM list"
      let d ← slotOf fvar
      notNat
      match calls ``List.mapM with
      | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sxs})"]
      | none => throwError "refused: internal error (missing List.mapM wrapper)"
    | _ => throwError "refused: malformed List.mapM application not lowered yet"
  else if n == ``List.foldl then
    match fvarArgs with
    | #[fn, init, xs] =>
      let sfn ← useSlot fn "List.foldl fn"
      let sinit ← useSlot init "List.foldl init"
      let sxs ← useSlot xs "List.foldl list"
      let d ← slotOf fvar
      notNat
      match calls ``List.foldl with
      | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sinit} {sxs})"]
      | none => throwError "refused: internal error (missing List.foldl wrapper)"
    | _ => throwError "refused: malformed List.foldl application not lowered yet"
  else if n == ``instBEqOption || n == ``List.instBEq then
    let wrapperName := if n == ``instBEqOption then ``Option.instDecidableEq else ``instDecidableEqList
    match calls wrapperName with
    | some (wi, wa) =>
      match fvarArgs with
      | #[inst] =>
        let si ← useSlot inst s!"{n} instance"
        let d ← slotOf fvar
        notNat
        return #[s!"(pap {d} {wi} {wa} {si})"]
      | #[inst, a, b] =>
        let si ← useSlot inst s!"{n} instance"
        let sa ← useSlot a s!"{n} lhs"
        let sb ← useSlot b s!"{n} rhs"
        let d ← slotOf fvar
        notNat
        return #[s!"(call {d} {wi} {si} {sa} {sb})"]
      | _ => throwError s!"refused: malformed {n} application not lowered yet"
    | none => throwError s!"refused: internal error (missing {wrapperName} wrapper)"
  else if n == ``Option.instDecidableEq || n == ``Nat.decidableBallLT || n == ``Nat.decidableExistsLT ||
          n == ``Nat.decidableBallLE || n == ``Nat.decidableExistsLE || n == ``Nat.decidableForallFin ||
          n == ``instDecidableEqProd || n == ``instDecidableEqList then
    match calls n with
    | some (wi, wa) =>
      if fvarArgs.size != wa then
        throwError s!"refused: malformed {n} application not lowered yet"
      let mut sl : Array Nat := #[]
      for a in fvarArgs do
        sl := sl.push (← useSlot a s!"{n} argument")
      let d ← slotOf fvar
      notNat
      return #[s!"(call {d} {wi} {" ".intercalate (sl.toList.map toString)})"]
    | none => throwError s!"refused: internal error (missing wrapper {n})"
  else if n == ``instHOrElseOfOrElse then
    match fvarArgs with
    | #[inst, a, th] =>
      if (← get).instNames[inst]? != some ``Option.instOrElse then
        throwError "refused: instHOrElseOfOrElse with a non-Option instance not lowered yet"
      let sa ← useSlot a "Option.orElse lhs"
      let sth ← useSlot th "Option.orElse rhs"
      let d ← slotOf fvar
      notNat
      match calls ``instHOrElseOfOrElse with
      | some (wi, _) => return #[s!"(call {d} {wi} {sa} {sth})"]
      | none => throwError "refused: internal error (missing instHOrElseOfOrElse wrapper)"
    | _ => throwError "refused: malformed instHOrElseOfOrElse application not lowered yet"
  else if n == ``instPowNat then
    match fvarArgs with
    | #[inst] =>
      let some iname := (← get).instNames[inst]?
        | throwError "refused: instPowNat with an unknown instance not lowered yet"
      modify fun s => { s with instNames := s.instNames.insert fvar iname }
      markErased fvar
      return #[]
    | _ => throwError "refused: malformed instPowNat application not lowered yet"
  else if n == ``instHPow then
    match fvarArgs with
    | #[inst, a, b] =>
      let some iname := (← get).instNames[inst]?
        | throwError "refused: instHPow with an unknown instance not lowered yet"
      let helper ←
        if iname == ``instNatPowNat then pure "leanrt_nat_pow"
        else if iname == ``Int.instNatPow then pure "leanrt_int_pow"
        else throwError s!"refused: instHPow at instance {iname} not lowered yet"
      let sa ← useSlot a "pow base"
      let sb ← useSlot b "pow exp"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
    | _ => throwError "refused: malformed instHPow application not lowered yet"
  else if n == ``Nat.cast then
    match fvarArgs with
    | #[inst, a] =>
      if (← get).instNames[inst]? != some ``instNatCastInt then
        throwError "refused: Nat.cast with a non-Int instance not lowered yet"
      let s ← useSlot a "Nat.cast argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError "refused: malformed Nat.cast application not lowered yet"
  else if n == ``Nat.gcd then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "Nat.gcd lhs"
      let sb ← useSlot b "Nat.gcd rhs"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_nat_gcd\" {sa} {sb})"]
    | _ => throwError "refused: malformed Nat.gcd application not lowered yet"
  else if n == ``instHShiftLeftOfShiftLeft || n == ``instHShiftRightOfShiftRight ||
          n == ``instHAndOfAndOp || n == ``instHOrOfOrOp || n == ``instHXorOfXorOp then
    match fvarArgs with
    | #[inst, a, b] =>
      let some iname := (← get).instNames[inst]?
        | throwError s!"refused: {n} with an instance that is not a known constant not lowered yet"
      let some helper := natBitwiseHelper n iname
        | throwError s!"refused: {n} at instance {iname} not lowered yet"
      let sa ← useSlot a "Nat bitwise lhs"
      let sb ← useSlot b "Nat bitwise rhs"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``UInt64.ofNat || n == ``UInt64.instOfNat then
    -- A `UInt64` literal (the `0` of `Repr Float`): the Nat word itself. The route has no `UInt64` arithmetic, so
    -- only a literal that needs no reduction is taken, and only `UInt64.toFloat` reads it.
    match fvarArgs with
    | #[a] =>
      match (← get).natLits[a]? with
      | some v =>
        if v >= (1 : Nat) <<< 62 then
          throwError "refused: UInt64 literal wider than 62 bits not lowered yet"
        let sa ← useSlot a "UInt64 literal"
        modify fun t => { t with slots := t.slots.insert fvar sa, natLits := t.natLits.insert fvar v }
        return #[]
      | none => throwError s!"refused: {n} of a value that is not a literal not lowered yet"
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if let some helper := uintOfNatHelper n then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a s!"{n} argument"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"{helper}\" {sa})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if let some cmp := uintCmpKind n then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a s!"{n} lhs"
      let sb ← useSlot b s!"{n} rhs"
      let d ← slotOf fvar
      notNat
      if cmp == "lt" then return #[s!"(lt {d} {sa} {sb})"]
      else if cmp == "eq" then return #[s!"(eq {d} {sa} {sb})"]
      else return #[s!"(extern {d} \"leanrt_nat_decle\" {sa} {sb})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- DecidableEq Nat: applied to two Nats, a Nat comparison; as a value, a closure over the wrapper.
  else if n == ``instDecidableEqNat then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "Nat equality lhs"
      let sb ← useSlot b "Nat equality rhs"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_nat_deceq\" {sa} {sb})"]
    | #[] =>
      -- Tracked as a Nat instance: `decEq` (the DecidableEq method of Fin's instance) on it is a Nat equality.
      modify fun s => { s with natInsts := s.natInsts.insert fvar }
      let d ← slotOf fvar
      match calls ``instDecidableEqNat with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError "refused: internal error (missing DecidableEq Nat wrapper)"
    | _ => throwError "refused: malformed DecidableEq Nat application not lowered yet"
  -- `decEq inst a b` (the `decEq` of `instDecidableEqFin`'s match): a Nat equality when the instance is the Nat one.
  else if n == ``decEq then
    match fvarArgs with
    | #[inst, a, b] =>
      if !(← get).natInsts.contains inst then
        throwError "refused: decEq with a non-Nat instance not lowered yet"
      let sa ← useSlot a "decEq lhs"
      let sb ← useSlot b "decEq rhs"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_nat_deceq\" {sa} {sb})"]
    | _ => throwError "refused: malformed decEq application not lowered yet"
  -- Char (a UInt32 codepoint, a small Nat): `c = d` (`instDecidableEqChar`) and `c < d` (`Char.instDecidableLt`)
  -- are the Nat compares. The 0-arg instance value is erased (see `isErasedInstance`), so a real value use refuses.
  else if n == ``instDecidableEqChar && fvarArgs.size == 2 then
    match fvarArgs with
    | #[a, b] => do
      let sa ← useSlot a "Char operand"
      let sb ← useSlot b "Char operand"
      let d ← slotOf fvar
      return #[s!"(eq {d} {sa} {sb})"]
    | _ => throwError "refused: malformed instDecidableEqChar application not lowered yet"
  else if n == ``Char.instDecidableLt then
    match fvarArgs with
    | #[a, b] => do
      let sa ← useSlot a "Char operand"
      let sb ← useSlot b "Char operand"
      let d ← slotOf fvar
      return #[s!"(lt {d} {sa} {sb})"]
    | _ => throwError "refused: partial or malformed Char.instDecidableLt application not lowered yet"
  else if n == ``instGetElem?OfGetElemOfDecidable then
    -- The `a[i]!` instance: only its `getElem!` field is used (see the `proj` and apply cases). Its arguments
    -- (the decidable test is a local lambda) are never lowered. Which collection it reads is known by the `GetElem`
    -- instance it wraps: an `Array` and a `List` have nothing in common at run time.
    let names := (← get).constNames
    let kind? := fvarArgs.findSome? fun a => match names[a]? with
      | some ``Array.instGetElemNatLtSize => some "array"
      | some ``List.instGetElemNatLtLength => some "list"
      | _ => none
    match kind? with
    | some kind => modify fun s => { s with getElemBang := s.getElemBang.insert fvar kind }
    | none => throwError "refused: a[i]? or a[i]! of a collection other than Array and List not lowered yet"
    return #[]
  else if isErasedInstance n then
    if fvarArgs.isEmpty then
      if n == ``instAddNat || n == ``instMulNat || n == ``instSubNat || n == ``Nat.instDiv || n == ``Nat.instMod then
        modify fun s => { s with natInsts := s.natInsts.insert fvar }
      if n == ``instAppendString then
        -- Remember string-append instances for `++` dispatch below.
        modify fun s => { s with strAppends := s.strAppends.insert fvar }
      if n == ``List.instAppend then
        modify fun s => { s with listAppends := s.listAppends.insert fvar }
      modify fun s => { s with instNames := s.instNames.insert fvar n }
      markErased fvar
      return #[]
    else
      throwError s!"refused: instance value ({n}) used as a value is not lowered yet"
  -- Recognized BaseIO/IO lift instances: compute them normally (thunk calls)
  -- so downstream code sees values, not erased holes. Applied uses (real args)
  -- refuse. (Marking for liftM-aliasing was removed: the projected bind
  -- closures carry instance-method arities our apply cannot match.)
  else if n == ``instMonadLiftBaseIOEIO || n == ``instMonadLiftT then
    if !fvarArgs.isEmpty then
      throwError s!"refused: applied lift instance ({n}) not lowered yet"
    match calls n with
    | some (idx, arity) =>
      let mut slots : Array Int := #[]
      for x in args do
        match x with
        | .fvar f => slots := slots.push (← argSlot f "lift instance argument")
        | _ => slots := slots.push (-1)
      if slots.size != arity then
        throwError s!"refused: arity mismatch on lift instance ({n}) not lowered yet"
      let d ← slotOf fvar
      notNat
      return #[s!"(call {d} {idx} {" ".intercalate (slots.toList.map toString)})"]
    | none => throwError s!"refused: lift instance ({n}) is not a compiled unit function"
  -- Monad-lift machinery (`liftM`, composed lifts): the projected bind closures
  -- carry instance-method arities our uniform apply cannot match (needs Lean's
  -- closure representation for typeclass methods). Refused with a named reason;
  -- direct IO (saturated print/println, getEnv wrapper) does not need it.
  else if n == ``liftM || n == ``instMonadLiftTOfMonadLift then
    throwError "refused: monad lift (liftM/composed lifts) needs instance-method closures not lowered yet"
  -- `inferInstanceAs x` is the identity (used to shuffle instances): alias it.
  -- `liftM` aliasing was removed (see above), so this only fires for direct
  -- shuffles, which are sound.
  -- `String.decEq a b` / `String.decLt a b` (the `DecidableEq String` and `<` instances, extern in Lean): a
  -- Decidable result is its Bool. Borrowed args; the runtime compares the bytes.
  else if n == ``String.decEq || n == ``String.decidableLT then
    match fvarArgs with
    | #[a, b] => do
      let sa ← useSlot a "string comparison lhs"
      let sb ← useSlot b "string comparison rhs"
      let d ← slotOf fvar
      notNat
      let helper := if n == ``String.decEq then "leanrt_string_eq" else "leanrt_string_lt"
      return #[s!"(extern {d} \"{helper}\" {sa} {sb})"]
    | _ => throwError s!"refused: partial or malformed {n} application not lowered yet"
  -- `Decidable.decide p h`: a Decidable value is its Bool (isTrue/isFalse are 1/0), so this is the identity on `h`.
  else if n == ``Decidable.decide then
    match args.toList with
    | [.erased, .fvar h] => do
      let s ← useSlot h "Decidable.decide argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError "refused: malformed Decidable.decide application not lowered yet"
  -- `Char.ofNatAux n h` / `Char.toNat` / `UInt8.toNat` / `UInt16.toNat` / `UInt32.toNat`: identity on the small Nat payload.
  else if n == ``Char.ofNatAux || n == ``Char.toNat || n == ``UInt8.toNat || n == ``UInt16.toNat || n == ``UInt32.toNat then
    match fvarArgs with
    | #[a] =>
      let s ← useSlot a s!"{n} argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- `Char.ofNat n`: n when it is a valid code point (`Nat.isValidChar`), else '\0'. A literal argument (how a char
  -- literal such as '\n' reaches the code) folds to its constant; any other goes through the runtime check.
  else if n == ``Char.ofNat then
    match fvarArgs with
    | #[a] => do
      let t ← get
      let d ← slotOf fvar
      match t.natLits[a]? with
      | some v =>
        let valid := v < 0xd800 || (0xdfff < v && v < 0x110000)
        return #[s!"(const {d} {if valid then v else 0})"]
      | none =>
        let s ← useSlot a "Char.ofNat argument"
        notNat
        return #[s!"(extern {d} \"leanrt_char_of_nat\" {s})"]
    | _ => throwError "refused: malformed Char.ofNat application not lowered yet"
  -- Append through the generic `HAppend` (`a ++ b`): String (`String.instAppend`) or List (`List.instAppend`).
  else if n == ``instHAppendOfAppend then
    match args.toList with
    | [.erased, .fvar inst, .fvar a, .fvar b] => do
      let t ← get
      let sa ← useSlot a "append lhs"
      let sb ← useSlot b "append rhs"
      let d ← slotOf fvar
      notNat
      if t.strAppends.contains inst then return #[s!"(extern {d} \"leanrt_string_append\" {sa} {sb})"]
      if t.listAppends.contains inst then return #[s!"(extern {d} \"leanrt_list_append\" {sa} {sb})"]
      -- Any other instance that is a value here (`Std.Format.instAppend`, an instance of the program, an instance
      -- parameter): `Append` has one field, so the instance is its `append` function, and `a ++ b` applies it.
      if !t.erased.contains inst then
        if let some si := t.slots[inst]? then
          return #[s!"(apply {d} {si} {sa} {sb})"]
      throwError "refused: non-String/List HAppend (++) not lowered yet"
    -- `++` on Strings as a function value (`instToStringOption` hands it to its lifted body): a closure of the wrapper.
    | [.erased, .fvar inst] => do
      unless (← get).strAppends.contains inst do
        -- The `append` function of an instance that is a value: `++` as a function is that function.
        let t ← get
        if !t.erased.contains inst then
          if let some si := t.slots[inst]? then
            let d ← slotOf fvar
            notNat
            return #[s!"(copy {d} {si})"]
        throwError "refused: non-String HAppend (++) as a function value not lowered yet"
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    | _ => throwError "refused: malformed HAppend application not lowered yet"
  else if n == ``String.length || n == ``String.utf8ByteSize then
    match fvarArgs with
    | #[s0] =>
      let ss ← useSlot s0 s!"{n} string"
      let d ← slotOf fvar
      let helper := if n == ``String.length then "leanrt_string_length" else "leanrt_string_bytesize"
      return #[s!"(extern {d} \"{helper}\" {ss})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``instToStringChar then
    match fvarArgs with
    | #[c0] =>
      let sc ← useSlot c0 "instToStringChar argument"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_char_tostring\" {sc})"]
    | #[] =>
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    | _ => throwError "refused: malformed instToStringChar application not lowered yet"
  else if n == ``String.toList then
    match fvarArgs with
    | #[s0] =>
      let ss ← useSlot s0 s!"{n} string"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_data\" {ss})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- `String.Internal.isPrefixOf p s` (what `String.startsWith s p` was): the prefix comes first.
  else if n == ``String.Internal.isPrefixOf then
    match fvarArgs with
    | #[p0, s0] =>
      let ss ← useSlot s0 "String.startsWith string"
      let sp ← useSlot p0 "String.startsWith prefix"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_string_startswith\" {ss} {sp})"]
    | _ => throwError "refused: malformed String.startsWith application not lowered yet"
  else if n == ``String.toInt? then
    match fvarArgs with
    | #[s0] =>
      let ss ← useSlot s0 "String.toInt? string"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_toint\" {ss})"]
    | _ => throwError "refused: malformed String.toInt? application not lowered yet"
  else if n == ``String.Internal.drop then
    match fvarArgs with
    | #[s0, k] =>
      let ss ← useSlot s0 "String.drop string"
      let sk ← useSlot k "String.drop count"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_drop\" {ss} {sk})"]
    | _ => throwError "refused: malformed String.drop application not lowered yet"
  else if n == ``panicCore then
    -- `panic msg`: Lean prints the message on stderr and goes on with the `Inhabited` default.
    match fvarArgs with
    | #[i0, m0] =>
      let si ← useSlot i0 "panicCore default"
      let sm ← useSlot m0 "panicCore message"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_panic_msg\" {si} {sm})"]
    | _ =>
      -- The default is a function (a panic in a state monad) and the call gives it its arguments: `panicCore`
      -- returns the default, which is then applied to the rest.
      if fvarArgs.size > 2 then
        let si ← useSlot fvarArgs[0]! "panicCore default"
        let sm ← useSlot fvarArgs[1]! "panicCore message"
        let mut rest : Array Nat := #[]
        for a in fvarArgs.extract 2 fvarArgs.size do
          rest := rest.push (← useSlot a "panicCore argument")
        let t ← freshSlot
        let d ← slotOf fvar
        notNat
        return #[s!"(extern {t} \"leanrt_panic_msg\" {si} {sm})",
                 s!"(apply {d} {t} {" ".intercalate (rest.toList.map toString)})"]
      throwError "refused: malformed panicCore application not lowered yet"
  else if n == ``String.toNat? then
    match fvarArgs with
    | #[s0] =>
      let ss ← useSlot s0 "String.toNat? string"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_tonat\" {ss})"]
    | _ => throwError "refused: malformed String.toNat? application not lowered yet"
  else if n == ``instToStringString then
    match fvarArgs with
    | #[s0] =>
      let s ← useSlot s0 "instToStringString argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | #[] =>
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    | _ => throwError "refused: malformed instToStringString application not lowered yet"
  else if n == ``instToStringNat || n == ``instToStringInt then
    let helper := if n == ``instToStringNat then "leanrt_usize_repr" else "leanrt_int_tostring"
    match fvarArgs with
    | #[a0] =>
      let sa ← useSlot a0 s!"{n} argument"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"{helper}\" {sa})"]
    | #[] =>
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Array.toList then
    match fvarArgs with
    | #[a0] =>
      let sa ← useSlot a0 "Array.toList array"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_tolist\" {sa})"]
    | _ => throwError "refused: malformed Array.toList application not lowered yet"
  -- Arrays. Every argument of a leanrt_array_* helper is owned by the helper: the lowering moves an
  -- argument that dies at the call and incs the others, so the helper may update an exclusive array in place.
  -- Array.size yields a Nat (no notNat); the others yield an array or an element (notNat).
  else if n == ``Array.mkEmpty then
    match fvarArgs with
    | #[c] =>
      let sc ← useSlot c "Array.mkEmpty capacity"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_mk_empty\" {sc})"]
    | _ => throwError "refused: malformed Array.mkEmpty application not lowered yet"
  -- `mkArray n v`: one allocation of n slots holding v (the runtime shares v among them).
  else if n == ``Array.replicate then
    match fvarArgs with
    | #[c, v] =>
      let sc ← useSlot c "mkArray size"
      let sv ← useSlot v "mkArray element"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_mk\" {sc} {sv})"]
    | _ => throwError "refused: malformed mkArray application not lowered yet"
  else if n == ``Array.push then
    match fvarArgs with
    | #[a, x] =>
      let sa ← useSlot a "Array.push array"
      let sx ← useSlot x "Array.push element"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_push\" {sa} {sx})"]
    | _ => throwError "refused: malformed Array.push application not lowered yet"
  -- `Array.get! [Inhabited α] a i`: the Inhabited instance is its default value (a one-field structure is the
  -- field itself), so the helper takes (array, index, default) like getD, and prints the panic when out of range.
  else if n == ``Array.get!Internal then
    match fvarArgs with
    | #[inst, a, i] =>
      let si ← useSlot i "Array.get! index"
      let sa ← useSlot a "Array.get! array"
      let sv ← useSlot inst "Array.get! default"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_get_bang\" {sa} {si} {sv})"]
    | _ => throwError "refused: malformed Array.get! application not lowered yet"
  else if n == ``Array.pop then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "Array.pop array"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_pop\" {sa})"]
    | _ => throwError "refused: malformed Array.pop application not lowered yet"
  else if n == ``Array.size then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "Array.size array"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_array_size\" {sa})"]
    | _ => throwError "refused: malformed Array.size application not lowered yet"
  else if n == ``Array.getInternal then
    match fvarArgs with
    | #[a, i] =>
      let sa ← useSlot a "Array.get array"
      let si ← useSlot i "Array.get index"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_get\" {sa} {si})"]
    | _ => throwError "refused: malformed Array.get application not lowered yet"
  else if n == ``Array.getD then
    match fvarArgs with
    | #[a, i, v] =>
      let sa ← useSlot a "Array.getD array"
      let si ← useSlot i "Array.getD index"
      let sv ← useSlot v "Array.getD default"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_getd\" {sa} {si} {sv})"]
    | _ => throwError "refused: malformed Array.getD application not lowered yet"
  else if n == ``Array.set || n == ``Array.set! then
    match fvarArgs with
    | #[a, i, x] =>
      let sa ← useSlot a "Array.set array"
      let si ← useSlot i "Array.set index"
      let sx ← useSlot x "Array.set element"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_set\" {sa} {si} {sx})"]
    | _ => throwError "refused: malformed Array.set application not lowered yet"
  else if n == ``Array.swap then
    match fvarArgs with
    | #[a, i, j] =>
      let sa ← useSlot a "Array.swap array"
      let si ← useSlot i "Array.swap index 1"
      let sj ← useSlot j "Array.swap index 2"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_swap\" {sa} {si} {sj})"]
    | _ => throwError "refused: malformed Array.swap application not lowered yet"
  -- `String.push s c` (Char as its UInt32 codepoint): UTF-8 encoded by the runtime.
  else if n == ``String.push then
    match fvarArgs with
    | #[a, c] =>
      let sa ← useSlot a "string push target"
      let sc ← useSlot c "string push char"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_push\" {sa} {sc})"]
    | _ => throwError "refused: malformed String.push application not lowered yet"
  -- `USize.ofNatLT n h` / `UInt*.ofNatCore n h` (the proof is erased): the value itself, as Nat.
  else if n == ``USize.ofNatLT || n == ``UInt8.ofNatLT || n == ``UInt16.ofNatLT || n == ``UInt32.ofNatLT then
    match fvarArgs with
    | #[a] | #[a, _] =>
      let s ← useSlot a s!"{n} argument"
      modify fun t => { t with slots := t.slots.insert fvar s }
      return #[]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- `String.atEnd s p`: the position is at or past the end (a Bool).
  else if n == ``String.Pos.Raw.atEnd then
    match fvarArgs with
    | #[s0, p] =>
      let ss ← useSlot s0 "String.atEnd string"
      let sp ← useSlot p "String.atEnd position"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_string_atend\" {ss} {sp})"]
    | _ => throwError "refused: malformed String.atEnd application not lowered yet"
  -- `String.get s p`, `String.next s p`, `String.prev s p`: UTF-8 decoding in the runtime.
  else if n == ``String.Pos.Raw.get || n == ``String.Pos.Raw.next || n == ``String.Pos.Raw.prev then
    match fvarArgs with
    | #[s0, p] =>
      let ss ← useSlot s0 "String position argument"
      let sp ← useSlot p "String position"
      let d ← slotOf fvar
      let helper := if n == ``String.Pos.Raw.get then "leanrt_string_get" else if n == ``String.Pos.Raw.next then "leanrt_string_next" else "leanrt_string_prev"
      return #[s!"(extern {d} \"{helper}\" {ss} {sp})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- `USize.repr n` (what `toString` on a Nat reaches): the decimal String of the word.
  else if n == ``USize.repr || n == natReprFast then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a "USize.repr argument"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_usize_repr\" {sa})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  -- `String.extract s b e` (byte positions): the substring.
  else if n == ``String.Pos.Raw.extract then
    match fvarArgs with
    | #[s0, b, e] =>
      let ss ← useSlot s0 "String.extract string"
      let sb ← useSlot b "String.extract begin"
      let se ← useSlot e "String.extract end"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_extract\" {ss} {sb} {se})"]
    | _ => throwError "refused: malformed String.extract application not lowered yet"
  -- `String.append` direct calls (same shape minus the instance wrapper).
  else if n == ``String.append then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a "string append lhs"
      let sb ← useSlot b "string append rhs"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_append\" {sa} {sb})"]
    | _ => throwError "refused: malformed String.append application not lowered yet"
  -- `IO.println msg world` (saturated): the message's `ToString` instance is applied first (`shownSlot`), so the
  -- runtime is handed a String; it builds an `EStateM.Result.ok`.
  -- Unsaturated (`IO.println msg`, missing world) becomes a pap of the
  -- synthetic `__io_println` wrapper (same for print/getEnv below).
  else if n == ``IO.println || n == ``IO.eprintln then
    let helper := if n == ``IO.println then "leanrt_io_println" else "leanrt_io_eprintln"
    match args.toList with
    | [.erased, .fvar inst, .fvar msg, .fvar world] => do
      let (pre, sm) ← shownSlot inst msg s!"{n}"
      let sw ← useSlot world s!"{n} world"
      let d ← slotOf fvar
      notNat
      return pre ++ #[s!"(extern {d} \"{helper}\" {sm} {sw})"]
    | [.erased, .fvar inst, .fvar msg] => do
      let (pre, sm) ← shownSlot inst msg s!"{n}"
      let d ← slotOf fvar
      notNat
      match calls n with
      | some (wi, wa) => return pre ++ #[s!"(pap {d} {wi} {wa} {sm})"]
      | none => throwError s!"refused: internal error (missing {n} wrapper)"
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Id.instMonad then
    modify fun s => { s with idMonads := s.idMonads.insert fvar }
    markErased fvar
    return #[]
  else if n == ``StateT.instMonad then
    modify fun s => { s with stateTMonads := s.stateTMonads.insert fvar }
    markErased fvar
    return #[]
  else if n == ``instMonadStateOfStateTOfMonad || n == ``instMonadStateOfMonadStateOf then
    modify fun s => { s with stateTMonadStates := s.stateTMonadStates.insert fvar }
    markErased fvar
    return #[]
  else if n == ``modify then
    match fvarArgs with
    | #[_inst, fn] =>
      let sfn ← useSlot fn "modify fn"
      let d ← slotOf fvar
      notNat
      match calls ``modify with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sfn})"]
      | none => throwError "refused: internal error (missing StateT.modify wrapper)"
    -- Applied to the state as well (the action run at once, in a function that takes the state as its last
    -- parameter): the wrapper called with both.
    | #[_inst, fn, st] =>
      let sfn ← useSlot fn "modify fn"
      let sst ← useSlot st "modify state"
      let d ← slotOf fvar
      notNat
      match calls ``modify with
      | some (wi, _) => return #[s!"(call {d} {wi} {sfn} {sst})"]
      | none => throwError "refused: internal error (missing StateT.modify wrapper)"
    | _ => throwError "refused: malformed modify application not lowered yet"
  else if n == ``get then
    let d ← slotOf fvar
    notNat
    match calls ``get with
    | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
    | none => throwError "refused: internal error (missing StateT.get wrapper)"
  else if n == ``set then
    match fvarArgs with
    | #[_inst, st] =>
      let sst ← useSlot st "set state"
      let d ← slotOf fvar
      notNat
      match calls ``set with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sst})"]
      | none => throwError "refused: internal error (missing StateT.set wrapper)"
    | _ => throwError "refused: malformed set application not lowered yet"
  else if n == ``StateT.run then
    match fvarArgs with
    | #[act, st] =>
      let sact ← useSlot act "StateT.run action"
      let sst ← useSlot st "StateT.run state"
      let d ← slotOf fvar
      notNat
      return #[s!"(apply {d} {sact} {sst})"]
    | _ => throwError "refused: malformed StateT.run application not lowered yet"
  else if n == ``Array.filter then
    match fvarArgs with
    | #[pred, arr, start, stop] =>
      let spred ← useSlot pred "Array.filter pred"
      let sarr ← useSlot arr "Array.filter array"
      let sstart ← useSlot start "Array.filter start"
      let sstop ← useSlot stop "Array.filter stop"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_filter\" {sarr} {spred} {sstart} {sstop})"]
    | _ => throwError "refused: malformed Array.filter application not lowered yet"
  else if n == ``Array.any then
    match fvarArgs with
    | #[arr, pred, start, stop] =>
      let sarr ← useSlot arr "Array.any array"
      let spred ← useSlot pred "Array.any pred"
      let sstart ← useSlot start "Array.any start"
      let sstop ← useSlot stop "Array.any stop"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_array_any\" {sarr} {spred} {sstart} {sstop})"]
    | _ => throwError "refused: malformed Array.any application not lowered yet"
  else if n == ``Array.findIdx? then
    match fvarArgs with
    | #[pred, arr] =>
      let sarr ← useSlot arr "Array.findIdx? array"
      let spred ← useSlot pred "Array.findIdx? pred"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_array_find_idx\" {sarr} {spred})"]
    | _ => throwError "refused: malformed Array.findIdx? application not lowered yet"
  else if n == ``String.intercalate then
    match fvarArgs with
    | #[sep, xs] =>
      let ssep ← useSlot sep "String.intercalate sep"
      let sxs ← useSlot xs "String.intercalate list"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_string_intercalate\" {ssep} {sxs})"]
    | _ => throwError "refused: malformed String.intercalate application not lowered yet"
  else if n == ``Std.HashMap.fold then
    match fvarArgs with
    | #[_beq, _hash, fn, init, m] =>
      let sfn ← useSlot fn "HashMap.fold fn"
      let sinit ← useSlot init "HashMap.fold init"
      let sm ← useSlot m "HashMap.fold map"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_hashmap_fold\" {sfn} {sinit} {sm})"]
    | _ => throwError "refused: malformed Std.HashMap.fold application not lowered yet"
  else if n == ``Std.HashMap.toList || n == ``Std.HashSet.toList then
    let helper := if n == ``Std.HashMap.toList then "leanrt_hashmap_tolist" else "leanrt_array_tolist"
    match fvarArgs with
    | #[_beq, _hash, m] =>
      let sm ← useSlot m s!"{n} collection"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"{helper}\" {sm})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Lean.Name.mkSimple then
    match fvarArgs with
    | #[s] =>
      let ss ← useSlot s "Name.mkSimple string"
      let anon ← freshSlot
      let d ← slotOf fvar
      notNat
      return #[s!"(const {anon} 0)", s!"(ctor {d} 1 {anon} {ss})"]
    | _ => throwError "refused: malformed Lean.Name.mkSimple application not lowered yet"
  else if n == ``Lean.Name.str._override || n == ``Lean.Name.num._override then
    let tag := if n == ``Lean.Name.str._override then 1 else 2
    match fvarArgs with
    | #[pre, arg] =>
      let sp ← useSlot pre s!"{n} prefix"
      let sa ← useSlot arg s!"{n} arg"
      let d ← slotOf fvar
      notNat
      return #[s!"(ctor {d} {tag} {sp} {sa})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Lean.Name.beq || n == ``Lean.Name.instBEq then
    match fvarArgs with
    | #[a, b] =>
      let sa ← useSlot a s!"{n} lhs"
      let sb ← useSlot b s!"{n} rhs"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_name_eq\" {sa} {sb})"]
    | #[] =>
      let d ← slotOf fvar
      notNat
      match calls ``Lean.Name.instBEq with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa})"]
      | none => throwError "refused: internal error (missing Lean.Name.instBEq wrapper)"
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Lean.Name.getPrefix then
    match fvarArgs with
    | #[a] =>
      let sa ← useSlot a s!"{n} arg"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_name_prefix\" {sa})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Lean.Name.toString then
    if let some a := fvarArgs[0]? then
      let sa ← useSlot a s!"{n} arg"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_name_tostring\" {sa})"]
    else
      throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``IO.FS.writeFile then
    match args.toList with
    | [.fvar path, .fvar content, .fvar world] => do
      let sp ← useSlot path "writeFile path"
      let sc ← useSlot content "writeFile content"
      let sw ← useSlot world "writeFile world"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_io_write_file\" {sp} {sc} {sw})"]
    | [.fvar path, .fvar content] => do
      let sp ← useSlot path "writeFile path"
      let sc ← useSlot content "writeFile content"
      let d ← slotOf fvar
      notNat
      match calls ``IO.FS.writeFile with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sp} {sc})"]
      | none => throwError "refused: internal error (missing writeFile wrapper)"
    | _ => throwError "refused: malformed IO.FS.writeFile application not lowered yet"
  else if n == ``Std.HashMap.emptyWithCapacity || n == ``Std.HashSet.emptyWithCapacity ||
          n == ``Std.HashMap.instEmptyCollection || n == ``Std.HashSet.instEmptyCollection then
    let d ← slotOf fvar
    notNat
    return #[s!"(extern {d} \"leanrt_hashmap_empty\")"]
  else if n == ``Std.HashMap.size || n == ``Std.HashSet.size then
    match fvarArgs with
    | #[m] | #[_, _, m] =>
      let sm ← useSlot m s!"{n} map"
      let d ← slotOf fvar
      return #[s!"(extern {d} \"leanrt_hashmap_size\" {sm})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Std.HashMap.insert then
    match fvarArgs with
    | #[beq, _hash, m, k, v] =>
      let sm ← useSlot m "HashMap.insert map"
      let sk ← useSlot k "HashMap.insert key"
      let sv ← useSlot v "HashMap.insert val"
      let d ← slotOf fvar
      notNat
      let (bOps, sb) ← match (← get).beqInsts[beq]? with
        | some ``instDecidableEqNat | some ``instDecidableEqBool | some ``instDecidableEqChar | some ``instDecidableEqString =>
          let z ← freshSlot
          pure (#[s!"(const {z} 0)"], z)
        | _ => pure (#[], ← useSlot beq "HashMap.insert beq")
      return bOps ++ #[s!"(extern {d} \"leanrt_hashmap_insert\" {sb} {sm} {sk} {sv})"]
    | _ => throwError "refused: malformed Std.HashMap.insert application not lowered yet"
  else if n == ``Std.HashMap.get? || n == ``Std.HashMap.contains || n == ``Std.HashSet.insert || n == ``Std.HashSet.contains then
    let helper :=
      if n == ``Std.HashMap.get? then "leanrt_hashmap_get_opt"
      else if n == ``Std.HashMap.contains then "leanrt_hashmap_contains"
      else if n == ``Std.HashSet.insert then "leanrt_hashset_insert"
      else "leanrt_hashset_contains"
    match fvarArgs with
    | #[beq, _hash, m, k] =>
      let sm ← useSlot m s!"{n} collection"
      let sk ← useSlot k s!"{n} key"
      let d ← slotOf fvar
      notNat
      let (bOps, sb) ← match (← get).beqInsts[beq]? with
        | some ``instDecidableEqNat | some ``instDecidableEqBool | some ``instDecidableEqChar | some ``instDecidableEqString =>
          let z ← freshSlot
          pure (#[s!"(const {z} 0)"], z)
        | _ => pure (#[], ← useSlot beq s!"{n} beq")
      return bOps ++ #[s!"(extern {d} \"{helper}\" {sb} {sm} {sk})"]
    | _ => throwError s!"refused: malformed {n} application not lowered yet"
  else if n == ``Std.HashMap.getD then
    match fvarArgs with
    | #[beq, _hash, m, k, dflt] =>
      let sm ← useSlot m "HashMap.getD map"
      let sk ← useSlot k "HashMap.getD key"
      let sd ← useSlot dflt "HashMap.getD default"
      let d ← slotOf fvar
      notNat
      let (bOps, sb) ← match (← get).beqInsts[beq]? with
        | some ``instDecidableEqNat | some ``instDecidableEqBool | some ``instDecidableEqChar | some ``instDecidableEqString =>
          let z ← freshSlot
          pure (#[s!"(const {z} 0)"], z)
        | _ => pure (#[], ← useSlot beq "HashMap.getD beq")
      return bOps ++ #[s!"(extern {d} \"leanrt_hashmap_get_d\" {sb} {sm} {sk} {sd})"]
    | _ => throwError "refused: malformed Std.HashMap.getD application not lowered yet"
  else if n == ``IO.FS.readFile then
    match args.toList with
    | [.fvar path, .fvar world] => do
      let sp ← useSlot path "readFile path"
      let sw ← useSlot world "readFile world"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_io_read_file\" {sp} {sw})"]
    | [.fvar path] => do
      let sp ← useSlot path "readFile path"
      let d ← slotOf fvar
      notNat
      match calls ``IO.FS.readFile with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sp})"]
      | none => throwError "refused: internal error (missing readFile wrapper)"
    | _ => throwError "refused: malformed IO.FS.readFile application not lowered yet"
  -- `IO.print`: same shapes as println, without the newline.
  else if n == ``IO.print then
    match args.toList with
    | [.erased, .fvar inst, .fvar msg, .fvar world] => do
      let (pre, sm) ← shownSlot inst msg "IO.print"
      let sw ← useSlot world "print world"
      let d ← slotOf fvar
      notNat
      return pre ++ #[s!"(extern {d} \"leanrt_io_print\" {sm} {sw})"]
    | [.erased, .fvar inst, .fvar msg] => do
      let (pre, sm) ← shownSlot inst msg "IO.print"
      let d ← slotOf fvar
      notNat
      match calls ``IO.print with
      | some (wi, wa) => return pre ++ #[s!"(pap {d} {wi} {wa} {sm})"]
      | none => throwError "refused: internal error (missing print wrapper)"
    | _ => throwError "refused: malformed IO.print application not lowered yet"
  -- `IO.getEnv name` (unsaturated, missing world): pap of the wrapper.
  else if n == ``IO.getEnv then
    match args.toList with
    | [.fvar name] => do
      let sn ← useSlot name "getEnv var"
      let d ← slotOf fvar
      notNat
      match calls ``IO.getEnv with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sn})"]
      | none => throwError "refused: internal error (missing getEnv wrapper)"
    | _ => throwError "refused: malformed IO.getEnv application not lowered yet"
  -- `IO.sleep ms` (unsaturated, missing world): pap of the wrapper. The UInt32
  -- payload flows as a small Nat. Saturated `IO.sleep ms world` goes direct.
  else if n == ``IO.sleep then
    match args.toList with
    | [.fvar ms] => do
      let sm ← useSlot ms "sleep ms"
      let d ← slotOf fvar
      notNat
      match calls ``IO.sleep with
      | some (wi, wa) => return #[s!"(pap {d} {wi} {wa} {sm})"]
      | none => throwError "refused: internal error (missing sleep wrapper)"
    | [.fvar ms, .fvar world] => do
      let sm ← useSlot ms "sleep ms"
      let sw ← useSlot world "sleep world"
      let d ← slotOf fvar
      notNat
      return #[s!"(extern {d} \"leanrt_io_sleep\" {sm} {sw})"]
    | _ => throwError "refused: malformed IO.sleep application not lowered yet"
  else
    -- A call or partial application: resolved by the driver (unknown = extern = refused there).
    -- Positional mapping (the C backend requires equal sizes too): arg[i] fills
    -- slot[i]; erased/type args emit -1 (skipped at copy time, never read).
    match calls n with
    | some (idx, arity) =>
      if args.size != arity then
        if args.size < arity then
          -- Partial application: capture positionally (with -1 for erased spots).
          let mut slots : Array Int := #[]
          let mut pre : Array String := #[]
          for h : i in [0:args.size] do
            match args[i] with
            | .fvar f =>
              let (ops, sl) ← callArg calls n i f "call argument"
              pre := pre ++ ops
              slots := slots.push sl
            | _ => slots := slots.push (-1)
          let d ← slotOf fvar
          notNat
          return pre.push s!"(pap {d} {idx} {arity} {" ".intercalate (slots.toList.map toString)})"
        else
          -- Over-application (`((f a b) c d)` flattened): pap the first `arity`
          -- args into a temp closure, then apply the rest into dst. Positional
          -- split keeps erased alignment.
          let mut caps : Array Int := #[]
          let mut pre : Array String := #[]
          for i in List.range arity do
            match args[i]? with
            | some (.fvar f) =>
              let (ops, sl) ← callArg calls n i f "call argument"
              pre := pre ++ ops
              caps := caps.push sl
            | _ => caps := caps.push (-1)
          let mut rest : Array Int := #[]
          for i in List.range (args.size - arity) do
            match args[arity + i]? with
            | some (.fvar f) =>
              -- The rest goes to the closure the call returns, which may read a dictionary: `Id.instMonad` as its
              -- value, and an `Except`/`Option` one (which has none) is refused.
              if let some (ops, sd) ← idDictSlot calls f then
                pre := pre ++ ops
                rest := rest.push (Int.ofNat sd)
              else
                if let some kind := exceptDictKind (← get) f then
                  throwError "refused: the {kind} dictionary of Except/Option is passed to the closure {n} returns: it has no value at run time, not lowered yet"
                rest := rest.push (← argSlot f "call argument")
            | _ => rest := rest.push (-1)
          let d ← slotOf fvar
          notNat
          let tmp ← freshSlot
          return pre ++ #[s!"(pap {tmp} {idx} {arity} {" ".intercalate (caps.toList.map toString)})",
            s!"(apply {d} {tmp} {" ".intercalate (rest.toList.map toString)})"]
      let mut slots : Array Int := #[]
      let mut pre : Array String := #[]
      for h : i in [0:args.size] do
        match args[i] with
        | .fvar f =>
          let (ops, sl) ← callArg calls n i f "call argument"
          pre := pre ++ ops
          slots := slots.push sl
        | _ => slots := slots.push (-1)  -- erased position: skipped at copy time
      let d ← slotOf fvar
      -- Calls do NOT block (unboxed): the ub twin runs them via the boxed path
      -- with unbox-or-bail, so usage-based inference stays sound.
      return pre.push s!"(call {d} {idx} {" ".intercalate (slots.toList.map toString)})"
    | none =>
      if isIOAction n then
        throwError s!"refused: IO action ({n}) needs World threading and bind (EStateM) not lowered yet"
      else
        throwError s!"refused: reference to {n} is not a compiled unit function"

/-- Emit a `Code` tree to dump lines. `calls` resolves unit references. -/
private partial def emitCode (calls : Name → Option (Nat × Nat)) : Code → ExportM (Array String) :=
  go
where
  go : Code → ExportM (Array String)
  | .let decl k => do
    let here ← emitLet calls decl.fvarId decl.value
    return here ++ (← go k)
  | .fun d _ =>
    -- Local functions cannot survive here: the LCNF pipeline runs lambda lifting
    -- before `saveMono` (verified: no `.fun` in real `LCNF.compile` output), so
    -- this is an unreachable safety net, not a supported shape.
    throwError s!"refused: local function ({d.binderName}) is a closure, not lowered yet"
  | .jp d k => do
    let lab ← freshLabel
    let mut ps := #[]
    for p in d.params do
      ps := ps.push (← slotOf p.fvarId)
    modify fun s => { s with jps := s.jps.insert d.fvarId (lab, ps) }
    -- The continuation runs first and jumps to the label; the body follows it (falling into the body from
    -- above would run it before its arguments are copied).
    let mut out := (← go k)
    out := out.push s!"(label {lab})"
    out := out ++ (← go d.value)
    return out
  | .jmp f args => do
    let t ← get
    match t.jps[f]? with
    | none => throwError "refused: jump to an unknown join point not lowered yet"
    | some (lab, ps) =>
      let vs := valueArgs args
      if vs.size != ps.size then
        throwError "refused: join-point arity mismatch not lowered yet"
      -- Copies are positional slot assignments; `(copy ...)` is an owned move
      -- (struct copy + inc, with the lowering's dec-before-write releasing dst-old).
      let mut lines := #[]
      for pv in ps.zip vs do
        match pv with
        | (p, v) =>
          let s ← useSlot v "join-point argument"
          if p != s then
            lines := lines.push s!"(copy {p} {s})"
      lines := lines.push s!"(goto {lab})"
      return lines
  | .cases c => emitCases calls c
  | .return f => do
    let s ← useSlot f "return"
    return #[s!"(return {s})"]
  | .unreach _ =>
    -- Unreachable code (e.g. after a panic or in a dead arm the simplifier kept):
    -- the lowering traps on it, like the generic path.
    return #["(unreachable)"]

/-- Emit a `cases`: Nat.zero/succ and Bool.false/true only. Dispatches on the
arm constructor names (the scrutinee type is unreliable after erasure: a
`decide`-coerced Bool can carry type `Nat`). -/
private partial def emitCases (calls : Name → Option (Nat × Nat)) (c : Cases) :
    ExportM (Array String) := do
  let d ← useSlot c.discr "scrutinee"
  let ctorNames := c.alts.toList.map fun
    | .alt n _ _ => some n
    | .default _ => none
  if ctorNames.any (fun | some n => n == ``Int.ofNat || n == ``Int.negSucc | none => false) then
    -- Int: a value is `ofNat n` when it is not negative (n is the value, the Nat word) and `negSucc n` when it is
    -- (n is its magnitude minus one). The switch is on the runtime's negativity test.
    let mut ofArm : Option (Array String) := none
    let mut negArm : Option (Array String) := none
    let mut dOps : Option (Array String) := none
    for alt in c.alts do
      match alt with
      | .alt n ps k =>
        if n == ``Int.ofNat then
          let p ← match ps with
            | #[p] => slotOf p.fvarId
            | _ => throwError "refused: malformed Int.ofNat arm not lowered yet"
          let body ← emitCode calls k
          ofArm := some (#[s!"(extern {p} \"leanrt_int_tonat\" {d})"] ++ body)
        else if n == ``Int.negSucc then
          let p ← match ps with
            | #[p] => slotOf p.fvarId
            | _ => throwError "refused: malformed Int.negSucc arm not lowered yet"
          let body ← emitCode calls k
          let a ← freshSlot
          let one ← freshSlot
          negArm := some (#[s!"(extern {a} \"leanrt_int_natabs\" {d})", s!"(const {one} 1)", s!"(sub {p} {a} {one})"] ++ body)
        else
          throwError s!"refused: constructor {n} of Int not lowered yet"
      | .default k => dOps := some (← emitCode calls k)
    let neg ← freshSlot
    let f := ofArm.orElse (fun _ => dOps)
    let g := negArm.orElse (fun _ => dOps)
    match f, g with
    | some f, some g =>
      return #[s!"(extern {neg} \"leanrt_int_isneg\" {d})", s!"(switch {neg} (body (case 0"] ++ f ++ #[s!") (case 1"] ++ g ++ #[s!") (default (unreachable))))"]
    | _, _ => throwError "refused: Int cases without both arms not lowered yet"
  let isNat := ctorNames.all (fun | some n => n == ``Nat.zero || n == ``Nat.succ | none => true)
  let isBool := ctorNames.all (fun | some n => n == ``Bool.false || n == ``Bool.true | none => true)
  if isNat && !isBool then
    let mut zeroOps : Option (Array String) := none
    let mut succArm : Option (Nat × Array String) := none
    for alt in c.alts do
      match alt with
      | .alt n ps k =>
        if n == ``Nat.zero then
          if ps.size != 0 then throwError "refused: malformed Nat.zero arm not lowered yet"
          zeroOps := some (← emitCode calls k)
        else if n == ``Nat.succ then
          match ps with
          | #[p] =>
            -- Bind the predecessor slot BEFORE emitting the arm body.
            let ps ← slotOf p.fvarId
            succArm := some (ps, (← emitCode calls k))
          | _ => throwError "refused: malformed Nat.succ arm not lowered yet"
        else
          throwError s!"constructor {n} of Nat not lowered yet"
      | .default _ => throwError "refused: default arm on Nat not lowered yet (want zero/succ)"
    match zeroOps, succArm with
    | some z, some (ps, s) =>
      -- p = d - 1 (d ≥ 1 on this arm). Arms nest their bodies:
      -- (switch D (body (case 0 Z...) (default (const 1) (sub P D 1) S...))).
      let one ← freshSlot
      let head := #[s!"(switch {d} (body (case 0"] ++ z ++ #[s!") (default", s!"(const {one} 1)", s!"(sub {ps} {d} {one})"] ++ s ++ #[s!")))"]
      return head
    | _, _ => throwError "refused: Nat cases without zero and succ not lowered yet"
  else if isBool && !isNat then
    let mut fOps : Option (Array String) := none
    let mut tOps : Option (Array String) := none
    let mut dOps : Option (Array String) := none
    -- The arm of `false` (or the default that stands for it) is emitted first, whatever the order of the arms: Lean
    -- 4.37 writes `true` first for a `Decidable` test, and the slots are numbered as the arms are emitted (the
    -- proved lowering, `LeanPathB.Proved`, numbers them false first too).
    let rank (a : Alt) : Nat := match a with
      | .alt n _ _ => if n == ``Bool.false then 0 else 2
      | .default _ => if c.alts.any (fun | .alt n _ _ => n == ``Bool.false | _ => false) then 2 else 1
    let ordered := (c.alts.filter (rank · == 0)) ++ (c.alts.filter (rank · == 1)) ++ (c.alts.filter (rank · == 2))
    for alt in ordered do
      match alt with
      | .alt n ps k =>
        if ps.size != 0 then throwError "refused: constructor arm with binders not lowered yet"
        if n == ``Bool.false then fOps := some (← emitCode calls k)
        else if n == ``Bool.true then tOps := some (← emitCode calls k)
        else throwError s!"refused: constructor {n} of Bool not lowered yet"
      | .default k => dOps := some (← emitCode calls k)
    -- Missing arms fall through to the default, or are refused when absent.
    -- A Bool switch with both arms is exhaustive: synthesize an unreachable
    -- default so the C++ fall-off check passes (it is unreachable by construction).
    let f := fOps.orElse (fun _ => dOps)
    let t := tOps.orElse (fun _ => dOps)
    match f, t, dOps with
    | some f, some t, _ =>
      -- No notNat: the scrutinee is a small 0/1 from lt/eq, and a switch on the payload is unboxed-safe.
      -- (A `default` arm stood for the missing one of the two and is emitted there.)
      return #[s!"(switch {d} (body (case 0"] ++ f ++ #[s!") (case 1"] ++ t ++ #[s!") (default (unreachable))))"]
    | _, _, _ => throwError "refused: non-exhaustive Bool cases without default not lowered yet"
  else
    -- General inductives: resolve each arm constructor to its cidx; binders become
    -- field projections. Non-nullary scrutinees need their heap tag first: emit
    -- `(ctag T D)` and switch on T. All-nullary (enum) switches run directly on
    -- the small payload. A missing default is refused unless the arms cover every
    -- constructor (checked against the inductive's numCtors).
    let mut arms : Array (Nat × Array String) := #[]
    let mut dflt : Option (Array String) := none
    let mut hasFields := false
    for alt in c.alts do
      match alt with
      | .alt n ps k =>
        match ← ctorInfoOf n with
        | some (cidx, nfields) =>
          if ps.size != nfields then
            throwError s!"refused: arm {n} binds {ps.size} of {nfields} fields not lowered yet"
          if nfields > 0 then hasFields := true
          -- Bind field slots BEFORE emitting the arm body.
          let mut pslots : Array Nat := #[]
          for p in ps do
            pslots := pslots.push (← slotOf p.fvarId)
          let ops ← emitCode calls k
          -- Then project each field: (proj P D I).
          let mut head : Array String := #[]
          let mut i := 0
          for s in pslots do
            head := head.push s!"(proj {s} {d} {i})"
            i := i + 1
          arms := arms.push (cidx, head ++ ops)
        | none => throwError s!"refused: non-constructor {n} in cases not lowered yet"
      | .default k => dflt := some (← emitCode calls k)
    -- Exhaustiveness: every cidx 0..numCtors-1 present.
    let mut covers : Std.HashSet Nat := {}
    for ac in arms do
      match ac with
      | (cidx, _) => covers := covers.insert cidx
    let mut need := 0
    if let some fst := c.alts[0]? then
      match fst with
      | .alt an _ _ =>
        match (← getEnv).find? an with
        | some (.ctorInfo v) =>
          match (← getEnv).find? v.induct with
          | some (.inductInfo iv) =>
            need := iv.numCtors
            for cn in iv.ctors do
              if let some (.ctorInfo cv) := (← getEnv).find? cn then
                if cv.numFields > 0 then hasFields := true
          | _ => throwError s!"refused: cannot find inductive of {an}"
        | _ => throwError s!"refused: cannot resolve {an}"
      | .default _ => pure ()
    let mut exhaustive := true
    for i in List.range need do
      if !covers.contains i then exhaustive := false
    -- Enum (all-nullary) switches run on the small payload directly and stay
    -- unboxed-compatible; fieldful switches need ctag and block unboxing.
    if hasFields then notNat
    let mut out : Array String := #[]
    if hasFields then
      let t ← freshSlot
      out := out.push s!"(ctag {t} {d})"
      out := out.push s!"(switch {t} (body"
    else
      out := out.push s!"(switch {d} (body"
    for ac in arms do
      match ac with
      | (cidx, ops) =>
        out := out.push s!"(case (const long {cidx})"
        out := out ++ ops
        out := out.push ")"
    match dflt with
    | some dd =>
      -- Exhaustive arms make an explicit default dead: drop it (the C++ switch
      -- falls through, which is unreachable by exhaustiveness). Otherwise emit it.
      if exhaustive then pure () else out := out.push "(default" ++ dd ++ #[")"]
    | none =>
      if exhaustive then
        out := out.push "(default (unreachable))"
      else
        throwError "refused: non-exhaustive cases without default not lowered yet"
    out := out.push "))"
    return out

end

/-- A type the compiler knows nothing of: `lcErased` (a type argument, and until Lean 4.22 also a value of a type
that is a variable) or `lcAny` (such a value since). -/
private def isOpaqueType : Expr → Bool
  | .const ``lcErased _ | .const ``lcAny _ => true
  | _ => false

private def isStateMProd (e : Expr) : Bool :=
  match e with
  | .app (.app (.const ``Prod _) a) _ => isOpaqueType a
  | _ => false

/-- True when `t` is the LCNF-unboxed type of `Pure.pure` for `StateM σ`
(`lcErased → lcAny → σ → Prod lcAny σ`). -/
private def isStateMPureType : Expr → Bool
  | .forallE _ (.const ``lcErased _)
      (.forallE _ a
        (.forallE _ _ ret _) _) _ => isOpaqueType a && isStateMProd ret
  | _ => false

/-- True when `t` is the LCNF-unboxed type of `Bind.bind` for `StateM σ`
(`lcErased → lcErased → (σ → Prod lcAny σ) → (lcAny → σ → Prod lcAny σ) → σ → Prod lcAny σ`). -/
private def isStateMBindType : Expr → Bool
  | .forallE _ (.const ``lcErased _)
      (.forallE _ (.const ``lcErased _)
        (.forallE _ (.forallE _ _ maRet _)
          (.forallE _ (.forallE _ a (.forallE _ _ contRet _) _)
            (.forallE _ _ ret _) _) _) _) _ =>
      isOpaqueType a && isStateMProd maRet && isStateMProd contRet && isStateMProd ret
  | _ => false

/-- True when `t` is the type `Bind.bind` of `Except ε` has once a function is lifted out of a `do` block and its
monad arrives as parameters: `lcErased → lcErased → Except ε lcAny → (lcAny → Except ε lcAny) → Except ε lcAny`.
In the function it was lifted from, the bind was a constant and is lowered directly (`exceptBinds`); here only the
type says what the parameter is. -/
private def isExceptBindType : Expr → Bool
  | .forallE _ (.const ``lcErased _)
      (.forallE _ (.const ``lcErased _)
        (.forallE _ ma
          (.forallE _ (.forallE _ a contRet _) ret _) _) _) _ =>
      isOpaqueType a &&
      ma.getAppFn.isConstOf ``Except && contRet.getAppFn.isConstOf ``Except && ret.getAppFn.isConstOf ``Except
  | _ => false

/-- The same for `Pure.pure` of `Except ε`: `lcErased → lcAny → Except ε lcAny`. -/
private def isExceptPureType : Expr → Bool
  | .forallE _ (.const ``lcErased _) (.forallE _ a ret _) _ => isOpaqueType a && ret.getAppFn.isConstOf ``Except
  | _ => false

/-- Is a parameter of this type a `StateT`/`StateM` dictionary that `emitFun` tracks, and so never reads? -/
private def tracksStateT (t : Expr) : Bool :=
  isStateMBindType t || isStateMPureType t ||
  (t.getAppArgs.any (fun a => a.getAppFn.isConstOf ``StateT || a.getAppFn.isConstOf ``StateM) &&
    (t.getAppFn.isConstOf ``Bind || t.getAppFn.isConstOf ``Pure || t.getAppFn.isConstOf ``Monad))

/-- Is a parameter of this type an `Except`/`Option` dictionary that `emitFun` tracks by its type? -/
private def tracksExcept (t : Expr) : Bool :=
  isExceptBindType t || isExceptPureType t || t.getAppFn.isConstOf ``MonadExcept || t.getAppFn.isConstOf ``MonadExceptOf

/--
Does the function `n` of the unit read its `i`-th parameter at run time? `none` where `n` is not one.

A dictionary that is lowered directly where the monad is known has no value there, and a callee is handed a dummy for
it. That is sound while the callee does nothing with the parameter, or only hands it on to one that does nothing with
it, or tracks it by its type (`tracked`) like the caller. It reads it when it projects a field out of it, applies it,
returns it, or hands it to a closure or a join point. An argument of anything that is not a function of the unit (a
constant the exporter lowers itself) is not a read: there the parameter is an ordinary variable, and the exporter
refuses what it cannot do with it. A recursive call hands the parameter to itself, which reads nothing more (`seen`).
-/
private partial def paramRead (decls : Name → Option Decl) (tracked : Expr → Bool) (seen : List (Name × Nat))
    (n : Name) (i : Nat) : Option Bool :=
  (decls n).map fun d =>
    match d.params[i]? with
    | none => true
    | some p =>
      if tracked p.type || seen.contains (n, i) then false
      else go ((n, i) :: seen) p.fvarId d.code
where
  go (seen : List (Name × Nat)) (x : FVarId) : Code → Bool
    | .let decl k =>
      (match decl.value with
        | .proj _ _ s => s == x
        | .fvar f args => f == x || args.any (fun a => a == .fvar x)
        | .const c _ args =>
          (List.range args.size).any fun j =>
            args[j]! == .fvar x && (paramRead decls tracked seen c j).getD false
        | _ => false) || go seen x k
    | .fun d k | .jp d k => go seen x d.value || go seen x k
    | .jmp _ args => args.any (fun a => a == .fvar x)
    | .cases c => c.discr == x || c.alts.any fun
      | .alt _ _ k => go seen x k
      | .default k => go seen x k
    | .return f => f == x
    | .unreach _ => false

/--
Which instance each parameter of a function is, where every call passes the same one (`instParams`).

An instance bound outside a lambda is hoisted, and when the lambda is lifted it reaches it as a parameter. In the
caller it was a constant (`instMulNat`), which is never a value at run time: an operation on it is lowered directly.
In the lifted function nothing says which constant it was, so its call sites are asked.

`instArgs` lists what each reference to a function of the unit says about its parameters: `some c` where the argument
is the constant `c` (bound in the caller, or a parameter of the caller that is known to be `c`), `none` where it is
anything else that exists at run time (a value computed in the caller, or a parameter the reference leaves for a later
application). An argument that is a parameter of the caller nothing is known about yet (`pending`) says nothing in
this round, and neither does an erased one.
-/
private partial def instArgs (arity : Name → Option Nat) (pending : Std.HashSet FVarId) (env : Std.HashMap FVarId Name)
    (out : Array (Name × Nat × Option Name)) : Code → Array (Name × Nat × Option Name)
  | .let decl k =>
    match decl.value with
    | .const n _ args =>
      let out := Id.run do
        let mut o := out
        for h : i in [0:args.size] do
          if let .fvar f := args[i] then
            if let some c := env[f]? then o := o.push (n, i, some c)
            else if !pending.contains f then o := o.push (n, i, none)
        -- A partial application: the parameters it leaves open are given by whoever applies the closure.
        if let some a := arity n then
          for i in [args.size:a] do
            o := o.push (n, i, none)
        return o
      -- Any constant without arguments: an instance is one, and what else is one is only ever looked up where an
      -- instance is expected. The decision procedures are named as the instances they are.
      let n' := if n == ``Nat.decEq then ``instDecidableEqNat else if n == ``String.decEq then ``instDecidableEqString else n
      let env := if args.isEmpty then env.insert decl.fvarId n' else env
      instArgs arity pending env out k
    | _ => instArgs arity pending env out k
  | .fun d k | .jp d k => instArgs arity pending env (instArgs arity pending env out d.value) k
  | .cases c => c.alts.foldl (fun o alt =>
      match alt with
      | .alt _ _ k => instArgs arity pending env o k
      | .default k => instArgs arity pending env o k) out
  | _ => out

/-- The table of `instArgs`' answers, joined over all references: no entry while nothing is known, `some c` while
every reference seen gives `c`, `none` once two differ or one gives a run-time value. An entry only ever moves in that
direction, and a parameter's entry feeds those of the functions it is passed on to, so the rounds are repeated until
one changes nothing: an instance goes down one lifted lambda a round at worst, and a long `do` block nests its lambdas
as deep as it has statements. A parameter that was `some c` and becomes `none` takes the parameters it was passed on
to with it in the next round (its argument is then no longer `pending` and not in `env`). The roots are called from
outside the unit, so nothing is known of their parameters. -/
private def instParams (decls : Array Decl) (roots : Array Name) : Std.HashMap (Name × Nat) (Option Name) := Id.run do
  let mut table : Std.HashMap (Name × Nat) (Option Name) := {}
  let mut arities : Std.HashMap Name Nat := {}
  for d in decls do
    arities := arities.insert d.name d.params.size
  for d in decls do
    if roots.contains d.name then
      for i in [0:d.params.size] do
        table := table.insert (d.name, i) none
  let mut changed := true
  let mut fuel := 2 * decls.foldl (fun n d => n + d.params.size) 0 + 4
  while changed && fuel > 0 do
    changed := false
    fuel := fuel - 1
    for d in decls do
      let mut env : Std.HashMap FVarId Name := {}
      let mut pending : Std.HashSet FVarId := {}
      for h : i in [0:d.params.size] do
        match table[(d.name, i)]? with
        | some (some c) => env := env.insert d.params[i].fvarId c
        | some none => pure ()
        | none => pending := pending.insert d.params[i].fvarId
      for (callee, i, c) in instArgs (arities[·]?) pending env #[] d.code do
        match table[(callee, i)]?, c with
        | none, _ => table := table.insert (callee, i) c; changed := true
        | some (some c'), some c => if c' != c then table := table.insert (callee, i) none; changed := true
        | some (some _), none => table := table.insert (callee, i) none; changed := true
        | some none, _ => pure ()
  -- Not settled (cannot happen: each entry changes at most twice): claim nothing.
  if changed then return {}
  return table

/-- What `emitFun` takes a parameter of type `t` for, as `LeanPathB/Proved.lean` is told it: the same tests, in the
same order, as at the head of `emitFun`. -/
private def provedParamKind (t : Expr) : Proved.PKind :=
  if isExceptBindType t then .exceptBind
  else if isExceptPureType t then .exceptPure
  else if t.getAppFn.isConstOf ``MonadExcept || t.getAppFn.isConstOf ``MonadExceptOf then .monadExcept
  else if t.getAppFn.isConstOf ``MonadState || t.getAppFn.isConstOf ``MonadStateOf then .stateT
  else if isStateMBindType t || isStateMPureType t then .stateT
  else if t.getAppArgs.any (fun a => a.getAppFn.isConstOf ``StateT || a.getAppFn.isConstOf ``StateM) &&
      (t.getAppFn.isConstOf ``Bind || t.getAppFn.isConstOf ``Pure || t.getAppFn.isConstOf ``Monad) then .stateT
  else .plain

/-- Is this the type of an IO action: a function that ends in an `EStateM.Result` (it takes the world)? -/
private partial def resultIsIO : Expr → Bool
  | .forallE _ _ b _ => resultIsIO b
  | t => t.getAppFn.isConstOf ``EStateM.Result

/-- Lower one compiled `Decl` to a `(fun ...)` form. `calls` resolves unit
references (including synthetic IO wrappers) to dump indices and arities. -/
private def emitFun (calls : Name → Option (Nat × Nat)) (known : Nat → Option Name) (d : Decl) : ExportM String := do
  -- Params take slots 0..P-1 in order, INCLUDING erased ones: LCNF call args
  -- align 1:1 with params (the C backend requires equal sizes too), and erased
  -- positions simply never get meaningful values. Value arguments therefore map
  -- positionally: arg[i] fills slot[i] when it is a `.fvar`.
  for h : pi in [0:d.params.size] do
    let p := d.params[pi]
    let _ ← slotOf p.fvarId
    if let some n := known pi then
      -- The instance every call passes here (`instParams`): as if it were bound in this function.
      if n == ``instAddNat || n == ``instMulNat || n == ``instSubNat || n == ``Nat.instDiv || n == ``Nat.instMod then
        modify fun s => { s with natInsts := s.natInsts.insert p.fvarId }
      if n == ``instAppendString then
        modify fun s => { s with strAppends := s.strAppends.insert p.fvarId }
      if n == ``List.instAppend then
        modify fun s => { s with listAppends := s.listAppends.insert p.fvarId }
      modify fun s => { s with instNames := s.instNames.insert p.fvarId n, constNames := s.constNames.insert p.fvarId n }
    if isExceptBindType p.type then
      modify fun s => { s with exceptBinds := s.exceptBinds.insert p.fvarId }
    else if isExceptPureType p.type then
      modify fun s => { s with exceptPures := s.exceptPures.insert p.fvarId }
    if p.type.getAppFn.isConstOf ``MonadExcept || p.type.getAppFn.isConstOf ``MonadExceptOf then
      modify fun s => { s with exceptMonadExcepts := s.exceptMonadExcepts.insert p.fvarId }
    else if p.type.getAppFn.isConstOf ``MonadState || p.type.getAppFn.isConstOf ``MonadStateOf then
      modify fun s => { s with stateTMonadStates := s.stateTMonadStates.insert p.fvarId }
    else if isStateMBindType p.type then
      modify fun s => { s with stateTBinds := s.stateTBinds.insert p.fvarId }
    else if isStateMPureType p.type then
      modify fun s => { s with stateTPures := s.stateTPures.insert p.fvarId }
    else if p.type.getAppArgs.any (fun a => a.getAppFn.isConstOf ``StateT || a.getAppFn.isConstOf ``StateM) then
      if p.type.getAppFn.isConstOf ``Bind then
        modify fun s => { s with stateTBinds := s.stateTBinds.insert p.fvarId }
      else if p.type.getAppFn.isConstOf ``Pure then
        modify fun s => { s with stateTPures := s.stateTPures.insert p.fvarId }
      else if p.type.getAppFn.isConstOf ``Monad then
        modify fun s => { s with stateTMonads := s.stateTMonads.insert p.fvarId }
  let ops ← emitCode calls d.code
  let s ← get
  let nslots := s.nextSlot
  -- `(params ...)` lists all param slots in order; the C++ side copies args
  -- positionally into slots 0...
  let ps := " ".intercalate ((List.range d.params.size).map toString)
  -- An IO action is never `(unboxed)`: the raw twin of such a function runs a call that does not return a small Nat
  -- (an `EStateM.Result` never is one) and then starts the function again on the boxed path, so what the callee
  -- wrote would be written twice, and twice again for each level of a recursion.
  let ub := if s.allNat && !resultIsIO d.type then " (unboxed)" else ""
  -- Full dotted name as linkage (unique; atoms may contain dots).
  return s!"(fun {d.name} (params {ps}) (locals {nslots}){ub}\n{"\n".intercalate ops.toList})"

/-- The compiled unit: dump index, arity, and LCNF decl per name. -/
structure CompUnit where
  order : Array Name := #[]
  arity : Std.HashMap Name Nat := {}
  decls : Std.HashMap Name Decl := {}

end Export

namespace Export

/-- Does a type take an instance argument (a generic definition)? -/
private partial def hasInstBinder : Expr → Bool
  | .forallE _ _ b bi => bi.isInstImplicit || hasInstBinder b
  | _ => false

private def isSpecInstance (n : Name) : Bool :=
  isErasedInstance n || n == ``Except.instMonad || n == ``instMonadOption || n == ``instAlternativeOption || n == exceptAppName || n == exceptFunName ||
  n == ``Except.bind || n == ``Except.pure || n == ``Except.error || n == ``Except.map ||
  n == ``Id.instMonad || n == ``StateT.instMonad || n == ``instMonadStateOfStateTOfMonad || n == ``instMonadStateOfMonadStateOf ||
  n == ``List.instForIn'InferInstanceMembershipOfMonad || n == ``Array.instForIn'InferInstanceMembershipOfMonad || n == ``instMonadExceptOfExcept || n == ``instMonadExceptOfMonadExceptOf ||
  n == ``instNatPowNat || n == ``Int.instNatPow

/-- Specialize a lifted lambda to the instance constant bound to one of its arguments. A `let f := g x ..` where `g`
is a lambda of the batch and an argument is an instance constant (`instMulNat` and friends) gets a copy of `g`
with that parameter bound to the constant, so arithmetic inside sees a known instance. The original stays for
other uses. -/
private partial def specCode (lams : Std.HashMap Name Decl) (insts : Std.HashMap FVarId Name) (code : Code) :
    StateM (Array Decl × Std.HashMap String Name) Code := do
  match code with
  | .let decl k =>
    let insts := match decl.value with
      | .const n _ args =>
        if (valueArgs args).isEmpty && isSpecInstance n then insts.insert decl.fvarId n
        else if n == ``instPowNat then
          match valueArgs args with
          | #[inst] => match insts[inst]? with | some iname => insts.insert decl.fvarId iname | none => insts
          | _ => insts
        else insts
      | .proj _ i s =>
        match insts[s]? with
        | some sn =>
          if sn == ``Except.instMonad || sn == ``instMonadOption then
            if i == 0 then insts.insert decl.fvarId exceptAppName
            else if i == 1 then insts.insert decl.fvarId ``Except.bind
            else insts
          else if sn == ``instAlternativeOption then
            if i == 0 then insts.insert decl.fvarId exceptAppName else insts
          else if sn == exceptAppName then
            if i == 0 then insts.insert decl.fvarId exceptFunName
            else if i == 1 then insts.insert decl.fvarId ``Except.pure
            else insts
          else if sn == exceptFunName then
            if i == 0 then insts.insert decl.fvarId ``Except.map else insts
          else if sn == ``instMonadExceptOfExcept || sn == ``instMonadExceptOfMonadExceptOf then
            if i == 0 then insts.insert decl.fvarId ``Except.error else insts
          else insts
        | none => insts
      | _ => insts
    let k' ← specCode lams insts k
    match decl.value with
    | .const g us args =>
      match lams[g]? with
      | none => return .let decl k'
      | some gd =>
        let mut subst : Array (Nat × Name) := #[]
        for i in [0:args.size] do
          if i < gd.params.size then
            match args[i]! with
            | .fvar x => if let some n := insts[x]? then subst := subst.push (i, n)
            | _ => pure ()
        if subst.isEmpty then return .let decl k'
        let idxs := subst.map (·.1)
        let key := g.toString ++ "|" ++ ",".intercalate (subst.toList.map fun (i, n) => s!"{i}:{n}")
        let (specs, byKey) ← get
        let specName ← match byKey[key]? with
          | some n => pure n
          | none => do
            let n := Name.mkStr g ("_spec_" ++ toString (hash key))
            let kept := (gd.params.toList.zipIdx.filter fun (_, i) => !idxs.contains i).map (·.1) |>.toArray
            let body := subst.foldr (fun (i, inst) c =>
              let p := gd.params[i]!
              Code.let { fvarId := p.fvarId, binderName := p.binderName, type := p.type,
                         value := .const inst [] #[] } c) gd.code
            set (specs.push { gd with name := n, params := kept, value := .code body }, byKey.insert key n)
            pure n
        let keptArgs := (args.toList.zipIdx.filter fun (_, i) => !idxs.contains i).map (·.1) |>.toArray
        return .let { decl with value := .const specName us keptArgs } k'
    | _ => return .let decl k'
  | .fun d k =>
    let d' ← specCode lams insts d.value
    return .fun (d.withValue (d')) (← specCode lams insts k)
  | .jp d k =>
    let d' ← specCode lams insts d.value
    return .jp (d.withValue (d')) (← specCode lams insts k)
  | .cases c => do
    let alts : Array Alt ← c.alts.mapM fun
      | .alt n ps k => return .alt n ps (← specCode lams insts k)
      | .default k => return .default (← specCode lams insts k)
    return .cases (c.withAlts alts)
  | c => return c

private def hasNamePartPrefix (pfx : String) : Name → Bool
  | .anonymous => false
  | .str p s => s.startsWith pfx || hasNamePartPrefix pfx p
  | .num p _ => hasNamePartPrefix pfx p

/-- A lambda lifted out of a declaration (`f._lam_N`, `f._elam_N`). -/
private def isLiftedName (n : Name) : Bool :=
  hasNamePartPrefix "_lam_" n || hasNamePartPrefix "_elam_" n

/-- The declaration a lifted lambda was lifted out of: the longest prefix that is not itself a lifted name. -/
private partial def liftedParent (n : Name) : Name :=
  if n.isAnonymous || !isLiftedName n then n else liftedParent n.getPrefix

/-- The batch's declarations, with each lifted lambda specialized to the instance constants it is called with.
Declarations nothing refers to any more (the originals of fully specialized lambdas) are dropped, except the
requested names `keep`. -/
private def specializeBatch (keep : Array Name) (decls : Array Decl) : Array Decl :=
  let keepSet : Std.HashSet Name := keep.foldl (fun s n => s.insert n) {}
  let rec loop (fuel : Nat) (cur : Array Decl) (byKey : Std.HashMap String Name) : Array Decl :=
    match fuel with
    | 0 => cur
    | fuel + 1 =>
      let lams : Std.HashMap Name Decl := cur.foldl (fun m d => m.insert d.name d) {}
      let act : StateM (Array Decl × Std.HashMap String Name) (Array Decl) := do
        let outs ← cur.mapM fun d => do
          let v ← specCode lams {} d.code
          return d.withCode v
        let (specs, _) ← get
        return outs ++ specs
      let (all, (_, byKey')) := act.run (#[], byKey)
      let specialized : Std.HashSet Name := all.foldl (fun s e =>
        if hasNamePartPrefix "_spec_" e.name && e.name.getPrefix != e.name
        then s.insert e.name.getPrefix else s) {}
      let refs : Std.HashSet Name := all.foldl (fun s d => (codeRefs d.code).foldl (fun s r => s.insert r) s) {}
      let next := all.filter fun d => !(specialized.contains d.name && !refs.contains d.name && !keepSet.contains d.name)
      if next.size == cur.size && all.size == cur.size then next else loop fuel next byKey'
  loop 8 decls {}

/-- The projections of a structure, brought together at the first of them (what `struct_cases_on` does in Lean's own
code generator; the LCNF passes leave each projection where its value is first needed). `{ p with ox := { p.ox with
tens := p.ox.tens.set! i v } }` reads `p.ox`, then `tens`, updates the array, and only then reads the other fields of
`p.ox` and of `p`: at the update `p` and `p.ox` are still alive and hold the array, so it is copied, however
exclusive `p` was. With the projections together, `p` is dead after them and gives its fields up when it is
exclusive (the lowering's deferred projection counts), then `p.ox` likewise, and the array is updated in place.
A projection has no effect and its structure is bound before the first one, so moving it up changes no value. -/
private partial def hoistProjs : Code → Code
  | .let d k =>
    match d.value with
    | .proj _ _ x =>
      let (same, rest) := pull x k
      .let d (same.foldr (fun ld acc => .let ld acc) (hoistProjs rest))
    | _ => .let d (hoistProjs k)
  | .fun d k => .fun (d.withValue (hoistProjs d.value)) (hoistProjs k)
  | .jp d k => .jp (d.withValue (hoistProjs d.value)) (hoistProjs k)
  | .cases c => .cases (c.withAlts (c.alts.map fun
      | .alt ctor ps k => .alt ctor ps (hoistProjs k)
      | .default k => .default (hoistProjs k)))
  | c => c
where
  /-- The later projections of `x` in the run of `let`s at the head of the code, and the code without them. -/
  pull (x : FVarId) : Code → Array LetDecl × Code
    | .let d k =>
      let (same, rest) := pull x k
      match d.value with
      | .proj _ _ y => if y == x then (#[d] ++ same, rest) else (same, .let d rest)
      | _ => (same, .let d rest)
    | c => (#[], c)

/-- Calls of a constant with a `@[csimp]` replacement go to the replacement (`List.map` to `List.mapTR`), as Lean's
own code generator has them. The LCNF pipeline of this toolchain does not apply the attribute, so without this the
structurally recursive originals are compiled, one stack frame per list element: a list of 10^5 elements then needs
megabytes of stack, which a WebAssembly host does not have. A replacement has the type of what it replaces, so the
arguments stay as they are. -/
private partial def csimpCode (m : Name → Option Name) : Code → Code
  | .let d k =>
    let d := match d.value with
      | .const n us args => match m n with
        | some n' => { d with value := .const n' us args }
        | none => d
      | _ => d
    .let d (csimpCode m k)
  | .fun d k => .fun (d.withValue (csimpCode m d.value)) (csimpCode m k)
  | .jp d k => .jp (d.withValue (csimpCode m d.value)) (csimpCode m k)
  | .cases c => .cases (c.withAlts (c.alts.map fun
      | .alt ctor ps k => .alt ctor ps (csimpCode m k)
      | .default k => .default (csimpCode m k)))
  | c => c

/-- Two names of one operation: the library's own code calls its strings through `String.Internal`, the functions
of the C runtime it starts from (`String.Internal.append` is `lean_string_append`, as `String.append` is), and the
functions on byte positions were renamed (`String.get` is `String.Pos.Raw.get`). Each is read as the name the
exporter lowers. -/
private def aliasOf : Name → Option Name
  | ``String.Internal.append => some ``String.append
  | ``String.Internal.length => some ``String.length
  | ``String.Internal.intercalate => some ``String.intercalate
  | ``String.Internal.get | ``String.get => some ``String.Pos.Raw.get
  | ``String.Internal.next | ``String.next => some ``String.Pos.Raw.next
  | ``String.Internal.atEnd | ``String.atEnd => some ``String.Pos.Raw.atEnd
  | ``String.Internal.extract => some ``String.Pos.Raw.extract
  | ``String.prev => some ``String.Pos.Raw.prev
  -- `String.extract {s} b e` on valid positions (byte offsets): the same bytes as the checked one
  | ``String.extract => some ``String.Pos.Raw.extract
  -- The one field of `instBEqOfDecidableEq inst`, as the library's instances come with it inlined (the `BEq String`
  -- inside `String.instLinearOrderPackage`): `fun a b => decide (a = b)` over `inst`, which is the dictionary.
  | `instBEqOfDecidableEq._redArg._lam_0 => some ``instBEqOfDecidableEq
  -- `String.toList` as the library compiles it (`@[csimp]`): an iterator over the characters, read as the list
  | ``String.toListImpl => some ``String.toList
  | _ => none

/-- A `cases` on a `Bool` with its two arms named, `false` first. The compiler gives them in either order, and one of
them as a `default`; the slots are numbered in the order the arms are lowered, which the proved lowering
(`PathBProved.compileCode`, `casesBool`) fixes as `false`, `true`. -/
private partial def boolCasesCode : Code → Code
  | .let d k => .let d (boolCasesCode k)
  | .fun d k => .fun (d.withValue (boolCasesCode d.value)) (boolCasesCode k)
  | .jp d k => .jp (d.withValue (boolCasesCode d.value)) (boolCasesCode k)
  | .cases c =>
    let alts := c.alts.map fun
      | .alt ctor ps k => .alt ctor ps (boolCasesCode k)
      | .default k => .default (boolCasesCode k)
    let arm (ctor : Name) : Option Code :=
      (alts.findSome? fun | .alt n #[] k => if n == ctor then some k else none | _ => none) <|>
        (alts.findSome? fun | .default k => some k | _ => none)
    let isBool := alts.size ≤ 2 && alts.any (fun | .alt n _ _ => n == ``Bool.false || n == ``Bool.true | _ => false) &&
      alts.all fun | .alt n ps _ => (n == ``Bool.false || n == ``Bool.true) && ps.isEmpty | .default _ => true
    match isBool, arm ``Bool.false, arm ``Bool.true with
    | true, some f, some t =>
      .cases (c.withAlts #[.alt ``Bool.false #[] f, .alt ``Bool.true #[] t])
    | _, _, _ => .cases (c.withAlts alts)
  | c => c

private def csimpDecls (decls : Array Decl) : CoreM (Array Decl) := do
  let decls := decls.map fun d => d.withCode (boolCasesCode d.code)
  let map := (Lean.Compiler.CSimp.ext.getState (← getEnv)).map
  let decls := if (← IO.getEnv "LEAN_PATHB_NOCSIMP").isSome then decls
    else
      -- Not for a name the exporter lowers itself: `String.toList` is one C helper, and its `@[csimp]` replacement in
      -- Lean 4.37 (`String.toListImpl`) is a fold over the positions of a slice. Lean's compiler has made these
      -- replacements already when it reads a definition, so for such a name the replacement is turned back.
      let back : Std.HashMap Name Name := map.fold (init := {}) fun acc n e =>
        if isMappedPrimitive n then acc.insert e.toDeclName n else acc
      decls.map fun d => d.withCode (csimpCode
        (fun n => if isMappedPrimitive n then none else (map.find? n).map (·.toDeclName))
        (csimpCode (fun n => (aliasOf n).orElse fun _ => back[n]?) d.code))
  -- Every declaration of the unit comes through here, so this is also where its projections are grouped.
  if (← IO.getEnv "LEAN_PATHB_NOHOIST").isSome then return decls
  return decls.map fun d => d.withCode (hoistProjs d.code)

/-- Compile declarations that take instance arguments, keeping those as ordinary parameters.

`LCNF.compile` returns nothing for such a declaration: `toMono` deletes it as a template the specializer has used up.
But the specializer never touches an instance of a `@[nospecialize]` class (`Inhabited`), and it cannot see the body of
an imported declaration at all, so a call like `List.head! _ inst l` survives with nothing to call. This runs the same
passes without the deletion: the instance arrives as a value (for `Inhabited`, the default itself). -/
private def compileKeepInst (declNames : Array Name) : CoreM (Array Decl) :=
  compileMono declNames (keepInst := true)

/-- A proposition (a theorem, or a definition of type `Prop`) becomes the Bool `n._decide := decide p`, with the
`Decidable` instance Lean synthesizes: the backend then runs the check. `none` for anything else. -/
private def decideAux (n : Name) : CoreM (Option Name) := do
  let info ← getConstInfo n
  let prop? : Option Expr :=
    match info with
    | .thmInfo v => some v.type
    | .defnInfo v => if v.type == .sort .zero then some v.value else none
    | _ => none
  let some prop := prop? | return none
  if !info.levelParams.isEmpty then return none
  let aux := Name.str n "_decide"
  if (← getEnv).contains aux then return some aux
  let value? ← Meta.MetaM.run' do
    let some inst ← Meta.synthInstance? (mkApp (mkConst ``Decidable) prop) | return none
    return some (mkApp2 (mkConst ``Decidable.decide) prop inst)
  let some value := value? | throwError s!"refused: {n} has no Decidable instance to run it"
  let tyBool : Expr := mkConst ``Bool
  let defn : DefinitionVal := { name := aux, levelParams := [], type := tyBool, value := value, hints := .abbrev, safety := .safe, all := [aux] }
  addDecl (Declaration.defnDecl defn)
  return some aux

/-- Compile `names` plus every auxiliary they reference, and write the dump to
`out`. Throws `refused: <reason>` for anything outside the subset. -/
partial def exportLeanPathB (names : Array Name) (out : System.FilePath) (attempt : Nat := 0)
    (cache : Std.HashMap Name Decl := {}) : CoreM Unit := do
  if attempt == 0 then
    if (← IO.getEnv "LEAN_PATHB_ISOLATE").isSome then hideSavedCode fun _ => true
    else hideSavedCode fun n => isMappedPrimitive n || isErasedInstance n || natOpNames.contains n || isSpecInstance n || isIOAction n
  -- A proposition is exported as its decision (`decideAux`); other names are unchanged.
  let names ← names.mapM fun n => do return (← decideAux n).getD n
  let mut cache := cache
  let mut unit : CompUnit := {}
  let mut todo := names.toList
  let mut seen : Std.HashSet Name := {}
  -- Worklist: compile each batch, collect unknown const references, repeat.
  -- IO actions are refused upfront (no World threading / EStateM bind yet).
  for n in names do
    if isIOAction n then
      throwError s!"refused: IO action ({n}) needs World threading and bind (EStateM) not lowered yet"
  while !todo.isEmpty do
    -- Each name once: a batch with duplicates compiles a declaration once, and the others of its group are lost.
    let mut fresh : Array Name := #[]
    for n in todo do
      if !seen.contains n && !unit.decls.contains n then
        seen := seen.insert n
        fresh := fresh.push n
    todo := []
    if fresh.isEmpty then break
    let raw ← csimpDecls (← compileMono fresh)
    let mut rawNames : Std.HashSet Name := {}
    for d in raw do
      cache := cache.insert d.name d
      rawNames := rawNames.insert d.name
    -- A lifted lambda of a parent returned here was compiled (and returned) by an earlier attempt only: take it from the cache.
    -- The parent may be here under its own name or as its `_redArg` form, and the lambda may be `f._elam_0._redArg`.
    let extra := cache.fold (fun (acc : Array Decl) k d =>
      if !rawNames.contains k && isLiftedName k &&
          (rawNames.contains k.getPrefix || rawNames.contains (liftedParent k) ||
            rawNames.contains ((liftedParent k).str "_redArg")) then acc.push d else acc) #[]
    let mut decls := specializeBatch fresh (raw ++ extra)
    let got := decls.map (·.name)
    for n in fresh do
      if !got.contains n then
        -- A generic definition (instance arguments) compiles to nothing on its own, but once it has been
        -- compiled the compiler can specialize its callers: export again from the entries, once.
        let generic := match (← getEnv).find? n with
          | some info => hasInstBinder info.type
          | none => false
        -- An imported generic definition is never specialized: the specializer looks for its body in the module
        -- it comes from, where this toolchain saved none; and an instance of a `@[nospecialize]` class
        -- (`Inhabited`) is not specialized anywhere. Compile it with its instances as parameters. A definition of
        -- this module gets the second export first, and this only if that still leaves it generic.
        if generic && (attempt != 0 || ((← getEnv).getModuleIdxFor? n).isSome) then
          let kept ← try csimpDecls (← compileKeepInst #[n]) catch _ => pure #[]
          -- What it returns is remembered like the batch's own: the second export compiles `n` this way again,
          -- and the compiler then reuses its lifted lambdas without returning them (`instReprTupleOfRepr`).
          for d in kept do
            cache := cache.insert d.name d
          if kept.any (·.name == n) then
            -- Its lifted lambdas may have been compiled, and returned, by an earlier attempt only (the compiler
            -- then reuses them without returning them again): take those from the cache.
            let have_ := (decls ++ kept).map (·.name)
            let lifted := cache.fold (fun (acc : Array Decl) k d =>
              if isLiftedName k && (liftedParent k == n || kept.any (·.name == liftedParent k)) &&
                  !have_.contains k then acc.push d else acc) #[]
            decls := decls ++ kept ++ lifted
            continue
        if generic && attempt == 0 then
          return (← exportLeanPathB names out 1 cache)
        -- LEAN_PATHB_MISSING=1 lists every such name of the program (stderr) before refusing the first.
        if (← IO.getEnv "LEAN_PATHB_MISSING").isSome then
          IO.eprintln s!"missing: {n}"
          continue
        throwError "refused: {n} is not compilable here (extern, opaque, or noncomputable?)"
    for d in decls do
      -- Mapped primitives are emitted at their uses, never compiled (the compiler may still return them).
      if !unit.decls.contains d.name && !isMappedPrimitive d.name then
        -- Total arity (including erased positions): call args align 1:1.
        unit := { unit with
          order := unit.order.push d.name
          arity := unit.arity.insert d.name d.params.size
          decls := unit.decls.insert d.name d }
    for d in decls do
      for r in codeRefs d.code do
        if isIOAction r && !isMappedPrimitive r && !isErasedInstance r then
          throwError s!"refused: IO action ({r}) needs World threading and bind (EStateM) not lowered yet"
        -- Constructors are data, not compiled code: the lowering resolves them
        -- by cidx at emission time. Mapped primitives are emitted, not compiled;
        -- erased instances are skipped entirely.
        match ← ctorInfoOf r with
        | some _ => pure ()
        | none =>
          if isMappedPrimitive r || isErasedInstance r then
            pure ()
          else if !natOpNames.contains r && !isMappedPrimitive r && !unit.decls.contains r && !seen.contains r
              -- A lifted lambda comes out with its parent declaration; it is never requested on its own.
              && !isLiftedName r then
            todo := r :: todo
          else if isLiftedName r && !unit.decls.contains r && !seen.contains r && !todo.contains r &&
              (← getDeclInfo? r).isNone && (← getMonoDecl? r).isSome then
            -- A lifted lambda of a library module, reached through a body the compiler inlined from what that
            -- module saved: taken as saved (`compileMono`), whatever becomes of its parent here.
            todo := r :: todo
          else if isLiftedName r && !unit.decls.contains r then
            -- A lifted lambda that is referred to from outside its parent (a specialization that kept the body of
            -- an instance, `instToStringColor._elam_0`): request the parent, the lambda comes out with it.
            let p := liftedParent r
            if !isMappedPrimitive p && !isErasedInstance p && !natOpNames.contains p && !unit.decls.contains p
                && !seen.contains p && !todo.contains p then
              todo := p :: todo
  -- A lifted lambda nothing refers to is left out. The second export (`attempt` 1) compiles the entry again, now
  -- with its generic callees specialized, and gets new lambdas for it; those of the first attempt come back from the
  -- cache with their parent (`extra` above) although nothing calls them any more. They are the unspecialized
  -- bodies: an instance reaches them as a parameter no call site names, so `++` or `+` in one was refused, in code
  -- that never runs. Every other declaration is kept, referred to or not (the emission looks some up by name).
  let mut live : Std.HashSet Name := {}
  let mut work : List Name := []
  for n in unit.order do
    if !isLiftedName n || names.contains n then
      live := live.insert n
      work := n :: work
  while !work.isEmpty do
    match work with
    | [] => break
    | n :: rest =>
      work := rest
      if let some d := unit.decls[n]? then
        for r in codeRefs d.code do
          if !live.contains r && unit.decls.contains r then
            live := live.insert r
            work := r :: work
  unit := { unit with order := unit.order.filter live.contains }
  -- Emit in discovery order. Synthetic IO wrappers are appended after all real
  -- funs (indices wrapBase+i, arity 2: [payload, world]); always emitted so pap
  -- targets resolve without a pre-scan (three tiny dead functions when unused).
  -- The first requested name is fun 0, the entry the driver runs: the compiler may list lifted lambdas first.
  let order0 : Array Name :=
    match names[0]? with
    | some e => if unit.order.contains e then #[e] ++ unit.order.filter (· != e) else unit.order
    | none => unit.order
  -- An IO entry (its declared type is `IO _`) takes the world token, which the driver does not pass: fun 0 is a
  -- wrapper that runs it on a fresh world and returns its result (the EStateM.Result the driver prints).
  let (entryIO, entryCliIO) ← match names[0]? with
    | some e => do
      let info ← getConstInfo e
      if info.type.getAppFn.isConstOf ``IO then pure (true, false)
      else match info.type with
        | .forallE _ _ b _ => pure (b.getAppFn.isConstOf ``IO, b.getAppFn.isConstOf ``IO)
        | _ => pure (false, false)
    | none => pure (false, false)
  -- A `String → String` entry is a library entry: fun 0 is a wrapper that takes the argument from the runtime
  -- (`leanrt_call_string` sets it; under the driver it is the first command-line argument) and returns the result.
  let entryStr ← match names[0]? with
    | some e => do
      let info ← getConstInfo e
      match info.type with
      | .forallE _ d b _ => pure (d.isConstOf ``String && b.isConstOf ``String)
      | _ => pure false
    | none => pure false
  let order : Array Name :=
    if entryIO then #[`__entry_io] ++ order0 else if entryStr then #[`__entry_str] ++ order0 else order0
  let wrapBase := order.size
  let mut idx : Std.HashMap Name Nat := {}
  let mut i := 0
  for m in order do
    idx := idx.insert m i
    i := i + 1
  let mut arity := unit.arity
  for w in allWrappers do
    arity := arity.insert w.1 2
  for (wn, wa, _) in customWrappers do
    arity := arity.insert wn wa
  -- Resolve wrapper pap targets: the `calls` map only knows real funs, so pass
  -- a resolver that maps wrapper names to their reserved indices.
  let mut callsMap : Std.HashMap Name (Nat × Nat) := {}
  for (m, ii) in idx.toList do
    if let some a := arity[m]? then
      callsMap := callsMap.insert m (ii, a)
  let mut wi := 0
  for w in allWrappers do
    callsMap := callsMap.insert w.1 (wrapBase + wi, 2)
    wi := wi + 1
  let mut ci := 0
  for (wn, wa, _) in customWrappers do
    callsMap := callsMap.insert wn (wrapBase + allWrappers.size + ci, wa)
    ci := ci + 1
  let calls (n : Name) : Option (Nat × Nat) := callsMap[n]?
  let instTable := instParams (order.filterMap (unit.decls[·]?)) names
  let mut forms := #[s!"(lcnf {leanPathBToolchain})"]
  for m in order do
    if m == `__entry_io then
      -- fun 0 (IO entry): run the entry (its index below) on the world token, return its result.
      let target := idx[names[0]!]?.getD 0
      if entryCliIO then
        -- A command-line main (`List String → IO _`) ends the process like a Lean executable: its UInt32 is the exit
        -- status (Unit gives 0) and an error is reported as an uncaught exception with status 1.
        forms := forms.push s!"(fun __entry_io (params) (locals 4)\n(world 0)\n(extern 1 \"leanrt_cli_args\")\n(call 2 {target} 1 0)\n(extern 3 \"leanrt_io_main_exit\" 2)\n(return 3))"
      else
        forms := forms.push s!"(fun __entry_io (params) (locals 3)\n(world 0)\n(call 1 {target} 0)\n(return 1))"
      continue
    if m == `__entry_str then
      let target := idx[names[0]!]?.getD 0
      forms := forms.push s!"(fun __entry_str (params) (locals 2)\n(extern 0 \"leanrt_lib_arg\")\n(call 1 {target} 0)\n(return 1))"
      continue
    match unit.decls[m]? with
    | none => throwError s!"refused: internal error (missing {m})"
    | some d =>
      try
        let tracked : Name → Nat → Option Bool := fun n i =>
          (unit.decls[n]?).bind fun c => (c.params[i]?).map fun q => tracksStateT q.type
        let known : Nat → Option Name := fun i => (instTable[(d.name, i)]?).join
        let r ← (emitFun calls known d).run {
          paramTracked := tracked
          paramReadId := paramRead (unit.decls[·]?) (fun _ => false) []
          paramReadExcept := paramRead (unit.decls[·]?) tracksExcept [] }
        -- A function of the fragment of the proved lowering is written by it (LeanPathB/Proved.lean).
        forms := forms.push (← Proved.viaProved calls (unit.decls[·]?) known (d.params.map (provedParamKind ·.type)) d r.1)
      catch e =>
        throwError "in {m}: {e.toMessageData}"
  -- Synthetic wrappers: (fun __io_X (params 0 1) (locals 3) (extern 2 "helper" 0 1) (return 2)).
  for w in allWrappers do
    forms := forms.push s!"(fun {w.1} (params 0 1) (locals 3)\n(extern 2 \"{w.2}\" 0 1)\n(return 2))"
  let mut si := wrapBase + allWrappers.size
  for (_, _, body) in customWrappers do
    -- `@SELF` is the wrapper's own index, `@SELF+k` the k-th wrapper after it.
    let body := (List.range 8).foldl (fun b k => b.replace s!"@SELF+{k + 1}" (toString (si + k + 1))) body
    forms := forms.push (body.replace "@SELF" (toString si))
    si := si + 1
  IO.FS.writeFile out ("\n".intercalate forms.toList ++ "\n")

end Export

end LeanPathB
