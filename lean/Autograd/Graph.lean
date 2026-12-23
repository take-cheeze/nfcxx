import Autograd.Algebra

/-!
Reverse-mode differentiation of a straight-line tensor program, with the gradient emitted as more instructions of the
same program (`backward`). This is the executable part: it works on value numbers and shapes only, never on numbers.

The meaning of a program (`evalOp`, `run`), the derivative it is specified against (`tanOp`, `runT`: the tangent of each
instruction, the table a calculus text gives) and the shape check (`wfProg`) are here too. `Autograd/Correct.lean` proves
`backward` against them.

Values are numbered. The inputs are values `0 .. nin - 1`, and instruction `i` of the program defines value `nin + i`
from earlier values.
-/

namespace Nfcxx.Autograd

/-- One instruction. Its operands are value numbers. The names follow the ONNX operators they are printed as. -/
inductive Op where
  | add (a b : Nat)
  | sub (a b : Nat)
  | mul (a b : Nat)
  | neg (a : Nat)
  | ident (a : Nat)
  | exp (a : Nat)
  | tanh (a : Nat)
  | sigmoid (a : Nat)
  | relu (a : Nat)
  /-- `Sign`: 1, 0 or -1. The backward pass of `relu` uses it. -/
  | sign (a : Nat)
  /-- A tensor of ones of the given shape (`ConstantOfShape`). -/
  | ones (s : Shape)
  /-- The product of two matrices; `k` is the inner dimension. -/
  | matmul (k : Nat) (a b : Nat)
  /-- The transpose of a matrix. -/
  | transpose (a : Nat)
  /-- `a / b`, which is `a * recip b`. -/
  | div (a b : Nat)
  | recip (a : Nat)
  | sqrt (a : Nat)
  | log (a : Nat)
  /-- Broadcast a value of shape `sa` to the shape `pre ++ t` (`Expand`). -/
  | expand (pre sa t : Shape) (a : Nat)
  /-- Sum a value of shape `pre ++ t` down to the shape `sa` (`ReduceSum` over the broadcast axes). -/
  | sumTo (pre sa t : Shape) (a : Nat)
  deriving Repr, DecidableEq, Inhabited

/-- The values an instruction reads. -/
def Op.args : Op → List Nat
  | .add a b | .sub a b | .mul a b | .div a b | .matmul _ a b => [a, b]
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a | .transpose a | .recip a | .sqrt a | .log a
  | .expand _ _ _ a | .sumTo _ _ _ a => [a]
  | .ones _ => []

/-- `env` with value `n` set to `v`. -/
def upd {α : Type} (env : Nat → α) (n : Nat) (v : α) : Nat → α := fun j => if j = n then v else env j

/-- The transcendental functions, left uninterpreted: the proofs hold for any choice of them. -/
structure Fns (R : Type) where
  exp : R → R
  tanh : R → R
  sigmoid : R → R
  relu : R → R
  sign : R → R
  recip : R → R
  sqrt : R → R
  log : R → R

section Semantics
variable {R : Type} [CRing R]

/-- The value an instruction computes. -/
def evalOp (F : Fns R) (env : Nat → T R) : Op → T R
  | .add a b => tadd (env a) (env b)
  | .sub a b => tadd (env a) (tneg (env b))
  | .mul a b => tmul (env a) (env b)
  | .neg a => tneg (env a)
  | .ident a => env a
  | .exp a => tmap F.exp (env a)
  | .tanh a => tmap F.tanh (env a)
  | .sigmoid a => tmap F.sigmoid (env a)
  | .relu a => tmap F.relu (env a)
  | .sign a => tmap F.sign (env a)
  | .ones _ => tones
  | .matmul k a b => tmatmul k (env a) (env b)
  | .transpose a => ttranspose (env a)
  | .div a b => tmul (env a) (tmap F.recip (env b))
  | .recip a => tmap F.recip (env a)
  | .sqrt a => tmap F.sqrt (env a)
  | .log a => tmap F.log (env a)
  | .expand pre sa _ a => texpand pre sa (env a)
  | .sumTo pre sa t a => tsumTo pre sa t (env a)

