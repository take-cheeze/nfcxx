/-!
Arithmetic of symbolic sizes: polynomials with integer coefficients in the dimensions of a model (`batch`, `seq`),
the numbers onnxsim's shape inference and view simplification compute with.

A dimension is a number here (`ρ i` is its size in a run). A monomial is the list of its dimensions, repeated by
their power; a polynomial is the list of its terms. `evalP ρ p` is the value of `p` in the run `ρ`, over the
integers, and every theorem holds for all `ρ`:

- `add_correct`, `sub_correct`, `mul_correct`: the operation on polynomials is the operation on their values;
- `divide_correct`: when `divide a b` answers `q`, `q * b = a` in every run;
- `equal_correct`: the answer "equal" means equal in every run, the answer "different" different in every run;
- `nonneg_correct`, `compare_correct`: in every run whose sizes are at least 1, a polynomial `nonneg` accepts is not
  negative, and `compare` orders two polynomials as their values are.

What is not claimed: that `divide`, `equal` and `compare` answer whenever an answer exists. They may say "unknown".
-/

namespace Nfcxx.Arith

abbrev Mono := List Nat
abbrev Poly := List (Mono × Int)

def evalM (ρ : Nat → Int) : Mono → Int
  | [] => 1
  | x :: m => ρ x * evalM ρ m

def evalP (ρ : Nat → Int) : Poly → Int
  | [] => 0
  | t :: p => t.2 * evalM ρ t.1 + evalP ρ p

/-! ### Monomials -/

/-- Lexicographic order, the order the terms are kept in. -/
def cmpM : Mono → Mono → Ordering
  | [], [] => .eq
  | [], _ :: _ => .lt
  | _ :: _, [] => .gt
  | x :: m, y :: n => if x < y then .lt else if y < x then .gt else cmpM m n

theorem cmpM_eq : ∀ {m n : Mono}, cmpM m n = .eq → m = n
  | [], [], _ => rfl
  | [], _ :: _, h => by simp [cmpM] at h
  | _ :: _, [], h => by simp [cmpM] at h
  | x :: m, y :: n, h => by
    unfold cmpM at h
    split at h
    · cases h
    · split at h
      · cases h
      · have hxy : x = y := by omega
        rw [hxy, cmpM_eq h]

def insertVar (x : Nat) : Mono → Mono
  | [] => [x]
  | y :: m => if x ≤ y then x :: y :: m else y :: insertVar x m

theorem eval_insertVar (ρ : Nat → Int) (x : Nat) : ∀ m, evalM ρ (insertVar x m) = ρ x * evalM ρ m
  | [] => rfl
  | y :: m => by
    unfold insertVar
    split
    · rfl
    · simp only [evalM, eval_insertVar ρ x m, Int.mul_left_comm]

def mulM : Mono → Mono → Mono
  | [], n => n
  | x :: m, n => mulM m (insertVar x n)

theorem eval_mulM (ρ : Nat → Int) : ∀ m n, evalM ρ (mulM m n) = evalM ρ m * evalM ρ n
  | [], n => by simp [mulM, evalM]
  | x :: m, n => by
    simp only [mulM, eval_mulM ρ m, eval_insertVar, evalM]
    rw [Int.mul_left_comm, Int.mul_assoc]

/-- One factor `x` less, if there is one. -/
def removeVar (x : Nat) : Mono → Option Mono
  | [] => none
  | y :: m =>
    if x = y then some m
    else match removeVar x m with
      | some r => some (y :: r)
      | none => none

theorem eval_removeVar (ρ : Nat → Int) (x : Nat) : ∀ m r, removeVar x m = some r → evalM ρ m = ρ x * evalM ρ r
  | [], _, h => by simp [removeVar] at h
  | y :: m, r, h => by
    unfold removeVar at h
    split at h
    · next hxy => cases h; rw [hxy]; rfl
    · cases hr : removeVar x m with
      | none => simp [hr] at h
      | some s =>
        simp only [hr, Option.some.injEq] at h
        subst h
        simp only [evalM, eval_removeVar ρ x m s hr, Int.mul_left_comm]

