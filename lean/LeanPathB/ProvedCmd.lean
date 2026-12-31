/-
`pathb_proved_prog ENTRY as NAME`: export `ENTRY` as `exportLeanPathB` does, and define

  NAME : List (Nat × PathBProved.Src.Fun)

as the functions of that export that were written by the proved lowering (`LeanPathB/Proved.lean`), each with its
index in the dump. The dump holds `(PathBProved.compileFun f).text` for each of them, so a theorem about
`PathBProved.compileProg NAME` is a theorem about what the dump says (tests/lean-pathb/proved).
-/
import LeanPathB.Export
import Lean.Meta.Tactic.Cases
import Lean.Elab.Tactic
import Lean.Util.CollectAxioms

namespace LeanPathB
namespace Proved

open Lean Elab Command Meta
open PathBProved

private def binOpExpr : BinOp → Expr
  | .add => mkConst ``BinOp.add | .sub => mkConst ``BinOp.sub | .mul => mkConst ``BinOp.mul
  | .div => mkConst ``BinOp.div | .mod => mkConst ``BinOp.mod | .eq => mkConst ``BinOp.eq
  | .lt => mkConst ``BinOp.lt

private def optNatsExpr (l : List (Option Nat)) : Expr := toExpr l

private partial def valExpr : Src.LetVal → Expr
  | .lit n => mkApp (mkConst ``Src.LetVal.lit) (toExpr n)
  | .alias x => mkApp (mkConst ``Src.LetVal.alias) (toExpr x)
  | .bin op a b => mkApp3 (mkConst ``Src.LetVal.bin) (binOpExpr op) (toExpr a) (toExpr b)
  | .succ a => mkApp (mkConst ``Src.LetVal.succ) (toExpr a)
  | .call f args => mkApp2 (mkConst ``Src.LetVal.call) (toExpr f) (optNatsExpr args)
  | .closure f arity => mkApp2 (mkConst ``Src.LetVal.closure) (toExpr f) (toExpr arity)
  | .pap f arity caps => mkApp3 (mkConst ``Src.LetVal.pap) (toExpr f) (toExpr arity) (optNatsExpr caps)
  | .ctor tag args => mkApp2 (mkConst ``Src.LetVal.ctor) (toExpr tag) (toExpr args)
  | .proj i x => mkApp2 (mkConst ``Src.LetVal.proj) (toExpr i) (toExpr x)
  | .str txt => mkApp (mkConst ``Src.LetVal.str) (toExpr txt)
  | .extern name args => mkApp2 (mkConst ``Src.LetVal.extern) (toExpr name) (toExpr args)
  | .apply f args => mkApp2 (mkConst ``Src.LetVal.apply) (toExpr f) (optNatsExpr args)
  | .beqVia i a b => mkApp3 (mkConst ``Src.LetVal.beqVia) (toExpr i) (toExpr a) (toExpr b)
  | .unit => mkConst ``Src.LetVal.unit
  | .isZero a => mkApp (mkConst ``Src.LetVal.isZero) (toExpr a)
  | .neg v => mkApp (mkConst ``Src.LetVal.neg) (valExpr v)
  | .over f arity caps rest =>
    mkApp4 (mkConst ``Src.LetVal.over) (toExpr f) (toExpr arity) (optNatsExpr caps) (optNatsExpr rest)

private def codeExpr : Src.Code → Expr
  | .let_ x v k => mkApp3 (mkConst ``Src.Code.let_) (toExpr x) (valExpr v) (codeExpr k)
  | .casesBool x f t => mkApp3 (mkConst ``Src.Code.casesBool) (toExpr x) (codeExpr f) (codeExpr t)
  | .casesNat x z p s => mkApp4 (mkConst ``Src.Code.casesNat) (toExpr x) (codeExpr z) (toExpr p) (codeExpr s)
  | .cases x tagged alts => mkApp3 (mkConst ``Src.Code.cases) (toExpr x) (toExpr tagged) (codeExpr alts)
  | .alt tag ps body rest => mkApp4 (mkConst ``Src.Code.alt) (toExpr tag) (toExpr ps) (codeExpr body) (codeExpr rest)
  | .altEnd => mkConst ``Src.Code.altEnd
  | .altDefault k => mkApp (mkConst ``Src.Code.altDefault) (codeExpr k)
  | .ret x => mkApp (mkConst ``Src.Code.ret) (toExpr x)
  | .jp j ps body k => mkApp4 (mkConst ``Src.Code.jp) (toExpr j) (toExpr ps) (codeExpr body) (codeExpr k)
  | .jmp j args => mkApp2 (mkConst ``Src.Code.jmp) (toExpr j) (toExpr args)

private def funExpr (f : Src.Fun) : Expr :=
  mkApp4 (mkConst ``Src.Fun.mk) (toExpr f.name) (toExpr f.nparams) (toExpr f.unboxed) (codeExpr f.body)

private def progExpr (l : List (Nat × Src.Fun)) : Expr :=
  let funTy := mkConst ``Src.Fun
  let pairTy := mkApp2 (mkConst ``Prod [0, 0]) (mkConst ``Nat) funTy
  l.foldr (fun (i, f) acc =>
      mkApp3 (mkConst ``List.cons [0]) pairTy (mkApp4 (mkConst ``Prod.mk [0, 0]) (mkConst ``Nat) funTy (toExpr i) (funExpr f)) acc)
    (mkApp (mkConst ``List.nil [0]) pairTy)

elab "pathb_proved_prog " entry:ident " as " name:ident : command => do
  let e ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo entry
  let fns ← liftCoreM do
    provedLog.set #[]
    IO.FS.withTempFile fun _ path => Export.exportLeanPathB #[e] path
    provedLog.get
  let ns ← getCurrNamespace
  let declName := ns ++ name.getId
  let funTy := mkConst ``Src.Fun
  let ty := mkApp (mkConst ``List [0]) (mkApp2 (mkConst ``Prod [0, 0]) (mkConst ``Nat) funTy)
  liftCoreM <| addAndCompile <| .defnDecl {
    name := declName, levelParams := [], type := ty, value := progExpr fns.toList,
    hints := .abbrev, safety := .safe }
  -- The equations of the definition (`simp [NAME]`) are made when they are first asked for.
  liftCoreM <| enableRealizationsForConst declName

