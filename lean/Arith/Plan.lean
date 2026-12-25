/-!
Where each tensor of a graph goes in one shared piece of memory.

A tensor has a size and a lifetime: the node that writes it (`first`) and the last one that reads it (`last`). One node
may write its output over an input it reads last, if the operator allows it; `donors` names those inputs, the preferred
one first. `plan` gives every tensor a place:

- `plan_apart`: tensors of different blocks whose lifetimes meet have no byte in common;
- `plan_handover`: tensors of one block follow each other. The next is written after the last read of the one before, or
  by the node that does it, and then only if that one is among its donors;
- `plan_member`: a tensor fits its block; `plan_covers`: every tensor is in just one block; `arena_bounds`: every block
  lies within the arena.

The placement is best fit, the largest block first. Nothing is claimed about how small the arena is.
-/

namespace Nfcxx.Arith

structure Tensor where
  id : Nat
  size : Int
  first : Int
  last : Int
  donors : List Nat

/-- Tensors that share one place, the newest first. -/
structure Group where
  size : Int
  first : Int
  last : Int
  members : List Tensor

structure Block where
  off : Int
  group : Group

def Block.stop (b : Block) : Int := b.off + b.group.size

/-! ### The function -/

/-- `acc` backwards, then `rest`. -/
def back {α : Type} : List α → List α → List α
  | [], rest => rest
  | a :: acc, rest => back acc (a :: rest)

/-- `t` may be written over the newest tensor of `g`, which is number `d`. -/
def mayTake (d : Nat) (t : Tensor) (g : Group) : Bool := match g.members with
  | h :: _ => decide (h.id = d) && decide (g.size = t.size) && decide (h.last = t.first) && decide (h.first < t.first)
  | [] => false

def later (a b : Int) : Int := if a < b then b else a

def extend (t : Tensor) (g : Group) : Group :=
  { size := g.size, first := if t.first < g.first then t.first else g.first, last := later g.last t.last,
    members := t :: g.members }

def takeFrom (d : Nat) (t : Tensor) : List Group → List Group → Option (List Group)
  | [], _ => none
  | g :: gs, acc => if mayTake d t g then some (back acc (extend t g :: gs)) else takeFrom d t gs (g :: acc)

/-- `t` in the place of one of its donors, or in one of its own. -/
def join (t : Tensor) (gs : List Group) : List Nat → List Group
  | [] => { size := t.size, first := t.first, last := t.last, members := [t] } :: gs
  | d :: ds => match takeFrom d t gs [] with
    | some gs' => gs'
    | none => join t gs ds

def groups : List Tensor → List Group → List Group
  | [], gs => gs
  | t :: ts, gs => groups ts (join t gs t.donors)

/-- Into a list with the largest first, before those of its size. -/
def insertSize (g : Group) : List Group → List Group → List Group
  | [], acc => back acc [g]
  | h :: hs, acc => if g.size < h.size then insertSize g hs (h :: acc) else back acc (g :: h :: hs)

def sortSize : List Group → List Group → List Group
  | [], acc => acc
  | g :: gs, acc => sortSize gs (insertSize g acc [])

/-- Their lifetimes do not meet. -/
def apart (g h : Group) : Bool := decide (g.last < h.first) || decide (h.last < g.first)

/-- A gap holds `n` bytes, and is smaller than the best one so far. -/
def better (n gap : Int) : Option (Int × Int) → Bool
  | none => decide (n ≤ gap)
  | some (_, w) => decide (n ≤ gap) && decide (gap < w)

/-- The place for `g` among `placed`, which is ordered by offset: the smallest gap that holds it between those it must
not touch, or the first place after them. All of those seen so far end by `cur`. -/
def fit (g : Group) : List Block → Int → Option (Int × Int) → Int
  | [], cur, none => cur
  | [], _, some (o, _) => o
  | b :: bs, cur, best =>
    if apart g b.group then fit g bs cur best
    else fit g bs (later cur b.stop) (if better g.size (b.off - cur) best then some (cur, b.off - cur) else best)

