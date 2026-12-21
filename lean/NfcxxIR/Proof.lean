import NfcxxIR.SExp
import NfcxxIR.Top

/-!
Lean 4 kernel support for Path B proof verification (`pathb-proof`),
modeled after `https://github.com/faithandbrave/proof_cpp`.

Provides:
- Structural validation of Path B `--proof` IR forms (`annotate`, `noexcept`,
  `param-nonnull`, `fn-decl`).
- Verified integer-bound helper lemmas used by Lean 4 proof certificates
  emitted by `tools/pathb-proof`.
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

theorem inS32_add_nonneg (a b : Int) (ha : 0 ≤ a ∧ a ≤ 1073741823) (hb : 0 ≤ b ∧ b ≤ 1073741823) :
    inS32 (a + b) := by
  unfold inS32
  omega

end Nfcxx.IR.Proof