/-!
`pathb_proved_theorem FN in PROG as NAME`: state and prove, for the function `FN` of `PROG` (a list made by
`pathb_proved_prog`), that the dump computes the Lean definition:

  theorem NAME (ext) (prim) [(hp : Helpers prim)] (x₁ : T₁) ... (fuel : Nat) (h : K < fuel) :
      IR.Prog.run ext prim (compileProg PROG) fuel INDEX [some (enc x₁), ...] = some (enc (FN x₁ ...))

`enc x` is how a Lean value is a value of the dump (`PathBProved.Enc`, lean/PathBProved/Enc.lean): written `.nat x`
for a `Nat`, `.nat x.toNat` for a `Bool`, `.str x` for a `String`, and `Enc.enc x` for any other type. A structure or
another inductive type of the user's without parameters that is not recursive gets its `Enc` instance from the
command (constructor `i` on its fields, or the number `i` when it has none; a structure with one field is that
field, as Lean compiles it). `hp` is there when the function, or one it calls, uses a helper of the runtime. `K` is
how deep the calls nest.

The class of functions: every argument and the result of a type with an `Enc` instance; a body of numbers,
constructors, projections, `cases`, join points, strings, helpers that `Helpers` gives a meaning, and calls of
functions of `PROG` that already have a theorem from this command (their theorems are used) or that call nothing
themselves (they are run in place: the wrappers of the exporter). A function that calls itself is proved by
induction on an argument that is a `Nat` or a `List`, when one of them goes down by one at each call; `K` is then a
number plus that argument, and no other theorem is built on it. Outside the class, and refused by name: a closure
that is called, `==` through an instance that is a value, a call of a function outside `PROG` or of one without a
theorem.

The proof is one script: `compileProg_ofList_correct`, the evaluator unfolded by `simp`, a case split wherever the
evaluation is stuck on a value that is not known (a condition, a `Bool`, a value that is taken apart), `omega`.
When the script does not close the goal the command fails with what is left.

`pathb_proved_theorems PROG` tries every function of `PROG` that is a Lean definition, callees first, names the
theorem of `FN` `FN.emitted`, and reports how many it proved and why not the others.
-/

/-- A theorem made by `pathb_proved_theorem`. -/
structure ThmInfo where
  prog : Name
  idx : Nat
  thm : Name
  /-- The theorem holds for `depth < fuel`. -/
  depth : Nat
  /-- It has the hypothesis `Helpers prim`. -/
  helpers : Bool
  /-- It is by induction: `depth` plus an argument is the bound, and no theorem is built on it. -/
  recursive : Bool
  deriving Inhabited

