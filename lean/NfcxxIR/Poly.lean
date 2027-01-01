/-!
# A verified validator for reordered instances (docs/notes/uop-validate.md)

PolCert (arXiv 2612.08368) checks each transformation of a polyhedral program by aligning the
instances of the optimized program with the source's one to one, and checking that every
dependence keeps its order (its Proposition 1). This file is that criterion, with its proof, for
finite programs: a program is a list of instances, each with the locations it writes and reads,
executed in order.

`valid src tgt` holds when `tgt` is a reordering of `src` (the same instances, each once) that
keeps the order of every two instances that conflict (one writes a location the other reads or
writes). `valid_sound` says that then `tgt` ends in the same state as `src`, from any state, for
any meaning of the instances that writes only its write locations and computes them only from
its read locations.

`scripts/uopgen/validate.rb --trace` writes the instances of a uopgen program and of the scalar
reference program; `nfcxx_ir poly FILE` runs `valid` on them. What this proof covers is the step
from the traces to the final state; reading the traces out of the C programs is the Ruby side's,
and is not proved.
-/

namespace Nfcxx.Poly

/-- One instance: an identity, and the locations it writes and reads. -/
structure Inst where
  id : Nat
  writes : List Nat
  reads : List Nat
  deriving DecidableEq, Repr, Inhabited