def insertOff (b : Block) : List Block → List Block → List Block
  | [], acc => back acc [b]
  | c :: cs, acc => if c.off < b.off then insertOff b cs (c :: acc) else back acc (b :: c :: cs)

def place : List Group → List Block → List Block
  | [], placed => placed
  | g :: gs, placed => place gs (insertOff { off := fit g placed 0 none, group := g } placed [])

/-- The blocks, by offset. -/
def plan (ts : List Tensor) : List Block := place (sortSize (groups ts []) []) []

/-- The size of the memory. -/
def arena : List Block → Int → Int
  | [], top => top
  | b :: bs, top => arena bs (later top b.stop)

/-! ### Every tensor has a place -/

theorem back_perm {α : Type} : ∀ (acc rest : List α), (back acc rest).Perm (acc ++ rest)
  | [], _ => .refl _
  | a :: acc, rest => (back_perm acc (a :: rest)).trans List.perm_middle

def membersOf : List Group → List Tensor
  | [] => []
  | g :: gs => g.members ++ membersOf gs

theorem membersOf_append : ∀ gs hs, membersOf (gs ++ hs) = membersOf gs ++ membersOf hs
  | [], hs => rfl
  | g :: gs, hs => by simp [membersOf, membersOf_append gs hs]

theorem membersOf_perm {gs hs : List Group} (h : gs.Perm hs) : (membersOf gs).Perm (membersOf hs) := by
  induction h with
  | nil => exact .refl _
  | cons g _ ih => exact ih.append_left _
  | swap g h l =>
    simp only [membersOf, ← List.append_assoc]
    exact List.perm_append_comm.append_right _
  | trans _ _ ih1 ih2 => exact ih1.trans ih2

