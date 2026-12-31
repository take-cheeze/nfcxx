-- What the Rust program prints (tests/mrustc-lean/run.sh compares the two).
#eval Misc.gcd 1071 462
#eval Misc.div_rem (-17) 5
#eval Misc.triangle 9
#eval Misc.run 7 (-3) 12
#eval (do let a ← Misc.clamp (-1) 5; let b ← Misc.clamp 0 0; pure (a, b) : Rust.Result _)

namespace Misc

/-- A division by zero is a panic of the translated function, as it is of the Rust one. -/
theorem div_rem_zero (a : Int32) : div_rem a 0 = Rust.fail .divByZero := rfl

/-- So is the one quotient that does not fit. -/
theorem div_rem_overflow : div_rem Int32.minValue (-1) = Rust.fail .divOverflow := rfl

/-- Otherwise it returns the quotient and the remainder. -/
theorem div_rem_spec (a b : Int32) (h : b ≠ 0) (ho : ¬(a = Int32.minValue ∧ b = -1)) :
    Rust.Holds (div_rem a b) (· = (a / b, a % b)) := by
  unfold div_rem
  repeat progress
  rfl

/-- The loop of `gcd` returns the greatest common divisor, whatever the two values: it ends because the second one
decreases, which is proved here and was not needed to define it. -/
theorem gcd_loop (b : Nat) : ∀ (x y : UInt64), y.toNat = b →
    Rust.Holds (gcd.loop1 x y) (fun r => r.toNat = Nat.gcd y.toNat x.toNat) := by
  induction b using Nat.strongRecOn with
  | ind b ih =>
    intro x y hb
    rw [gcd.loop1]
    by_cases hy : y = 0
    · subst hy
      exact ⟨x, by simp, by simp⟩
    · have hlt : (x % y).toNat < b := by
        have : y.toNat ≠ 0 := fun h => hy (UInt64.toNat_inj.mp h)
        rw [UInt64.toNat_mod, ← hb]; exact Nat.mod_lt _ (by omega)
      simp only [bne_iff_ne, ne_eq, hy, not_false_eq_true, ite_true, (Rust.urem_spec hy).eq, Rust.ok_bind]
      refine Rust.Holds.mono (ih _ hlt y (x % y) rfl) (fun r hr => ?_)
      rw [hr, UInt64.toNat_mod, ← Nat.gcd_rec]

theorem gcd_spec (a b : UInt64) : Rust.Holds (gcd a b) (fun r => r.toNat = Nat.gcd a.toNat b.toNat) := by
  unfold gcd
  refine Rust.Holds.mono (gcd_loop _ a b rfl) (fun r hr => ?_)
  rw [hr, Nat.gcd_comm]

/-- `add` counts one more value and adds it to the total, whatever the two were. -/
theorem add_spec (acc : Acc) (v : UInt32) :
    add acc v = Rust.ok ((), ⟨acc.total + v.toUInt64, acc.count + 1⟩) := rfl

/-- `note` refuses a negative value and leaves the statistics as they were. -/
theorem note_negative (s : Stats) (v : Int32) (h : v < 0) : note s v = Rust.ok (false, s) := by
  simp [note, h]

/-- `clamp` never leaves the range of `u32`: from zero and zero it stays at zero. -/
theorem clamp_zero : clamp 0 0 = Rust.ok 0 := rfl

end Misc
