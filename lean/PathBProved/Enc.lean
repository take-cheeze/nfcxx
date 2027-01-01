import PathBProved.Correct

/-!
How a Lean value is a value of the dump, and what the helpers of the runtime compute.

Nothing here is used by `compileFun` or by the theorems about it (`Correct.lean`). It is what a statement about one
function of a dump needs (`tests/lean-pathb/proved`, `pathb_proved_theorem` of `LeanPathB/ProvedCmd.lean`): the
dump runs on `Val`s, the Lean definition on Lean values, and a theorem that the first computes the second has to
say which `Val` a Lean value is.

`Enc α` is that, for a type `α`: `enc x` is the value the runtime holds for `x`, as the exporter lays it out (a
`Nat` is the number, a `Bool` 0 or 1, a constructor without fields its index, any other constructor its index with
its fields, a `String` and an `Array` themselves). These are definitions: that the runtime lays values out so is
part of what is trusted. `dec` goes back, with any value of the type where `v` is no `enc x`; it is there so that a
theorem about a function can be used on a value that was built by the dump and is not syntactically an `enc x`
(`enc (dec v) = v` is then a side condition that `simp` decides).

`Helpers prim` says what each helper of the runtime (`extern`) computes, as a function of the values it is given.
It is a hypothesis of every theorem that needs it: the runtime (`tests/lean-pathb/runtime/leanrt.c`) is trusted to
meet it. For the helpers that take an array this includes that the array a helper is given is still what it was for
every other holder of it, which the runtime obtains by updating in place only an array nothing else holds; the
counts that decide that are added by `lean_lower` and are not modelled.
-/

namespace PathBProved

/-- A Lean type whose values are values of the dump. -/
class Enc (α : Type) where
  /-- The value of the dump that `x` is. -/
  enc : α → Val
  /-- The Lean value that `v` is; any value of the type when `v` is none. -/
  dec : Val → α
  dec_enc : ∀ x, dec (enc x) = x

attribute [simp] Enc.dec_enc

/-- A list of values as the runtime holds a `List`: `[]` is 0, `x :: xs` is constructor 1. -/
def Val.list : List Val → Val
  | [] => .nat 0
  | x :: xs => .ctor 1 [x, Val.list xs]

/-- The elements of a value that is a `List`. -/
def Val.unlist : Val → List Val
  | .ctor 1 [x, xs] => x :: Val.unlist xs
  | _ => []

@[simp] theorem Val.unlist_list (l : List Val) : Val.unlist (Val.list l) = l := by
  induction l with
  | nil => rfl
  | cons x xs ih => simp [Val.list, Val.unlist, ih]

/-- An `Option` as the runtime holds it: `none` is 0, `some v` is constructor 1. -/
def Val.opt : Option Val → Val
  | none => .nat 0
  | some v => .ctor 1 [v]

instance : Enc Nat where
  enc n := .nat n
  dec v := match v with | .nat n => n | _ => 0
  dec_enc _ := rfl

instance : Enc Bool where
  enc b := .nat b.toNat
  dec v := match v with | .nat n => decide (n = 1) | _ => false
  dec_enc b := by cases b <;> rfl

instance : Enc String where
  enc s := .str s
  dec v := match v with | .str s => s | _ => ""
  dec_enc _ := rfl

instance : Enc Int where
  enc i := match i with | .ofNat n => .nat n | .negSucc n => .negSucc n
  dec v := match v with | .nat n => .ofNat n | .negSucc n => .negSucc n | _ => 0
  dec_enc i := by cases i <;> rfl

instance : Enc Unit where
  enc _ := .nat 0
  dec _ := ()
  dec_enc _ := rfl

instance [Enc α] : Enc (Option α) where
  enc o := match o with | none => .nat 0 | some v => .ctor 1 [Enc.enc v]
  dec v := match v with | .ctor 1 [x] => some (Enc.dec x) | _ => none
  dec_enc o := by cases o <;> simp

