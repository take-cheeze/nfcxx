import Autograd

/-!
The hypotheses of the locked theorems can be met: a theorem whose hypotheses nothing satisfies is true and says
nothing. `tests/lean/statements/run.sh` checks this file.

Most hypotheses in `lean/Spec/statements.txt` are a check that the compiled code runs before it answers
(`wfProg … = true`, `valid src tgt = true`, `lower h w ops = some ns`), so they hold whenever there is an answer.
`backward_correct` has two more, which nothing checks at run time: a commutative ring `R` and the functions `F`.
Here is one of each, and a program that passes the shape check, so the theorem's conclusion is stated about it.
-/

namespace Nfcxx.Autograd.Witness

/-- The integers are a `CRing`: its axioms do not contradict each other. -/
instance : CRing Int where
  zero := 0
  one := 1
  add := Int.add
  mul := Int.mul
  neg := Int.neg
  add_assoc := Int.add_assoc
  add_comm := Int.add_comm
  add_zero := Int.add_zero
  add_neg := Int.add_right_neg
  mul_assoc := Int.mul_assoc
  mul_comm := Int.mul_comm
  mul_one := Int.mul_one
  mul_add := Int.mul_add

/-- Some functions over the integers; the theorem holds for any. -/
def fns : Fns Int where
  exp := id
  tanh := id
  sigmoid := id
  relu := id
  sign := id
  recip := id
  sqrt := id
  log := id
  konst := fun _ => 1
  softmax := fun _ _ t => t
  logsoftmax := fun _ _ t => t
  rmax := fun _ _ t => t
  rmaxsel := fun _ _ t => t
  abs := id
  erf := id
  softplus := id

/-- `x2 = x0 * x1`, `x3 = x2 + x0`, on vectors of two entries. -/
def prog : List Op := [.mul 0 1, .add 2 0]
def shp : Nat → Shape := fun _ => [2]

theorem prog_wf : wfProg shp prog 2 = true := by decide

/-- `backward_correct` about that program, with nothing left to assume. -/
theorem holds (env denv : Nat → T Int) (seed : T Int) :
    sum 2 (fun j => dot (shp j) (grad fns shp 2 prog 3 env seed j) (denv j))
      = dot (shp 3) seed (runT fns prog 2 env denv 3) :=
  backward_correct fns shp 2 prog 3 prog_wf (by decide) env denv seed

end Nfcxx.Autograd.Witness
