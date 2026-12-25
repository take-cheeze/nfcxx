/-!
Which values of two graphs are the same because they are computed the same way, whatever the operators do.

A graph is a list of steps, and each step gives one value: it applies an operator to earlier values, or copies one. An
operator is only a number. Equal numbers stand for the same function; who writes a graph down puts everything the
function depends on into the choice of the number.

Someone gives every value of both graphs a class, and every class an operator and the classes of its arguments. `check`
looks whether each value is what its class says. Then two values of one class are equal, for every meaning of the
operators: `same_value`. How the classes were found does not matter. This covers merging equal nodes, removing unused
ones and copies, reordering and renaming.
-/

namespace Nfcxx.Arith.Graph

inductive Step where
  | copy (a : Nat)
  | apply (op : Nat) (args : List Nat)

/-! ### What a graph computes -/

section
variable {V : Type}

/-- The values at some positions; `none` when one of them is not there yet. -/
def fetch (vs : List V) : List Nat → Option (List V)
  | [] => some []
  | a :: as => match vs[a]?, fetch vs as with
    | some x, some xs => some (x :: xs)
    | _, _ => none

def value (f : Nat → List V → V) (vs : List V) : Step → Option V
  | .copy a => vs[a]?
  | .apply op args => match fetch vs args with
    | some xs => some (f op xs)
    | none => none

/-- All values of a graph, after those in `vs`. `f` is the meaning of the operators. -/
def run (f : Nat → List V → V) : List Step → List V → Option (List V)
  | [], vs => some vs
  | s :: ss, vs => match value f vs s with
    | some v => run f ss (vs ++ [v])
    | none => none

end

/-! ### The check -/

/-- The arguments `as` have the classes `ts`; `m` holds the classes of the values so far. -/
def classes (m : Array Nat) : List Nat → List Nat → Bool
  | [], [] => true
  | a :: as, t :: ts => match m[a]? with
    | some x => if x = t then classes m as ts else false
    | none => false
  | _, _ => false

def fits (table : Array (Nat × List Nat)) (m : Array Nat) (t : Nat) : Step → Bool
  | .copy a => match m[a]? with
    | some x => if x = t then true else false
    | none => false
  | .apply op args => match table[t]? with
    | some (op', ts) => if op = op' then classes m args ts else false
    | none => false

/-- Every value is what its class says. -/
def check (table : Array (Nat × List Nat)) : List (Step × Nat) → Array Nat → Bool
  | [], _ => true
  | (s, t) :: g, m => if fits table m t s then check table g (m.push t) else false

/-- Both graphs, for the same table. -/
def checkBoth (table : Array (Nat × List Nat)) (a b : List (Step × Nat)) : Bool :=
  if check table a #[] then check table b #[] else false

/-! ### Proofs -/

/-- The same on lists. -/
def Fits (table : Array (Nat × List Nat)) (m : List Nat) (t : Nat) : Step → Prop
  | .copy a => m[a]? = some t
  | .apply op args => ∃ ts, table[t]? = some (op, ts) ∧ args.map (fun a => m[a]?) = ts.map some

theorem classes_iff (m : Array Nat) : ∀ as ts, classes m as ts = true →
    as.map (fun a => m.toList[a]?) = ts.map some := by
  intro as
  induction as with
  | nil => intro ts h; cases ts with
    | nil => rfl
    | cons t ts => simp [classes] at h
  | cons a as ih =>
    intro ts h
    cases ts with
    | nil => simp [classes] at h
    | cons t ts =>
      simp only [classes] at h
      split at h
      · rename_i x hx
        split at h
        · rename_i e
          subst e
          simp only [List.map_cons, ih ts h, List.cons.injEq, and_true]
          rw [← hx, Array.getElem?_eq_getElem?_toList]
        · cases h
      · cases h

theorem fits_sound (table : Array (Nat × List Nat)) (m : Array Nat) (t : Nat) (s : Step)
    (h : fits table m t s = true) : Fits table m.toList t s := by
  cases s with
  | copy a =>
    simp only [fits] at h
    split at h
    · rename_i x hx
      split at h
      · rename_i e
        subst e
        show m.toList[a]? = _
        rw [← hx, Array.getElem?_eq_getElem?_toList]
      · cases h
    · cases h
  | apply op args =>
    simp only [fits] at h
    split at h
    · rename_i op' ts hx
      split at h
      · rename_i e
        subst e
        exact ⟨ts, hx, classes_iff m args ts h⟩
      · cases h
    · cases h

theorem check_sound (table : Array (Nat × List Nat)) : ∀ (g : List (Step × Nat)) (m : Array Nat),
    check table g m = true → ∀ k s t, g[k]? = some (s, t) →
      Fits table (m.toList ++ (g.take k).map Prod.snd) t s := by
  intro g
  induction g with
  | nil => intro m _ k s t h; simp at h
  | cons p g ih =>
    intro m h k s t hk
    obtain ⟨s', t'⟩ := p
    simp only [check] at h
    split at h
    · rename_i hf
      cases k with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq, Prod.mk.injEq] at hk
        obtain ⟨rfl, rfl⟩ := hk
        simpa using fits_sound table m _ _ hf
      | succ k =>
        have := ih _ h k s t (by simpa using hk)
        simpa [Array.push_toList, List.append_assoc] using this
    · cases h