instance [Enc α] [Enc β] : Enc (α × β) where
  enc p := .ctor 0 [Enc.enc p.1, Enc.enc p.2]
  dec v := match v with
    | .ctor 0 [a, b] => (Enc.dec a, Enc.dec b)
    | _ => (Enc.dec (.nat 0), Enc.dec (.nat 0))
  dec_enc p := by simp

instance [Enc ε] [Enc α] : Enc (Except ε α) where
  enc r := match r with | .error e => .ctor 0 [Enc.enc e] | .ok a => .ctor 1 [Enc.enc a]
  dec v := match v with
    | .ctor 1 [a] => .ok (Enc.dec a)
    | .ctor 0 [e] => .error (Enc.dec e)
    | _ => .error (Enc.dec (.nat 0))
  dec_enc r := by cases r <;> simp

instance [Enc α] : Enc (List α) where
  enc l := Val.list (l.map Enc.enc)
  dec v := (Val.unlist v).map Enc.dec
  dec_enc l := by simp [Function.comp_def]

instance [Enc α] : Enc (Array α) where
  enc a := .arr (a.toList.map Enc.enc)
  dec v := match v with | .arr l => (l.map Enc.dec).toArray | _ => #[]
  dec_enc a := by simp [Function.comp_def]

/-! What `enc` and `dec` are on each form of a value: the rewriting rules a proof about a function uses. -/

namespace Enc

theorem enc_nat (n : Nat) : Enc.enc n = Val.nat n := rfl
theorem dec_nat (n : Nat) : (Enc.dec (Val.nat n) : Nat) = n := rfl
theorem enc_bool (b : Bool) : Enc.enc b = Val.nat b.toNat := rfl
theorem dec_bool (n : Nat) : (Enc.dec (Val.nat n) : Bool) = decide (n = 1) := rfl
theorem enc_string (s : String) : Enc.enc s = Val.str s := rfl
theorem dec_string (s : String) : (Enc.dec (Val.str s) : String) = s := rfl
theorem enc_int_natCast (n : Nat) : Enc.enc ((n : Nat) : Int) = Val.nat n := rfl
theorem enc_int_ofNat (n : Nat) : Enc.enc (no_index (OfNat.ofNat n) : Int) = Val.nat n := rfl
theorem dec_int_nat (n : Nat) : (Enc.dec (Val.nat n) : Int) = (n : Int) := rfl
theorem enc_unit (u : Unit) : Enc.enc u = Val.nat 0 := rfl
theorem enc_none [Enc α] : Enc.enc (none : Option α) = Val.nat 0 := rfl
theorem enc_some [Enc α] (x : α) : Enc.enc (some x) = Val.ctor 1 [Enc.enc x] := rfl
theorem dec_none [Enc α] (n : Nat) : (Enc.dec (Val.nat n) : Option α) = none := rfl
theorem dec_some [Enc α] (v : Val) : (Enc.dec (Val.ctor 1 [v]) : Option α) = some (Enc.dec v) := rfl
theorem enc_pair [Enc α] [Enc β] (p : α × β) : Enc.enc p = Val.ctor 0 [Enc.enc p.1, Enc.enc p.2] := rfl
theorem dec_pair [Enc α] [Enc β] (a b : Val) :
    (Enc.dec (Val.ctor 0 [a, b]) : α × β) = (Enc.dec a, Enc.dec b) := rfl
theorem enc_error [Enc ε] [Enc α] (e : ε) : Enc.enc (Except.error e : Except ε α) = Val.ctor 0 [Enc.enc e] := rfl
theorem enc_ok [Enc ε] [Enc α] (a : α) : Enc.enc (Except.ok a : Except ε α) = Val.ctor 1 [Enc.enc a] := rfl
theorem dec_error [Enc ε] [Enc α] (v : Val) :
    (Enc.dec (Val.ctor 0 [v]) : Except ε α) = .error (Enc.dec v) := rfl