/-- `m / d`, if every factor of `d` is in `m`. -/
def divM (m : Mono) : Mono → Option Mono
  | [] => some m
  | x :: d => match removeVar x m with
    | some r => divM r d
    | none => none

theorem eval_divM (ρ : Nat → Int) : ∀ d m q, divM m d = some q → evalM ρ m = evalM ρ q * evalM ρ d
  | [], m, q, h => by simp only [divM, Option.some.injEq] at h; subst h; simp [evalM]
  | x :: d, m, q, h => by
    unfold divM at h
    cases hr : removeVar x m with
    | none => simp [hr] at h
    | some r =>
      simp only [hr] at h
      rw [eval_removeVar ρ x m r hr, eval_divM ρ d r q h]
      simp only [evalM, Int.mul_left_comm]

/-! ### Sums -/

/-- `acc` in reverse, then `p`. -/
def revOnto : Poly → Poly → Poly
  | [], p => p
  | t :: acc, p => revOnto acc (t :: p)

theorem eval_revOnto (ρ : Nat → Int) : ∀ acc p, evalP ρ (revOnto acc p) = evalP ρ acc + evalP ρ p
  | [], p => by simp [revOnto, evalP]
  | t :: acc, p => by simp only [revOnto, eval_revOnto ρ acc, evalP]; omega

/-- `acc` (reversed) and `p` with the term `c * m` added in its place. A loop: a sum can have many terms, and the
WebAssembly build has a small stack. -/
def addTermAux (m : Mono) (c : Int) : Poly → Poly → Poly
  | acc, [] => revOnto acc (if c = 0 then [] else [(m, c)])
  | acc, (n, d) :: p =>
    match cmpM m n with
    | .lt => revOnto acc (if c = 0 then (n, d) :: p else (m, c) :: (n, d) :: p)
    | .eq => revOnto acc (if d + c = 0 then p else (n, d + c) :: p)
    | .gt => addTermAux m c ((n, d) :: acc) p

theorem eval_addTermAux (ρ : Nat → Int) (m : Mono) (c : Int) :
    ∀ p acc, evalP ρ (addTermAux m c acc p) = evalP ρ acc + (c * evalM ρ m + evalP ρ p)
  | [], acc => by
    unfold addTermAux
    rw [eval_revOnto]
    split
    · next h => simp [h, evalP]
    · simp [evalP]
  | (n, d) :: p, acc => by
    unfold addTermAux
    split
    · rw [eval_revOnto]
      split
      · next h => simp [h]
      · rfl
    · next h =>
      have hmn := cmpM_eq h
      subst hmn
      rw [eval_revOnto]
      split
      · next h0 =>
        have := congrArg (· * evalM ρ m) h0
        simp only [Int.add_mul, Int.zero_mul] at this
        simp only [evalP]; omega
      · simp only [evalP, Int.add_mul]; omega
    · rw [eval_addTermAux ρ m c p]
      simp only [evalP]; omega

def addTerm (m : Mono) (c : Int) (p : Poly) : Poly := addTermAux m c [] p

theorem eval_addTerm (ρ : Nat → Int) (m : Mono) (c : Int) (p : Poly) :
    evalP ρ (addTerm m c p) = c * evalM ρ m + evalP ρ p := by
  simp [addTerm, eval_addTermAux, evalP]

/-- `p + k * m * q`. -/
def addScaled (m : Mono) (k : Int) : Poly → Poly → Poly
  | p, [] => p
  | p, (n, c) :: q => addScaled m k (addTerm (mulM n m) (c * k) p) q

theorem eval_addScaled (ρ : Nat → Int) (m : Mono) (k : Int) :
    ∀ q p, evalP ρ (addScaled m k p q) = evalP ρ p + k * evalM ρ m * evalP ρ q
  | [], p => by simp [addScaled, evalP]
  | (n, c) :: q, p => by
    simp only [addScaled, eval_addScaled ρ m k q, eval_addTerm, eval_mulM, evalP, Int.mul_add]
    have : c * k * (evalM ρ n * evalM ρ m) = k * evalM ρ m * (c * evalM ρ n) := by
      simp only [Int.mul_assoc, Int.mul_comm, Int.mul_left_comm]
    omega

