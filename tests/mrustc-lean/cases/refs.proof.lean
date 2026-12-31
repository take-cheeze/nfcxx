-- What the Rust program prints (tests/mrustc-lean/run.sh compares the two).
#eval (Refs.twice 5).map (·.1)
#eval (Refs.mix ⟨3, 10⟩ 4).map (·.1)
#eval (Refs.mix ⟨3, 10⟩ 4).map (fun r => (r.2.a, r.2.b))

namespace Refs

/-- `swap` exchanges what its two `&mut` parameters point to, and always returns. -/
theorem swap_spec (a b : UInt32) : swap a b = some ((), b, a) := rfl

/-- `bump(x, by)` leaves `*x + by` (wrapping) in `*x`. -/
theorem bump_spec (x k : UInt32) : bump x k = some ((), x + k) := rfl

/-- `twice` adds 3 through two calls that each take the same `&mut`, and returns the new value. -/
theorem twice_spec (x : UInt32) : twice x = some (x + 3, x + 3) := by
  simp only [twice, bump_spec, Option.bind_eq_bind, Option.bind_some, Option.pure_def]
  have : x + 1 + 2 = x + 3 := by rw [UInt32.add_assoc]; rfl
  rw [this]

/-- `mix` returns the distance between the two fields after the bump and the swap, and leaves them swapped. -/
theorem mix_spec (p : Pair) (k : UInt32) :
    mix p k = some (if p.b < p.a + k then p.a + k - p.b else p.b - (p.a + k), ⟨p.b, p.a + k⟩) := by
  simp only [mix, mix.join6, bump_spec, swap_spec, Option.bind_eq_bind, Option.bind_some, Option.pure_def]
  by_cases h : p.b < p.a + k <;> simp [h]

end Refs
