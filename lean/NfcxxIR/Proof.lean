import NfcxxIR.SExp
import NfcxxIR.Top
import Std.Tactic.BVDecide

/-!
Lean 4 kernel support for Path B proof verification (`pathb-proof`),
modeled after `https://github.com/faithandbrave/proof_cpp`.

Provides:
- Structural validation of Path B `--proof` IR forms (`annotate`, `noexcept`,
  `param-nonnull`, `fn-decl`).
- Verified integer, nonlinear-induction, and array-frame lemmas used by
  Lean 4 proof obligations emitted by `tools/pathb-proof`.
-/

namespace Nfcxx.IR.Proof

structure ProofSummary where
  functions : Nat := 0
  fnDecls : Nat := 0
  annotations : Nat := 0
  noexceptFns : Nat := 0
  deriving Repr

private def countAnnotate : List SExp → Nat
  | [] => 0
  | SExp.list (SExp.atom "annotate" :: _) :: rest => 1 + countAnnotate rest
  | _ :: rest => countAnnotate rest

private def hasNoexcept : List SExp → Bool
  | [] => false
  | SExp.list [SExp.atom "noexcept"] :: _ => true
  | _ :: rest => hasNoexcept rest

/-- Validate and summarize Path B `--proof` IR top-level forms. -/
def summarizeForms (forms : Array SExp) : Except String ProofSummary := do
  let mut acc : ProofSummary := {}
  for form in forms do
    match form with
    | SExp.list (SExp.atom "function" :: SExp.atom _ :: rest) =>
      acc := {
        acc with
        functions := acc.functions + 1
        annotations := acc.annotations + countAnnotate rest
        noexceptFns := acc.noexceptFns + (if hasNoexcept rest then 1 else 0)
      }
    | SExp.list (SExp.atom "fn-decl" :: SExp.atom _ :: rest) =>
      acc := {
        acc with
        fnDecls := acc.fnDecls + 1
        annotations := acc.annotations + countAnnotate rest
        noexceptFns := acc.noexceptFns + (if hasNoexcept rest then 1 else 0)
      }
    | SExp.list (SExp.atom "global" :: SExp.atom _ :: rest) =>
      acc := { acc with annotations := acc.annotations + countAnnotate rest }
    | _ => pure ()
  return acc

/-- Signed 32-bit range predicate for Lean 4 proof certificates. -/
def inS32 (x : Int) : Prop := -2147483648 ≤ x ∧ x ≤ 2147483647

/-- Signed 64-bit range predicate for Lean 4 proof certificates. -/
def inS64 (x : Int) : Prop := -9223372036854775808 ≤ x ∧ x ≤ 9223372036854775807

/-- Triangular sum step lemma: `i * (i - 1) / 2 + i = (i + 1) * i / 2` for `i ≥ 0`. -/
theorem sum_step (i : Int) (_hi : 0 ≤ i) :
    i * (i - 1) / 2 + i = (i + 1) * i / 2 := by
  have h1 : (i + 1) * i = i * (i - 1) + 2 * i := by
    rw [Int.add_mul, Int.one_mul, Int.mul_sub, Int.mul_one]
    omega
  rw [h1, Int.add_ediv_of_dvd_right (by exact ⟨i, by omega⟩)]
  omega

theorem sum_nonneg (i : Int) (hi : 0 ≤ i) : 0 ≤ i * (i - 1) / 2 := by
  have : 0 ≤ i * (i - 1) := by
    by_cases h0 : i = 0
    · simp [h0]
    · exact Int.mul_nonneg hi (by omega)
  omega

theorem sum_bound (i : Int) (h0 : 0 ≤ i) (hi : i ≤ 1000) :
    0 ≤ i * (i - 1) / 2 ∧ i * (i - 1) / 2 ≤ 500000 := by
  have h1 : 0 ≤ i * (i - 1) := by
    by_cases he : i = 0
    · simp [he]
    · exact Int.mul_nonneg h0 (by omega)
  have h2 : i * (i - 1) ≤ 1000 * 1000 := by
    by_cases he : i = 0
    · simp [he]
    · exact Int.mul_le_mul (by omega) (by omega) (by omega) (by omega)
  omega

theorem eq_of_le_of_not_lt {a b : Int} (h1 : a ≤ b) (h2 : ¬ (a < b)) : a = b := by
  omega

/-- Functional array frame update for `modifies { p[lo .. hi] }`. -/
def arrayRangeHavoc (oldArr freshArr : Int → Int) (lo hi idx : Int) : Int :=
  if lo ≤ idx ∧ idx ≤ hi then freshArr idx else oldArr idx

theorem arrayRangeHavoc_outside (oldArr freshArr : Int → Int) (lo hi idx : Int)
    (h : ¬ (lo ≤ idx ∧ idx ≤ hi)) :
    arrayRangeHavoc oldArr freshArr lo hi idx = oldArr idx := by
  simp [arrayRangeHavoc, h]

end Nfcxx.IR.Proof
