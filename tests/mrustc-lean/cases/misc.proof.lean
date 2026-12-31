-- What the Rust program prints (tests/mrustc-lean/run.sh compares the two).
#eval Misc.gcd 1071 462
#eval Misc.div_rem (-17) 5
#eval Misc.triangle 9
#eval Misc.run 7 (-3) 12

namespace Misc

/-- A division by zero is a failure of the translated function, as it is a panic of the Rust one. -/
theorem div_rem_zero (a : Int32) : div_rem a 0 = none := rfl

/-- So is the one quotient that does not fit. -/
theorem div_rem_overflow : div_rem Int32.minValue (-1) = none := by decide

/-- `add` counts one more value and adds it to the total, whatever the two were. -/
theorem add_spec (acc : Acc) (v : UInt32) :
    add acc v = some ((), ⟨acc.total + v.toUInt64, acc.count + 1⟩) := rfl

/-- `note` refuses a negative value and leaves the statistics as they were. -/
theorem note_negative (s : Stats) (v : Int32) (h : v < 0) : note s v = some (false, s) := by
  simp [note, h]

end Misc