def add (p q : Poly) : Poly := addScaled [] 1 p q
def sub (p q : Poly) : Poly := addScaled [] (-1) p q

theorem add_correct (ρ : Nat → Int) (p q : Poly) : evalP ρ (add p q) = evalP ρ p + evalP ρ q := by
  simp [add, eval_addScaled, evalM]

theorem sub_correct (ρ : Nat → Int) (p q : Poly) : evalP ρ (sub p q) = evalP ρ p - evalP ρ q := by
  simp only [sub, eval_addScaled, evalM]; omega

def mulAux (q : Poly) : Poly → Poly → Poly
  | acc, [] => acc
  | acc, (m, c) :: p => mulAux q (addScaled m c acc q) p

theorem eval_mulAux (ρ : Nat → Int) (q : Poly) :
    ∀ p acc, evalP ρ (mulAux q acc p) = evalP ρ acc + evalP ρ p * evalP ρ q
  | [], acc => by simp [mulAux, evalP]
  | (m, c) :: p, acc => by
    simp only [mulAux, eval_mulAux ρ q p, eval_addScaled, evalP, Int.add_mul]; omega

def mul (p q : Poly) : Poly := mulAux q [] p

theorem mul_correct (ρ : Nat → Int) (p q : Poly) : evalP ρ (mul p q) = evalP ρ p * evalP ρ q := by
  simp [mul, eval_mulAux, evalP]

/-! ### Exact division -/

def divideAux (m : Mono) (c : Int) : Poly → Poly → Option Poly
  | acc, [] => some acc
  | acc, (n, d) :: p =>
    if d / c * c = d then
      match divM n m with
      | some q => divideAux m c (addTerm q (d / c) acc) p
      | none => none
    else none

/-- `p / q` for a `q` of one term, when it leaves nothing over. -/
def divide (p : Poly) : Poly → Option Poly
  | [(m, c)] => if c = 0 then none else divideAux m c [] p
  | _ => none

theorem eval_divideAux (ρ : Nat → Int) (m : Mono) (c : Int) : ∀ p acc r, divideAux m c acc p = some r →
    evalP ρ r * (c * evalM ρ m) = evalP ρ acc * (c * evalM ρ m) + evalP ρ p
  | [], acc, r, h => by simp only [divideAux, Option.some.injEq] at h; subst h; simp [evalP]
  | (n, d) :: p, acc, r, h => by
    unfold divideAux at h
    split at h
    · next hd =>
      cases hq : divM n m with
      | none => simp [hq] at h
      | some q =>
        simp only [hq] at h
        rw [eval_divideAux ρ m c p _ r h, eval_addTerm]
        simp only [evalP, eval_divM ρ m n q hq, Int.add_mul]
        have : d / c * evalM ρ q * (c * evalM ρ m) = d * (evalM ρ q * evalM ρ m) := by
          calc d / c * evalM ρ q * (c * evalM ρ m)
              = d / c * c * (evalM ρ q * evalM ρ m) := by
                simp only [Int.mul_assoc, Int.mul_comm, Int.mul_left_comm]
            _ = _ := by rw [hd]
        omega
    · cases h

theorem divide_correct (ρ : Nat → Int) (p q r : Poly) (h : divide p q = some r) :
    evalP ρ r * evalP ρ q = evalP ρ p := by
  unfold divide at h
  split at h
  · next m c =>
    split at h
    · cases h
    · have := eval_divideAux ρ m c p [] r h
      simpa [evalP] using this
  · cases h

/-! ### Comparison -/

/-- Equal in every run (`some true`), in none (`some false`), or not known. -/
def equal (p q : Poly) : Option Bool :=
  match sub p q with
  | [] => some true
  | [([], c)] => if c = 0 then some true else some false
  | _ => none