theorem takeFrom_perm {d : Nat} {t : Tensor} : ∀ {gs acc gs' : List Group}, takeFrom d t gs acc = some gs' →
    (membersOf gs').Perm (t :: membersOf (acc ++ gs))
  | [], _, _, h => by cases h
  | g :: gs, acc, gs', h => by
    unfold takeFrom at h
    split at h
    · cases h
      refine (membersOf_perm (back_perm _ _)).trans ?_
      simp only [membersOf_append, membersOf, extend, List.cons_append]
      exact List.perm_middle
    · refine (takeFrom_perm h).trans (.cons _ (membersOf_perm ?_))
      exact (List.perm_middle (a := g) (l₁ := acc) (l₂ := gs)).symm

theorem join_perm (t : Tensor) (gs : List Group) : ∀ ds, (membersOf (join t gs ds)).Perm (t :: membersOf gs)
  | [] => .refl _
  | d :: ds => by
    unfold join
    split
    · next h => exact takeFrom_perm h
    · exact join_perm t gs ds

theorem groups_perm : ∀ ts gs, (membersOf (groups ts gs)).Perm (ts ++ membersOf gs)
  | [], _ => .refl _
  | t :: ts, gs => (groups_perm ts _).trans
      (((join_perm t gs t.donors).append_left ts).trans List.perm_middle)

theorem insertSize_perm (g : Group) : ∀ hs acc, (insertSize g hs acc).Perm (g :: (acc ++ hs))
  | [], acc => by
    simpa [insertSize] using (back_perm acc [g]).trans List.perm_middle
  | h :: hs, acc => by
    unfold insertSize
    split
    · exact (insertSize_perm g hs (h :: acc)).trans (.cons _ List.perm_middle.symm)
    · exact (back_perm _ _).trans List.perm_middle

theorem sortSize_perm : ∀ gs acc, (sortSize gs acc).Perm (gs ++ acc)
  | [], _ => .refl _
  | g :: gs, acc => (sortSize_perm gs _).trans
      (((insertSize_perm g acc []).append_left gs).trans List.perm_middle)

theorem insertOff_perm (b : Block) : ∀ cs acc, (insertOff b cs acc).Perm (b :: (acc ++ cs))
  | [], acc => by
    simpa [insertOff] using (back_perm acc [b]).trans List.perm_middle
  | c :: cs, acc => by
    unfold insertOff
    split
    · exact (insertOff_perm b cs (c :: acc)).trans (.cons _ List.perm_middle.symm)
    · exact (back_perm _ _).trans List.perm_middle

theorem place_perm : ∀ gs placed, ((place gs placed).map Block.group).Perm (gs ++ placed.map Block.group)
  | [], _ => .refl _
  | g :: gs, placed => by
    refine (place_perm gs _).trans ?_
    refine (((insertOff_perm _ placed []).map Block.group).append_left gs).trans ?_
    simpa using (List.perm_middle (a := g) (l₁ := gs) (l₂ := placed.map Block.group))

/-- The tensors of all blocks. -/
def planned (bs : List Block) : List Tensor := membersOf (bs.map Block.group)

/-- **Every tensor is in just one block.** -/
theorem plan_covers (ts : List Tensor) : (planned (plan ts)).Perm ts := by
  refine (membersOf_perm (place_perm _ [])).trans ?_
  simp only [List.map_nil, List.append_nil]
  refine (membersOf_perm (sortSize_perm _ [])).trans ?_
  simpa [membersOf] using groups_perm ts []

/-! ### The tensors of a block follow each other -/

/-- `y` is written after the last read of `x`, or by the node that does it and may write over `x`. -/
def Follows (y x : Tensor) : Prop := x.last < y.first ∨ (x.last = y.first ∧ x.id ∈ y.donors)

structure Group.Ok (g : Group) : Prop where
  fits : ∀ t ∈ g.members, t.size = g.size ∧ g.first ≤ t.first ∧ t.last ≤ g.last
  chain : g.members.Pairwise Follows

theorem extend_ok {d : Nat} {t : Tensor} {g : Group} (hg : g.Ok) (h : mayTake d t g = true) (hd : d ∈ t.donors) :
    (extend t g).Ok := by
  unfold mayTake at h
  split at h
  · next x xs hm =>
    simp only [Bool.and_eq_true, decide_eq_true_eq] at h
    obtain ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩ := h
    refine ⟨fun y hy => ?_, ?_⟩
    · simp only [extend, List.mem_cons, later] at *
      rcases hy with rfl | hy
      · refine ⟨h2.symm, ?_, ?_⟩ <;> split <;> omega
      · have := hg.fits y hy
        refine ⟨this.1, ?_, ?_⟩ <;> split <;> omega
    · refine List.pairwise_cons.2 ⟨fun y hy => ?_, hg.chain⟩
      have hc := hg.chain
      rw [hm] at hy hc
      rcases List.mem_cons.1 hy with rfl | hy
      · exact Or.inr ⟨h3, h1 ▸ hd⟩
      · have := (List.pairwise_cons.1 hc).1 y hy
        unfold Follows at *; omega
  · cases h

theorem back_all {α : Type} {P : α → Prop} {acc rest : List α} (h1 : ∀ a ∈ acc, P a) (h2 : ∀ a ∈ rest, P a) :
    ∀ a ∈ back acc rest, P a := fun a ha =>
  (List.mem_append.1 ((back_perm acc rest).mem_iff.1 ha)).elim (h1 a) (h2 a)

theorem takeFrom_ok {d : Nat} {t : Tensor} (hd : d ∈ t.donors) : ∀ {gs acc gs' : List Group},
    takeFrom d t gs acc = some gs' → (∀ g ∈ acc, g.Ok) → (∀ g ∈ gs, g.Ok) → ∀ g ∈ gs', g.Ok
  | [], _, _, h, _, _ => by cases h
  | g :: gs, acc, gs', h, h1, h2 => by
    rw [List.forall_mem_cons] at h2
    unfold takeFrom at h
    split at h
    · next hm => cases h; exact back_all h1 (List.forall_mem_cons.2 ⟨extend_ok h2.1 hm hd, h2.2⟩)
    · exact takeFrom_ok hd h (List.forall_mem_cons.2 ⟨h2.1, h1⟩) h2.2

theorem join_ok {t : Tensor} {gs : List Group} (h : ∀ g ∈ gs, g.Ok) : ∀ ds, (∀ d ∈ ds, d ∈ t.donors) →
    ∀ g ∈ join t gs ds, g.Ok
  | [], _ => List.forall_mem_cons.2 ⟨⟨by simp, by simp⟩, h⟩
  | d :: ds, hd => by
    rw [List.forall_mem_cons] at hd
    unfold join
    split
    · next ht => exact takeFrom_ok hd.1 ht (by simp) h
    · exact join_ok h ds hd.2

theorem groups_ok : ∀ ts gs, (∀ g ∈ gs, g.Ok) → ∀ g ∈ groups ts gs, g.Ok
  | [], _, h => h
  | t :: ts, _, h => groups_ok ts _ (join_ok h _ (fun _ hd => hd))

theorem plan_ok (ts : List Tensor) : ∀ b ∈ plan ts, b.group.Ok := by
  intro b hb
  have h1 : b.group ∈ (plan ts).map Block.group := List.mem_map_of_mem _ hb
  have h2 := (place_perm _ []).mem_iff.1 h1
  simp only [List.map_nil, List.append_nil] at h2
  have h3 := (sortSize_perm _ []).mem_iff.1 h2
  rw [List.append_nil] at h3
  exact groups_ok ts [] (by simp) _ h3

/-- **A tensor fits its block, in size and in time.** -/
theorem plan_member {ts : List Tensor} {b : Block} (hb : b ∈ plan ts) {t : Tensor} (ht : t ∈ b.group.members) :
    t.size = b.group.size ∧ b.group.first ≤ t.first ∧ t.last ≤ b.group.last := (plan_ok ts b hb).fits t ht

/-- **Of two tensors of one block, the later one is written after the other is done with.** -/
theorem plan_handover {ts : List Tensor} {b : Block} (hb : b ∈ plan ts) : b.group.members.Pairwise Follows :=
  (plan_ok ts b hb).chain

/-! ### Blocks in use at the same time have no byte in common -/

/-- The bytes from `o` on, `n` of them, are not those of `b`. -/
def Off (o n : Int) (b : Block) : Prop := b.stop ≤ o ∨ o + n ≤ b.off

theorem fit_ok (g : Group) : ∀ (bs : List Block) (cur : Int) (best : Option (Int × Int)) (seen : List Block),
    0 ≤ cur → bs.Pairwise (fun b c => b.off ≤ c.off) →
    (∀ b ∈ seen, apart g b.group = false → b.stop ≤ cur) →
    (∀ o w, best = some (o, w) → 0 ≤ o ∧ (∀ b ∈ seen, apart g b.group = false → Off o g.size b) ∧
      ∀ b ∈ bs, o + g.size ≤ b.off) →
    0 ≤ fit g bs cur best ∧
      ∀ b, b ∈ seen ∨ b ∈ bs → apart g b.group = false → Off (fit g bs cur best) g.size b
  | [], cur, none, seen, h0, _, hs, _ => ⟨h0, fun b hb ha => Or.inl (hs b (by simpa using hb) ha)⟩
  | [], cur, some (o, w), seen, _, _, _, hb => by
    have := hb o w rfl
    exact ⟨this.1, fun b hm ha => this.2.1 b (by simpa using hm) ha⟩
  | b :: bs, cur, best, seen, h0, hp, hs, hb => by
    rw [List.pairwise_cons] at hp
    have regroup : ∀ {P : Block → Prop}, (∀ c, c ∈ b :: seen ∨ c ∈ bs → P c) → ∀ c, c ∈ seen ∨ c ∈ b :: bs → P c := by
      intro P h c hc
      apply h c
      simp only [List.mem_cons] at *
      rcases hc with hc | hc | hc
      · exact Or.inl (Or.inr hc)
      · exact Or.inl (Or.inl hc)
      · exact Or.inr hc
    unfold fit
    split
    · next ha =>
      have ih := fit_ok g bs cur best (b :: seen) h0 hp.2
        (List.forall_mem_cons.2 ⟨(fun h => by rw [ha] at h; cases h), hs⟩)
        (fun o w ho => ⟨(hb o w ho).1,
          List.forall_mem_cons.2 ⟨(fun h => by rw [ha] at h; cases h), (hb o w ho).2.1⟩,
          fun c hc => (hb o w ho).2.2 c (List.mem_cons_of_mem _ hc)⟩)
      exact ⟨ih.1, regroup ih.2⟩
    · next ha =>
      have hcur : cur ≤ later cur b.stop ∧ b.stop ≤ later cur b.stop := by unfold later; split <;> omega
      have ih := fit_ok g bs (later cur b.stop)
        (if better g.size (b.off - cur) best then some (cur, b.off - cur) else best) (b :: seen) (by omega) hp.2
        (List.forall_mem_cons.2 ⟨fun _ => hcur.2, fun c hc hca => Int.le_trans (hs c hc hca) hcur.1⟩)
        (by
          intro o w ho
          split at ho
          · next hbetter =>
            cases ho
            have hfit : g.size ≤ b.off - cur := by
              unfold better at hbetter
              split at hbetter
              · simpa using hbetter
              · simp only [Bool.and_eq_true, decide_eq_true_eq] at hbetter; exact hbetter.1
            refine ⟨h0, List.forall_mem_cons.2 ⟨fun _ => Or.inr (by omega), fun c hc hca => Or.inl (hs c hc hca)⟩,
              fun c hc => ?_⟩
            have := hp.1 c hc; omega
          · have h := hb o w ho
            exact ⟨h.1, List.forall_mem_cons.2 ⟨fun _ => Or.inr (h.2.2 b (List.mem_cons_self _ _)), h.2.1⟩,
              fun c hc => h.2.2 c (List.mem_cons_of_mem _ hc)⟩)
      exact ⟨ih.1, regroup ih.2⟩

/-- Two blocks are not in use at the same time, or have no byte in common. -/
def Clear (b c : Block) : Prop :=
  b.group.last < c.group.first ∨ c.group.last < b.group.first ∨ b.stop ≤ c.off ∨ c.stop ≤ b.off

theorem back_sorted : ∀ {acc rest : List Block}, acc.Pairwise (fun a c => c.off ≤ a.off) →
    rest.Pairwise (fun a c => a.off ≤ c.off) → (∀ a ∈ acc, ∀ c ∈ rest, a.off ≤ c.off) →
    (back acc rest).Pairwise (fun a c => a.off ≤ c.off)
  | [], _, _, h, _ => h
  | a :: acc, rest, h1, h2, h3 => by
    have h1' := List.pairwise_cons.1 h1
    have h3' := List.forall_mem_cons.1 h3
    exact back_sorted (acc := acc) h1'.2 (List.pairwise_cons.2 ⟨h3'.1, h2⟩)
      (fun x hx => List.forall_mem_cons.2 ⟨h1'.1 x hx, h3'.2 x hx⟩)

theorem insertOff_sorted {b : Block} : ∀ {cs acc : List Block}, acc.Pairwise (fun a c => c.off ≤ a.off) →
    cs.Pairwise (fun a c => a.off ≤ c.off) → (∀ a ∈ acc, a.off ≤ b.off) → (∀ a ∈ acc, ∀ c ∈ cs, a.off ≤ c.off) →
    (insertOff b cs acc).Pairwise (fun a c => a.off ≤ c.off)
  | [], acc, h1, _, h3, _ => back_sorted h1 (by simp) (by simpa using h3)
  | c :: cs, acc, h1, h2, h3, h4 => by
    have h2' := List.pairwise_cons.1 h2
    unfold insertOff
    split
    · refine insertOff_sorted (List.pairwise_cons.2 ⟨fun a ha => h4 a ha c (List.mem_cons_self _ _), h1⟩) h2'.2
        (List.forall_mem_cons.2 ⟨by omega, h3⟩)
        (List.forall_mem_cons.2 ⟨h2'.1, fun a ha x hx => h4 a ha x (List.mem_cons_of_mem _ hx)⟩)
    · refine back_sorted h1 (List.pairwise_cons.2 ⟨List.forall_mem_cons.2 ⟨by omega, fun x hx => ?_⟩, h2⟩)
        (fun a ha => List.forall_mem_cons.2 ⟨h3 a ha, h4 a ha⟩)
      have := h2'.1 x hx; omega

theorem clear_symm {b c : Block} (h : Clear b c) : Clear c b := by unfold Clear at *; omega

structure Placed (bs : List Block) : Prop where
  sorted : bs.Pairwise (fun a c => a.off ≤ c.off)
  clear : bs.Pairwise Clear
  pos : ∀ b ∈ bs, 0 ≤ b.off

theorem place_ok : ∀ gs placed, Placed placed → Placed (place gs placed)
  | [], _, h => h
  | g :: gs, placed, h => by
    refine place_ok gs _ ?_
    have hf := fit_ok g placed 0 none [] (by omega) h.sorted (by simp) (by simp)
    have hperm := insertOff_perm { off := fit g placed 0 none, group := g } placed []
    refine ⟨insertOff_sorted (by simp) h.sorted (by simp) (by simp), ?_, fun b hb => ?_⟩
    · refine (List.Perm.pairwise_iff (fun h => clear_symm h) hperm).2 (List.pairwise_cons.2 ⟨fun c hc => ?_, h.clear⟩)
      have hc' : c ∈ placed := by simpa using hc
      unfold Clear
      cases ha : apart g c.group with
      | true => simp only [apart, Bool.or_eq_true, decide_eq_true_eq] at ha; simp only; omega
      | false =>
        have := hf.2 c (Or.inr hc') ha
        unfold Off at this; simp only [Block.stop] at *; omega
    · rcases List.mem_cons.1 (hperm.mem_iff.1 hb) with rfl | hb
      · exact hf.1
      · exact h.pos b (by simpa using hb)

/-- **Tensors of different blocks whose lifetimes meet have no byte in common.** -/
theorem plan_apart (ts : List Tensor) : (plan ts).Pairwise (fun b c => ∀ x ∈ b.group.members, ∀ y ∈ c.group.members,
    x.first ≤ y.last → y.first ≤ x.last → b.off + x.size ≤ c.off ∨ c.off + y.size ≤ b.off) := by
  have h := (place_ok (sortSize (groups ts []) []) [] ⟨by simp, by simp, by simp⟩).clear
  refine List.Pairwise.imp_of_mem (fun {b c} hb hc hcl => ?_) h
  intro x hx y hy h1 h2
  have hx := plan_member hb hx
  have hy := plan_member hc hy
  unfold Clear Block.stop at hcl
  omega

theorem arena_le : ∀ bs top, top ≤ arena bs top ∧ ∀ b ∈ bs, b.stop ≤ arena bs top
  | [], top => ⟨Int.le_refl _, by simp⟩
  | b :: bs, top => by
    have ih := arena_le bs (later top b.stop)
    have : top ≤ later top b.stop ∧ b.stop ≤ later top b.stop := by unfold later; split <;> omega
    unfold arena
    exact ⟨by omega, List.forall_mem_cons.2 ⟨by omega, ih.2⟩⟩

/-- **Every block lies within the arena.** -/
theorem arena_bounds {ts : List Tensor} {b : Block} (hb : b ∈ plan ts) :
    0 ≤ b.off ∧ b.off + b.group.size ≤ arena (plan ts) 0 :=
  ⟨(place_ok _ [] ⟨by simp, by simp, by simp⟩).pos b hb, (arena_le _ 0).2 b hb⟩

end Nfcxx.Arith