initialize thmExt : SimplePersistentEnvExtension ThmInfo (Array ThmInfo) ←
  registerSimplePersistentEnvExtension
    { addEntryFn := Array.push, addImportedFn := fun arrs => arrs.foldl (· ++ ·) #[] }

/-- The rewriting rules of the `Enc` instances the command made. -/
initialize encLemmaExt : SimplePersistentEnvExtension Name (Array Name) ←
  registerSimplePersistentEnvExtension
    { addEntryFn := Array.push, addImportedFn := fun arrs => arrs.foldl (· ++ ·) #[] }

private unsafe def progOfUnsafe (n : Name) : CoreM (List (Nat × Src.Fun)) :=
  evalConst (List (Nat × Src.Fun)) n

@[implemented_by progOfUnsafe]
private opaque progOf (n : Name) : CoreM (List (Nat × Src.Fun))

private def rootIdent (n : Name) : Ident := mkIdent (`_root_ ++ n)

/-! ## The `Enc` instance of a type of the user's -/

private def hasEnc (t : Lean.Expr) : MetaM Bool := do
  try
    let _ ← synthInstance (mkApp (mkConst ``PathBProved.Enc) t)
    return true
  catch _ => return false

/-- Make sure `t` has an `Enc` instance, deriving one for an inductive type without parameters that is not
recursive and whose constructors take values of types that have one. -/
private partial def ensureEnc (t : Lean.Expr) : CommandElabM Unit := do
  if ← liftTermElabM (hasEnc t) then return
  let fmt ← liftTermElabM (ppExpr t)
  let no (why : String) : CommandElabM Unit :=
    throwError "the type {fmt} has no encoding as a value of the dump ({why})"
  if !t.isApp && !t.isConst then return ← no "it is not a data type"
  for a in t.getAppArgs do
    if (← liftTermElabM (inferType a)).isSort then ensureEnc a
  if ← liftTermElabM (hasEnc t) then return
  let .const tn _ := t | return ← no "no instance of PathBProved.Enc"
  -- Types the runtime holds in a way of its own.
  if tn == ``Float || tn == ``Char || tn == ``UInt8 || tn == ``UInt16 || tn == ``UInt32 || tn == ``UInt64 ||
      tn == ``USize || tn == ``Int || tn == ``String || tn == ``Nat then
    return ← no "no instance of PathBProved.Enc"
  let some (.inductInfo iv) := (← getEnv).find? tn | return ← no "it is not an inductive type"
  if iv.numParams != 0 || iv.numIndices != 0 then return ← no "it has parameters"
  if iv.isRec || iv.isUnsafe || iv.all.length != 1 || iv.isNested then return ← no "it is recursive"
  -- The fields of each constructor.
  let mut ctors : Array (Name × Nat) := #[]
  for c in iv.ctors do
    let some (.ctorInfo cv) := (← getEnv).find? c | return ← no "a constructor is missing"
    let mut ty := cv.type
    let mut n := 0
    while ty.isForall do
      let d := ty.bindingDomain!
      if d.hasLooseBVars then return ← no s!"a field of {c} has a type that depends on another"
      ensureEnc d
      ty := ty.bindingBody!
      n := n + 1
    ctors := ctors.push (c, n)
  let tid := rootIdent tn
  let enc := mkIdent ``PathBProved.Enc.enc
  let dec := mkIdent ``PathBProved.Enc.dec
  let vnat := mkIdent ``PathBProved.Val.nat
  let vctor := mkIdent ``PathBProved.Val.ctor
  let fieldIds (n : Nat) : Array Ident := (Array.range n).map fun i => mkIdent (Name.mkSimple s!"a{i + 1}")
  let trivial := ctors.size == 1 && ctors[0]!.2 == 1
  let mut lemmas : Array (Ident × Term) := #[]
  if trivial then
    -- A structure with one field is the field.
    let cid := rootIdent ctors[0]!.1
    elabCommand (← `(command|
      instance : PathBProved.Enc $tid where
        enc := fun x => match x with | $cid a => $enc a
        dec := fun v => $cid ($dec v)
        dec_enc := by intro x; cases x; simp))
    lemmas := lemmas.push (mkIdent (tn ++ `pathb_enc_1), ← `(∀ a, $enc ($cid a) = $enc a))
    lemmas := lemmas.push (mkIdent (tn ++ `pathb_dec_1), ← `(∀ v, ($dec v : $tid) = $cid ($dec v)))
  else
    let mut encAlts : Array (TSyntax ``Lean.Parser.Term.matchAlt) := #[]
    let mut decAlts : Array (TSyntax ``Lean.Parser.Term.matchAlt) := #[]
    let mut k := 0
    for (c, n) in ctors, i in [0:ctors.size] do
      let cid := rootIdent c
      let xs := fieldIds n
      let il := Syntax.mkNumLit (toString i)
      k := k + 1
      if n == 0 then
        encAlts := encAlts.push (← `(Lean.Parser.Term.matchAltExpr| | $cid => $vnat $il))
        decAlts := decAlts.push (← `(Lean.Parser.Term.matchAltExpr| | $vnat $il => $cid))
        lemmas := lemmas.push (mkIdent (tn ++ Name.mkSimple s!"pathb_enc_{k}"), ← `($enc ($cid : $tid) = $vnat $il))
        lemmas := lemmas.push (mkIdent (tn ++ Name.mkSimple s!"pathb_dec_{k}"), ← `(($dec ($vnat $il) : $tid) = $cid))
      else
        let encs ← xs.mapM fun x => `($enc $x)
        let decs ← xs.mapM fun x => `($dec $x)
        encAlts := encAlts.push (← `(Lean.Parser.Term.matchAltExpr| | $cid $xs* => $vctor $il [$encs,*]))
        decAlts := decAlts.push (← `(Lean.Parser.Term.matchAltExpr| | $vctor $il [$xs,*] => $cid $decs*))
        lemmas := lemmas.push (mkIdent (tn ++ Name.mkSimple s!"pathb_enc_{k}"),
          ← `(∀ $xs*, $enc ($cid $xs*) = $vctor $il [$encs,*]))
        lemmas := lemmas.push (mkIdent (tn ++ Name.mkSimple s!"pathb_dec_{k}"),
          ← `(∀ $xs*, ($dec ($vctor $il [$xs,*]) : $tid) = $cid $decs*))
    -- Any other value: a constructor without fields if there is one, else the first on any fields.
    let (dc, dn) := (ctors.find? (·.2 == 0)).getD ctors[0]!
    let zeros ← (Array.range dn).mapM fun _ => `($dec ($vnat 0))
    let dflt ← if dn == 0 then `($(rootIdent dc)) else `($(rootIdent dc) $zeros*)
    decAlts := decAlts.push (← `(Lean.Parser.Term.matchAltExpr| | _ => $dflt))
    elabCommand (← `(command|
      instance : PathBProved.Enc $tid where
        enc := fun x => match x with $encAlts:matchAlt*
        dec := fun v => match v with $decAlts:matchAlt*
        dec_enc := by intro x; cases x <;> simp))
  for (name, stmt) in lemmas do
    elabCommand (← `(command| theorem $name : $stmt := by intros; rfl))
    modifyEnv fun env => encLemmaExt.addEntry env name.getId
  if (← MonadLog.hasErrors) then return ← no "its instance did not check"
  unless ← liftTermElabM (hasEnc t) do return ← no "its instance was not found"

/-! ## The proof script -/

/-- The value that the evaluation is stuck on: under the wrappers of the encoding. -/
private partial def stuckCore (e : Lean.Expr) : Lean.Expr :=
  let e := e.consumeMData
  if e.isAppOfArity ``Option.some 2 || e.isAppOfArity ``PathBProved.Val.nat 1 ||
      e.isAppOfArity ``PathBProved.Enc.enc 3 || e.isAppOfArity ``Bool.toNat 1 ||
      e.isAppOfArity ``PathBProved.Val.tag 1 || e.isAppOfArity ``PathBProved.Val.asNat 1 then
    stuckCore e.appArg!
  else if e.isAppOfArity ``PathBProved.Val.field 2 then stuckCore (e.getArg! 0)
  else e

private def mentionsVal (t : Lean.Expr) : Bool :=
  (t.find? fun e => e.isConstOf ``PathBProved.Val).isSome

/-- Whether to split on `c`: a term of an inductive type of Lean values that is not yet a constructor. -/
private def splittable (c : Lean.Expr) : MetaM Bool := do
  if c.hasLooseBVars || c.isLit || c.isMVar then return false
  if c.isAppOf ``OfNat.ofNat then return false
  if let .const n _ := c.getAppFn then
    if (← getEnv).find? n matches some (.ctorInfo _) then return false
  let t ← whnfR (← inferType c)
  if mentionsVal t then return false
  let .const tn _ := t.getAppFn | return false
  if tn == ``String || tn == ``Array || tn == ``Char || tn == ``Int then return false
  if (`PathBProved).isPrefixOf tn then return false
  return (← getEnv).find? tn matches some (.inductInfo _)

private inductive Split where
  | cond (c : Lean.Expr)
  | term (t : Lean.Expr)

/-- The values the evaluation may be stuck on: the discriminants of every `match`, and what a value of the dump
is taken apart from. -/
private partial def stuckCands (env : Environment) (e : Lean.Expr) (acc : Array Lean.Expr) : Array Lean.Expr :=
  match e with
  | .app .. =>
    let acc := e.getAppArgs.foldl (fun acc a => stuckCands env a acc) (stuckCands env e.getAppFn acc)
    if e.isAppOfArity ``PathBProved.Val.tag 1 || e.isAppOfArity ``PathBProved.Val.asNat 1 ||
        e.isAppOfArity ``PathBProved.Val.field 2 || e.isAppOfArity ``Bool.toNat 1 then acc.push (stuckCore e)
    else
      match e.getAppFn with
      | .const n _ =>
        match Lean.Meta.Match.Extension.getMatcherInfo? env n with
        | some info =>
          let args := e.getAppArgs
          (List.range info.numDiscrs).foldl (fun acc i =>
            match args[info.getFirstDiscrPos + i]? with
            | some d => acc.push (stuckCore d)
            | none => acc) acc
        | none => acc
      | _ => acc
  | .lam _ d b _ | .forallE _ d b _ => stuckCands env b (stuckCands env d acc)
  | .letE _ ty v b _ => stuckCands env b (stuckCands env v (stuckCands env ty acc))
  | .mdata _ b => stuckCands env b acc
  | .proj _ _ b => stuckCands env b acc
  | _ => acc

private def findSplit (g : MVarId) : MetaM (Option Split) := g.withContext do
  let t ← instantiateMVars (← g.getType)
  -- 1. A condition.
  let cond? := t.find? fun e =>
    (e.isAppOfArity ``ite 5 || e.isAppOfArity ``Decidable.decide 2) && !e.hasLooseBVars &&
      !(if e.isAppOfArity ``ite 5 then e.getArg! 1 else e.getArg! 0).isConstOf ``True &&
      !(if e.isAppOfArity ``ite 5 then e.getArg! 1 else e.getArg! 0).isConstOf ``False
  if let some e := cond? then
    return some (.cond (if e.isAppOfArity ``ite 5 then e.getArg! 1 else e.getArg! 0))
  -- 2. A `match` on a value that is not known, or a value of the dump that is taken apart. A variable first:
  -- nothing is lost by taking it apart.
  let cands := stuckCands (← getEnv) t #[]
  for c in cands do
    if c.isFVar && (← splittable c) then return some (.term c)
  for c in cands do
    if ← splittable c then return some (.term c)
  return none

/-- The script: `simp` with the evaluator, then a case split where the evaluation is stuck, and again. -/
private partial def autoLoop (simpTac close : Syntax) (budget : IO.Ref Nat) (depth : Nat) : Tactic.TacticM Unit := do
  let g ← Tactic.getMainGoal
  Tactic.setGoals [g]
  let mut simpErr := ""
  try Tactic.withoutRecover (Tactic.evalTactic simpTac)
  catch e => simpErr := s!" (simp: {← e.toMessageData.toString})"
  let gs ← Tactic.getUnsolvedGoals
  for g in gs do
    Tactic.setGoals [g]
    if (← budget.get) == 0 || depth == 0 then
      throwError "pathb_auto: too many case splits; what is left:\n{g}"
    budget.modify (· - 1)
    match ← findSplit g with
    | none =>
      try Tactic.withoutRecover (Tactic.evalTactic close)
      catch _ => throwError "pathb_auto: the script does not close the goal{simpErr}; what is left:\n{g}"
      unless (← Tactic.getUnsolvedGoals).isEmpty do
        throwError "pathb_auto: the script does not close the goal; what is left:\n{g}"
    | some (.cond c) =>
      let (a, b) ← g.byCases c `hc
      for g' in [a.mvarId, b.mvarId] do
        Tactic.setGoals [g']
        autoLoop simpTac close budget (depth - 1)
    | some (.term t) =>
      let (x, g1) ← if t.isFVar then pure (t.fvarId!, g) else do
        -- The equation is kept: which case it is says something of `t`.
        let (xs, g1) ← g.generalize #[{ expr := t, hName? := some `hs }]
        pure (xs[0]!, g1)
      let subs ← g1.cases x
      for s in subs do
        Tactic.setGoals [s.mvarId]
        autoLoop simpTac close budget (depth - 1)
  Tactic.setGoals []

syntax "pathb_auto " "[" Lean.Parser.Tactic.simpLemma,* "]" : tactic

elab_rules : tactic
  | `(tactic| pathb_auto [$extras,*]) => do
    let encs : Array (TSyntax ``Lean.Parser.Tactic.simpLemma) ←
      (encLemmaExt.getState (← getEnv)).mapM fun n => do
        let id := rootIdent n
        `(Lean.Parser.Tactic.simpLemma| $id:ident)
    let all := encs ++ extras.getElems
    let simpTac ← `(tactic|
      simp (config := { maxSteps := 2000000 }) [*, PathBProved.Src.Fun.run, PathBProved.Src.Code.eval, PathBProved.Src.LetVal.eval,
        PathBProved.Src.Env.set, PathBProved.Src.Env.init, PathBProved.Src.Env.read, PathBProved.Src.Env.readArgs,
        PathBProved.Src.Env.bindFields, PathBProved.Src.Env.bindAll, PathBProved.Src.Jps.set,
        PathBProved.BinOp.eval, PathBProved.BinOp.evalNat, PathBProved.Val.field, PathBProved.Val.tag,
        PathBProved.Val.asNat, PathBProved.Val.list, Bool.beq_eq_decide_eq,
        PathBProved.Enc.enc_nat, PathBProved.Enc.dec_nat, PathBProved.Enc.enc_bool, PathBProved.Enc.dec_bool,
        PathBProved.Enc.enc_string, PathBProved.Enc.dec_string, PathBProved.Enc.enc_unit,
        PathBProved.Enc.enc_int_natCast, PathBProved.Enc.enc_int_ofNat, PathBProved.Enc.dec_int_nat,
        PathBProved.Enc.enc_none, PathBProved.Enc.enc_some, PathBProved.Enc.dec_none, PathBProved.Enc.dec_some,
        PathBProved.Enc.enc_pair, PathBProved.Enc.dec_pair, PathBProved.Enc.enc_error, PathBProved.Enc.enc_ok,
        PathBProved.Enc.dec_error, PathBProved.Enc.dec_ok, PathBProved.Enc.enc_nil, PathBProved.Enc.enc_cons,
        PathBProved.Enc.dec_nil, PathBProved.Enc.dec_cons, PathBProved.Enc.enc_array,
        PathBProved.Enc.getD_map_enc, PathBProved.Enc.option_getD_map_enc, PathBProved.Enc.opt_getElem?_map_enc,
        PathBProved.Enc.opt_map_enc, PathBProved.Enc.array_getD,
        PathBProved.Enc.array_getElem!, PathBProved.Enc.array_getElem?, PathBProved.Enc.array_set!,
        PathBProved.Enc.array_setD,
        PathBProved.Enc.ite_one_zero, PathBProved.Enc.toNat_eq_one, PathBProved.Enc.one_sub_toNat,
        PathBProved.Enc.toNat_true, PathBProved.Enc.toNat_false, Nat.succ_eq_add_one,
        -Array.getElem?_toList, $all,*])
    let close ← `(tactic| first | done | rfl | omega | (simp_all; done) | (simp_all <;> omega))
    let budget ← IO.mkRef 600
    Tactic.withMainContext do
      autoLoop simpTac close budget 24

/-! ## The command -/

/-- The functions a body calls, and the forms in it that are outside the class. -/
private partial def valScan : Src.LetVal → Array Nat × Array String × Bool
  | .call f _ => (#[f], #[], false)
  | .apply .. => (#[], #["a closure that is called"], false)
  | .over .. => (#[], #["a function on more arguments than it takes"], false)
  | .beqVia .. => (#[], #["`==` through an instance that is a value"], false)
  | .extern .. => (#[], #[], true)
  | .neg v => valScan v
  | _ => (#[], #[], false)

private partial def codeScan : Src.Code → Array Nat × Array String × Bool
  | .let_ _ v k => merge (valScan v) (codeScan k)
  | .casesBool _ f t => merge (codeScan f) (codeScan t)
  | .casesNat _ z _ s => merge (codeScan z) (codeScan s)
  | .cases _ _ alts => codeScan alts
  | .alt _ _ body rest => merge (codeScan body) (codeScan rest)
  | .altEnd => (#[], #[], false)
  | .altDefault k => codeScan k
  | .ret _ => (#[], #[], false)
  | .jp _ _ body k => merge (codeScan body) (codeScan k)
  | .jmp .. => (#[], #[], false)
where
  merge (a b : Array Nat × Array String × Bool) : Array Nat × Array String × Bool :=
    (a.1 ++ b.1, a.2.1 ++ b.2.1, a.2.2 || b.2.2)

/-- `PROG.lowered`: every function of `PROG` is lowered by the proved function. Checked once, by the kernel. -/
private def ensureLowered (progName : Name) : CommandElabM Name := do
  let name := progName ++ `pathb_lowered
  if (← getEnv).contains name then return name
  let prog := rootIdent progName
  let ty ← liftTermElabM do
    let t ← Term.elabTerm (← `(List.all $prog (fun p => (PathBProved.compileFun p.2).isSome) = true)) none
    instantiateMVars t
  liftCoreM <| addDecl <| .thmDecl {
    name, levelParams := [], type := ty,
    value := mkApp2 (mkConst ``Eq.refl [1]) (mkConst ``Bool) (mkConst ``Bool.true) }
  return name

/-- `PROG.pathb_src_I`, function `I` of `PROG` as a constant, and `PROG.pathb_at_I`: it is what `PROG` holds at
`I`. -/
private def ensureFun (progName : Name) (idx : Nat) (src : Src.Fun) : CommandElabM (Name × Name) := do
  let fname := progName ++ Name.mkSimple s!"pathb_src_{idx}"
  let lname := progName ++ Name.mkSimple s!"pathb_at_{idx}"
  if (← getEnv).contains lname then return (fname, lname)
  let funTy := mkConst ``Src.Fun
  liftCoreM <| addDecl <| .defnDecl {
    name := fname, levelParams := [], type := funTy, value := funExpr src, hints := .abbrev, safety := .safe }
  liftCoreM <| enableRealizationsForConst fname
  let prog := rootIdent progName
  let fid := rootIdent fname
  let il := Syntax.mkNumLit (toString idx)
  let ty ← liftTermElabM do
    let t ← Term.elabTerm (← `(PathBProved.Src.Prog.ofList $prog $il = some $fid)) none
    instantiateMVars t
  liftCoreM <| addDecl <| .thmDecl {
    name := lname, levelParams := [], type := ty,
    value := mkApp2 (mkConst ``Eq.refl [1]) (mkApp (mkConst ``Option [0]) funTy)
      (mkApp2 (mkConst ``Option.some [0]) funTy (mkConst fname)) }
  return (fname, lname)

/-- How a value of type `t` named by the term `x` is written in a statement. -/
private def encTerm (t : Lean.Expr) (x : Term) : CommandElabM Term := do
  if t.isConstOf ``Nat then `(PathBProved.Val.nat $x)
  else if t.isConstOf ``Bool then `(PathBProved.Val.nat (Bool.toNat $x))
  else if t.isConstOf ``String then `(PathBProved.Val.str $x)
  else `(PathBProved.Enc.enc $x)

/-- The arguments and the result of a constant, when none depends on another. -/
private def signature (fnName : Name) : CommandElabM (Array Lean.Expr × Lean.Expr) := do
  let info ← getConstInfo fnName
  let mut t := info.type
  let mut doms := #[]
  while t.isForall do
    if t.bindingBody!.hasLooseBVars then
      throwError "{fnName} is outside the class this command proves (its type is dependent)"
    doms := doms.push t.bindingDomain!
    t := t.bindingBody!
  return (doms, t)

/-- Elaborate a command; whether it logged no error. The messages are kept. -/
private def elabChecked (stx : Syntax) (thm : Name) : CommandElabM Bool := do
  let saved ← get
  modify fun s => { s with messages := {} }
  elabCommand stx
  let mut ok := !(← get).messages.hasErrors && (← getEnv).contains thm
  if ok then
    -- No axiom but Lean's own: a proof that was given up is no theorem.
    let axs ← liftCoreM (collectAxioms thm)
    ok := axs.all fun a => a == ``propext || a == ``Classical.choice || a == ``Quot.sound
  let msgs := (← get).messages
  -- A statement that was not proved is not left behind.
  unless ok do set saved
  modify fun s => { s with messages := saved.messages ++ msgs }
  return ok

/-- State and prove the theorem of `fnName`, under the name `thmName` (from the root). -/
private def proveOne (fnName progName thmName : Name) (fns : List (Nat × Src.Fun)) : CommandElabM Unit := do
  let out (why : String) : CommandElabM Unit :=
    throwError "pathb_proved_theorem: {fnName} is outside the class this command proves ({why})"
  let some (idx, src) := fns.find? (fun p => p.2.name == toString fnName)
    | throwError "pathb_proved_theorem: {fnName} is not a function of {progName} (it was not written by the proved lowering, or it was inlined)"
  let (doms, resTy) ← signature fnName
  if src.nparams != doms.size then
    throwError "pathb_proved_theorem: {fnName} takes {doms.size} arguments, its compiled form {src.nparams}"
  for d in doms.push resTy do
    try ensureEnc d
    catch e => return ← out (← e.toMessageData.toString)
  let (calls, bad, ext) := codeScan src.body
  if let some b := bad[0]? then return ← out s!"its body has {b}"
  -- The callees: with a theorem, or run in place.
  let known := thmExt.getState (← getEnv)
  let mut withThm : Array (ThmInfo × Name × Src.Fun) := #[]
  let mut inl : Array (Nat × Src.Fun) := #[]
  let mut selfRec := false
  let mut helpers := ext
  let mut depth := 0
  for c in calls.toList.eraseDups do
    if c == idx then selfRec := true; continue
    let some (_, csrc) := fns.find? (·.1 == c)
      | return ← out s!"it calls function {c} of the dump, which the proved lowering did not write"
    match known.find? (fun t => t.prog == progName && t.idx == c) with
    | some t =>
      if t.recursive then
        return ← out s!"it calls {csrc.name}, whose theorem is by induction"
      withThm := withThm.push (t, csrc.name.toName, csrc)
      helpers := helpers || t.helpers
      depth := max depth (t.depth + 1)
    | none =>
      let (ccalls, cbad, cext) := codeScan csrc.body
      if !ccalls.isEmpty || !cbad.isEmpty then
        return ← out s!"it calls {csrc.name}, which has no theorem"
      inl := inl.push (c, csrc)
      helpers := helpers || cext
      depth := max depth 1
  let lowered ← ensureLowered progName
  let (fconst, fat) ← ensureFun progName idx src
  let prog := rootIdent progName
  let fn := rootIdent fnName
  let loweredId := rootIdent lowered
  let run ← `(PathBProved.Src.Prog.run ext prim (PathBProved.Src.Prog.ofList $prog))
  let hp := mkIdent `hp
  -- The statement.
  let xs : Array Ident := (Array.range doms.size).map fun i => mkIdent (Name.mkSimple s!"x{i + 1}")
  let mut binders : Array (TSyntax ``Lean.Parser.Term.bracketedBinder) := #[]
  let mut args : Array Term := #[]
  if helpers then binders := binders.push (← `(bracketedBinder| ($hp : PathBProved.Helpers prim)))
  for x in xs, d in doms do
    let ty ← liftTermElabM (PrettyPrinter.delab d)
    binders := binders.push (← `(bracketedBinder| ($x : $ty)))
    args := args.push (← `(some $(← encTerm d x)))
  let res ← encTerm resTy (← `($fn $xs*))
  let idxLit := Syntax.mkNumLit (toString idx)
  -- The callees' theorems, at the depth of the body.
  let mut tacs : Array (TSyntax `tactic) := #[]
  let mut extras : Array (TSyntax ``Lean.Parser.Tactic.simpLemma) := #[]
  let mut k := 0
  for (t, cname, _) in withThm do
    k := k + 1
    let (cdoms, cres) ← signature cname
    let vs : Array Ident := (Array.range cdoms.size).map fun i => mkIdent (Name.mkSimple s!"v{i + 1}")
    let hs : Array Ident := (Array.range cdoms.size).map fun i => mkIdent (Name.mkSimple s!"hv{i + 1}")
    let mut conds : Array Term := #[]
    let mut decs : Array Term := #[]
    let mut encdecs : Array Term := #[]
    for v in vs, d in cdoms do
      let ty ← liftTermElabM (PrettyPrinter.delab d)
      conds := conds.push (← `(PathBProved.Enc.enc (PathBProved.Enc.dec $v : $ty) = $v))
      decs := decs.push (← `((PathBProved.Enc.dec $v : $ty)))
      encdecs := encdecs.push (← `(some (PathBProved.Enc.enc (PathBProved.Enc.dec $v : $ty))))
    let cfn := rootIdent cname
    let cresTy ← liftTermElabM (PrettyPrinter.delab cres)
    let cresTerm ← `(some (PathBProved.Enc.enc ($cfn $decs* : $cresTy)))
    let cil := Syntax.mkNumLit (toString t.idx)
    let somevs ← vs.mapM fun v => `(some $v)
    let mut stmt ← `($run fuel $cil [$somevs,*] = $cresTerm)
    for c in conds.reverse do stmt ← `($c → $stmt)
    let hg := mkIdent (Name.mkSimple s!"hg{k}")
    let cthm := rootIdent t.thm
    let app ← if t.helpers then `($cthm ext prim $hp $decs* fuel (by omega)) else `($cthm ext prim $decs* fuel (by omega))
    let rws ← hs.mapM fun h => `(tactic| rw [$h:ident] at h0)
    let rwsAll := rws.push (← `(tactic| exact h0))
    tacs := tacs.push (← if vs.isEmpty then `(tactic|
      have $hg : $stmt := by
        rw [← PathBProved.compileProg_ofList_correct ext prim $prog $loweredId]
        exact $app)
    else `(tactic|
      have $hg : ∀ $vs*, $stmt := by
        intro $vs* $hs*
        have h0 : $run fuel $cil [$encdecs,*] = $cresTerm := by
          rw [← PathBProved.compileProg_ofList_correct ext prim $prog $loweredId]
          exact $app
        $[$rwsAll]*))
    extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $hg:ident))
  -- The callees that are run in place, one level down.
  let mut inner : Array (TSyntax `tactic) := #[]
  if !inl.isEmpty then
    for (c, csrc) in inl do
      k := k + 1
      let (cconst, cat) ← ensureFun progName c csrc
      let hw := mkIdent (Name.mkSimple s!"hw{k}")
      let cil := Syntax.mkNumLit (toString c)
      let cid := rootIdent cconst
      let catId := rootIdent cat
      inner := inner.push (← `(tactic|
        have $hw : ∀ avs, $run (fuel + 1) $cil avs = PathBProved.Src.Fun.run ($run fuel) prim $cid avs := by
          intro avs
          rw [PathBProved.Src.Prog.run_succ, $catId:ident]))
      extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $hw:ident))
      extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $cid:ident))
      -- The Lean definition it is, if it is one, is unfolded with it.
      if csrc.name.toName != fnName && !Lean.Meta.isInstanceCore (← getEnv) csrc.name.toName then
        if let some (.defnInfo _) := (← getEnv).find? csrc.name.toName then
          let lid := rootIdent csrc.name.toName
          extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $lid:ident))
  if helpers then
    for f in ["natLe", "natLt", "natEq", "natPow", "natGcd", "natLand", "natLor", "natXor", "natShl", "natShr",
        "natRepr", "strAppend", "strEq", "strLt", "strLength", "strPush", "listAppend", "listGetOpt", "listGetBang",
        "u8OfNat", "u16OfNat", "u32OfNat", "strByteSize", "strIntercalate", "strStartsWith", "strDrop", "strToNat", "strToInt",
        "arrMkEmpty", "arrMk", "arrPush", "arrSize", "arrGetD", "arrGetBang", "arrGetOpt", "arrSet", "arrPop",
        "arrToList"] do
      let t ← `($hp.$(mkIdent (Name.mkSimple f)))
      extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $t:term))
    for f in ["int_add", "int_sub", "int_mul", "int_div", "int_mod", "int_neg", "int_toNat", "int_natAbs", "int_lt",
        "int_le", "int_eq", "int_pow", "int_repr", "arr_get"] do
      let t ← `($(mkIdent (``PathBProved.Helpers ++ Name.mkSimple f)) $hp)
      extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $t:term))
  let fid := rootIdent fconst
  let fatId := rootIdent fat
  extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $fid:ident))
  extras := extras.push (← `(Lean.Parser.Tactic.simpLemma| $fn:ident))
  let depthLit := Syntax.mkNumLit (toString depth)
  let name := rootIdent thmName
  let auto ← `(tactic| pathb_auto [$extras,*])
  let innerAll := inner.push auto
  let last ← if inl.isEmpty then pure auto else
    `(tactic| (cases fuel with
      | zero => exact absurd h (by omega)
      | succ fuel =>
        $[$innerAll]*))
  if !selfRec then
    let allTacs := tacs.push last
    let ok ← elabChecked (thm := thmName) (← `(command|
      set_option maxHeartbeats 400000 in
      set_option maxRecDepth 4000 in
      theorem $name (ext : Nat → List (Option PathBProved.Val) → Option PathBProved.Val) (prim : PathBProved.Prim)
          $binders* (fuel : Nat) (h : $depthLit < fuel) :
          PathBProved.IR.Prog.run ext prim (PathBProved.compileProg $prog) fuel $idxLit [$args,*] = some $res := by
        rw [PathBProved.compileProg_ofList_correct ext prim $prog $loweredId]
        cases fuel with
        | zero => omega
        | succ fuel =>
          rw [PathBProved.Src.Prog.run_succ, $fatId:ident]
          $[$allTacs]*))
    unless ok do
      throwError "pathb_proved_theorem: the script does not prove the statement for {fnName}"
    modifyEnv fun env => thmExt.addEntry env
      { prog := progName, idx, thm := thmName, depth, helpers, recursive := false }
    return
  -- A function that calls itself: by induction on an argument that is a `Nat` or a `List`, each tried in turn.
  let resTyStx ← liftTermElabM (PrettyPrinter.delab resTy)
  let n := mkIdent `n
  let ih := mkIdent `ih
  let mut done := false
  let mut failed := (← get).messages
  for r in [0:doms.size] do
    if done then break
    let d := doms[r]!
    let isNat := d.isConstOf ``Nat
    let isList := d.isAppOfArity ``List 1
    if !isNat && !isList then continue
    let xr := xs[r]!
    let others := (xs.toList.zipIdx.filter (·.2 != r)).map (·.1) |>.toArray
    let measure ← if isNat then `($xr) else `(List.length $xr)
    let bound ← if depth == 0 then pure measure else `($depthLit + $measure)
    -- The theorem at the smaller argument, as a rule for the other arguments as values of the dump.
    let mut vs : Array Ident := #[]
    let mut hs : Array Ident := #[]
    let mut conds : Array Term := #[]
    let mut decs : Array Term := #[]
    let mut callArgs : Array Term := #[]
    let mut patArgs : Array Term := #[]
    let mut fnArgs : Array Term := #[]
    for j in [0:doms.size] do
      if j == r then
        let a ← if isNat then `(some (PathBProved.Val.nat $n)) else `(some (PathBProved.Enc.enc $n))
        callArgs := callArgs.push a
        patArgs := patArgs.push a
        fnArgs := fnArgs.push n
      else
        let v := mkIdent (Name.mkSimple s!"v{j + 1}")
        let hv := mkIdent (Name.mkSimple s!"hv{j + 1}")
        let ty ← liftTermElabM (PrettyPrinter.delab doms[j]!)
        vs := vs.push v
        hs := hs.push hv
        conds := conds.push (← `(PathBProved.Enc.enc (PathBProved.Enc.dec $v : $ty) = $v))
        decs := decs.push (← `((PathBProved.Enc.dec $v : $ty)))
        callArgs := callArgs.push (← `(some (PathBProved.Enc.enc (PathBProved.Enc.dec $v : $ty))))
        patArgs := patArgs.push (← `(some $v))
        fnArgs := fnArgs.push (← `((PathBProved.Enc.dec $v : $ty)))
    let selfRes ← `(some (PathBProved.Enc.enc ($fn $fnArgs* : $resTyStx)))
    let mut stmt ← `($run fuel $idxLit [$patArgs,*] = $selfRes)
    for c in conds.reverse do stmt ← `($c → $stmt)
    let rws ← hs.mapM fun h => `(tactic| rw [$h:ident] at h0)
    let rwsAll := rws.push (← `(tactic| exact h0))
    let hself := mkIdent `hself
    let selfTac ← if vs.isEmpty then
      `(tactic| have $hself : $stmt := $ih fuel (by omega))
    else `(tactic|
      have $hself : ∀ $vs*, $stmt := by
        intro $vs* $hs*
        have h0 : $run fuel $idxLit [$callArgs,*] = $selfRes := $ih $decs* fuel (by omega)
        $[$rwsAll]*)
    let selfLemma ← `(Lean.Parser.Tactic.simpLemma| $hself:ident)
    let autoRec ← `(tactic| pathb_auto [$selfLemma, $extras,*])
    let innerRec := inner.push autoRec
    let lastRec ← if inl.isEmpty then pure autoRec else
      `(tactic| (cases fuel with
        | zero => exact absurd h (by omega)
        | succ fuel =>
          $[$innerRec]*))
    let baseTacs := tacs.push last
    let stepTacs := (tacs.push selfTac).push lastRec
    let body ← if isNat then
      `(tactic| induction $xr:ident generalizing $others* fuel with
        | zero =>
          cases fuel with
          | zero => exact absurd h (Nat.not_lt_zero _)
          | succ fuel =>
            rw [PathBProved.Src.Prog.run_succ, $fatId:ident]
            $[$baseTacs]*
        | succ $n $ih =>
          cases fuel with
          | zero => exact absurd h (Nat.not_lt_zero _)
          | succ fuel =>
            rw [PathBProved.Src.Prog.run_succ, $fatId:ident]
            $[$stepTacs]*)
    else
      `(tactic| induction $xr:ident generalizing $others* fuel with
        | nil =>
          cases fuel with
          | zero => exact absurd h (Nat.not_lt_zero _)
          | succ fuel =>
            rw [PathBProved.Src.Prog.run_succ, $fatId:ident]
            $[$baseTacs]*
        | cons hd $n $ih =>
          simp only [List.length_cons] at h
          cases fuel with
          | zero => exact absurd h (Nat.not_lt_zero _)
          | succ fuel =>
            rw [PathBProved.Src.Prog.run_succ, $fatId:ident]
            $[$stepTacs]*)
    let saved ← get
    let ok ← elabChecked (thm := thmName) (← `(command|
      set_option maxHeartbeats 400000 in
      set_option maxRecDepth 4000 in
      theorem $name (ext : Nat → List (Option PathBProved.Val) → Option PathBProved.Val) (prim : PathBProved.Prim)
          $binders* (fuel : Nat) (h : $bound < fuel) :
          PathBProved.IR.Prog.run ext prim (PathBProved.compileProg $prog) fuel $idxLit [$args,*] = some $res := by
        rw [PathBProved.compileProg_ofList_correct ext prim $prog $loweredId]
        $body:tactic))
    if ok then done := true else
      failed := (← get).messages
      set saved
  unless done do
    modify fun s => { s with messages := failed }
    throwError "pathb_proved_theorem: the script does not prove the statement for {fnName} (it calls itself: by induction on an argument that is a Nat or a List, if there is one)"
  modifyEnv fun env => thmExt.addEntry env
    { prog := progName, idx, thm := thmName, depth, helpers, recursive := true }

elab "pathb_proved_theorem " fn:ident " in " prog:ident " as " name:ident : command => do
  let fnName ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo fn
  let progName ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo prog
  let fns ← liftCoreM <| progOf progName
  proveOne fnName progName ((← getCurrNamespace) ++ name.getId) fns

/-- `pathb_proved_theorems PROG`: `pathb_proved_theorem FN in PROG as FN.emitted` for every function of `PROG` that
is a Lean definition, callees first; a line for each, and the count. -/
elab "pathb_proved_theorems " prog:ident : command => do
  let progName ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo prog
  let fns ← liftCoreM <| progOf progName
  let env ← getEnv
  let defs := fns.filter fun (_, f) => env.contains f.name.toName
  let mut pending := defs
  let mut why : Std.HashMap Nat String := {}
  let mut proved : Array (Nat × String) := #[]
  -- Callees first: a function is tried once every definition it calls has been (all of them, when they call
  -- each other in a circle).
  while !pending.isEmpty do
    let waiting := pending.map (·.1)
    let ready := pending.filter fun (i, f) =>
      (codeScan f.body).1.all fun c => c == i || !waiting.contains c
    let batch := if ready.isEmpty then pending else ready
    pending := pending.filter fun (i, _) => !(batch.any (·.1 == i))
    for (i, f) in batch do
      let saved ← get
      try
        proveOne f.name.toName progName (f.name.toName ++ `emitted) fns
        -- Only the declarations and the registry are kept: not what a failed attempt logged before.
        modify fun s => { s with messages := saved.messages }
        proved := proved.push (i, f.name)
      catch e =>
        set saved
        why := why.insert i ((← e.toMessageData.toString).splitOn "\n").head!
  let mut lines : Array String := #[]
  for (i, f) in fns do
    if let some _ := proved.find? (·.1 == i) then lines := lines.push s!"theorem {i} {f.name}"
    else if let some w := why[i]? then
      lines := lines.push s!"none {i} {f.name}: {(w.splitOn "pathb_proved_theorem: ").getLast!}"
    else lines := lines.push s!"none {i} {f.name}: not a Lean definition (a function the compiler made)"
  logInfo m!"pathb_proved_theorems {progName}: {proved.size} theorems for {fns.length} functions ({defs.length} of them Lean definitions)\n{"\n".intercalate lines.toList}"

end Proved
end LeanPathB