section
variable {V : Type}

theorem fetch_some (vs : List V) : ∀ as, (∀ a ∈ as, a < vs.length) → ∃ xs, fetch vs as = some xs := by
  intro as
  induction as with
  | nil => intro _; exact ⟨[], rfl⟩
  | cons a as ih =>
    intro h
    obtain ⟨xs, hxs⟩ := ih (fun b hb => h b (List.mem_cons_of_mem _ hb))
    have ha : a < vs.length := h a (List.mem_cons_self _ _)
    exact ⟨vs[a] :: xs, by simp only [fetch, hxs, List.getElem?_eq_getElem ha]⟩

/-- `ws` holds the value of every step, computed from the values before it. -/
def Computes (f : Nat → List V → V) (g : List Step) (ws : List V) : Prop :=
  ws.length = g.length ∧ ∀ k s, g[k]? = some s → value f (ws.take k) s = ws[k]?

theorem run_computes (f : Nat → List V → V) : ∀ (g : List Step) (vs ws : List V), run f g vs = some ws →
    (∃ us, ws = vs ++ us ∧ us.length = g.length) ∧
      ∀ k s, g[k]? = some s → value f (ws.take (vs.length + k)) s = ws[vs.length + k]? := by
  intro g
  induction g with
  | nil =>
    intro vs ws h
    simp only [run, Option.some.injEq] at h
    subst h
    exact ⟨⟨[], by simp, rfl⟩, by intro k s hk; simp at hk⟩
  | cons s g ih =>
    intro vs ws h
    simp only [run] at h
    split at h
    · rename_i v hv
      obtain ⟨⟨us, rfl, hl⟩, hs⟩ := ih _ _ h
      refine ⟨⟨v :: us, by simp, by simp [hl]⟩, ?_⟩
      intro k s' hk
      cases k with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hk
        subst hk
        simp [List.take_append_of_le_length, hv, List.getElem_append_right]
      | succ k =>
        have := hs k s' (by simpa using hk)
        simpa [Nat.add_assoc, Nat.add_comm 1 k] using this
    · cases h

