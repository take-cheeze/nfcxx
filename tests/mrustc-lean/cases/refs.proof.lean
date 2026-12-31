-- What the Rust program prints (tests/mrustc-lean/run.sh compares the two).
#eval (Refs.twice 5 >>= fun r => pure r.1 : Rust.Result _)
#eval (Refs.mix ⟨3, 10⟩ 4 >>= fun r => pure r.1 : Rust.Result _)
#eval (Refs.mix ⟨3, 10⟩ 4 >>= fun r => pure (r.2.a, r.2.b) : Rust.Result _)

namespace Refs

/-- `swap` exchanges what its two `&mut` parameters point to, and always returns. -/
@[rust_spec] theorem swap_spec (a b : UInt32) : Rust.Holds (swap a b) (· = ((), b, a)) := ⟨_, rfl, rfl⟩

/-- `bump(x, by)` leaves `*x + by` (wrapping) in `*x`. -/
@[rust_spec] theorem bump_spec (x k : UInt32) : Rust.Holds (bump x k) (· = ((), x + k)) := ⟨_, rfl, rfl⟩

/-- `twice` adds 3 through two calls that each take the same `&mut`, and returns the new value. -/
theorem twice_spec (x : UInt32) : Rust.Holds (twice x) (· = (x + 3, x + 3)) := by
  unfold twice
  repeat progress
  have : x + 1 + 2 = x + 3 := by rw [UInt32.add_assoc]; rfl
  simp [this]

/-- `mix` returns the distance between the two fields after the bump and the swap, and leaves them swapped. -/
theorem mix_spec (p : Pair) (k : UInt32) :
    mix p k = Rust.ok (if p.b < p.a + k then p.a + k - p.b else p.b - (p.a + k), ⟨p.b, p.a + k⟩) := by
  simp only [mix, mix.join6, (bump_spec _ _).eq, (swap_spec _ _).eq, Rust.ok_bind, Rust.pure_eq_ok]
  by_cases h : p.b < p.a + k <;> simp [h]

end Refs