/-- Membership as a Boolean, with its own lemma (so as not to depend on the names of core's). -/
def memb (l : Nat) : List Nat → Bool
  | [] => false
  | x :: xs => x == l || memb l xs

theorem memb_iff (l : Nat) (xs : List Nat) : memb l xs = true ↔ l ∈ xs := by
  induction xs with
  | nil => simp [memb]
  | cons x xs ih =>
    simp only [memb, Bool.or_eq_true, beq_iff_eq, ih, List.mem_cons]
    constructor
    · intro h; cases h with
      | inl h => exact Or.inl h.symm
      | inr h => exact Or.inr h
    · intro h; cases h with
      | inl h => exact Or.inl h.symm
      | inr h => exact Or.inr h

/-- No location of `a` is in `b`. -/
def disj (a b : List Nat) : Bool := a.all (fun l => !memb l b)

theorem disj_mem {a b : List Nat} (h : disj a b = true) {l : Nat} (ha : l ∈ a) : l ∉ b := by
  intro hb
  have := (List.all_eq_true.mp h) l ha
  simp [(memb_iff l b).mpr hb] at this

/-- `a` and `b` can run in either order: neither writes what the other reads or writes. -/
def indep (a b : Inst) : Bool :=
  disj a.writes b.writes && disj a.writes b.reads && disj b.writes a.reads

/-- The first occurrence of `x` in a list: the instances before it and after it. -/
def split? (x : Inst) : List Inst → Option (List Inst × List Inst)
  | [] => none
  | y :: ys => if y = x then some ([], ys) else (split? x ys).map (fun pq => (y :: pq.1, pq.2))

theorem split?_spec (x : Inst) : ∀ (l p q : List Inst), split? x l = some (p, q) → l = p ++ x :: q
  | [], p, q, h => by simp [split?] at h
  | y :: ys, p, q, h => by
    unfold split? at h
    by_cases hy : y = x
    · simp only [hy, ite_true, Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨hp, hq⟩ := h
      subst hp; subst hq; subst hy; simp
    · simp only [hy, ite_false] at h
      cases hs : split? x ys with
      | none => rw [hs] at h; simp at h
      | some pq =>
        rw [hs] at h
        simp only [Option.map_some, Option.some.injEq, Prod.mk.injEq] at h
        obtain ⟨hp, hq⟩ := h
        subst hp; subst hq
        have := split?_spec x ys pq.1 pq.2 hs
        simp [this]

/-- The validator: `tgt` takes the instances of `src` in its own order. Its first instance must
be independent of every instance `src` runs before it; then the rest, recursively. -/
def valid : List Inst → List Inst → Bool
  | src, [] => src.isEmpty
  | src, x :: rest =>
    match split? x src with
    | none => false
    | some (p, q) => p.all (fun y => indep y x) && valid (p ++ q) rest

/-! ## Semantics -/

/-- A meaning for the instances, over any values: a state is a value per location. `frame`: an
instance changes only its write locations. `local_`: what it writes depends only on its read
locations. -/
structure Sem (V : Type) where
  run : Inst → (Nat → V) → (Nat → V)
  frame : ∀ i σ l, l ∉ i.writes → run i σ l = σ l
  local_ : ∀ i σ σ', (∀ l ∈ i.reads, σ l = σ' l) → ∀ l ∈ i.writes, run i σ l = run i σ' l

variable {V : Type} (S : Sem V)

/-- Running a list of instances in order. -/
def exec : List Inst → (Nat → V) → (Nat → V)
  | [], σ => σ
  | i :: is, σ => exec is (S.run i σ)

theorem exec_append (a b : List Inst) (σ : Nat → V) : exec S (a ++ b) σ = exec S b (exec S a σ) := by
  induction a generalizing σ with
  | nil => rfl
  | cons i is ih => exact ih (S.run i σ)

/-- Two independent instances commute. -/
theorem commute (a b : Inst) (h : indep a b = true) (σ : Nat → V) :
    S.run a (S.run b σ) = S.run b (S.run a σ) := by
  simp only [indep, Bool.and_eq_true] at h
  obtain ⟨⟨hww, hwr⟩, hrw⟩ := h
  funext l
  by_cases la : l ∈ a.writes
  · have lb : l ∉ b.writes := disj_mem hww la
    rw [S.frame b (S.run a σ) l lb]
    apply S.local_ a (S.run b σ) σ _ l la
    intro r hr
    exact S.frame b σ r (fun hb => disj_mem hrw hb hr)
  · by_cases lb : l ∈ b.writes
    · rw [S.frame a (S.run b σ) l la]
      apply S.local_ b σ (S.run a σ) _ l lb
      intro r hr
      exact (S.frame a σ r (fun h => disj_mem hwr h hr)).symm
    · rw [S.frame a _ l la, S.frame b _ l lb, S.frame b _ l lb, S.frame a _ l la]

/-- An instance independent of every instance of a list can run before the list. -/
theorem hoist (x : Inst) (p : List Inst) (h : p.all (fun y => indep y x) = true) (σ : Nat → V) :
    S.run x (exec S p σ) = exec S p (S.run x σ) := by
  induction p generalizing σ with
  | nil => rfl
  | cons y ys ih =>
    simp only [List.all_cons, Bool.and_eq_true] at h
    show S.run x (exec S ys (S.run y σ)) = exec S ys (S.run y (S.run x σ))
    rw [ih h.2, commute S y x h.1]

/-- Soundness: a valid reordering ends in the source's state. -/
theorem valid_sound (src tgt : List Inst) (h : valid src tgt = true) (σ : Nat → V) :
    exec S tgt σ = exec S src σ := by
  induction tgt generalizing src σ with
  | nil =>
    simp only [valid, List.isEmpty_iff] at h
    subst h; rfl
  | cons x rest ih =>
    simp only [valid] at h
    cases hs : split? x src with
    | none => rw [hs] at h; simp at h
    | some pq =>
      rw [hs] at h
      simp only [Bool.and_eq_true] at h
      obtain ⟨hp, hv⟩ := h
      rw [split?_spec x src pq.1 pq.2 hs]
      show exec S rest (S.run x σ) = exec S (pq.1 ++ x :: pq.2) σ
      rw [ih (pq.1 ++ pq.2) hv, exec_append, exec_append]
      show exec S pq.2 (exec S pq.1 (S.run x σ)) = exec S pq.2 (S.run x (exec S pq.1 σ))
      rw [hoist S x pq.1 hp]

/-! ## Reading traces, and a reason when they fail -/

/-- Why `valid` fails, for the message (not proved: the verdict is `valid`'s). -/
def explain : List Inst → List Inst → Nat → String
  | [], [], _ => "valid"
  | src, [], _ => s!"{src.length} source instance(s) never run, the first {src.head!.id}"
  | src, x :: rest, k =>
    match split? x src with
    | none => s!"target instance {k} (id {x.id}) is not a source instance, or runs twice"
    | some (p, q) =>
      match p.find? (fun y => !indep y x) with
      | some y => s!"target instance {k} (id {x.id}) runs before source instance {y.id}, which it conflicts with"
      | none => explain (p ++ q) rest (k + 1)

private def nats (s : String) : Except String (List Nat) :=
  (s.splitOn " ").filter (· ≠ "") |>.mapM fun w =>
    match w.toNat? with
    | some n => .ok n
    | none => .error s!"not a number: {w}"

/-- One line "id write... | read...". -/
def parseInst (line : String) : Except String Inst := do
  match line.splitOn "|" with
  | [lhs, rhs] =>
    match ← nats lhs with
    | id :: ws => return { id, writes := ws, reads := ← nats rhs }
    | [] => .error s!"no id: {line}"
  | _ => .error s!"expected one '|': {line}"

/-- The trace file: "source N", N instances, "target M", M instances. -/
def parseTrace (text : String) : Except String (List Inst × List Inst) := do
  let lines := (text.splitOn "\n").filter (· ≠ "")
  let sect (ls : List String) (name : String) : Except String (List Inst × List String) := do
    match ls with
    | h :: t =>
      match h.splitOn " " with
      | [n, k] =>
        if n ≠ name then .error s!"expected {name}, got {h}" else
        match k.toNat? with
        | some k => return (← (t.take k).mapM parseInst, t.drop k)
        | none => .error s!"bad count: {h}"
      | _ => .error s!"expected '{name} N', got {h}"
    | [] => .error s!"missing {name}"
  let (src, rest) ← sect lines "source"
  let (tgt, _) ← sect rest "target"
  return (src, tgt)

end Nfcxx.Poly