/--
The tangent of an instruction: the change of its value, to first order, when its operands change by `denv`.
This table is the specification of the derivative. `exp' = exp`, `tanh' = 1 - tanh²`,
`sigmoid' = sigmoid * (1 - sigmoid)`, `relu' = sign ∘ relu` (1 where the input is positive and 0 elsewhere, 0 being
the usual choice at the kink), `sign' = 0`, `recip' = -recip²`, `sqrt' = recip (2 sqrt)`, `log' = recip`, and the
quotient rule for `a / b = a * recip b`.
-/
def tanOp (F : Fns R) (env denv : Nat → T R) : Op → T R
  | .add a b => tadd (denv a) (denv b)
  | .sub a b => tadd (denv a) (tneg (denv b))
  | .mul a b => tadd (tmul (denv a) (env b)) (tmul (env a) (denv b))
  | .neg a => tneg (denv a)
  | .ident a => denv a
  | .exp a => tmul (tmap F.exp (env a)) (denv a)
  | .tanh a =>
    tmul (tadd tones (tneg (tmul (tmap F.tanh (env a)) (tmap F.tanh (env a))))) (denv a)
  | .sigmoid a =>
    tmul (tmul (tmap F.sigmoid (env a)) (tadd tones (tneg (tmap F.sigmoid (env a))))) (denv a)
  | .relu a => tmul (tmap F.sign (tmap F.relu (env a))) (denv a)
  | .sign _ => tzero
  | .ones _ => tzero
  | .matmul k a b => tadd (tmatmul k (denv a) (env b)) (tmatmul k (env a) (denv b))
  | .transpose a => ttranspose (denv a)
  | .div a b =>
    tmul (tadd (denv a) (tneg (tmul (tmul (env a) (tmap F.recip (env b))) (denv b)))) (tmap F.recip (env b))
  | .recip a => tmul (tneg (tmul (tmap F.recip (env a)) (tmap F.recip (env a)))) (denv a)
  | .sqrt a => tmul (tmap F.recip (tadd (tmap F.sqrt (env a)) (tmap F.sqrt (env a)))) (denv a)
  | .log a => tmul (tmap F.recip (env a)) (denv a)
  | .expand pre sa _ a => texpand pre sa (denv a)
  | .sumTo pre sa t a => tsumTo pre sa t (denv a)

/-- Run a program: instruction `i` defines value `n + i`. -/
def run (F : Fns R) : List Op → Nat → (Nat → T R) → (Nat → T R)
  | [], _, env => env
  | op :: ops, n, env => run F ops (n + 1) (upd env n (evalOp F env op))

/-- The tangents of a program's values, for the input tangents in `denv`. -/
def runT (F : Fns R) : List Op → Nat → (Nat → T R) → (Nat → T R) → (Nat → T R)
  | [], _, _, denv => denv
  | op :: ops, n, env, denv =>
    runT F ops (n + 1) (upd env n (evalOp F env op)) (upd denv n (tanOp F env denv op))

end Semantics

/-- Whether instruction `op`, defining value `n`, uses earlier values only and agrees with the shapes `shp`. -/
def opOk (shp : Nat → Shape) (n : Nat) : Op → Bool
  | .add a b | .sub a b | .mul a b | .div a b =>
    decide (a < n) && decide (b < n) && decide (shp a = shp n) && decide (shp b = shp n)
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a | .recip a | .sqrt a | .log a =>
    decide (a < n) && decide (shp a = shp n)
  | .expand pre sa t a =>
    decide (a < n) && decide (shp a = sa) && decide (shp n = pre ++ t) && bokA sa t
  | .sumTo pre sa t a =>
    decide (a < n) && decide (shp a = pre ++ t) && decide (shp n = sa) && bokA sa t
  | .ones s => decide (s = shp n)
  | .matmul k a b =>
    decide (a < n) && decide (b < n) &&
      (match shp n with
       | [m, c] => decide (shp a = [m, k]) && decide (shp b = [k, c])
       | _ => false)
  | .transpose a =>
    decide (a < n) &&
      (match shp n with
       | [c, m] => decide (shp a = [m, c])
       | _ => false)

/-- Whether every instruction of the program is `opOk`; the first one defines value `n`. -/
def wfProg (shp : Nat → Shape) : List Op → Nat → Bool
  | [], _ => true
  | op :: ops, n => opOk shp n op && wfProg shp ops (n + 1)

/--
The state of the backward sweep: `code` is the instructions emitted so far, `next` the number of the next value they
define, and `adj j` the value holding the adjoint of value `j` accumulated so far (`none`: zero).
-/
structure St where
  next : Nat
  code : List Op
  adj : Nat → Option Nat

/-- Emit one instruction. It defines value `st.next`. -/
def push (st : St) (op : Op) : St :=
  { next := st.next + 1, code := st.code ++ [op], adj := st.adj }

