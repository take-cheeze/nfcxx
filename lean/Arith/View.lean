import Arith.Poly

/-!
Chains of Identity, Transpose, Reshape, Expand and Slice. None of them computes anything: an output element is an element
of the input, and the chain is a map from output coordinates to input positions.

`run` is what each operator does to such a map. `fold` is the function onnxsim runs: it carries the map as a strided view
with symbolic sizes and says which single operator the chain equals, if any. `fold_correct`: for every value of the sizes
(at least 1), the chain gives the shape that `fold` says, and that single operator gives the same tensor.

A Reshape is found by a guess that need not be right: it is accepted when the axes, with neighbours that are contiguous
merged, are the same before and after. One that has to copy ends the view; for known sizes a new view of the copy is
begun, and the maps are compared element by element.
-/

namespace Nfcxx.Arith.View

/-! ### Tensors and operators, for known sizes -/

def prod : List Int → Int
  | [] => 1
  | d :: ds => d * prod ds

/-- The row-major position of a coordinate. -/
def ravel : List Int → List Int → Int
  | _ :: ds, x :: c => x * prod ds + ravel ds c
  | _, _ => 0

def unravel : List Int → Int → List Int
  | [], _ => []
  | _ :: ds, k => k / prod ds :: unravel ds (k % prod ds)

def Valid : List Int → List Int → Prop
  | [], [] => True
  | d :: ds, x :: c => (0 ≤ x ∧ x < d) ∧ Valid ds c
  | _, _ => False

/-- A tensor whose elements are elements of the input of the chain: for each coordinate, the position of its element. -/
structure Tens where
  shape : List Int
  read : List Int → Int

/-- The input itself. -/
def start (ds : List Int) : Tens := ⟨ds, ravel ds⟩

inductive Op (α : Type) where
  | identity
  | transpose (perm : List Nat)
  | reshape (shape : List α)
  | expand (shape : List α)
  | slice (axis : Nat) (first last step : Int)

def isPerm (p : List Nat) (r : Nat) : Bool := p.length == r && (List.range r).all (fun j => p.contains j)

/-- The coordinate on axis `j` of the input, `c` being that of the output. -/
def look : List Nat → List Int → Nat → Int
  | a :: p, x :: c, j => if j = a then x else look p c j
  | _, _, _ => 0

def allPos : List Int → Bool
  | [] => true
  | d :: ds => decide (0 < d) && allPos ds

/-- An axis of size 1 stretches to any size. -/
def stretches : List Int → List Int → Bool
  | [], [] => true
  | d :: ds, n :: ns => (d == 1 || d == n) && stretches ds ns
  | _, _ => false

def under : List Int → List Int → List Int
  | d :: ds, x :: c => (if d = 1 then 0 else x) :: under ds c
  | _, _ => []

def atAxis (f : Int → Int) : Nat → List Int → List Int
  | 0, x :: c => f x :: c
  | a + 1, x :: c => x :: atAxis f a c
  | _, [] => []

def huge : Int := 2147483648 * 2147483648

def clampTo (lo hi x : Int) : Int := if x < lo then lo else if hi < x then hi else x

/-- An index below 0 counts from the end. -/
def fromEnd (d x : Int) : Int := if x < 0 then x + d else x

/-- `s`, `s + k`, ... below `e`: the first and how many. -/
def rangeUp (s e k : Int) : Option (Int × Int) := if s < e then some (s, (e - s + k - 1) / k) else none

/-- `s`, `s - k`, ... above `e`. -/
def rangeDown (s e k : Int) : Option (Int × Int) := if e < s then some (s, (s - e + k - 1) / k) else none

/-- The first index and the number of indices that ONNX's Slice takes of an axis of size `d`; `none` for none. -/
def sliceRange (d first last step : Int) : Option (Int × Int) :=
  if 0 < step then rangeUp (clampTo 0 d (fromEnd d first)) (clampTo 0 d (fromEnd d last)) step
  else if step < 0 then rangeDown (clampTo 0 (d - 1) (fromEnd d first)) (clampTo (-1) (d - 1) (fromEnd d last)) (-step)
  else none

/-- What an operator does; `none` when it does not apply, or when nothing is left. Every axis has fewer than
2^62 elements. -/
def run : Op Int → Tens → Option Tens
  | .identity, T => some T
  | .transpose p, T =>
    if isPerm p T.shape.length then
      some ⟨p.map (fun j => T.shape.getD j 0), fun c => T.read ((List.range T.shape.length).map (look p c))⟩
    else none
  | .reshape ds, T =>
    if allPos ds ∧ prod ds = prod T.shape then some ⟨ds, fun c => T.read (unravel T.shape (ravel ds c))⟩ else none
  | .expand ds, T =>
    if allPos ds ∧ T.shape.length ≤ ds.length ∧ stretches T.shape (ds.drop (ds.length - T.shape.length)) then
      some ⟨ds, fun c => T.read (under T.shape (c.drop (ds.length - T.shape.length)))⟩
    else none
  | .slice a first last step, T => match T.shape[a]? with
    | some d => if d < huge then match sliceRange d first last step with
        | some (s, n) => some ⟨atAxis (fun _ => n) a T.shape, fun c => T.read (atAxis (fun x => s + x * step) a c)⟩
        | none => none
      else none
    | none => none

def runAll : List (Op Int) → Tens → Option Tens
  | [], T => some T
  | op :: ops, T => match run op T with
    | some T' => runAll ops T'
    | none => none

