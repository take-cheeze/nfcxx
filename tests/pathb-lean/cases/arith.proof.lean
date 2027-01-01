
namespace Arith
open Cxx (Signed)

/-- Each operation that would be undefined is reported, not wrapped. -/
theorem sum_to_zero : sum_to 0 = Rust.ok 0 := by
  simp [sum_to, sum_to.loop1, sum_to.join3, sum_to.join4, Int32.le_iff_toInt_le]

theorem twice_spec (v : Int32) (h : -2147483648 ≤ v.toInt ∧ v.toInt + 4 ≤ 2147483647) :
    Rust.Holds (twice v) (fun r => r.toInt = v.toInt + 4) := by
  obtain ⟨h1, h2⟩ := h
  have two : (2 : Int32).toInt = 2 := by decide
  have step : ∀ x : Int32, -2147483648 ≤ x.toInt → x.toInt + 2 ≤ 2147483647 →
      Rust.Holds (bump x 2) (fun r => r.2.toInt = x.toInt + 2) := by
    intro x a b
    unfold bump
    refine Rust.Holds.bind (Cxx.add_spec x 2 (by simp [two]; omega)) fun s hs => ?_
    simp [two] at hs
    exact Rust.Holds.pure hs
  unfold twice
  refine Rust.Holds.bind (step v h1 (by omega)) fun a ha => ?_
  refine Rust.Holds.bind (step a.2 (by omega) (by omega)) fun b hb => ?_
  exact Rust.Holds.pure (by omega)

/-- The loop of `gcd` ends and computes the greatest common divisor. -/
theorem gcd_loop (b a : UInt32) : Rust.Holds (gcd.loop1 a b) (fun r => r.toNat = Nat.gcd b.toNat a.toNat) := by
  induction h : b.toNat using Nat.strongRecOn generalizing a b with
  | ind n ih =>
    subst h
    unfold gcd.loop1
    by_cases hb : b = 0
    · subst hb
      simp
      exact Rust.Holds.pure rfl
    · have hb' : b.toNat ≠ 0 := fun h => hb (UInt32.toNat_inj.mp h)
      simp only [bne_iff_ne, ne_eq, hb, not_false_eq_true, ↓reduceIte]
      refine Rust.Holds.bind (Rust.urem_spec hb) fun t ht => ?_
      subst ht
      have hlt : (a % b).toNat < b.toNat := by
        rw [UInt32.toNat_mod]; exact Nat.mod_lt _ (Nat.pos_of_ne_zero hb')
      have := ih _ hlt (a % b) b rfl
      rw [UInt32.toNat_mod] at this
      rw [Nat.gcd_rec]
      exact this

end Arith
