-- What the Rust program prints (tests/mrustc-lean/run.sh compares the two).
#eval Sum.sum_to 0
#eval Sum.sum_to 10
#eval Sum.sum_to 100000

namespace Sum

/-- The loop, from any state it can be in: `i` more rounds are left, and each adds the next number. -/
theorem loop_spec (n : UInt32) (k : Nat) : ∀ (s i : UInt32), i.toNat + k = n.toNat →
    sum_to.loop1 n s i = Rust.ok (s + UInt32.ofNat (k * i.toNat + k * (k + 1) / 2)) := by
  induction k with
  | zero =>
    intro s i h
    have hi : ¬ i < n := by rw [UInt32.lt_iff_toNat_lt]; omega
    rw [sum_to.loop1]
    simp [hi]
  | succ k ih =>
    intro s i h
    have hi : i < n := by rw [UInt32.lt_iff_toNat_lt]; omega
    have h1 : (i + 1).toNat = i.toNat + 1 := by
      rw [UInt32.toNat_add]; have := n.toNat_lt; simp; omega
    rw [sum_to.loop1]
    simp only [hi, decide_true, ite_true, Rust.pure_eq_ok]
    rw [ih (s + (i + 1)) (i + 1) (by omega), UInt32.add_assoc]
    congr 2
    rw [h1]
    have e : (k + 1) * i.toNat + (k + 1) * (k + 1 + 1) / 2 = (i.toNat + 1) + (k * (i.toNat + 1) + k * (k + 1) / 2) := by
      have : (k + 1) * (k + 1 + 1) = k * (k + 1) + 2 * (k + 1) := by
        simp only [Nat.mul_add, Nat.add_mul, Nat.mul_one, Nat.one_mul]; omega
      rw [this, Nat.add_mul_div_left _ _ (by omega : 0 < 2)]
      simp only [Nat.mul_add, Nat.add_mul, Nat.mul_one, Nat.one_mul]; omega
    rw [e, ← h1]
    simp only [UInt32.ofNat_add, UInt32.ofNat_toNat]

/-- `sum_to(n)` always returns, with 1 + 2 + ... + n = n (n + 1) / 2 modulo 2^32. -/
theorem sum_to_spec (n : UInt32) : sum_to n = Rust.ok (UInt32.ofNat (n.toNat * (n.toNat + 1) / 2)) := by
  rw [sum_to]
  rw [loop_spec n n.toNat 0 0 (by simp)]
  simp

end Sum