/-- The same shape and the same elements. -/
def Same (T T' : Tens) : Prop := T.shape = T'.shape ∧ ∀ c, Valid T.shape c → T.read c = T'.read c

/-! ### The function -/

/-- The size of an axis and how far apart its elements are. -/
abbrev Axes := List (Poly × Poly)
abbrev IAxes := List (Int × Int)

def one : Poly := [([], 1)]
def same (a b : Poly) : Bool := match sub a b with
  | [] => true
  | _ => false
def isOne (a : Poly) : Bool := same a one

def asInt : Poly → Option Int
  | [] => some 0
  | [([], c)] => some c
  | _ => none

def asInts : List Poly → Option (List Int)
  | [] => some []
  | p :: ps => match asInt p, asInts ps with
    | some n, some ns => some (n :: ns)
    | _, _ => none

def intAxes : Axes → Option IAxes
  | [] => some []
  | (d, s) :: as => match asInt d, asInt s, intAxes as with
    | some d, some s, some as => some ((d, s) :: as)
    | _, _, _ => none

def sameList : List Poly → List Poly → Bool
  | [], [] => true
  | a :: as, b :: bs => same a b && sameList as bs
  | _, _ => false

def sameAxes : Axes → Axes → Bool
  | [], [] => true
  | (d, s) :: as, (e, t) :: bs => same d e && same s t && sameAxes as bs
  | _, _ => false

/-- The axes of a tensor in row-major order, and its number of elements. -/
def contigGo : List Poly → Axes × Poly
  | [] => ([], one)
  | d :: ds => match contigGo ds with
    | (as, n) => ((d, n) :: as, mul d n)

def contig (ds : List Poly) : Axes := (contigGo ds).1
def count (ds : List Poly) : Poly := (contigGo ds).2

/-- An axis in front of merged ones: left out if its size is 1, merged with the next if they are contiguous. -/
def push (d s : Poly) : Axes → Axes
  | [] => if isOne d then [] else [(d, s)]
  | (e, t) :: as =>
    if isOne d then (e, t) :: as
    else if same s (mul e t) then (mul d e, t) :: as
    else (d, s) :: (e, t) :: as

def merged : Axes → Axes
  | [] => []
  | (d, s) :: as => push d s (merged as)

/-- Splits merged axes into axes of the given sizes. Both lists have the last axis first; `n` is the number of elements
of the current merged axis that are used up. -/
def spread : List Poly → Axes → Poly → Axes → Option Axes
  | [], _, _, acc => some acc
  | d :: ds, gs, n, acc =>
    if isOne d then spread ds gs n ((d, []) :: acc)
    else match gs with
      | [] => none
      | (e, t) :: gs' =>
        let n' := mul n d
        if same n' e then spread ds gs' one ((d, mul t n) :: acc) else spread ds gs n' ((d, mul t n) :: acc)

def reshapeAxes (as : Axes) (ds : List Poly) : Option Axes :=
  let m := merged as
  match spread ds.reverse m.reverse one [] with
  | some bs => if sameAxes (merged bs) m then some bs else none
  | none => none

/-- `(n, s)` for each axis: the number of elements of an index of it, and how far apart they are. -/
def withCount : IAxes → IAxes × Int
  | [] => ([], 1)
  | (d, s) :: as => match withCount as with
    | (bs, n) => ((n, s) :: bs, d * n)

def flatBy : IAxes → Int → Int
  | [], _ => 0
  | (n, s) :: as, k => k / n * s + flatBy as (k % n)

/-- The map so far: a view of what is made by the copies, the last one first. -/
structure State where
  copies : List (IAxes × Int)
  axes : Axes
  off : Poly

def through : List (IAxes × Int) → Int → Int
  | [], x => x
  | (as, o) :: st, x => through st (o + flatBy as x)

def sizeOf (ds : List Int) : Int := prod ds

/-- A copy: only for known sizes, at most `most` elements. -/
def copy (most : Int) (st : State) (ds : List Poly) : Option State :=
  match intAxes st.axes, asInt st.off, asInts ds with
  | some as, some o, some ns =>
    if allPos ns ∧ (withCount as).2 = prod ns ∧ prod ns ≤ most then
      some { copies := ((withCount as).1, o) :: st.copies, axes := contig ds, off := [] }
    else none
  | _, _, _ => none

def stretchAxes : Axes → List Poly → Option Axes
  | [], [] => some []
  | (d, s) :: as, n :: ns => match stretchAxes as ns with
    | some bs => if same d n then some ((n, s) :: bs) else if isOne d then some ((n, []) :: bs) else none
    | none => none
  | _, _ => none

/-- The first index of a slice and the number of them. Of a size that is not known, only the whole axis. -/
def symRange (d : Poly) (first last step : Int) : Option (Poly × Poly) :=
  match asInt d with
  | some n => match sliceRange n first last step with
    | some (s, k) => some (addTerm [] s [], addTerm [] k [])
    | none => none
  | none =>
    if step = 1 ∧ (first = 0 ∨ first ≤ -huge) ∧ huge ≤ last then some ([], d)
    else if step = -1 ∧ (first = -1 ∨ huge ≤ first) ∧ last ≤ -huge then some (sub d one, d)
    else none

def sliceAxes (first last step : Int) : Nat → Axes → Option (Axes × Poly)
  | 0, (d, s) :: as => match symRange d first last step with
    | some (b, n) => some ((n, mul s (addTerm [] step [])) :: as, mul b s)
    | none => none
  | a + 1, x :: as => match sliceAxes first last step a as with
    | some (bs, o) => some (x :: bs, o)
    | none => none
  | _, [] => none

def step (most : Int) (st : State) : Op Poly → Option State
  | .identity => some st
  | .transpose p =>
    if isPerm p st.axes.length then some { st with axes := p.map (fun j => st.axes.getD j ([], [])) } else none
  | .reshape ds => match reshapeAxes st.axes ds with
    | some as => some { st with axes := as }
    | none => copy most st ds
  | .expand ds =>
    if st.axes.length ≤ ds.length then
      match stretchAxes st.axes (ds.drop (ds.length - st.axes.length)) with
      | some as => some { st with axes := (ds.take (ds.length - st.axes.length)).map (fun d => (d, [])) ++ as }
      | none => none
    else none
  | .slice a first last k => match sliceAxes first last k a st.axes with
    | some (as, o) => some { st with axes := as, off := add st.off o }
    | none => none

def steps (most : Int) : List (Op Poly) → State → Option State
  | [], st => some st
  | op :: ops, st => match step most st op with
    | some st' => steps most ops st'
    | none => none

/-- Equal but for the stride of an axis of size 1. -/
def sameMap : Axes → Axes → Bool
  | [], [] => true
  | (d, s) :: as, (e, t) :: bs => same d e && (isOne d || same s t) && sameMap as bs
  | _, _ => false

/-- The maps agree at the first `n` positions. -/
def agreeTo (copies : List (IAxes × Int)) (o : Int) (as bs : IAxes) : Nat → Int → Bool
  | 0, _ => true
  | n + 1, k => if through copies (o + flatBy as k) = flatBy bs k then agreeTo copies o as bs n (k + 1) else false

/-- `st` is the view of the input with these axes. -/
def agrees (most : Int) (st : State) (cand : Axes) : Bool :=
  match st.copies with
  | [] => same st.off [] && sameMap st.axes cand
  | _ :: _ => match intAxes st.axes, asInt st.off, intAxes cand with
    | some as, some o, some bs =>
      match withCount as with
      | (as', n) => as.map Prod.fst == bs.map Prod.fst && decide (n ≤ most) &&
          agreeTo st.copies o as' (withCount bs).1 n.toNat 0
    | _, _, _ => false

/-- The first permutation that gives `out` and passes `ok`, position by position; `acc` holds the axes chosen, the last
one first. `fuel` is the number of positions left, and `j` the axis to try. -/
def search (rank : Nat) (inp : List Poly) (ok : List Nat → Bool) : List Poly → List Nat → Option (List Nat)
  | [], acc => if ok acc.reverse then some acc.reverse else none
  | d :: ds, acc => tryAxes (List.range rank) (fun j => !acc.contains j && same (inp.getD j []) d)
      (fun j => search rank inp ok ds (j :: acc))
where
  tryAxes : List Nat → (Nat → Bool) → (Nat → Option (List Nat)) → Option (List Nat)
    | [], _, _ => none
    | j :: js, may, next => if may j then match next j with
        | some p => some p
        | none => tryAxes js may next
      else tryAxes js may next

inductive Outcome where
  | identity
  | reshape
  | transpose (p : List Nat)
  | irreducible

def permuted (inp : List Poly) (p : List Nat) : Axes := p.map (fun j => (contig inp).getD j ([], []))

def classify (most : Int) (inp : List Poly) (st : State) : Outcome :=
  let out := st.axes.map Prod.fst
  if same (count inp) (count out) then
    if sameList inp out && agrees most st (contig inp) then .identity
    else if agrees most st (contig out) then .reshape
    else if inp.length = out.length ∧ inp.length ≤ 6 then
      match search inp.length inp (fun p => isPerm p inp.length && agrees most st (permuted inp p)) out [] with
      | some p => if isPerm p inp.length && agrees most st (permuted inp p) then .transpose p else .irreducible
      | none => .irreducible
    else .irreducible
  else .irreducible

/-- The shape that a chain gives and the operator it equals; `none` when that cannot be told. -/
def fold (most : Int) (inp : List Poly) (ops : List (Op Poly)) : Option (List Poly × Outcome) :=
  match steps most ops { copies := [], axes := contig inp, off := [] } with
  | some st => some (st.axes.map Prod.fst, classify most inp st)
  | none => none

/-! ### Row-major positions -/

def Pos (ds : List Int) : Prop := ∀ d ∈ ds, 0 < d

theorem allPos_iff : ∀ {ds : List Int}, allPos ds = true → Pos ds
  | [], _ => by simp [Pos]
  | d :: ds, h => by
    simp only [allPos, Bool.and_eq_true, decide_eq_true_eq] at h
    exact List.forall_mem_cons.2 ⟨h.1, allPos_iff h.2⟩

theorem prod_pos : ∀ {ds : List Int}, Pos ds → 0 < prod ds
  | [], _ => by decide
  | d :: ds, h => Int.mul_pos (List.forall_mem_cons.1 h).1 (prod_pos (List.forall_mem_cons.1 h).2)

theorem ravel_bounds : ∀ {ds c : List Int}, Valid ds c → 0 ≤ ravel ds c ∧ ravel ds c < prod ds
  | [], [], _ => by decide
  | d :: ds, x :: c, h => by
    have ih := ravel_bounds h.2
    have h1 : x * prod ds + prod ds ≤ d * prod ds := by
      have := Int.mul_le_mul_of_nonneg_right (show x + 1 ≤ d by have := h.1; omega) (show 0 ≤ prod ds by omega)
      rwa [Int.add_mul, Int.one_mul] at this
    have h2 : 0 ≤ x * prod ds := Int.mul_nonneg h.1.1 (by omega)
    simp only [ravel, prod]; omega
  | [], _ :: _, h => h.elim
  | _ :: _, [], h => h.elim

theorem div_rem {p x r : Int} (h : 0 ≤ r) (h' : r < p) : (x * p + r) / p = x ∧ (x * p + r) % p = r := by
  constructor
  · rw [Int.add_comm, Int.add_mul_ediv_right _ _ (by omega), Int.ediv_eq_zero_of_lt h h', Int.zero_add]
  · rw [Int.add_comm, Int.add_mul_emod_self_right, Int.emod_eq_of_lt h h']

theorem unravel_ravel : ∀ {ds c : List Int}, Valid ds c → unravel ds (ravel ds c) = c
  | [], [], _ => rfl
  | d :: ds, x :: c, h => by
    have hb := ravel_bounds h.2
    have := div_rem (x := x) hb.1 hb.2
    simp only [unravel, ravel, this.1, this.2, unravel_ravel h.2]
  | [], _ :: _, h => h.elim
  | _ :: _, [], h => h.elim

theorem split_bounds {d p k : Int} (hp : 0 < p) (h : 0 ≤ k) (h' : k < d * p) :
    (0 ≤ k / p ∧ k / p < d) ∧ 0 ≤ k % p ∧ k % p < p :=
  ⟨⟨Int.ediv_nonneg h (by omega), Int.ediv_lt_of_lt_mul hp h'⟩, Int.emod_nonneg _ (by omega), Int.emod_lt_of_pos _ hp⟩

theorem unravel_valid : ∀ {ds : List Int}, Pos ds → ∀ {k : Int}, 0 ≤ k → k < prod ds →
    Valid ds (unravel ds k) ∧ ravel ds (unravel ds k) = k
  | [], _, k, h, h' => by simp only [prod] at h'; exact ⟨trivial, by simp only [ravel]; omega⟩
  | d :: ds, hp, k, h, h' => by
    have hp' := (List.forall_mem_cons.1 hp).2
    have hb := split_bounds (prod_pos hp') h h'
    have ih := unravel_valid hp' hb.2.1 hb.2.2
    refine ⟨⟨hb.1, ih.1⟩, ?_⟩
    simp only [unravel, ravel, ih.2]
    rw [Int.mul_comm]; exact Int.mul_ediv_add_emod _ _

/-! ### Strided views -/

def dot : List Int → IAxes → Int
  | x :: c, (_, s) :: as => x * s + dot c as
  | _, _ => 0

def dims (as : IAxes) : List Int := as.map Prod.fst

/-- What a view reads at the `k`-th element. -/
def flat (as : IAxes) (k : Int) : Int := dot (unravel (dims as) k) as

theorem flat_cons (d s : Int) (as : IAxes) (k : Int) :
    flat ((d, s) :: as) k = k / prod (dims as) * s + flat as (k % prod (dims as)) := rfl

theorem dot_eq_flat {as : IAxes} {c : List Int} (h : Valid (dims as) c) : dot c as = flat as (ravel (dims as) c) := by
  unfold flat; rw [unravel_ravel h]

theorem withCount_snd : ∀ as, (withCount as).2 = prod (dims as)
  | [] => rfl
  | (d, s) :: as => by simp only [withCount, withCount_snd as]; rfl

theorem flatBy_eq : ∀ (as : IAxes) (k : Int), flatBy (withCount as).1 k = flat as k
  | [], k => rfl
  | (d, s) :: as, k => by
    rw [flat_cons, ← flatBy_eq as]
    simp only [withCount, flatBy, withCount_snd]

/-! ### Values of the symbolic parts -/

section Sizes
variable (ρ : Nat → Int)

def ev (as : Axes) : IAxes := as.map (fun a => (evalP ρ a.1, evalP ρ a.2))
def evs (ds : List Poly) : List Int := ds.map (evalP ρ)

theorem dims_ev (as : Axes) : dims (ev ρ as) = evs ρ (as.map Prod.fst) := by simp [dims, ev, evs]

theorem same_eval {a b : Poly} (h : same a b = true) : evalP ρ a = evalP ρ b := by
  unfold same at h
  split at h
  · next hs => have := sub_correct ρ a b; rw [hs] at this; simp only [evalP] at this; omega
  · cases h

theorem one_eval : evalP ρ one = 1 := by simp [one, evalP, evalM]
theorem isOne_eval {a : Poly} (h : isOne a = true) : evalP ρ a = 1 := by rw [same_eval ρ h, one_eval]

theorem num_eval (n : Int) : evalP ρ (addTerm [] n []) = n := by rw [eval_addTerm]; simp [evalP, evalM]

theorem asInt_eval {a : Poly} {n : Int} (h : asInt a = some n) : evalP ρ a = n := by
  unfold asInt at h
  split at h
  · cases h; rfl
  · cases h; simp [evalP, evalM]
  · cases h

theorem asInts_eval : ∀ {ds : List Poly} {ns : List Int}, asInts ds = some ns → evs ρ ds = ns
  | [], _, h => by cases h; rfl
  | d :: ds, _, h => by
    unfold asInts at h
    split at h
    · next h1 h2 => cases h; simp only [evs, List.map_cons, asInt_eval ρ h1]; rw [← asInts_eval h2]; rfl
    · cases h

theorem intAxes_eval : ∀ {as : Axes} {bs : IAxes}, intAxes as = some bs → ev ρ as = bs
  | [], _, h => by cases h; rfl
  | (d, s) :: as, _, h => by
    unfold intAxes at h
    split at h
    · next h1 h2 h3 =>
      cases h; simp only [ev, List.map_cons, asInt_eval ρ h1, asInt_eval ρ h2]; rw [← intAxes_eval h3]; rfl
    · cases h

theorem sameList_eval : ∀ {as bs : List Poly}, sameList as bs = true → evs ρ as = evs ρ bs
  | [], [], _ => rfl
  | a :: as, b :: bs, h => by
    simp only [sameList, Bool.and_eq_true] at h
    simp only [evs, List.map_cons, same_eval ρ h.1]; congr 1; exact sameList_eval h.2
  | [], _ :: _, h => by cases h
  | _ :: _, [], h => by cases h

theorem sameAxes_eval : ∀ {as bs : Axes}, sameAxes as bs = true → ev ρ as = ev ρ bs
  | [], [], _ => rfl
  | (d, s) :: as, (e, t) :: bs, h => by
    simp only [sameAxes, Bool.and_eq_true] at h
    simp only [ev, List.map_cons, same_eval ρ h.1.1, same_eval ρ h.1.2]; congr 1; exact sameAxes_eval h.2
  | [], _ :: _, h => by cases h
  | _ :: _, [], h => by cases h

theorem contigGo_eval : ∀ ds, dims (ev ρ (contigGo ds).1) = evs ρ ds ∧ evalP ρ (contigGo ds).2 = prod (evs ρ ds) ∧
    ∀ c, dot c (ev ρ (contigGo ds).1) = ravel (evs ρ ds) c
  | [] => ⟨rfl, one_eval ρ, fun c => by cases c <;> rfl⟩
  | d :: ds => by
    have ih := contigGo_eval ds
    refine ⟨?_, ?_, fun c => ?_⟩
    · simp only [contigGo, dims, ev, evs, List.map_cons]; congr 1; exact ih.1
    · simp only [contigGo, mul_correct, ih.2.1]; rfl
    · cases c with
      | nil => rfl
      | cons x c =>
        show x * evalP ρ (contigGo ds).2 + dot c (ev ρ (contigGo ds).1) = _
        rw [ih.2.1, ih.2.2]; rfl

theorem dims_contig (ds : List Poly) : dims (ev ρ (contig ds)) = evs ρ ds := (contigGo_eval ρ ds).1
theorem dot_contig (ds : List Poly) (c : List Int) : dot c (ev ρ (contig ds)) = ravel (evs ρ ds) c :=
  (contigGo_eval ρ ds).2.2 c
theorem count_eval (ds : List Poly) : evalP ρ (count ds) = prod (evs ρ ds) := (contigGo_eval ρ ds).2.1

/-! ### Reshape -/

/-- The same number of elements, read from the same places in the same order. -/
def Alike (as bs : IAxes) : Prop :=
  Pos (dims bs) ∧ prod (dims as) = prod (dims bs) ∧ ∀ k, 0 ≤ k → k < prod (dims bs) → flat as k = flat bs k

theorem drop_one (s : Int) (as : IAxes) (h : Pos (dims as)) : Alike as ((1, s) :: as) := by
  refine ⟨List.forall_mem_cons.2 ⟨show (0 : Int) < 1 by decide, h⟩, by simp [dims, prod], fun k h0 h1 => ?_⟩
  have h1' : k < prod (dims as) := by simpa [dims, prod] using h1
  rw [flat_cons, Int.ediv_eq_zero_of_lt h0 h1', Int.emod_eq_of_lt h0 h1']; simp

theorem merge_two (d e t : Int) (as : IAxes) (hd : 0 < d) (he : 0 < e) (h : Pos (dims as)) :
    Alike ((d * e, t) :: as) ((d, e * t) :: (e, t) :: as) := by
  have hp := prod_pos h
  have hep : 0 < e * prod (dims as) := Int.mul_pos he hp
  refine ⟨List.forall_mem_cons.2 ⟨hd, List.forall_mem_cons.2 ⟨he, h⟩⟩, ?_, fun k h0 _ => ?_⟩
  · simp only [dims, List.map_cons, prod, Int.mul_assoc]
  · rw [flat_cons, flat_cons, flat_cons]
    show k / prod (dims as) * t + _ = k / (e * prod (dims as)) * (e * t) +
      (k % (e * prod (dims as)) / prod (dims as) * t + flat as (k % (e * prod (dims as)) % prod (dims as)))
    generalize hP : prod (dims as) = P at *
    have hk : k = k % (e * P) + P * (e * (k / (e * P))) := by
      have := Int.emod_add_mul_ediv k (e * P)
      rw [Int.mul_comm e P, Int.mul_assoc] at this
      rw [Int.mul_comm e P]; exact this.symm
    generalize k / (e * P) = q at *
    generalize k % (e * P) = r at *
    subst hk
    rw [Int.add_mul_ediv_left _ _ (by omega), Int.add_mul_emod_self_left, Int.add_mul]
    have : e * q * t = q * (e * t) := by rw [Int.mul_comm e q, Int.mul_assoc]
    omega

theorem alike_cons {as bs : IAxes} (d s : Int) (hd : 0 < d) (h : Alike as bs) :
    Alike ((d, s) :: as) ((d, s) :: bs) := by
  refine ⟨List.forall_mem_cons.2 ⟨hd, h.1⟩, ?_, fun k h0 h1 => ?_⟩
  · show d * prod (dims as) = d * prod (dims bs); rw [h.2.1]
  · have hb := split_bounds (prod_pos h.1) h0 h1
    rw [flat_cons, flat_cons, h.2.1, h.2.2 _ hb.2.1 hb.2.2]

theorem alike_trans {as bs cs : IAxes} (h1 : Alike as bs) (h2 : Alike bs cs) : Alike as cs :=
  ⟨h2.1, h1.2.1.trans h2.2.1, fun k h0 hk =>
    (h1.2.2 k h0 (by rw [h2.2.1]; exact hk)).trans (h2.2.2 k h0 hk)⟩

theorem push_alike (d s : Poly) : ∀ (as : Axes), Pos (dims (ev ρ ((d, s) :: as))) →
    Pos (dims (ev ρ (push d s as))) ∧ Alike (ev ρ (push d s as)) (ev ρ ((d, s) :: as))
  | [], h => by
    simp only [push]
    split
    · next h1 =>
      refine ⟨by simp [Pos, dims, ev], ?_⟩
      have := drop_one (evalP ρ s) [] (by simp [Pos, dims])
      simpa [ev, isOne_eval ρ h1] using this
    · exact ⟨h, h, rfl, fun _ _ _ => rfl⟩
  | (e, t) :: as, h => by
    have h' := List.forall_mem_cons.1 h
    have h'' := List.forall_mem_cons.1 h'.2
    simp only [push]
    split
    · next h1 =>
      refine ⟨h'.2, ?_⟩
      have := drop_one (evalP ρ s) (ev ρ ((e, t) :: as)) h'.2
      simpa [ev, isOne_eval ρ h1] using this
    · split
      · next h2 =>
        have hm := merge_two (evalP ρ d) (evalP ρ e) (evalP ρ t) (ev ρ as) h'.1 h''.1 h''.2
        have he := (same_eval ρ h2).trans (mul_correct ρ e t)
        refine ⟨List.forall_mem_cons.2 ⟨?_, h''.2⟩, ?_⟩
        · show 0 < evalP ρ (mul d e); rw [mul_correct]; exact Int.mul_pos h'.1 h''.1
        · simpa [ev, he, mul_correct] using hm
      · exact ⟨h, h, rfl, fun _ _ _ => rfl⟩

theorem merged_alike : ∀ (as : Axes), Pos (dims (ev ρ as)) →
    Pos (dims (ev ρ (merged as))) ∧ Alike (ev ρ (merged as)) (ev ρ as)
  | [], h => ⟨h, h, rfl, fun _ _ _ => rfl⟩
  | (d, s) :: as, h => by
    have h' := List.forall_mem_cons.1 h
    have ih := merged_alike as h'.2
    have hp := push_alike ρ d s (merged as) (List.forall_mem_cons.2 ⟨h'.1, ih.1⟩)
    exact ⟨hp.1, alike_trans hp.2 (alike_cons _ _ h'.1 ih.2)⟩

theorem spread_dims : ∀ {ds : List Poly} {gs : Axes} {n : Poly} {acc bs : Axes}, spread ds gs n acc = some bs →
    bs.map Prod.fst = ds.reverse ++ acc.map Prod.fst
  | [], _, _, _, _, h => by cases h; rfl
  | d :: ds, gs, n, acc, bs, h => by
    unfold spread at h
    split at h
    · rw [spread_dims h]; simp
    · split at h
      · cases h
      · simp only at h
        split at h <;> (rw [spread_dims h]; simp)

theorem reshapeAxes_alike {as bs : Axes} {ds : List Poly} (h : reshapeAxes as ds = some bs)
    (ha : Pos (dims (ev ρ as))) (hd : Pos (evs ρ ds)) :
    dims (ev ρ bs) = evs ρ ds ∧ prod (dims (ev ρ as)) = prod (evs ρ ds) ∧
      ∀ k, 0 ≤ k → k < prod (evs ρ ds) → flat (ev ρ bs) k = flat (ev ρ as) k := by
  unfold reshapeAxes at h
  simp only at h
  split at h
  · next cs hs =>
    split at h
    · next hm =>
      cases h
      have h1 : dims (ev ρ bs) = evs ρ ds := by rw [dims_ev, spread_dims hs]; simp
      have h2 := merged_alike ρ bs (by rw [h1]; exact hd)
      have h3 := merged_alike ρ as ha
      rw [sameAxes_eval ρ hm] at h2
      refine ⟨h1, h3.2.2.1.symm.trans (h2.2.2.1.trans (by rw [h1])), fun k h0 hk => ?_⟩
      have e1 := h2.2.2.2 k h0 (by rw [h1]; exact hk)
      have e2 := h3.2.2.2 k h0 (by rw [← h3.2.2.1, h2.2.2.1, h1]; exact hk)
      exact e1.symm.trans e2
    · cases h
  · cases h

/-! ### Transpose -/

theorem perm_of_subset : ∀ (l p : List Nat), l.Nodup → (∀ j ∈ l, j ∈ p) → p.length = l.length → p.Perm l
  | [], p, _, _, h => by have := List.eq_nil_of_length_eq_zero h; subst this; exact .refl _
  | a :: l, p, hn, hs, h => by
    have ha := hs a (List.mem_cons_self)
    have hn' := List.nodup_cons.1 hn
    refine (List.perm_cons_erase ha).trans (.cons a (perm_of_subset l _ hn'.2 (fun j hj => ?_) ?_))
    · exact (List.mem_erase_of_ne (fun e => hn'.1 (by rw [← e]; exact hj))).2 (hs j (List.mem_cons_of_mem _ hj))
    · rw [List.length_erase_of_mem ha, h]; simp

theorem isPerm_perm {p : List Nat} {r : Nat} (h : isPerm p r = true) : p.Perm (List.range r) := by
  simp only [isPerm, Bool.and_eq_true, beq_iff_eq, List.all_eq_true] at h
  exact perm_of_subset _ _ List.nodup_range (fun j hj => List.mem_of_elem_eq_true (h.2 j hj)) (by simp [h.1])

def lsum : List Int → Int
  | [] => 0
  | x :: xs => x + lsum xs

theorem lsum_perm {l l' : List Int} (h : l.Perm l') : lsum l = lsum l' := by
  induction h with
  | nil => rfl
  | cons x _ ih => simp only [lsum, ih]
  | swap x y l => simp only [lsum]; omega
  | trans _ _ h1 h2 => exact h1.trans h2

theorem dot_map (g : Nat → Int) (f : Nat → Int × Int) : ∀ l : List Nat,
    dot (l.map g) (l.map f) = lsum (l.map (fun j => g j * (f j).2))
  | [] => rfl
  | _ :: l => by simp only [List.map_cons, dot, lsum, dot_map g f l]

theorem valid_map (g d : Nat → Int) : ∀ l : List Nat, (∀ j ∈ l, 0 ≤ g j ∧ g j < d j) → Valid (l.map d) (l.map g)
  | [], _ => trivial
  | _ :: l, h => ⟨(List.forall_mem_cons.1 h).1, valid_map g d l (List.forall_mem_cons.1 h).2⟩

theorem look_spec (f : Nat → Int × Int) : ∀ (p : List Nat) (c : List Int), p.Nodup →
    Valid (p.map (fun j => (f j).1)) c →
    (∀ j ∈ p, 0 ≤ look p c j ∧ look p c j < (f j).1) ∧ p.map (look p c) = c
  | [], [], _, _ => ⟨by simp, rfl⟩
  | a :: p, x :: c, hn, hv => by
    have hn' := List.nodup_cons.1 hn
    have ih := look_spec f p c hn'.2 hv.2
    have hne : ∀ j ∈ p, look (a :: p) (x :: c) j = look p c j := by
      intro j hj
      have : j ≠ a := fun e => hn'.1 (e ▸ hj)
      simp [look, this]
    have ha : look (a :: p) (x :: c) a = x := by simp [look]
    refine ⟨List.forall_mem_cons.2 ⟨by rw [ha]; exact hv.1, fun j hj => by rw [hne j hj]; exact ih.1 j hj⟩, ?_⟩
    rw [List.map_cons, ha, List.map_congr_left hne, ih.2]
  | [], _ :: _, _, h => h.elim
  | _ :: _, [], _, h => h.elim

theorem range_getD {α : Type} (x : α) (l : List α) : (List.range l.length).map (fun j => l.getD j x) = l := by
  apply List.ext_getElem
  · simp
  · intro i h1 h2; simp [List.getD, List.getElem?_eq_getElem h2]

theorem transpose_ok {as : IAxes} {p : List Nat} (h : isPerm p as.length = true) {c : List Int}
    (hv : Valid (dims (p.map (fun j => as.getD j (0, 0)))) c) :
    Valid (dims as) ((List.range as.length).map (look p c)) ∧
      dot ((List.range as.length).map (look p c)) as = dot c (p.map (fun j => as.getD j (0, 0))) := by
  have hp := isPerm_perm h
  have hl := look_spec (fun j => as.getD j (0, 0)) p c (hp.nodup_iff.2 List.nodup_range)
    (by simpa [dims, Function.comp_def] using hv)
  have has := range_getD (0, 0) as
  constructor
  · have := valid_map (look p c) (fun j => (as.getD j (0, 0)).1) (List.range as.length)
      (fun j hj => hl.1 j (hp.mem_iff.2 hj))
    have e : (List.range as.length).map (fun j => (as.getD j (0, 0)).1) = dims as := by
      conv => rhs; rw [← has]
      simp [dims, Function.comp]
    rwa [e] at this
  · have e1 := dot_map (look p c) (fun j => as.getD j (0, 0)) (List.range as.length)
    have e2 := dot_map (look p c) (fun j => as.getD j (0, 0)) p
    rw [has] at e1
    rw [hl.2] at e2
    rw [e1, e2]
    exact lsum_perm (hp.symm.map _)

/-! ### Slice -/

theorem sliceRange_ok {d first last step s n : Int} (hd : 0 < d) (h : sliceRange d first last step = some (s, n)) :
    0 < n ∧ ∀ x, 0 ≤ x → x < n → 0 ≤ s + x * step ∧ s + x * step < d := by
  have clamp : ∀ lo hi x : Int, lo ≤ hi → lo ≤ clampTo lo hi x ∧ clampTo lo hi x ≤ hi := by
    intro lo hi x h; unfold clampTo; split <;> (try split) <;> omega
  have key : ∀ len k : Int, 0 < k → 0 < len → 0 < (len + k - 1) / k ∧
      ∀ x, 0 ≤ x → x < (len + k - 1) / k → 0 ≤ x * k ∧ x * k ≤ len - 1 := by
    intro len k hk hl
    have h1 := Int.mul_ediv_add_emod (len + k - 1) k
    have h2 := Int.emod_nonneg (len + k - 1) (show k ≠ 0 by omega)
    have h3 := Int.emod_lt_of_pos (len + k - 1) hk
    refine ⟨Int.lt_of_lt_of_le Int.zero_lt_one (Int.le_ediv_of_mul_le hk (by omega)), fun x h0 hx => ⟨Int.mul_nonneg h0 (by omega), ?_⟩⟩
    have h4 := Int.mul_le_mul_of_nonneg_right (show x + 1 ≤ (len + k - 1) / k by omega) (show 0 ≤ k by omega)
    rw [Int.add_mul, Int.one_mul, Int.mul_comm ((len + k - 1) / k)] at h4
    omega
  unfold sliceRange at h
  split at h
  · next hk =>
    have c1 := clamp 0 d (fromEnd d first) (by omega)
    have c2 := clamp 0 d (fromEnd d last) (by omega)
    unfold rangeUp at h
    split at h
    · next hlt =>
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl⟩ := h
      have := key (clampTo 0 d (fromEnd d last) - clampTo 0 d (fromEnd d first)) step hk (by omega)
      exact ⟨this.1, fun x h0 hx => by have := this.2 x h0 hx; omega⟩
    · cases h
  · split at h
    · next hk =>
      have c1 := clamp 0 (d - 1) (fromEnd d first) (by omega)
      have c2 := clamp (-1) (d - 1) (fromEnd d last) (by omega)
      unfold rangeDown at h
      split at h
      · next hlt =>
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        obtain ⟨rfl, rfl⟩ := h
        have := key (clampTo 0 (d - 1) (fromEnd d first) - clampTo (-1) (d - 1) (fromEnd d last)) (-step)
          (by omega) (by omega)
        exact ⟨this.1, fun x h0 hx => by have := this.2 x h0 hx; rw [Int.mul_neg] at this; omega⟩
      · cases h
    · cases h

theorem symRange_ok {d b m : Poly} {first last step s n : Int} (hd : 0 < evalP ρ d) (hh : evalP ρ d < huge)
    (h : symRange d first last step = some (b, m)) (hr : sliceRange (evalP ρ d) first last step = some (s, n)) :
    evalP ρ b = s ∧ evalP ρ m = n := by
  unfold symRange at h
  split at h
  · next k hk =>
    rw [asInt_eval ρ hk] at hr
    rw [hr] at h
    cases h
    exact ⟨num_eval ρ s, num_eval ρ n⟩
  · unfold huge at *
    split at h
    · next hc =>
      obtain ⟨rfl, hf, hl⟩ := hc
      cases h
      generalize evalP ρ d = D at *
      have e1 : clampTo 0 D (fromEnd D first) = 0 := by
        unfold clampTo fromEnd; split <;> (try split) <;> (try split) <;> omega
      have e2 : clampTo 0 D (fromEnd D last) = D := by
        unfold clampTo fromEnd; split <;> (try split) <;> (try split) <;> omega
      unfold sliceRange at hr
      rw [ite_eq_left (by decide), e1, e2] at hr
      unfold rangeUp at hr
      rw [ite_eq_left hd] at hr
      simp only [Option.some.injEq, Prod.mk.injEq, Int.ediv_one] at hr
      exact ⟨by rw [← hr.1]; rfl, by omega⟩
    · split at h
      · next hc =>
        obtain ⟨rfl, hf, hl⟩ := hc
        cases h
        rw [sub_correct, one_eval]
        generalize evalP ρ d = D at *
        have e1 : clampTo 0 (D - 1) (fromEnd D first) = D - 1 := by
          unfold clampTo fromEnd; split <;> (try split) <;> (try split) <;> omega
        have e2 : clampTo (-1) (D - 1) (fromEnd D last) = -1 := by
          unfold clampTo fromEnd; split <;> (try split) <;> (try split) <;> omega
        unfold sliceRange at hr
        rw [ite_eq_right (by decide), ite_eq_left (by decide), e1, e2] at hr
        unfold rangeDown at hr
        rw [ite_eq_left (by omega)] at hr
        simp only [Option.some.injEq, Prod.mk.injEq, Int.neg_neg, Int.ediv_one] at hr
        omega
      · cases h

theorem sliceAxes_ok {first last step s n d : Int} : ∀ {a : Nat} {as bs : Axes} {o : Poly},
    sliceAxes first last step a as = some (bs, o) → Pos (dims (ev ρ as)) → (dims (ev ρ as))[a]? = some d →
    d < huge → sliceRange d first last step = some (s, n) →
    dims (ev ρ bs) = atAxis (fun _ => n) a (dims (ev ρ as)) ∧ Pos (dims (ev ρ bs)) ∧
      ∀ c, Valid (dims (ev ρ bs)) c → Valid (dims (ev ρ as)) (atAxis (fun x => s + x * step) a c) ∧
        dot (atAxis (fun x => s + x * step) a c) (ev ρ as) = evalP ρ o + dot c (ev ρ bs)
  | 0, (e, t) :: as, bs, o, h, hp, hd, hh, hr => by
    have hp' := List.forall_mem_cons.1 hp
    simp only [sliceAxes] at h
    split at h
    · next b m hs =>
      cases h
      have he : evalP ρ e = d := by simpa [dims, ev] using hd
      subst he
      have h1 := symRange_ok ρ hp'.1 hh hs hr
      have h2 := sliceRange_ok hp'.1 hr
      refine ⟨by simp [dims, ev, atAxis, h1.2], List.forall_mem_cons.2 ⟨by simpa [h1.2] using h2.1, hp'.2⟩, ?_⟩
      intro c hc
      cases c with
      | nil => exact hc.elim
      | cons x c =>
        have hx : 0 ≤ x ∧ x < n := by have := hc.1; simpa [h1.2] using this
        refine ⟨⟨h2.2 x hx.1 hx.2, hc.2⟩, ?_⟩
        show (s + x * step) * evalP ρ t + dot c (ev ρ as) =
          evalP ρ (mul b t) + (x * evalP ρ (mul t (addTerm [] step [])) + dot c (ev ρ as))
        rw [mul_correct, mul_correct, num_eval, h1.1, Int.add_mul, Int.mul_assoc, Int.mul_comm step]
        omega
    · cases h
  | a + 1, (e, t) :: as, bs, o, h, hp, hd, hh, hr => by
    have hp' := List.forall_mem_cons.1 hp
    simp only [sliceAxes] at h
    split at h
    · next cs o' hs =>
      cases h
      have ih := sliceAxes_ok hs hp'.2 (by simpa [dims, ev] using hd) hh hr
      refine ⟨by simp only [dims, ev, List.map_cons, atAxis] at *; rw [ih.1],
        List.forall_mem_cons.2 ⟨hp'.1, ih.2.1⟩, ?_⟩
      intro c hc
      cases c with
      | nil => exact hc.elim
      | cons x c =>
        have := ih.2.2 c hc.2
        refine ⟨⟨hc.1, this.1⟩, ?_⟩
        show x * evalP ρ t + dot (atAxis _ a c) (ev ρ as) = evalP ρ o + (x * evalP ρ t + dot c (ev ρ cs))
        rw [this.2]; omega
    · cases h
  | 0, [], _, _, h, _, _, _, _ => by cases h
  | _ + 1, [], _, _, h, _, _, _, _ => by cases h

/-! ### Expand -/

theorem stretchAxes_ok : ∀ {as bs : Axes} {ns : List Poly}, stretchAxes as ns = some bs → Pos (dims (ev ρ as)) →
    dims (ev ρ bs) = evs ρ ns ∧ ∀ c, Valid (evs ρ ns) c →
      Valid (dims (ev ρ as)) (under (dims (ev ρ as)) c) ∧ dot (under (dims (ev ρ as)) c) (ev ρ as) = dot c (ev ρ bs)
  | [], _, [], h, _ => by
    cases h
    exact ⟨rfl, fun c hc => by cases c with
      | nil => exact ⟨trivial, rfl⟩
      | cons _ _ => exact hc.elim⟩
  | (d, s) :: as, bs, n :: ns, h, hp => by
    have hp' := List.forall_mem_cons.1 hp
    simp only [stretchAxes] at h
    split at h
    · next cs hs =>
      have ih := stretchAxes_ok hs hp'.2
      have go : ∀ (s' : Poly), (∀ x, 0 ≤ x → x < evalP ρ n →
            (0 ≤ (if evalP ρ d = 1 then 0 else x) ∧ (if evalP ρ d = 1 then 0 else x) < evalP ρ d) ∧
              (if evalP ρ d = 1 then 0 else x) * evalP ρ s = x * evalP ρ s') →
          dims (ev ρ ((n, s') :: cs)) = evs ρ (n :: ns) ∧ ∀ c, Valid (evs ρ (n :: ns)) c →
            Valid (dims (ev ρ ((d, s) :: as))) (under (dims (ev ρ ((d, s) :: as))) c) ∧
              dot (under (dims (ev ρ ((d, s) :: as))) c) (ev ρ ((d, s) :: as)) = dot c (ev ρ ((n, s') :: cs)) := by
        intro s' hx
        refine ⟨by simp only [dims, ev, evs, List.map_cons] at *; rw [ih.1], fun c hc => ?_⟩
        cases c with
        | nil => exact hc.elim
        | cons x c =>
          have h1 := hx x hc.1.1 hc.1.2
          have h2 := ih.2 c hc.2
          refine ⟨⟨h1.1, h2.1⟩, ?_⟩
          show (if evalP ρ d = 1 then 0 else x) * evalP ρ s + dot (under (dims (ev ρ as)) c) (ev ρ as) =
            x * evalP ρ s' + dot c (ev ρ cs)
          rw [h1.2, h2.2]
      split at h
      · next hdn =>
        cases h
        refine go s (fun x h0 hx => ?_)
        rw [← same_eval ρ hdn] at hx
        split
        · next h1 => rw [h1] at hx; have : x = 0 := by omega
                     subst this; exact ⟨⟨by omega, by omega⟩, rfl⟩
        · exact ⟨⟨h0, hx⟩, rfl⟩
      · split at h
        · next h1 =>
          cases h
          refine go [] (fun x _ _ => ?_)
          rw [ite_eq_left (isOne_eval ρ h1), isOne_eval ρ h1]
          exact ⟨by decide, by simp [evalP]⟩
        · cases h
    · cases h
  | [], _, _ :: _, h, _ => by cases h
  | _ :: _, _, [], h, _ => by cases h

theorem lead_ok (as : Axes) : ∀ (ls : List Poly) (c : List Int), Valid (evs ρ ls ++ dims (ev ρ as)) c →
    Valid (dims (ev ρ as)) (c.drop ls.length) ∧
      dot c (ev ρ (ls.map (fun d => (d, [])) ++ as)) = dot (c.drop ls.length) (ev ρ as)
  | [], c, h => ⟨h, rfl⟩
  | l :: ls, x :: c, h => by
    have ih := lead_ok as ls c h.2
    refine ⟨ih.1, ?_⟩
    show x * evalP ρ [] + dot c (ev ρ (ls.map (fun d => (d, [])) ++ as)) = _
    rw [ih.2]; simp [evalP]
  | _ :: _, [], h => h.elim

/-! ### The chain -/

def Op.at : Op Poly → Op Int
  | .identity => .identity
  | .transpose p => .transpose p
  | .reshape ds => .reshape (evs ρ ds)
  | .expand ds => .expand (evs ρ ds)
  | .slice a first last step => .slice a first last step

/-- `st` is the map of `T`. -/
structure Is (st : State) (T : Tens) : Prop where
  shape : dims (ev ρ st.axes) = T.shape
  pos : Pos T.shape
  read : ∀ c, Valid T.shape c → T.read c = through st.copies (evalP ρ st.off + dot c (ev ρ st.axes))

theorem getD_map {α β : Type} (f : α → β) (x : α) : ∀ (l : List α) (j : Nat), (l.map f).getD j (f x) = f (l.getD j x)
  | [], _ => rfl
  | _ :: _, 0 => rfl
  | _ :: l, j + 1 => getD_map f x l j

theorem ev_getD (as : Axes) (j : Nat) : (evalP ρ (as.getD j ([], [])).1, evalP ρ (as.getD j ([], [])).2) =
    (ev ρ as).getD j (0, 0) :=
  (getD_map (fun a : Poly × Poly => (evalP ρ a.1, evalP ρ a.2)) ([], []) as j).symm

theorem ev_permute (as : Axes) (p : List Nat) :
    ev ρ (p.map (fun j => as.getD j ([], []))) = p.map (fun j => (ev ρ as).getD j (0, 0)) := by
  simp only [← ev_getD]; simp [ev, Function.comp]

theorem dims_getD (as : IAxes) (j : Nat) : (dims as).getD j 0 = (as.getD j (0, 0)).1 :=
  getD_map Prod.fst (0, 0) as j

theorem copy_ok {most : Int} {st st' : State} {ds : List Poly} {T T' : Tens} (hi : Is ρ st T)
    (h : copy most st ds = some st') (hr : run (.reshape (evs ρ ds)) T = some T') : Is ρ st' T' := by
  simp only [run] at hr
  split at hr
  · next hc =>
    cases hr
    unfold copy at h
    split at h
    · next as o ns h1 h2 h3 =>
      split at h
      · cases h
        have hp := allPos_iff hc.1
        refine ⟨dims_contig ρ ds, hp, fun c hv => ?_⟩
        have hb := ravel_bounds hv
        rw [hc.2] at hb
        have hu := unravel_valid hi.pos hb.1 hb.2
        simp only
        rw [hi.read _ hu.1]
        simp only [through, dot_contig, evalP, Int.zero_add, flatBy_eq, asInt_eval ρ h2]
        rw [← hi.shape, intAxes_eval ρ h1]; rfl
      · cases h
    · cases h
  · cases hr

theorem step_ok {most : Int} {st st' : State} {op : Op Poly} {T T' : Tens} (hi : Is ρ st T)
    (h : step most st op = some st') (hr : run (op.at ρ) T = some T') : Is ρ st' T' := by
  cases op with
  | identity => cases h; cases hr; exact hi
  | transpose p =>
    simp only [step] at h
    simp only [Op.at, run] at hr
    split at h
    · next hp =>
      cases h
      split at hr
      · cases hr
        have hlen : (ev ρ st.axes).length = T.shape.length := by rw [← hi.shape]; simp [dims]
        have hp' : isPerm p (ev ρ st.axes).length = true := by simpa [ev] using hp
        have hs : dims (p.map (fun j => (ev ρ st.axes).getD j (0, 0))) = p.map (fun j => T.shape.getD j 0) := by
          rw [← hi.shape]; simp only [dims_getD]; simp [dims, Function.comp]
        refine ⟨by simp only [ev_permute, hs], ?_, fun c hv => ?_⟩
        · intro d hd
          simp only [List.mem_map] at hd
          obtain ⟨j, hj, rfl⟩ := hd
          have hj' := (isPerm_perm hp').mem_iff.1 hj
          rw [List.mem_range, hlen] at hj'
          have : ∀ (l : List Int) (j : Nat), j < l.length → l.getD j 0 ∈ l := by
            intro l
            induction l with
            | nil => intro j h; simp at h
            | cons a l ih =>
              intro j h
              cases j with
              | zero => exact List.mem_cons_self
              | succ j => exact List.mem_cons_of_mem _ (ih j (by simpa using h))
          exact hi.pos _ (this _ _ hj')
        · simp only at hv ⊢
          rw [← hs] at hv
          have ht := transpose_ok hp' hv
          rw [hlen, hi.shape] at ht
          rw [hi.read _ ht.1, ev_permute, ht.2]
      · cases hr
    · cases h
  | reshape ds =>
    simp only [step] at h
    split at h
    · next as ha =>
      cases h
      simp only [Op.at, run] at hr
      split at hr
      · next hc =>
        cases hr
        have hp := allPos_iff hc.1
        have hk := reshapeAxes_alike ρ ha (by rw [hi.shape]; exact hi.pos) hp
        refine ⟨hk.1, hp, fun c hv => ?_⟩
        have hb := ravel_bounds hv
        have hb' := hb.2
        rw [hc.2] at hb'
        have hu := unravel_valid hi.pos hb.1 hb'
        simp only at hv ⊢
        have hd := dot_eq_flat (as := ev ρ as) (c := c) (by rw [hk.1]; exact hv)
        rw [hk.1, hk.2.2 _ hb.1 hb.2] at hd
        rw [hi.read _ hu.1, hd]
        unfold flat; rw [hi.shape]
      · cases hr
    · exact copy_ok ρ hi h hr
  | expand ds =>
    simp only [step] at h
    simp only [Op.at, run] at hr
    split at h
    · next hl =>
      split at h
      · next as ha =>
        cases h
        split at hr
        · next hc =>
          cases hr
          have hlen : st.axes.length = T.shape.length := by rw [← hi.shape]; simp [dims, ev]
          have hk := stretchAxes_ok ρ ha (by rw [hi.shape]; exact hi.pos)
          have hsplit : evs ρ (ds.take (ds.length - st.axes.length)) ++ dims (ev ρ as) = evs ρ ds := by
            rw [hk.1]; simp only [evs, ← List.map_append, List.take_append_drop]
          have hlead : (ds.take (ds.length - st.axes.length)).length = (evs ρ ds).length - T.shape.length := by
            rw [List.length_take, ← hlen]; simp only [evs, List.length_map]; omega
          refine ⟨?_, allPos_iff hc.1, fun c hv => ?_⟩
          · simp only; rw [← hsplit]
            simp only [dims, ev, evs, List.map_append, List.map_map]; rfl
          · simp only at hv ⊢
            rw [← hsplit] at hv
            have h1 := lead_ok ρ as _ c hv
            rw [hk.1] at h1
            have h2 := hk.2 _ h1.1
            rw [hlead] at h1 h2
            rw [hi.shape] at h2
            rw [hi.read _ h2.1, h2.2, h1.2]
        · cases hr
      · cases h
    · cases h
  | slice a first last k =>
    simp only [step] at h
    simp only [Op.at, run] at hr
    split at h
    · next as o ha =>
      cases h
      split at hr
      · next d hd =>
        split at hr
        · next hh =>
          split at hr
          · next s n hs =>
            cases hr
            have hk := sliceAxes_ok ρ ha (by rw [hi.shape]; exact hi.pos) (by rw [hi.shape]; exact hd) hh hs
            rw [hi.shape] at hk
            refine ⟨hk.1, by rw [← hk.1]; exact hk.2.1, fun c hv => ?_⟩
            simp only at hv ⊢
            rw [← hk.1] at hv
            have := hk.2.2 c hv
            rw [hi.read _ this.1, this.2, add_correct, Int.add_assoc]
          · cases hr
        · cases hr
      · cases hr
    · cases h

theorem steps_ok {most : Int} : ∀ {ops : List (Op Poly)} {st st' : State} {T T' : Tens}, Is ρ st T →
    steps most ops st = some st' → runAll (ops.map (Op.at ρ)) T = some T' → Is ρ st' T'
  | [], _, _, _, _, hi, h, hr => by cases h; cases hr; exact hi
  | op :: ops, st, st', T, T', hi, h, hr => by
    simp only [steps] at h
    simp only [List.map_cons, runAll] at hr
    split at h
    · next st1 h1 =>
      split at hr
      · next T1 h2 => exact steps_ok (step_ok ρ hi h1 h2) h hr
      · cases hr
    · cases h

/-! ### The operator it equals -/

theorem sameMap_ok : ∀ {as bs : Axes}, sameMap as bs = true → dims (ev ρ as) = dims (ev ρ bs) ∧
    ∀ c, Valid (dims (ev ρ as)) c → dot c (ev ρ as) = dot c (ev ρ bs)
  | [], [], _ => ⟨rfl, fun _ _ => rfl⟩
  | (d, s) :: as, (e, t) :: bs, h => by
    simp only [sameMap, Bool.and_eq_true, Bool.or_eq_true] at h
    have ih := sameMap_ok h.2
    refine ⟨by simp only [dims, ev, List.map_cons] at *; rw [same_eval ρ h.1.1, ih.1], fun c hc => ?_⟩
    cases c with
    | nil => exact hc.elim
    | cons x c =>
      show x * evalP ρ s + dot c (ev ρ as) = x * evalP ρ t + dot c (ev ρ bs)
      rw [ih.2 c hc.2]
      rcases h.1.2 with h1 | h1
      · have hx : 0 ≤ x ∧ x < evalP ρ d := hc.1
        rw [isOne_eval ρ h1] at hx
        have : x = 0 := by omega
        subst this; simp
      · rw [same_eval ρ h1]
  | [], _ :: _, h => by cases h
  | _ :: _, [], h => by cases h

theorem agreeTo_ok {copies : List (IAxes × Int)} {o : Int} {as bs : IAxes} : ∀ (n : Nat) (k : Int),
    agreeTo copies o as bs n k = true → ∀ j, k ≤ j → j < k + n → through copies (o + flatBy as j) = flatBy bs j
  | 0, k, _, j, h1, h2 => by simp at h2; omega
  | n + 1, k, h, j, h1, h2 => by
    unfold agreeTo at h
    split at h
    · next he =>
      by_cases hj : j = k
      · subst hj; exact he
      · exact agreeTo_ok n (k + 1) h j (by omega) (by omega)
    · cases h

theorem agrees_ok {most : Int} {st : State} {cand : Axes} {T : Tens} (hi : Is ρ st T)
    (h : agrees most st cand = true) :
    dims (ev ρ cand) = T.shape ∧ ∀ c, Valid T.shape c → T.read c = dot c (ev ρ cand) := by
  unfold agrees at h
  split at h
  · next hc =>
    simp only [Bool.and_eq_true] at h
    have hm := sameMap_ok ρ h.2
    rw [hi.shape] at hm
    refine ⟨hm.1.symm, fun c hv => ?_⟩
    rw [hi.read c hv, hc, same_eval ρ h.1, hm.2 c hv]; simp [through, evalP]
  · split at h
    · next as o bs h1 h2 h3 =>
      simp only [Bool.and_eq_true, beq_iff_eq] at h
      have ha := intAxes_eval ρ h1
      have hb := intAxes_eval ρ h3
      have hd : dims bs = T.shape := by rw [← hi.shape, ha]; exact h.1.1.symm
      refine ⟨by rw [hb, hd], fun c hv => ?_⟩
      have hr := ravel_bounds hv
      have hn : (withCount as).2 = prod T.shape := by rw [withCount_snd, ← ha, hi.shape]
      have := agreeTo_ok _ 0 h.2 (ravel T.shape c) hr.1 (by rw [hn]; omega)
      rw [flatBy_eq, flatBy_eq] at this
      rw [hi.read c hv, asInt_eval ρ h2, ha, hb, dot_eq_flat (by rw [← ha, hi.shape]; exact hv),
        dot_eq_flat (by rw [hd]; exact hv), hd, ← this, ← ha, hi.shape]
    · cases h

theorem start_is {inp : List Poly} (h : Pos (evs ρ inp)) :
    Is ρ { copies := [], axes := contig inp, off := [] } (start (evs ρ inp)) :=
  ⟨dims_contig ρ inp, h, fun c _ => by simp [start, through, evalP, dot_contig]⟩

/-- `T` is what this operator makes of an input of shape `inp`. -/
def Equals (inp out : List Int) (T : Tens) : Outcome → Prop
  | .identity => Same T (start inp)
  | .reshape => ∃ T', run (.reshape out) (start inp) = some T' ∧ Same T T'
  | .transpose p => ∃ T', run (.transpose p) (start inp) = some T' ∧ Same T T'
  | .irreducible => True

/-- **The shape of the chain, and one operator that gives the same tensor.** For all sizes `ρ` (none has to be
positive but those of the axes of the input) and for a chain that runs. -/
theorem fold_correct {most : Int} {inp out : List Poly} {ops : List (Op Poly)} {r : Outcome} {T : Tens}
    (hin : Pos (evs ρ inp)) (h : fold most inp ops = some (out, r))
    (hr : runAll (ops.map (Op.at ρ)) (start (evs ρ inp)) = some T) :
    T.shape = evs ρ out ∧ Equals (evs ρ inp) (evs ρ out) T r := by
  unfold fold at h
  split at h
  · next st hs =>
    simp only [Option.some.injEq, Prod.mk.injEq] at h
    have hi := steps_ok ρ (start_is ρ hin) hs hr
    have hout : T.shape = evs ρ out := by rw [← hi.shape, dims_ev, h.1]
    refine ⟨hout, ?_⟩
    rw [← h.2]
    unfold classify
    simp only [h.1]
    split
    · next hcount =>
      have hprod : prod (evs ρ out) = prod (evs ρ inp) := by
        have := same_eval ρ hcount; rw [count_eval, count_eval] at this; exact this.symm
      split
      · next hc =>
        simp only [Bool.and_eq_true] at hc
        have ha := agrees_ok ρ hi hc.2
        refine ⟨by rw [← ha.1, dims_contig]; rfl, fun c hv => ?_⟩
        rw [ha.2 c hv, dot_contig]; rfl
      · split
        · next hc =>
          have ha := agrees_ok ρ hi hc
          have hpos : allPos (evs ρ out) = true := by
            have : ∀ {ds : List Int}, Pos ds → allPos ds = true := by
              intro ds
              induction ds with
              | nil => intro _; rfl
              | cons d ds ih =>
                intro hp
                have hp := List.forall_mem_cons.1 hp
                simp [allPos, hp.1, ih hp.2]
            exact this (by rw [← hout]; exact hi.pos)
          refine ⟨⟨evs ρ out, _⟩, by simp only [run, start]; exact ite_eq_left ⟨hpos, hprod⟩, hout, fun c hv => ?_⟩
          have hb := ravel_bounds hv
          rw [ha.2 c hv, dot_contig]
          simp only [start]
          rw [hout, hprod] at hb
          rw [(unravel_valid hin hb.1 hb.2).2]
        · split
          · split
            · next p _ =>
              split
              · next hc =>
                simp only [Bool.and_eq_true] at hc
                have ha := agrees_ok ρ hi hc.2
                have hlen : (evs ρ inp).length = inp.length := by simp [evs]
                have hal : (ev ρ (contig inp)).length = inp.length := by
                  have := congrArg List.length (dims_contig ρ inp); simpa [dims, evs] using this
                unfold permuted at ha
                rw [ev_permute] at ha
                refine ⟨_, by simp only [run, start, hlen]; rw [ite_eq_left hc.1], ?_, fun c hv => ?_⟩
                · rw [← ha.1, ← dims_contig ρ inp]; simp only [dims_getD]; simp [dims, Function.comp]
                · have ht := transpose_ok (p := p) (as := ev ρ (contig inp)) (by rw [hal]; exact hc.1)
                    (by rw [ha.1]; exact hv)
                  rw [ha.2 c hv, ← ht.2, hal, dot_contig]
              · trivial
            · trivial
          · trivial
    · trivial
  · cases h

end Sizes

end Nfcxx.Arith.View
