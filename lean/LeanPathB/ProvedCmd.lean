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

/-!
`pathb_proved_theorem FN in PROG as NAME`: state and prove, for the function `FN` of `PROG` (a list made by
`pathb_proved_prog`), that the dump computes the Lean definition:

  theorem NAME (ext) (prim) (x₁ ... : Nat or Bool) (fuel : Nat) (h : 0 < fuel) :
      IR.Prog.run ext prim (compileProg PROG) fuel INDEX [some (.nat x₁), ...] = some (.nat (FN x₁ ...))

with `x.toNat` for a `Bool`, argument or result. It is for the simplest class of functions only: every argument
and the result a `Nat` or a `Bool`, no call of another function, no helper of the runtime, no recursion. The proof is
one fixed script (`compileProg_ofList_correct`, a case split for each `Bool` argument, the evaluator unfolded by
`simp`, a case split for each condition left, `omega`); when the script does not close the goal the command fails with what is left.
-/

/-- `Nat` or `Bool`. -/
private def simpleType? (t : Lean.Expr) : Option Bool :=
  if t.isConstOf ``Nat then some false else if t.isConstOf ``Bool then some true else none

private unsafe def progOfUnsafe (n : Name) : CoreM (List (Nat × Src.Fun)) :=
  evalConst (List (Nat × Src.Fun)) n

@[implemented_by progOfUnsafe]
private opaque progOf (n : Name) : CoreM (List (Nat × Src.Fun))

/-- Split on the first condition of an `if` or a `decide` of the goal, and rewrite with it in both cases. -/
elab "pathb_cases" : tactic => Tactic.withMainContext do
  let g ← Tactic.getMainGoal
  let t ← instantiateMVars (← g.getType)
  let some e := t.find? fun e =>
      (e.isAppOfArity ``ite 5 || e.isAppOfArity ``Decidable.decide 2) && !e.hasLooseBVars
    | throwError "pathb_cases: no condition in the goal"
  let c := if e.isAppOfArity ``ite 5 then e.getArg! 1 else e.getArg! 0
  let (a, b) ← g.byCases c `hc
  Tactic.replaceMainGoal [a.mvarId, b.mvarId]
  let hc := mkIdent `hc
  -- `simp` must use the condition, or the same split would come again.
  Tactic.evalTactic (← `(tactic| all_goals (first | (simp [$hc:ident, Bool.beq_eq_decide_eq]; done) | simp [$hc:ident, Bool.beq_eq_decide_eq])))

/-- What is left after the evaluator is unfolded: case splits on the conditions, and arithmetic. -/
syntax "pathb_close" : tactic
macro_rules
  | `(tactic| pathb_close) =>
    `(tactic| ((repeat' pathb_cases) <;> first | done | omega | (simp_all; done) | (simp_all <;> omega)))

elab "pathb_proved_theorem " fn:ident " in " prog:ident " as " name:ident : command => do
  let fnName ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo fn
  let progName ← liftCoreM <| realizeGlobalConstNoOverloadWithInfo prog
  let info ← getConstInfo fnName
  -- The arguments and the result.
  let mut t := info.type
  let mut kinds : Array Bool := #[]
  while t.isForall do
    let some b := simpleType? t.bindingDomain!
      | throwError "pathb_proved_theorem: an argument of {fnName} is neither a Nat nor a Bool"
    kinds := kinds.push b
    t := t.bindingBody!
  let some resBool := simpleType? t
    | throwError "pathb_proved_theorem: the result of {fnName} is neither a Nat nor a Bool"
  let fns ← liftCoreM <| progOf progName
  let some (idx, src) := fns.find? (fun p => p.2.name == toString fnName)
    | throwError "pathb_proved_theorem: {fnName} is not a function of {progName} (it was not written by the proved lowering, or it was inlined)"
  if src.nparams != kinds.size then
    throwError "pathb_proved_theorem: {fnName} takes {kinds.size} arguments, its compiled form {src.nparams}"
  let body := toString (repr src.body)
  for c in ["call", "extern", "pap", "apply", "over", "beqVia", "str", "ctor", "proj"] do
    if (body.splitOn s!"LetVal.{c}").length > 1 then
      throwError "pathb_proved_theorem: {fnName} is outside the class this command proves (its body has a `{c}`)"
  let xs : Array Ident := (Array.range kinds.size).map fun i => mkIdent (Name.mkSimple s!"x{i + 1}")
  let mut binders : Array (TSyntax ``Lean.Parser.Term.bracketedBinder) := #[]
  let mut args : Array Term := #[]
  for x in xs, b in kinds do
    if b then
      binders := binders.push (← `(bracketedBinder| ($x : Bool)))
      args := args.push (← `(some (PathBProved.Val.nat (Bool.toNat $x))))
    else
      binders := binders.push (← `(bracketedBinder| ($x : Nat)))
      args := args.push (← `(some (PathBProved.Val.nat $x)))
  let app ← `($fn $xs*)
  let res ← if resBool then `(Bool.toNat $app) else pure app
  let idxLit := Syntax.mkNumLit (toString idx)
  let mut tac ← `(tactic|
    (simp [$prog:ident, PathBProved.Src.Prog.ofList, PathBProved.Src.Fun.run, PathBProved.Src.Code.eval,
        PathBProved.Src.LetVal.eval, PathBProved.Src.Env.set, PathBProved.Src.Env.init, PathBProved.Src.Env.read,
        PathBProved.Src.Env.readArgs, PathBProved.Src.Env.bindFields, PathBProved.Src.Env.bindAll,
        PathBProved.Src.Jps.set, PathBProved.BinOp.eval, PathBProved.BinOp.evalNat, PathBProved.Val.field,
        PathBProved.Val.tag, PathBProved.Val.asNat, Bool.beq_eq_decide_eq, $fn:ident] <;> pathb_close))
  for x in xs.reverse, b in kinds.reverse do
    if b then tac ← `(tactic| (cases $x:ident <;> $tac:tactic))
  elabCommand (← `(command|
    theorem $name (ext : Nat → List (Option PathBProved.Val) → Option PathBProved.Val) (prim : PathBProved.Prim)
        $binders* (fuel : Nat) (h : 0 < fuel) :
        PathBProved.IR.Prog.run ext prim (PathBProved.compileProg $prog) fuel $idxLit [$args,*] =
          some (PathBProved.Val.nat $res) := by
      rw [PathBProved.compileProg_ofList_correct ext prim $prog (by decide)]
      cases fuel with
      | zero => omega
      | succ fuel =>
        rw [PathBProved.Src.Prog.run_succ]
        $tac:tactic))

end Proved
end LeanPathB