theorem dec_ok [Enc ε] [Enc α] (v : Val) : (Enc.dec (Val.ctor 1 [v]) : Except ε α) = .ok (Enc.dec v) := rfl
theorem enc_nil [Enc α] : Enc.enc ([] : List α) = Val.nat 0 := rfl
theorem enc_cons [Enc α] (x : α) (xs : List α) : Enc.enc (x :: xs) = Val.ctor 1 [Enc.enc x, Enc.enc xs] := rfl
theorem dec_nil [Enc α] (n : Nat) : (Enc.dec (Val.nat n) : List α) = [] := rfl
theorem dec_cons [Enc α] (a b : Val) :
    (Enc.dec (Val.ctor 1 [a, b]) : List α) = Enc.dec a :: Enc.dec b := by
  show (Val.unlist (Val.ctor 1 [a, b])).map Enc.dec = _
  simp [Val.unlist]; rfl
theorem enc_array [Enc α] (a : Array α) : Enc.enc a = Val.arr (a.toList.map Enc.enc) := rfl

/-! A `Bool` in the dump is the number 0 or 1, and a comparison gives `if p then 1 else 0`. The rules below bring
every such number to `b.toNat`, and decide the side condition of a theorem that is used on one. -/

theorem ite_one_zero (p : Prop) [Decidable p] : (if p then 1 else 0 : Nat) = (decide p).toNat := by
  by_cases h : p <;> simp [h]
theorem toNat_eq_one (b : Bool) : decide (b.toNat = 1) = b := by cases b <;> rfl
theorem one_sub_toNat (b : Bool) : 1 - b.toNat = (!b).toNat := by cases b <;> rfl
theorem toNat_eq_zero (b : Bool) : (if b.toNat = 0 then 1 else 0 : Nat) = (!b).toNat := by cases b <;> rfl
theorem toNat_eq_toNat (a b : Bool) : (if a.toNat = b.toNat then 1 else 0 : Nat) = (a == b).toNat := by
  cases a <;> cases b <;> rfl
theorem toNat_true : Bool.toNat true = 1 := rfl
theorem toNat_false : Bool.toNat false = 0 := rfl

/-! An array in the dump is the list of its elements as values (`enc_array`). The rules below bring what the
helpers give on such a list (`Helpers`) and what Lean's array functions give to the same form. -/

theorem getD_map_enc [Enc α] (l : List α) (i : Nat) (v : Val) (h : Enc.enc (Enc.dec v : α) = v) :
    (l.map Enc.enc).getD i v = Enc.enc (l.getD i (Enc.dec v)) := by
  simp only [List.getD_eq_getElem?_getD, List.getElem?_map]
  cases l[i]? <;> simp [h]

theorem option_getD_map_enc [Enc α] (o : Option α) (v : Val) (h : Enc.enc (Enc.dec v : α) = v) :
    (o.map Enc.enc).getD v = Enc.enc (o.getD (Enc.dec v)) := by
  cases o <;> simp [h]

theorem opt_getElem?_map_enc [Enc α] (l : List α) (i : Nat) :
    Val.opt ((l.map Enc.enc)[i]?) = Enc.enc l[i]? := by
  simp only [List.getElem?_map]
  cases l[i]? <;> rfl

theorem opt_map_enc [Enc α] (o : Option α) : Val.opt (o.map Enc.enc) = Enc.enc o := by
  cases o <;> rfl

theorem array_getD (a : Array α) (i : Nat) (d : α) : a.getD i d = a.toList.getD i d := by
  cases a with | mk l =>
  simp only [Array.getD, List.getD_eq_getElem?_getD]
  split <;> rename_i h
  · simp at h; simp [h]
  · simp at h; simp [List.getElem?_eq_none h]

theorem array_getElem! [Inhabited α] (a : Array α) (i : Nat) : a[i]! = a.toList.getD i default := by
  rw [← array_getD]; simp only [Array.getD]
  split <;> rename_i h
  · first | exact getElem!_pos a i h | simp [getElem!_pos, h]
  · first | exact getElem!_neg a i h | simp [getElem!_neg, h]

theorem array_getElem? (a : Array α) (i : Nat) : a[i]? = a.toList[i]? := by
  cases a; simp

theorem array_set! (a : Array α) (i : Nat) (x : α) : (a.set! i x).toList = a.toList.set i x := by
  cases a with | mk l =>
  simp only [Array.set!, Array.setIfInBounds]
  split <;> rename_i h
  · simp
  · simp at h; simp [List.set_eq_of_length_le h]

