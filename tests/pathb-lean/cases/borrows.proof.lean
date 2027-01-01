
namespace Borrows

/-- The backward function of `choose` changes the one that was chosen and no other. -/
theorem choose_spec (c : Bool) (x y : Int32) :
    Rust.Holds (choose c x y) (fun r =>
      r.1 = (if c then x else y) ∧ ∀ v, r.2 v = (if c then (v, y) else (x, v))) := by
  unfold choose
  cases c <;> exact ⟨_, rfl, rfl, fun _ => rfl⟩

/-- Giving back what was taken changes nothing. -/
theorem second_id (p : Pair) : Rust.Holds (second p) (fun r => r.2 r.1 = p) := by
  unfold second
  exact ⟨_, rfl, rfl⟩

#eval (run true, run false)
#eval (chain true true, chain false true)
#eval twice
#eval max3 3 9 5

end Borrows