/-- Make value `v` the adjoint of value `a`. -/
def setAdj (st : St) (a v : Nat) : St :=
  { next := st.next, code := st.code, adj := upd st.adj a (some v) }

/-- Add value `c` to the adjoint of value `a`. -/
def accum (st : St) (a c : Nat) : St :=
  match st.adj a with
  | none => setAdj st a c
  | some p => setAdj (push st (.add p c)) a st.next

/--
The vector-Jacobian product of one instruction: `k` is the value it defines and `g` the value holding the adjoint of
`k`. Emits the instructions computing each operand's share and adds it to that operand's adjoint.
-/
def vjp (shp : Nat → Shape) (k : Nat) (st : St) (g : Nat) : Op → St
  | .add a b => accum (accum st a g) b g
  | .sub a b =>
    let st1 := accum st a g
    let st2 := push st1 (.neg g)
    accum st2 b st1.next
  | .mul a b =>
    let st1 := push st (.mul g b)
    let st2 := accum st1 a st.next
    let st3 := push st2 (.mul g a)
    accum st3 b st2.next
  | .neg a =>
    let st1 := push st (.neg g)
    accum st1 a st.next
  | .ident a => accum st a g
  | .exp a =>
    let st1 := push st (.mul g k)
    accum st1 a st.next
  | .tanh a =>
    let st1 := push st (.mul k k)
    let st2 := push st1 (.ones (shp k))
    let st3 := push st2 (.sub st1.next st.next)
    let st4 := push st3 (.mul g st2.next)
    accum st4 a st3.next
  | .sigmoid a =>
    let st1 := push st (.ones (shp k))
    let st2 := push st1 (.sub st.next k)
    let st3 := push st2 (.mul k st1.next)
    let st4 := push st3 (.mul g st2.next)
    accum st4 a st3.next
  | .relu a =>
    let st1 := push st (.sign k)
    let st2 := push st1 (.mul g st.next)
    accum st2 a st1.next
  | .sign _ => st
  | .ones _ => st
  | .matmul _ a b =>
    match shp k with
    | [m, c] =>
      let st1 := push st (.transpose b)
      let st2 := push st1 (.matmul c g st.next)
      let st3 := accum st2 a st1.next
      let st4 := push st3 (.transpose a)
      let st5 := push st4 (.matmul m st3.next g)
      accum st5 b st4.next
    | _ => st
  | .transpose a =>
    let st1 := push st (.transpose g)
    accum st1 a st.next
  | .div a b =>
    let st1 := push st (.div g b)
    let st2 := accum st1 a st.next
    let st3 := push st2 (.mul st.next k)
    let st4 := push st3 (.neg st2.next)
    accum st4 b st3.next
  | .recip a =>
    let st1 := push st (.mul k k)
    let st2 := push st1 (.mul g st.next)
    let st3 := push st2 (.neg st1.next)
    accum st3 a st2.next
  | .sqrt a =>
    let st1 := push st (.add k k)
    let st2 := push st1 (.div g st.next)
    accum st2 a st1.next
  | .log a =>
    let st1 := push st (.div g a)
    accum st1 a st.next
  | .expand pre sa t a =>
    let st1 := push st (.sumTo pre sa t g)
    accum st1 a st.next
  | .sumTo pre sa t a =>
    let st1 := push st (.expand pre sa t g)
    accum st1 a st.next

/-- Handle the instruction defining value `n`, if anything depends on it. -/
def stepBack (shp : Nat → Shape) (n : Nat) (op : Op) (st : St) : St :=
  match st.adj n with
  | none => st
  | some g => vjp shp n st g op

/-- The backward sweep over a program whose first instruction defines value `n`: last instruction first. -/
def bwd (shp : Nat → Shape) : List Op → Nat → St → St
  | [], _, st => st
  | op :: ops, n, st => stepBack shp n op (bwd shp ops (n + 1) st)

/--
Differentiate value `out` of the program `ops` over `nin` inputs. With `N = nin + ops.length`, value `N` is the seed
(the adjoint of `out`, supplied by the caller), the emitted `code` defines the values from `N + 1` on, and `adj j` is
the value holding the gradient of input `j`.
-/
def backward (shp : Nat → Shape) (nin : Nat) (ops : List Op) (out : Nat) : St :=
  let N := nin + ops.length
  bwd shp ops nin { next := N + 1, code := [], adj := upd (fun _ => none) out (some N) }

end Nfcxx.Autograd