theorem array_setD (a : Array α) (i : Nat) (x : α) : (a.setIfInBounds i x).toList = a.toList.set i x := by
  cases a with | mk l =>
  simp only [Array.setIfInBounds]
  split <;> rename_i h
  · simp
  · simp at h; simp [List.set_eq_of_length_le h]

end Enc

/-- What the helpers of the runtime compute (`(extern D "name" args)`), each as a function of the values it is
given. A hypothesis: the runtime is trusted to meet it. A helper that is given an array or a string gives a new
value and leaves the one it was given as it was, for whoever else holds it (the runtime updates in place only what
nothing else holds). `leanrt_array_get_bang` and `leanrt_array_set` also write a message on the standard error when
the index is out of range, as Lean's own do; the meaning here is of the value alone. -/
structure Helpers (prim : Prim) : Prop where
  natLe : ∀ a b, prim "leanrt_nat_decle" [.nat a, .nat b] = some (.nat (if a ≤ b then 1 else 0))
  natLt : ∀ a b, prim "leanrt_nat_declt" [.nat a, .nat b] = some (.nat (if a < b then 1 else 0))
  natEq : ∀ a b, prim "leanrt_nat_deceq" [.nat a, .nat b] = some (.nat (if a = b then 1 else 0))
  natPow : ∀ a b, prim "leanrt_nat_pow" [.nat a, .nat b] = some (.nat (a ^ b))
  natGcd : ∀ a b, prim "leanrt_nat_gcd" [.nat a, .nat b] = some (.nat (Nat.gcd a b))
  natLand : ∀ a b, prim "leanrt_nat_land" [.nat a, .nat b] = some (.nat (a &&& b))
  natLor : ∀ a b, prim "leanrt_nat_lor" [.nat a, .nat b] = some (.nat (a ||| b))
  natXor : ∀ a b, prim "leanrt_nat_xor" [.nat a, .nat b] = some (.nat (a ^^^ b))
  natShl : ∀ a b, prim "leanrt_nat_shl" [.nat a, .nat b] = some (.nat (a <<< b))
  natShr : ∀ a b, prim "leanrt_nat_shr" [.nat a, .nat b] = some (.nat (a >>> b))
  natRepr : ∀ a, prim "leanrt_usize_repr" [.nat a] = some (.str (toString a))
  u8OfNat : ∀ a, prim "leanrt_u8_ofnat" [.nat a] = some (.nat (a % 2 ^ 8))
  u16OfNat : ∀ a, prim "leanrt_u16_ofnat" [.nat a] = some (.nat (a % 2 ^ 16))
  u32OfNat : ∀ a, prim "leanrt_u32_ofnat" [.nat a] = some (.nat (a % 2 ^ 32))
  strByteSize : ∀ a, prim "leanrt_string_bytesize" [.str a] = some (.nat a.utf8ByteSize)
  strAppend : ∀ a b, prim "leanrt_string_append" [.str a, .str b] = some (.str (a ++ b))
  strEq : ∀ a b, prim "leanrt_string_eq" [.str a, .str b] = some (.nat (if a = b then 1 else 0))
  strLt : ∀ a b, prim "leanrt_string_lt" [.str a, .str b] = some (.nat (if a < b then 1 else 0))
  strLength : ∀ a, prim "leanrt_string_length" [.str a] = some (.nat a.length)
  strIntercalate : ∀ (a : String) (l : List String),
    prim "leanrt_string_intercalate" [.str a, Enc.enc l] = some (.str (a.intercalate l))
  strStartsWith : ∀ a b : String,
    prim "leanrt_string_startswith" [.str a, .str b] = some (.nat (a.startsWith b).toNat)
  strDrop : ∀ (a : String) (n : Nat), prim "leanrt_string_drop" [.str a, .nat n] = some (.str (a.drop n).copy)
  strToNat : ∀ a : String, prim "leanrt_string_tonat" [.str a] = some (Enc.enc a.toNat?)
  strToInt : ∀ a : String, prim "leanrt_string_toint" [.str a] = some (Enc.enc a.toInt?)
  strPush : ∀ a (c : Char), prim "leanrt_string_push" [.str a, .nat c.toNat] = some (.str (a.push c))
  listAppend : ∀ a b, prim "leanrt_list_append" [Val.list a, Val.list b] = some (Val.list (a ++ b))
  listGetOpt : ∀ l i, prim "leanrt_list_get_opt" [Val.list l, .nat i] = some (Val.opt l[i]?)
  listGetBang : ∀ l i d, prim "leanrt_list_get_bang" [Val.list l, .nat i, d] = some (l.getD i d)
  /-- `+` on `Int`. An `Int` is `Enc.enc i`: the number when it is not negative, `Val.negSucc` when it is. -/
  intAdd : ∀ a b : Int, prim "leanrt_int_add" [Enc.enc a, Enc.enc b] = some (Enc.enc (a + b))
  intSub : ∀ a b : Int, prim "leanrt_int_sub" [Enc.enc a, Enc.enc b] = some (Enc.enc (a - b))
  intMul : ∀ a b : Int, prim "leanrt_int_mul" [Enc.enc a, Enc.enc b] = some (Enc.enc (a * b))
  intDiv : ∀ a b : Int, prim "leanrt_int_ediv" [Enc.enc a, Enc.enc b] = some (Enc.enc (a / b))
  intMod : ∀ a b : Int, prim "leanrt_int_emod" [Enc.enc a, Enc.enc b] = some (Enc.enc (a % b))
  intNeg : ∀ a : Int, prim "leanrt_int_neg" [Enc.enc a] = some (Enc.enc (-a))
  intToNat : ∀ a : Int, prim "leanrt_int_tonat" [Enc.enc a] = some (.nat a.toNat)
  intNatAbs : ∀ a : Int, prim "leanrt_int_natabs" [Enc.enc a] = some (.nat a.natAbs)
  intLt : ∀ a b : Int, prim "leanrt_int_lt" [Enc.enc a, Enc.enc b] = some (.nat (if a < b then 1 else 0))
  intLe : ∀ a b : Int, prim "leanrt_int_le" [Enc.enc a, Enc.enc b] = some (.nat (if a ≤ b then 1 else 0))
  intEq : ∀ a b : Int, prim "leanrt_int_eq" [Enc.enc a, Enc.enc b] = some (.nat (if a = b then 1 else 0))
  intPow : ∀ (a : Int) (n : Nat), prim "leanrt_int_pow" [Enc.enc a, .nat n] = some (Enc.enc (a ^ n))
  intRepr : ∀ a : Int, prim "leanrt_int_tostring" [Enc.enc a] = some (.str (toString a))
  /-- `Array.mkEmpty c`: no elements, whatever the capacity. -/
  arrMkEmpty : ∀ c, prim "leanrt_array_mk_empty" [.nat c] = some (.arr [])
  /-- `mkArray n v`. -/
  arrMk : ∀ n v, prim "leanrt_array_mk" [.nat n, v] = some (.arr (List.replicate n v))
  /-- `Array.push a x`: `a` with `x` after it. -/
  arrPush : ∀ l x, prim "leanrt_array_push" [.arr l, x] = some (.arr (l ++ [x]))
  arrSize : ∀ l, prim "leanrt_array_size" [.arr l] = some (.nat l.length)
  /-- `Array.get a i` for an index in range (a `Fin`); nothing is said about any other. -/
  arrGet : ∀ l i v, l[i]? = some v → prim "leanrt_array_get" [.arr l, .nat i] = some v
  /-- `Array.getD a i d`. -/
  arrGetD : ∀ l i d, prim "leanrt_array_getd" [.arr l, .nat i, d] = some (l.getD i d)
  /-- `a[i]!` with the default `d` of the type (and a message when out of range). -/
  arrGetBang : ∀ l i d, prim "leanrt_array_get_bang" [.arr l, .nat i, d] = some (l.getD i d)
  /-- `a[i]?`. -/
  arrGetOpt : ∀ l i, prim "leanrt_array_get_opt" [.arr l, .nat i] = some (Val.opt l[i]?)
  /-- `Array.set` and `Array.set!`: out of range the array as it was (and a message). -/
  arrSet : ∀ l i x, prim "leanrt_array_set" [.arr l, .nat i, x] = some (.arr (l.set i x))
  arrPop : ∀ l, prim "leanrt_array_pop" [.arr l] = some (.arr l.dropLast)
  arrToList : ∀ l, prim "leanrt_array_tolist" [.arr l] = some (Val.list l)

