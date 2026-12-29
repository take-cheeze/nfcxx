/-
`pathb_proved_prog ENTRY as NAME`: export `ENTRY` as `exportLeanPathB` does, and define

  NAME : List (Nat × PathBProved.Src.Fun)

as the functions of that export that were written by the proved lowering (`LeanPathB/Proved.lean`), each with its
index in the dump. The dump holds `(PathBProved.compileFun f).text` for each of them, so a theorem about
`PathBProved.compileProg NAME` is a theorem about what the dump says (tests/lean-pathb/proved).
-/
import LeanPathB.Export

namespace LeanPathB
namespace Proved

open Lean Elab Command
open PathBProved

private def binOpExpr : BinOp → Expr
  | .add => mkConst ``BinOp.add | .sub => mkConst ``BinOp.sub | .mul => mkConst ``BinOp.mul
  | .div => mkConst ``BinOp.div | .mod => mkConst ``BinOp.mod | .eq => mkConst ``BinOp.eq
  | .lt => mkConst ``BinOp.lt

private def valExpr : Src.Val → Expr
  | .lit n => mkApp (mkConst ``Src.Val.lit) (toExpr n)
  | .boolLit b => mkApp (mkConst ``Src.Val.boolLit) (toExpr b)
  | .alias x => mkApp (mkConst ``Src.Val.alias) (toExpr x)
  | .bin op a b => mkApp3 (mkConst ``Src.Val.bin) (binOpExpr op) (toExpr a) (toExpr b)
  | .succ a => mkApp (mkConst ``Src.Val.succ) (toExpr a)
  | .call f args => mkApp2 (mkConst ``Src.Val.call) (toExpr f) (toExpr args)
  | .closure f arity => mkApp2 (mkConst ``Src.Val.closure) (toExpr f) (toExpr arity)

private def codeExpr : Src.Code → Expr
  | .let_ x v k => mkApp3 (mkConst ``Src.Code.let_) (toExpr x) (valExpr v) (codeExpr k)
  | .casesBool x f t => mkApp3 (mkConst ``Src.Code.casesBool) (toExpr x) (codeExpr f) (codeExpr t)
  | .casesNat x z p s => mkApp4 (mkConst ``Src.Code.casesNat) (toExpr x) (codeExpr z) (toExpr p) (codeExpr s)
  | .ret x => mkApp (mkConst ``Src.Code.ret) (toExpr x)

private def funExpr (f : Src.Fun) : Expr :=
  mkApp3 (mkConst ``Src.Fun.mk) (toExpr f.name) (toExpr f.nparams) (codeExpr f.body)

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

end Proved
end LeanPathB
