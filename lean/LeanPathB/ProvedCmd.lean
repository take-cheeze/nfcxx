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

private def optNatsExpr (l : List (Option Nat)) : Expr := toExpr l

private def valExpr : Src.LetVal → Expr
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

end Proved
end LeanPathB