/-! The `Int` helpers on any two values that are an `Int`: the form a proof uses, since a value the dump built (a
literal is the number) is not syntactically an `Enc.enc i`. -/

namespace Helpers

variable {prim : Prim} (hp : Helpers prim)
include hp

theorem int_add (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_add" [v, w] = some (Enc.enc ((Enc.dec v : Int) + Enc.dec w)) := by
  have := hp.intAdd (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_sub (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_sub" [v, w] = some (Enc.enc ((Enc.dec v : Int) - Enc.dec w)) := by
  have := hp.intSub (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_mul (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_mul" [v, w] = some (Enc.enc ((Enc.dec v : Int) * Enc.dec w)) := by
  have := hp.intMul (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_div (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_ediv" [v, w] = some (Enc.enc ((Enc.dec v : Int) / Enc.dec w)) := by
  have := hp.intDiv (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_mod (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_emod" [v, w] = some (Enc.enc ((Enc.dec v : Int) % Enc.dec w)) := by
  have := hp.intMod (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_neg (v : Val) (hv : Enc.enc (Enc.dec v : Int) = v) :
    prim "leanrt_int_neg" [v] = some (Enc.enc (-(Enc.dec v : Int))) := by
  have := hp.intNeg (Enc.dec v); rwa [hv] at this
theorem int_toNat (v : Val) (hv : Enc.enc (Enc.dec v : Int) = v) :
    prim "leanrt_int_tonat" [v] = some (.nat (Enc.dec v : Int).toNat) := by
  have := hp.intToNat (Enc.dec v); rwa [hv] at this
theorem int_natAbs (v : Val) (hv : Enc.enc (Enc.dec v : Int) = v) :
    prim "leanrt_int_natabs" [v] = some (.nat (Enc.dec v : Int).natAbs) := by
  have := hp.intNatAbs (Enc.dec v); rwa [hv] at this
theorem int_lt (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_lt" [v, w] = some (.nat (if (Enc.dec v : Int) < Enc.dec w then 1 else 0)) := by
  have := hp.intLt (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_le (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_le" [v, w] = some (.nat (if (Enc.dec v : Int) ≤ Enc.dec w then 1 else 0)) := by
  have := hp.intLe (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_eq (v w : Val) (hv : Enc.enc (Enc.dec v : Int) = v) (hw : Enc.enc (Enc.dec w : Int) = w) :
    prim "leanrt_int_eq" [v, w] = some (.nat (if (Enc.dec v : Int) = Enc.dec w then 1 else 0)) := by
  have := hp.intEq (Enc.dec v) (Enc.dec w); rwa [hv, hw] at this
theorem int_pow (v : Val) (n : Nat) (hv : Enc.enc (Enc.dec v : Int) = v) :
    prim "leanrt_int_pow" [v, .nat n] = some (Enc.enc ((Enc.dec v : Int) ^ n)) := by
  have := hp.intPow (Enc.dec v) n; rwa [hv] at this
theorem int_repr (v : Val) (hv : Enc.enc (Enc.dec v : Int) = v) :
    prim "leanrt_int_tostring" [v] = some (.str (toString (Enc.dec v : Int))) := by
  have := hp.intRepr (Enc.dec v); rwa [hv] at this

/-- `Array.getInternal a i` for an index in range (what `a[i]` and, under its test of the index, `a[i]?` are compiled
to), on the array as the dump holds it: from `arrGet`. -/
theorem arr_get [Enc α] (a : Array α) (i : Nat) (h : i < a.size) :
    prim "leanrt_array_get" [.arr (a.toList.map Enc.enc), .nat i] = some (Enc.enc a[i]) :=
  hp.arrGet _ _ _ (by simp [h])

end Helpers

end PathBProved