theorem equal_correct (ρ : Nat → Int) (p q : Poly) :
    (equal p q = some true → evalP ρ p = evalP ρ q) ∧ (equal p q = some false → evalP ρ p ≠ evalP ρ q) := by
  have hs := sub_correct ρ p q
  unfold equal
  split
  · next h => rw [h] at hs; simp only [evalP] at hs; constructor <;> intro h1
              · omega
              · simp at h1
  · next c h =>
    rw [h] at hs
    simp only [evalP, evalM, Int.mul_one, Int.add_zero] at hs
    split <;> constructor <;> intro h1 <;> first | omega | simp at h1
  · constructor <;> intro h <;> simp at h

/-- Takes what it can of `need * m` out of the terms of `p` whose monomial `m` divides: what is still needed, and
what is left of `p`. -/
def cover (m : Mono) : Int → Poly → Poly → Int × Poly
  | need, acc, [] => (need, revOnto acc [])
  | need, acc, (n, h) :: p =>
    if need = 0 then (0, revOnto acc ((n, h) :: p))
    else match divM n m with
      | some _ => if need ≤ h then (0, revOnto acc ((n, h - need) :: p))
                  else cover m (need - h) ((n, 0) :: acc) p
      | none => cover m need ((n, h) :: acc) p

def coverAll (pos : Poly) : Poly → Bool
  | [] => true
  | (m, need) :: neg =>
    match cover m need [] pos with
    | (r, pos') => if r = 0 then coverAll pos' neg else false

/-- Insertion by degree, highest first, after the terms of the same degree. -/
def insertDeg (t : Mono × Int) : Poly → Poly
  | [] => [t]
  | u :: p => if u.1.length < t.1.length then t :: u :: p else u :: insertDeg t p

/-- The positive terms, reversed, and the others, negated and by degree. -/
def split : Poly → Poly → Poly → Poly × Poly
  | pos, neg, [] => (pos, neg)
  | pos, neg, (m, c) :: p => if 0 < c then split ((m, c) :: pos) neg p else split pos (insertDeg (m, -c) neg) p

/-- Whether every negative term is covered by positive terms that its monomial divides. -/
def nonneg (p : Poly) : Bool :=
  match split [] [] p with
  | (pos, neg) => coverAll (revOnto pos []) neg

section Order
variable {ρ : Nat → Int} (hρ : ∀ i, 1 ≤ ρ i)
include hρ

theorem evalM_pos : ∀ m, 1 ≤ evalM ρ m
  | [] => Int.le_refl 1
  | x :: m => by
    have h := Int.mul_le_mul (hρ x) (evalM_pos m) (by omega) (by have := hρ x; omega)
    simpa [evalM] using h

/-- A monomial is at least any monomial that divides it. -/
theorem evalM_mono {n m q : Mono} (h : divM n m = some q) : evalM ρ m ≤ evalM ρ n := by
  rw [eval_divM ρ m n q h]
  have := Int.mul_le_mul_of_nonneg_right (evalM_pos hρ q) (show 0 ≤ evalM ρ m by have := evalM_pos hρ m; omega)
  omega

def Pos (p : Poly) : Prop := ∀ t ∈ p, 0 ≤ t.2

omit hρ in
theorem pos_revOnto : ∀ {acc p : Poly}, Pos acc → Pos p → Pos (revOnto acc p)
  | [], _, _, hp => hp
  | t :: acc, p, ha, hp => by
    apply pos_revOnto (acc := acc) (fun u hu => ha u (List.mem_cons_of_mem _ hu))
    intro u hu
    cases hu with
    | head => exact ha t (List.mem_cons_self _ _)
    | tail _ h => exact hp u h

omit hρ in
theorem pos_cons {t : Mono × Int} {p : Poly} (h : 0 ≤ t.2) (hp : Pos p) : Pos (t :: p) := by
  intro u hu
  cases hu with
  | head => exact h
  | tail _ h' => exact hp u h'

theorem evalP_nonneg : ∀ {p : Poly}, Pos p → 0 ≤ evalP ρ p
  | [], _ => Int.le_refl 0
  | t :: p, h => by
    have h1 := Int.mul_nonneg (h t (List.mem_cons_self _ _)) (show 0 ≤ evalM ρ t.1 by have := evalM_pos hρ t.1; omega)
    have h2 := evalP_nonneg (p := p) (fun u hu => h u (List.mem_cons_of_mem _ hu))
    simp only [evalP]; omega

theorem cover_spec (m : Mono) : ∀ (p : Poly) (need : Int) (acc : Poly), 0 ≤ need → Pos acc → Pos p →
    0 ≤ (cover m need acc p).1 ∧ Pos (cover m need acc p).2 ∧
      (need - (cover m need acc p).1) * evalM ρ m + evalP ρ (cover m need acc p).2 ≤ evalP ρ acc + evalP ρ p
  | [], need, acc, hn, ha, _ => by
    refine ⟨hn, pos_revOnto ha (fun _ h => by cases h), ?_⟩
    simp [cover, eval_revOnto, evalP]
  | (n, h) :: p, need, acc, hn, ha, hp => by
    have hh : 0 ≤ h := hp (n, h) (List.mem_cons_self _ _)
    have hp' : Pos p := fun u hu => hp u (List.mem_cons_of_mem _ hu)
    unfold cover
    split
    · next h0 =>
      refine ⟨Int.le_refl 0, pos_revOnto ha hp, ?_⟩
      simp [h0, eval_revOnto]
    · split
      · next q hq =>
        have hle := evalM_mono hρ hq
        split
        · next hnh =>
          refine ⟨Int.le_refl 0, pos_revOnto ha (pos_cons (by show 0 ≤ h - need; omega) hp'), ?_⟩
          have := Int.mul_le_mul_of_nonneg_left hle hn
          simp only [eval_revOnto, evalP, Int.sub_mul, Int.sub_zero]
          omega
        · next hnh =>
          have ih := cover_spec m p (need - h) ((n, 0) :: acc) (by omega) (pos_cons (Int.le_refl 0) ha) hp'
          refine ⟨ih.1, ih.2.1, ?_⟩
          have h3 := ih.2.2
          have := Int.mul_le_mul_of_nonneg_left hle hh
          simp only [evalP, Int.sub_mul, Int.zero_mul] at h3 ⊢
          omega
      · have ih := cover_spec m p need ((n, h) :: acc) hn (pos_cons hh ha) hp'
        refine ⟨ih.1, ih.2.1, ?_⟩
        have h3 := ih.2.2
        simp only [evalP] at h3 ⊢
        omega

theorem coverAll_spec : ∀ (neg pos : Poly), Pos neg → Pos pos → coverAll pos neg = true →
    evalP ρ neg ≤ evalP ρ pos
  | [], pos, _, hp, _ => evalP_nonneg hρ hp
  | (m, need) :: neg, pos, hn, hp, h => by
    have hs := cover_spec hρ m pos need [] (hn (m, need) (List.mem_cons_self _ _)) (fun _ h => by cases h) hp
    unfold coverAll at h
    generalize cover m need [] pos = r at h hs
    obtain ⟨r, pos'⟩ := r
    simp only at h hs
    split at h
    · next h0 =>
      have ih := coverAll_spec neg pos' (fun u hu => hn u (List.mem_cons_of_mem _ hu)) hs.2.1 h
      have h3 := hs.2.2
      simp only [h0, Int.sub_zero, evalP, Int.zero_add] at h3
      simp only [evalP]; omega
    · cases h

omit hρ in
theorem eval_insertDeg (t : Mono × Int) : ∀ p, evalP ρ (insertDeg t p) = t.2 * evalM ρ t.1 + evalP ρ p
  | [] => rfl
  | u :: p => by
    unfold insertDeg
    split
    · rfl
    · simp only [evalP, eval_insertDeg t p]; omega

omit hρ in
theorem pos_insertDeg {t : Mono × Int} (ht : 0 ≤ t.2) : ∀ {p : Poly}, Pos p → Pos (insertDeg t p)
  | [], h => pos_cons ht h
  | u :: p, h => by
    unfold insertDeg
    split
    · exact pos_cons ht h
    · exact pos_cons (h u (List.mem_cons_self _ _)) (pos_insertDeg ht (fun v hv => h v (List.mem_cons_of_mem _ hv)))

omit hρ in
theorem split_spec : ∀ (p pos neg : Poly), Pos pos → Pos neg →
    Pos (split pos neg p).1 ∧ Pos (split pos neg p).2 ∧
      evalP ρ (split pos neg p).1 - evalP ρ (split pos neg p).2 = evalP ρ pos - evalP ρ neg + evalP ρ p
  | [], pos, neg, h1, h2 => by simp [split, h1, h2, evalP]
  | (m, c) :: p, pos, neg, h1, h2 => by
    unfold split
    split
    · next hc =>
      have ih := split_spec p ((m, c) :: pos) neg (pos_cons (by show 0 ≤ c; omega) h1) h2
      refine ⟨ih.1, ih.2.1, ?_⟩
      rw [ih.2.2]; simp only [evalP]; omega
    · next hc =>
      have ih := split_spec p pos (insertDeg (m, -c) neg) h1 (pos_insertDeg (by show 0 ≤ -c; omega) h2)
      refine ⟨ih.1, ih.2.1, ?_⟩
      rw [ih.2.2, eval_insertDeg]; simp only [evalP, Int.neg_mul]; omega

theorem nonneg_correct (p : Poly) (h : nonneg p = true) : 0 ≤ evalP ρ p := by
  have hs := split_spec (ρ := ρ) p [] [] (fun _ h => by cases h) (fun _ h => by cases h)
  unfold nonneg at h
  generalize split [] [] p = r at h hs
  obtain ⟨pos, neg⟩ := r
  simp only at h hs
  have hc := coverAll_spec hρ neg _ hs.2.1 (pos_revOnto hs.1 (fun _ h => by cases h)) h
  have h3 := hs.2.2
  rw [eval_revOnto] at hc
  simp only [evalP] at hc h3
  omega

end Order

/-- How two sizes compare, when it is the same in every run: `a ≤ b`, `a = b`, `b ≤ a`. -/
inductive Cmp where
  | le | eq | ge | unknown

def compare (p q : Poly) : Cmp :=
  match sub q p with
  | [] => .eq
  | d => if nonneg d then .le else if nonneg (sub p q) then .ge else .unknown

theorem compare_correct {ρ : Nat → Int} (hρ : ∀ i, 1 ≤ ρ i) (p q : Poly) :
    match compare p q with
    | .le => evalP ρ p ≤ evalP ρ q
    | .eq => evalP ρ p = evalP ρ q
    | .ge => evalP ρ q ≤ evalP ρ p
    | .unknown => True := by
  have h1 := sub_correct ρ q p
  have h2 := sub_correct ρ p q
  unfold compare
  split
  · next h => 
    split at h
    · cases h
    · split at h
      · next hn => have := nonneg_correct hρ _ hn; omega
      · split at h <;> cases h
  · next h =>
    split at h
    · next h0 => rw [h0] at h1; simp only [evalP] at h1; omega
    · split at h
      · cases h
      · split at h <;> cases h
  · next h =>
    split at h
    · cases h
    · split at h
      · cases h
      · split at h
        · next hn => have := nonneg_correct hρ _ hn; omega
        · cases h
  · trivial

/-! ### What is handed back

The caller keeps a polynomial in a map from monomials to 64-bit coefficients, so an answer has to have each monomial
once, sorted, with no zero coefficient and none that does not fit. That is checked on the answer itself. -/

/-- Written as a product because nfcxx does not lower a constant of more than 62 bits. -/
def int64Max : Int := 2147483647 * 4294967298 + 1

theorem int64Max_eq : int64Max = 9223372036854775807 := by decide

def sortedM : Mono → Bool
  | x :: y :: m => decide (x ≤ y) && sortedM (y :: m)
  | _ => true

def termOk (t : Mono × Int) : Bool :=
  sortedM t.1 && decide (t.2 ≠ 0) && decide (-int64Max - 1 ≤ t.2) && decide (t.2 ≤ int64Max)

def canonical : Poly → Bool
  | [] => true
  | [t] => termOk t
  | t :: u :: p => termOk t && (match cmpM t.1 u.1 with | .lt => true | _ => false) && canonical (u :: p)

end Nfcxx.Arith