theorem lt_of_getElem? {α : Type} {l : List α} {i : Nat} {x : α} (h : l[i]? = some x) : i < l.length := by
  rcases Nat.lt_or_ge i l.length with h' | h'
  · exact h'
  · rw [List.getElem?_eq_none h'] at h; cases h

theorem mem_of_map_eq {m : List Nat} : ∀ {as ts : List Nat}, as.map (fun a => m[a]?) = ts.map some →
    ∀ a ∈ as, a < m.length := by
  intro as
  induction as with
  | nil => intro ts _ a ha; cases ha
  | cons b as ih =>
    intro ts h a ha
    cases ts with
    | nil => simp at h
    | cons t ts =>
      simp only [List.map_cons, List.cons.injEq] at h
      cases ha with
      | head => exact lt_of_getElem? h.1
      | tail _ ha => exact ih h.2 a ha

/-- A graph that passes has a value for every step. -/
theorem run_some (f : Nat → List V → V) (table : Array (Nat × List Nat)) : ∀ (g : List (Step × Nat)) (m : Array Nat)
    (vs : List V), m.toList.length = vs.length → check table g m = true →
      ∃ ws, run f (g.map Prod.fst) vs = some ws := by
  intro g
  induction g with
  | nil => intro m vs _ _; exact ⟨vs, rfl⟩
  | cons p g ih =>
    intro m vs hl h
    obtain ⟨s, t⟩ := p
    simp only [check] at h
    split at h
    · rename_i hf
      have hv : ∃ v, value f vs s = some v := by
        have := fits_sound table m t s hf
        cases s with
        | copy a =>
          have ha := lt_of_getElem? this
          rw [hl] at ha
          exact ⟨vs[a], List.getElem?_eq_getElem ha⟩
        | apply op args =>
          obtain ⟨ts, _, e⟩ := this
          obtain ⟨xs, hxs⟩ := fetch_some vs args (fun a ha => hl ▸ mem_of_map_eq e a ha)
          exact ⟨f op xs, by simp only [value, hxs]⟩
      obtain ⟨v, hv⟩ := hv
      obtain ⟨ws, hw⟩ := ih (m.push t) (vs ++ [v]) (by simp [Array.push_toList, hl]) h
      exact ⟨ws, by simp only [List.map_cons, run, hv, hw]⟩
    · cases h

theorem fetch_eq {vs ws : List V} {m n : List Nat} (hv : ∀ a b t : Nat, m[a]? = some t → n[b]? = some t → vs[a]? = ws[b]?) :
    ∀ {as bs ts : List Nat}, as.map (fun a => m[a]?) = ts.map some → bs.map (fun b => n[b]?) = ts.map some →
      fetch vs as = fetch ws bs := by
  intro as
  induction as with
  | nil =>
    intro bs ts ha hb
    cases ts with
    | cons => simp at ha
    | nil => cases bs with
      | nil => rfl
      | cons => simp at hb
  | cons a as ih =>
    intro bs ts ha hb
    cases ts with
    | nil => simp at ha
    | cons t ts => cases bs with
      | nil => simp at hb
      | cons b bs =>
        simp only [List.map_cons, List.cons.injEq] at ha hb
        simp only [fetch, hv a b t ha.1 hb.1, ih ha.2 hb.2]

theorem take_get {α : Type} {l : List α} {k a : Nat} {x : α} (h : (l.take k)[a]? = some x) : a < k ∧ l[a]? = some x := by
  have h1 := lt_of_getElem? h
  rw [List.length_take] at h1
  have h2 : a < k := by omega
  exact ⟨h2, by rwa [List.getElem?_take_of_lt h2] at h⟩

/-- Two values of one class are equal, in both graphs, for every meaning of the operators. Both graphs have a value for
every step. -/
theorem same_value (table : Array (Nat × List Nat)) (a b : List (Step × Nat)) (h : checkBoth table a b = true)
    (f : Nat → List V → V) : ∃ vs ws, run f (a.map Prod.fst) [] = some vs ∧ run f (b.map Prod.fst) [] = some ws ∧
      ∀ i j t : Nat, (a.map Prod.snd)[i]? = some t → (b.map Prod.snd)[j]? = some t →
        ∃ x, vs[i]? = some x ∧ ws[j]? = some x := by
  simp only [checkBoth] at h
  split at h
  case isFalse => cases h
  rename_i ha
  obtain ⟨vs, hvs⟩ := run_some f table a #[] [] rfl ha
  obtain ⟨ws, hws⟩ := run_some f table b #[] [] rfl h
  refine ⟨vs, ws, hvs, hws, ?_⟩
  obtain ⟨⟨us, hu, hul⟩, hva⟩ := run_computes f _ _ _ hvs
  obtain ⟨⟨us', hu', hul'⟩, hwb⟩ := run_computes f _ _ _ hws
  simp only [List.nil_append] at hu hu'
  subst hu; subst hu'
  simp only [List.length_nil, Nat.zero_add, List.length_map] at hva hwb hul hul'
  have key : ∀ n i j t : Nat, i + j < n → (a.map Prod.snd)[i]? = some t → (b.map Prod.snd)[j]? = some t →
      vs[i]? = ws[j]? := by
    intro n
    induction n with
    | zero => intro i j t hn; omega
    | succ n ih =>
      intro i j t hn hi hj
      rw [List.getElem?_map] at hi hj
      cases hai : a[i]? with
      | none => rw [hai] at hi; cases hi
      | some p => cases hbj : b[j]? with
        | none => rw [hbj] at hj; cases hj
        | some q =>
          obtain ⟨s, t1⟩ := p
          obtain ⟨s', t2⟩ := q
          rw [hai] at hi; rw [hbj] at hj
          simp only [Option.map_some', Option.some.injEq] at hi hj
          subst hi; subst hj
          have fa := check_sound table a #[] ha i s _ hai
          have fb := check_sound table b #[] h j s' _ hbj
          simp only [List.nil_append, List.map_take] at fa fb
          have va := hva i s (by rw [List.getElem?_map, hai]; rfl)
          have vb := hwb j s' (by rw [List.getElem?_map, hbj]; rfl)
          cases s with
          | copy c =>
            have ⟨hc, e⟩ := take_get fa
            simp only [value, List.getElem?_take_of_lt hc] at va
            rw [← va]
            exact ih c j _ (by omega) e (by rw [List.getElem?_map, hbj]; rfl)
          | apply op as => cases s' with
            | copy c =>
              have ⟨hc, e⟩ := take_get fb
              simp only [value, List.getElem?_take_of_lt hc] at vb
              rw [← vb]
              exact ih i c _ (by omega) (by rw [List.getElem?_map, hai]; rfl) e
            | apply op' bs =>
              obtain ⟨ts, e1, m1⟩ := fa
              obtain ⟨ts', e2, m2⟩ := fb
              rw [e1] at e2
              simp only [Option.some.injEq, Prod.mk.injEq] at e2
              obtain ⟨rfl, rfl⟩ := e2
              rw [← va, ← vb]
              simp only [value]
              rw [fetch_eq (vs := vs.take i) (ws := ws.take j) _ m1 m2]
              intro x y u hx hy
              have ⟨hx1, hx2⟩ := take_get hx
              have ⟨hy1, hy2⟩ := take_get hy
              rw [List.getElem?_take_of_lt hx1, List.getElem?_take_of_lt hy1]
              exact ih x y u (by omega) hx2 hy2
  intro i j t hi hj
  have e := key _ i j t (Nat.lt_succ_self _) hi hj
  have hl := lt_of_getElem? hi
  rw [List.length_map, ← hul] at hl
  exact ⟨vs[i], List.getElem?_eq_getElem hl, by rw [← e]; exact List.getElem?_eq_getElem hl⟩

end

end Nfcxx.Arith.Graph
