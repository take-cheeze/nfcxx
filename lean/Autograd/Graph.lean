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
  /-- A constant: every entry is the `id`-th constant. Its tangent is zero. -/
  | konst (id : Nat) (s : Shape)
  /-- Remove the axes the mask marks (each of size 1). -/
  | squeeze (m : List Bool) (a : Nat)
  /-- Insert an axis of size 1 at each place the mask marks. -/
  | unsqueeze (m : List Bool) (a : Nat)
  /-- Softmax along the axes where `sa` is 1 and `t` is not. -/
  | softmax (sa t : Shape) (a : Nat)
  | logsoftmax (sa t : Shape) (a : Nat)
  /-- The matrix product over the last two axes, `bs ++ [m, k]` times `bs ++ [k, c]`. -/
  | bmatmul (bs : Shape) (m k c : Nat) (a b : Nat)
  /-- The transpose of the last two axes of a value of shape `bs ++ [m, c]`. -/
  | btranspose (bs : Shape) (m c : Nat) (a : Nat)
  /-- The same entries in row-major order, from shape `s` to shape `s'` (`Reshape`). -/
  | reshape (s s' : Shape) (a : Nat)
  /--
  Along the last axis, of size `n`: entry `j` of the result is entry `tb[j]` of the source, or zero where the table
  has no index (`Gather`, with padding).
  -/
  | take (bs : Shape) (n : Nat) (tb : List (Option Nat)) (a : Nat)
  /-- The adjoint of `take`: entry `j` of the source is added into entry `tb[j]` of the result. -/
  | put (bs : Shape) (n : Nat) (tb : List (Option Nat)) (a : Nat)
  /--
  Leave out the first `b` and the last `e` places of the axis after `bs`, of size `m`; `n` are left (`Slice`). No
  table, so any of these may be a size only known when the program runs.
  -/
  | drop (bs : Shape) (m n b e : Nat) (post : Shape) (a : Nat)
  /-- The adjoint of `drop`: `b` zeros before and `e` after the `n` places of that axis (`Pad`). -/
  | pad (bs : Shape) (m n b e : Nat) (post : Shape) (a : Nat)
  /-- The maximum along the axes where `sa` is 1 and `t` is not; those axes are kept. -/
  | rmax (sa t : Shape) (a : Nat)
  /-- Where `a` attains that maximum: 1 there, 0 elsewhere. `y` is the value holding the maximum. -/
  | rmaxsel (sa t : Shape) (a y : Nat)
  | abs (a : Nat)
  /-- `Erf`; `kid` names the constant `2 / sqrt pi` of its derivative. -/
  | erf (kid : Nat) (a : Nat)
  | softplus (a : Nat)
  /-- Every entry times the `kid`-th constant. -/
  | scale (kid : Nat) (a : Nat)
  /-- Every entry plus the `kid`-th constant. -/
  | shift (kid : Nat) (a : Nat)
  deriving Repr, DecidableEq, Inhabited

/-- The values an instruction reads. -/
def Op.args : Op → List Nat
  | .add a b | .sub a b | .mul a b | .div a b | .matmul _ a b | .bmatmul _ _ _ _ a b | .rmaxsel _ _ a b => [a, b]
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a | .transpose a | .recip a | .sqrt a | .log a
  | .expand _ _ _ a | .sumTo _ _ _ a | .squeeze _ a | .unsqueeze _ a | .softmax _ _ a | .logsoftmax _ _ a
  | .btranspose _ _ _ a | .reshape _ _ a | .take _ _ _ a | .put _ _ _ a
  | .drop _ _ _ _ _ _ a | .pad _ _ _ _ _ _ a | .rmax _ _ a | .abs a | .erf _ a | .softplus a
  | .scale _ a | .shift _ a => [a]
  | .ones _ | .konst _ _ => []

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
  /-- The constants a program names by number (`1/n`, an epsilon). -/
  konst : Nat → R
  softmax : Shape → Shape → T R → T R
  logsoftmax : Shape → Shape → T R → T R
  rmax : Shape → Shape → T R → T R
  rmaxsel : Shape → Shape → T R → T R
  abs : R → R
  erf : R → R
  softplus : R → R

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
  | .konst id _ => fun _ => F.konst id
  | .squeeze m a => tsqueeze m (env a)
  | .unsqueeze m a => tunsqueeze m (env a)
  | .softmax sa t a => F.softmax sa t (env a)
  | .logsoftmax sa t a => F.logsoftmax sa t (env a)
  | .bmatmul bs _ k _ a b => tbmatmul bs k (env a) (env b)
  | .btranspose bs _ _ a => tbtranspose bs (env a)
  | .reshape s s' a => treshape s s' (env a)
  | .take bs _ tb a => ttake bs tb (env a)
  | .put bs _ tb a => tput bs tb (env a)
  | .drop bs _ _ b _ _ a => tdrop bs b (env a)
  | .pad bs _ n b _ _ a => tpad bs b n (env a)
  | .rmax sa t a => F.rmax sa t (env a)
  | .rmaxsel sa t a _ => F.rmaxsel sa t (env a)
  | .abs a => tmap F.abs (env a)
  | .erf _ a => tmap F.erf (env a)
  | .softplus a => tmap F.softplus (env a)
  | .scale kid a => tscale (F.konst kid) (env a)
  | .shift kid a => fun ix => env a ix + F.konst kid

/--
The tangent of an instruction: the change of its value, to first order, when its operands change by `denv`.
This table is the specification of the derivative. `exp' = exp`, `tanh' = 1 - tanh²`,
`sigmoid' = sigmoid * (1 - sigmoid)`, `relu' = sign ∘ relu` (1 where the input is positive and 0 elsewhere, 0 being
the usual choice at the kink), `sign' = 0`, `recip' = -recip²`, `sqrt' = recip (2 sqrt)`, `log' = recip`, and the
quotient rule for `a / b = a * recip b`. For `y = softmax x` along an axis, `dy = y * (dx - Σ (y * dx))`, the sum taken
along that axis; for `y = logsoftmax x`, `dy = dx - Σ (exp y * dx)`. The tangent of a maximum is the sum of the
tangents where it is attained (`rmaxsel`, itself with tangent zero): the derivative wherever the maximum is attained
once, and a choice where it is not, as for `relu` at 0. `abs' = sign`, `erf' = c * exp (-x²)` with `c` the constant
the instruction names (`2 / sqrt pi`), and `softplus' = 1 - exp (-softplus)`, which is the sigmoid.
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
  | .konst _ _ => tzero
  | .squeeze m a => tsqueeze m (denv a)
  | .unsqueeze m a => tunsqueeze m (denv a)
  | .softmax sa t a =>
    tmul (F.softmax sa t (env a))
      (tadd (denv a) (tneg (texpand [] sa (tsumTo [] sa t (tmul (F.softmax sa t (env a)) (denv a))))))
  | .logsoftmax sa t a =>
    tadd (denv a)
      (tneg (texpand [] sa (tsumTo [] sa t (tmul (tmap F.exp (F.logsoftmax sa t (env a))) (denv a)))))
  | .bmatmul bs _ k _ a b => tadd (tbmatmul bs k (denv a) (env b)) (tbmatmul bs k (env a) (denv b))
  | .btranspose bs _ _ a => tbtranspose bs (denv a)
  | .reshape s s' a => treshape s s' (denv a)
  | .take bs _ tb a => ttake bs tb (denv a)
  | .put bs _ tb a => tput bs tb (denv a)
  | .drop bs _ _ b _ _ a => tdrop bs b (denv a)
  | .pad bs _ n b _ _ a => tpad bs b n (denv a)
  | .rmax sa t a => tsumTo [] sa t (tmul (F.rmaxsel sa t (env a)) (denv a))
  | .rmaxsel _ _ _ _ => tzero
  | .abs a => tmul (tmap F.sign (env a)) (denv a)
  | .erf kid a => tmul (tscale (F.konst kid) (tmap F.exp (tneg (tmul (env a) (env a))))) (denv a)
  | .softplus a => tmul (tadd tones (tneg (tmap F.exp (tneg (tmap F.softplus (env a)))))) (denv a)
  | .scale kid a => tscale (F.konst kid) (denv a)
  | .shift _ a => denv a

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
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a | .recip a | .sqrt a | .log a
  | .abs a | .erf _ a | .softplus a | .scale _ a | .shift _ a =>
    decide (a < n) && decide (shp a = shp n)
  | .expand pre sa t a =>
    decide (a < n) && decide (shp a = sa) && decide (shp n = pre ++ t) && bokA sa t
  | .sumTo pre sa t a =>
    decide (a < n) && decide (shp a = pre ++ t) && decide (shp n = sa) && bokA sa t
  | .ones s | .konst _ s => decide (s = shp n)
  | .squeeze m a => decide (a < n) && decide (sqShape m (shp a) = some (shp n))
  | .unsqueeze m a => decide (a < n) && decide (sqShape m (shp n) = some (shp a))
  | .softmax sa t a | .logsoftmax sa t a =>
    decide (a < n) && decide (shp a = t) && decide (shp n = t) && bokA sa t
  | .bmatmul bs m k c a b =>
    decide (a < n) && decide (b < n) && decide (shp a = bs ++ [m, k]) && decide (shp b = bs ++ [k, c]) &&
      decide (shp n = bs ++ [m, c])
  | .btranspose bs m c a => decide (a < n) && decide (shp a = bs ++ [m, c]) && decide (shp n = bs ++ [c, m])
  | .reshape s s' a => decide (a < n) && decide (shp a = s) && decide (shp n = s') && decide (prod s = prod s')
  | .rmax sa t a => decide (a < n) && decide (shp a = t) && decide (shp n = sa) && bokA sa t
  | .rmaxsel sa t a y =>
    decide (a < n) && decide (y < n) && decide (shp a = t) && decide (shp y = sa) && decide (shp n = t) && bokA sa t
  | .take bs k tb a =>
    decide (a < n) && decide (shp a = bs ++ [k]) && decide (shp n = bs ++ [tb.length]) && tableOk k tb
  | .put bs k tb a =>
    decide (a < n) && decide (shp a = bs ++ [tb.length]) && decide (shp n = bs ++ [k]) && tableOk k tb
  | .drop bs m k b e post a =>
    decide (a < n) && decide (shp a = bs ++ m :: post) && decide (shp n = bs ++ k :: post) && decide (m = b + k + e)
  | .pad bs m k b e post a =>
    decide (a < n) && decide (shp a = bs ++ k :: post) && decide (shp n = bs ++ m :: post) && decide (m = b + k + e)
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

The adjoints are kept in an array indexed by value (`tab`), and `adj` reads it. A function `Nat → Option Nat`
updated with `upd` says the same thing (`setAdj_adj`), but as compiled code it is a chain of closures as long as the
number of updates, a lookup needs a stack frame per update (too deep for a WebAssembly host once a graph has a few
thousand nodes), and a list of pairs is searched from the front for every operand met for the first time: quadratic
in the size of the graph. The array is read and written in one step.
-/
def tabPad : Nat → Array (Option Nat) → Array (Option Nat)
  | 0, t => t
  | n + 1, t => tabPad n (t.push none)

/-- Entry `a` of the table becomes `x`; the table grows first if it is too short (it never is: `initSt`). -/
def tabSet (t : Array (Option Nat)) (a : Nat) (x : Option Nat) : Array (Option Nat) :=
  (tabPad (a + 1 - t.size) t).set! a x

theorem tabPad_size (n : Nat) (t : Array (Option Nat)) : (tabPad n t).size = t.size + n := by
  induction n generalizing t with
  | zero => rfl
  | succ n ih =>
    show (tabPad n (t.push none)).size = t.size + (n + 1)
    rw [ih, Array.size_push, Nat.add_assoc, Nat.add_comm 1 n]

theorem tabPad_get (n : Nat) (t : Array (Option Nat)) (j : Nat) : (tabPad n t).getD j none = t.getD j none := by
  induction n generalizing t with
  | zero => rfl
  | succ n ih =>
    show (tabPad n (t.push none)).getD j none = t.getD j none
    rw [ih, Array.getD_eq_get?, Array.getD_eq_get?, Array.getElem?_push]
    by_cases h : j = t.size
    · rw [if_pos h, h, Array.getElem?_eq_none_iff.mpr (Nat.le_refl _)]
      rfl
    · rw [if_neg h]

theorem tabSet_get (t : Array (Option Nat)) (a : Nat) (x : Option Nat) (j : Nat) :
    (tabSet t a x).getD j none = if j = a then x else t.getD j none := by
  have hsz : a < (tabPad (a + 1 - t.size) t).size := by
    rw [tabPad_size]; omega
  have e : tabSet t a x = (tabPad (a + 1 - t.size) t).set ⟨a, hsz⟩ x := by
    show (tabPad (a + 1 - t.size) t).setD a x = _
    unfold Array.setD
    rw [dif_pos hsz]
  rw [e, Array.getD_eq_get?, Array.get?_set]
  by_cases h : j = a
  · rw [if_pos h, if_pos h.symm]
    rfl
  · rw [if_neg h, if_neg (fun h' => h h'.symm), ← Array.getD_eq_get?, tabPad_get]

structure St where
  next : Nat
  /-- The instructions emitted so far, the newest first: `code` is this list reversed. Appending to the end of a
  list copies it, and the sweep emits an instruction or two for each one it reads. -/
  rcode : List Op
  tab : Array (Option Nat)

/-- The instructions emitted so far, in order. -/
def St.code (st : St) : List Op := st.rcode.reverse

/-- The value holding the adjoint of value `j`, if there is one yet. -/
def St.adj (st : St) (j : Nat) : Option Nat := st.tab.getD j none

/-- Emit one instruction. It defines value `st.next`. -/
def push (st : St) (op : Op) : St :=
  { next := st.next + 1, rcode := op :: st.rcode, tab := st.tab }

/-- Make value `v` the adjoint of value `a`. The state is taken apart first, so that the table is written in place:
an array is only when nothing else holds it. -/
def setAdj (st : St) (a v : Nat) : St :=
  match st with
  | { next, rcode, tab } => { next := next, rcode := rcode, tab := tabSet tab a (some v) }

/-- The state the sweep starts from: nothing emitted, and value `N` (the seed) as the adjoint of `out`. -/
def initSt (N out : Nat) : St :=
  { next := N + 1, rcode := [], tab := tabSet (tabPad (N + 1) (Array.mkEmpty (N + 1))) out (some N) }

theorem push_adj (st : St) (op : Op) : (push st op).adj = st.adj := rfl

theorem push_code (st : St) (op : Op) : (push st op).code = st.code ++ [op] := List.reverse_cons _ _

theorem setAdj_adj (st : St) (a v : Nat) : (setAdj st a v).adj = upd st.adj a (some v) := by
  funext j
  show (tabSet st.tab a (some v)).getD j none = if j = a then some v else st.tab.getD j none
  exact tabSet_get _ _ _ _

theorem setAdj_next (st : St) (a v : Nat) : (setAdj st a v).next = st.next := rfl

theorem setAdj_code (st : St) (a v : Nat) : (setAdj st a v).code = st.code := rfl

theorem initSt_adj (N out : Nat) : (initSt N out).adj = upd (fun _ => none) out (some N) := by
  funext j
  show (tabSet (tabPad (N + 1) (Array.mkEmpty (N + 1))) out (some N)).getD j none = if j = out then some N else none
  rw [tabSet_get, tabPad_get]
  rfl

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
    let st2 := push st1 (.mul g st.next)
    let st3 := push st2 (.sub g st1.next)
    accum st3 a st2.next
  | .sigmoid a =>
    let st1 := push st (.mul g k)
    let st2 := push st1 (.mul st.next k)
    let st3 := push st2 (.sub st.next st1.next)
    accum st3 a st2.next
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
  | .konst _ _ => st
  | .squeeze m a =>
    let st1 := push st (.unsqueeze m g)
    accum st1 a st.next
  | .unsqueeze m a =>
    let st1 := push st (.squeeze m g)
    accum st1 a st.next
  | .softmax sa t a =>
    let st1 := push st (.mul g k)
    let st2 := push st1 (.sumTo [] sa t st.next)
    let st3 := push st2 (.expand [] sa t st1.next)
    let st4 := push st3 (.sub g st2.next)
    let st5 := push st4 (.mul k st3.next)
    accum st5 a st4.next
  | .logsoftmax sa t a =>
    let st1 := push st (.sumTo [] sa t g)
    let st2 := push st1 (.expand [] sa t st.next)
    let st3 := push st2 (.exp k)
    let st4 := push st3 (.mul st1.next st2.next)
    let st5 := push st4 (.sub g st3.next)
    accum st5 a st4.next
  | .bmatmul bs m kk c a b =>
    let st1 := push st (.btranspose bs kk c b)
    let st2 := push st1 (.bmatmul bs m c kk g st.next)
    let st3 := accum st2 a st1.next
    let st4 := push st3 (.btranspose bs m kk a)
    let st5 := push st4 (.bmatmul bs kk m c st3.next g)
    accum st5 b st4.next
  | .btranspose bs m c a =>
    let st1 := push st (.btranspose bs c m g)
    accum st1 a st.next
  | .reshape s s' a =>
    let st1 := push st (.reshape s' s g)
    accum st1 a st.next
  | .take bs n tb a =>
    let st1 := push st (.put bs n tb g)
    accum st1 a st.next
  | .put bs n tb a =>
    let st1 := push st (.take bs n tb g)
    accum st1 a st.next
  | .drop bs m n b e post a =>
    let st1 := push st (.pad bs m n b e post g)
    accum st1 a st.next
  | .pad bs m n b e post a =>
    let st1 := push st (.drop bs m n b e post g)
    accum st1 a st.next
  | .rmax sa t a =>
    let st1 := push st (.rmaxsel sa t a k)
    let st2 := push st1 (.expand [] sa t g)
    let st3 := push st2 (.mul st1.next st.next)
    accum st3 a st2.next
  | .rmaxsel _ _ _ _ => st
  | .abs a =>
    let st1 := push st (.sign a)
    let st2 := push st1 (.mul g st.next)
    accum st2 a st1.next
  | .erf kid a =>
    let st1 := push st (.mul a a)
    let st2 := push st1 (.neg st.next)
    let st3 := push st2 (.exp st1.next)
    let st4 := push st3 (.scale kid st2.next)
    let st5 := push st4 (.mul g st3.next)
    accum st5 a st4.next
  | .softplus a =>
    let st1 := push st (.neg k)
    let st2 := push st1 (.exp st.next)
    let st3 := push st2 (.mul g st1.next)
    let st4 := push st3 (.sub g st2.next)
    accum st4 a st3.next
  | .scale kid a =>
    let st1 := push st (.scale kid g)
    accum st1 a st.next
  | .shift _ a => accum st a g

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
`bwd` as a loop: over the program reversed, `k` one more than the number of the value the first instruction of the
list defines. `bwd` itself returns through one stack frame per instruction, which a long program cannot afford where
the stack is small (WebAssembly); `bwd_eq_bwdTR` below proves the two equal, and its `@[csimp]` makes compiled code
run this one. What is proved about `bwd` is thereby proved about the code that runs.
-/
def bwdLoop (shp : Nat → Shape) : List Op → Nat → St → St
  | [], _, st => st
  | op :: rops, k, st => bwdLoop shp rops (k - 1) (stepBack shp (k - 1) op st)

def bwdTR (shp : Nat → Shape) (ops : List Op) (n : Nat) (st : St) : St :=
  bwdLoop shp ops.reverse (n + ops.length) st

theorem bwdLoop_append (shp : Nat → Shape) (xs ys : List Op) (k : Nat) (st : St) :
    bwdLoop shp (xs ++ ys) k st = bwdLoop shp ys (k - xs.length) (bwdLoop shp xs k st) := by
  induction xs generalizing k st with
  | nil => rfl
  | cons x xs ih =>
    show bwdLoop shp (xs ++ ys) (k - 1) _ = bwdLoop shp ys (k - (xs.length + 1)) (bwdLoop shp xs (k - 1) _)
    rw [ih, Nat.sub_sub, Nat.add_comm 1]

theorem bwd_eq_bwdLoop (shp : Nat → Shape) (ops : List Op) (n : Nat) (st : St) :
    bwd shp ops n st = bwdLoop shp ops.reverse (n + ops.length) st := by
  induction ops generalizing n with
  | nil => rfl
  | cons op ops ih =>
    show stepBack shp n op (bwd shp ops (n + 1) st) = bwdLoop shp (op :: ops).reverse (n + (ops.length + 1)) st
    rw [ih, List.reverse_cons, bwdLoop_append, List.length_reverse]
    have e1 : n + (ops.length + 1) = n + 1 + ops.length := by
      rw [Nat.add_assoc, Nat.add_comm ops.length 1]
    have e2 : n + 1 + ops.length - ops.length = n + 1 := Nat.add_sub_cancel _ _
    rw [e1, e2]
    rfl

@[csimp] theorem bwd_eq_bwdTR : @bwd = @bwdTR := by
  funext shp ops n st
  exact bwd_eq_bwdLoop shp ops n st

/--
Differentiate value `out` of the program `ops` over `nin` inputs. With `N = nin + ops.length`, value `N` is the seed
(the adjoint of `out`, supplied by the caller), the emitted `code` defines the values from `N + 1` on, and `adj j` is
the value holding the gradient of input `j`.
-/
def backward (shp : Nat → Shape) (nin : Nat) (ops : List Op) (out : Nat) : St :=
  let N := nin + ops.length
  bwd shp ops nin (initSt N out)

end Nfcxx.Autograd
