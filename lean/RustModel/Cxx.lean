import RustModel.Basic

/-!
The operations of C++ that `scripts/pathb-to-lean.rb` writes for C++. Undefined behaviour is a failure of `Cxx.Result`, so a
theorem that a function returns (`Rust.Holds`) also says that the run has none of it.
-/

namespace Cxx

abbrev Result (α : Type) := Rust.Result α

/-- A signed integer type: its values as integers, between `lo` and `hi`. -/
class Signed (α : Type) where
  toInt : α → Int
  ofInt : Int → α
  lo : Int
  hi : Int
  toInt_ofInt : ∀ n, lo ≤ n → n ≤ hi → toInt (ofInt n) = n

instance : Signed Int8 := ⟨Int8.toInt, Int8.ofInt, -128, 127, fun _ h h' => Int8.toInt_ofInt_of_le h (by simp; omega)⟩
instance : Signed Int16 :=
  ⟨Int16.toInt, Int16.ofInt, -32768, 32767, fun _ h h' => Int16.toInt_ofInt_of_le h (by simp; omega)⟩
instance : Signed Int32 :=
  ⟨Int32.toInt, Int32.ofInt, -2147483648, 2147483647, fun _ h h' => Int32.toInt_ofInt_of_le h (by simp; omega)⟩
instance : Signed Int64 :=
  ⟨Int64.toInt, Int64.ofInt, -9223372036854775808, 9223372036854775807,
    fun _ h h' => Int64.toInt_ofInt_of_le h (by simp; omega)⟩

open Signed

@[simp] theorem lo_int8 : Signed.lo Int8 = -128 := rfl
@[simp] theorem hi_int8 : Signed.hi Int8 = 127 := rfl
@[simp] theorem toInt_int8 (x : Int8) : Signed.toInt x = x.toInt := rfl
@[simp] theorem lo_int16 : Signed.lo Int16 = -32768 := rfl
@[simp] theorem hi_int16 : Signed.hi Int16 = 32767 := rfl
@[simp] theorem toInt_int16 (x : Int16) : Signed.toInt x = x.toInt := rfl
@[simp] theorem lo_int32 : Signed.lo Int32 = -2147483648 := rfl
@[simp] theorem hi_int32 : Signed.hi Int32 = 2147483647 := rfl
@[simp] theorem toInt_int32 (x : Int32) : Signed.toInt x = x.toInt := rfl
@[simp] theorem lo_int64 : Signed.lo Int64 = -9223372036854775808 := rfl
@[simp] theorem hi_int64 : Signed.hi Int64 = 9223372036854775807 := rfl
@[simp] theorem toInt_int64 (x : Int64) : Signed.toInt x = x.toInt := rfl

/-- An integer as a value of `α`, undefined when it does not fit. -/
def fit {α : Type} [Signed α] (n : Int) : Result α :=
  if lo α ≤ n ∧ n ≤ hi α then Rust.ok (ofInt n) else Rust.fail .overflow

def add {α : Type} [Signed α] (x y : α) : Result α := fit (toInt x + toInt y)
def sub {α : Type} [Signed α] (x y : α) : Result α := fit (toInt x - toInt y)
def mul {α : Type} [Signed α] (x y : α) : Result α := fit (toInt x * toInt y)
def neg {α : Type} [Signed α] (x : α) : Result α := fit (-toInt x)

theorem fit_spec {α : Type} [Signed α] (n : Int) (h : lo α ≤ n ∧ n ≤ hi α) :
    Rust.Holds (fit n : Result α) (fun r => toInt r = n) := by
  simp only [fit, h, and_self, ↓reduceIte]
  exact Rust.Holds.ok (toInt_ofInt n h.1 h.2)

@[rust_spec] theorem add_spec {α : Type} [Signed α] (x y : α)
    (h : lo α ≤ toInt x + toInt y ∧ toInt x + toInt y ≤ hi α) :
    Rust.Holds (add x y) (fun r => toInt r = toInt x + toInt y) := fit_spec _ h

@[rust_spec] theorem sub_spec {α : Type} [Signed α] (x y : α)
    (h : lo α ≤ toInt x - toInt y ∧ toInt x - toInt y ≤ hi α) :
    Rust.Holds (sub x y) (fun r => toInt r = toInt x - toInt y) := fit_spec _ h

@[rust_spec] theorem mul_spec {α : Type} [Signed α] (x y : α)
    (h : lo α ≤ toInt x * toInt y ∧ toInt x * toInt y ≤ hi α) :
    Rust.Holds (mul x y) (fun r => toInt r = toInt x * toInt y) := fit_spec _ h

@[rust_spec] theorem neg_spec {α : Type} [Signed α] (x : α) (h : lo α ≤ -toInt x ∧ -toInt x ≤ hi α) :
    Rust.Holds (neg x) (fun r => toInt r = -toInt x) := fit_spec _ h

/-- A shift amount, which must be below the width of the shifted value. -/
def shiftBy (width : Nat) (n : Int) : Result Nat :=
  if 0 ≤ n ∧ n < width then Rust.ok n.toNat else Rust.fail .undefined

end Cxx
