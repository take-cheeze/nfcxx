/-
More definitions of the fragment of the proved lowering, for what it took in second (docs/notes/lean-pathb.md,
"A proved lowering"): a closure that is called, a function on more arguments than it takes, `==` through an
instance that is a value, `!=`, `¬`, the `Except` monad dictionary, `Unit`, more helpers of the runtime on strings. For each one a theorem about the dump, as in
Proved.lean; run.sh checks the rest of the chain in the same way.

A closure is a value of the dump (`Val.clo`), not a Lean function, so a theorem about a function that takes one has
a hypothesis: what applying the value gives (`Val.apply`), at every depth of calls from `c` on. `useTwice` and
`entry` then pass a closure of `addK` and prove that hypothesis for it.
-/
import LeanPathB
open PathBProved

namespace Wx

structure Pt where
  x : Nat
  y : Nat

/-- Written out and not derived: a derived instance goes through a private function, whose name holds the name of
the file. -/
instance instDecidableEqPt : DecidableEq Pt := fun p q =>
  if h : p.x = q.x ∧ p.y = q.y then isTrue (by cases p; cases q; simp_all)
  else isFalse (by intro h'; subst h'; simp at h)

def pick (c : Bool) (a b : Nat) : Nat := if c then a else b
def addK (k x : Nat) : Nat := k + x
/-- A closure that is called, twice. -/
def applyTwice (f : Nat → Nat) (x : Nat) : Nat := f (f x)
def useTwice (k x : Nat) : Nat := applyTwice (addK k) x
/-- A closure that is called in a recursion over a list. -/
def sumWith (f : Nat → Nat) : List Nat → Nat
  | [] => 0
  | x :: xs => f x + sumWith f xs
/-- `==` through an instance that is a value: `DecidableEq Pt`, a closure. -/
def eqVia {α : Type} [DecidableEq α] (a b : α) : Bool := a == b
def samePt (p q : Pt) : Bool := eqVia p q
/-- `!=` on strings: 1 minus the helper's answer. -/
def strNe (a b : String) : Bool := a != b
def notLt (a b : Nat) : Bool := decide (¬ a < b)
/-- `throw` and `pure` of `Except`, through the monad dictionary. -/
def safeDiv (a b : Nat) : Except String Nat := if b == 0 then throw "div" else pure (a / b)
def getOk (r : Except String Nat) : Nat := match r with
  | .ok v => v
  | .error _ => 0
/-- `()` given to a closure. -/
def force (f : Unit → Nat) : Nat := f ()
def konst (k : Nat) (_ : Unit) : Nat := k
def lenPlus (s : String) : Nat := s.length + (if String.Internal.isPrefixOf "0" s then 1 else 0)
/-- An instance that is a function of the module without parameters: `Mix.mix a b` at it is that function on more
arguments than it takes (none), so the closure it returns is applied to the two. -/
class Mix (α : Type) where
  mix : α → α → Nat
def mixNat (a b : Nat) : Nat := a * 2 + b
@[noinline] instance instMixNat : Mix Nat := ⟨mixNat⟩
def useMix (a b : Nat) : Nat := Mix.mix a b

def entry : Nat :=
  useTwice 3 4 + sumWith (addK 1) [1, 2, 3] + pick (samePt ⟨1, 2⟩ ⟨1, 2⟩) 1 0 + pick (strNe "a" "b") 1 0 +
    pick (notLt 3 2) 1 0 + getOk (safeDiv 100 5) + lenPlus "012" + force (konst 5) + useMix 3 4

/-- `bind` of `Except` is a wrapper of the exporter that calls a closure: the functions here are written by the
proved lowering, the wrapper is not (run.sh runs this entry). -/
def twoDivs (a b c : Nat) : Except String Nat := do
  let x ← safeDiv a b
  let y ← safeDiv x c
  pure (x + y)
def monadic : Nat := getOk (twoDivs 100 5 2)

end Wx

-- end of the definitions (run.sh gives scripts/lean-pathb-run.sh the file up to this line)

pathb_proved_prog Wx.entry as Wx.prog

namespace Wx
open PathBProved.Src

/-- Every function of `prog` is lowered by the proved function. -/
theorem prog_lowered : prog.all (fun p => (compileFun p.2).isSome) = true := by decide

/-- The indices used below. When the export orders the functions differently, this fails first. -/
example : prog.map (fun p => (p.1, p.2.name)) =
    [(0, "Wx.entry"), (1, "Wx.konst"), (2, "Wx.konst._redArg"), (3, "Wx.useMix"), (4, "Wx.addK"), (5, "Wx.force"),
     (6, "Wx.notLt"), (7, "Wx.samePt"), (8, "Wx.useTwice"), (9, "Wx.pick"), (10, "Wx.strNe"), (11, "Wx.getOk"),
     (12, "Wx.sumWith"), (13, "Wx.lenPlus"), (14, "Wx.safeDiv"), (15, "Wx.eqVia"),
     (16, "Wx.eqVia._redArg"), (17, "Wx.instMixNat"), (40, "instDecidableEqString"), (19, "Wx.applyTwice"),
     (20, "Wx.instDecidableEqPt"), (21, "Wx.mixNat")] := by decide

/-! How the Lean values are values of the dump, as in Proved.lean; an `Except` is constructor 0 (`error`) or 1
(`ok`) with its value. -/

def encPt (p : Pt) : Val := .ctor 0 [.nat p.x, .nat p.y]
def encList : List Nat → Val
  | [] => .nat 0
  | x :: xs => .ctor 1 [.nat x, encList xs]
def encExcept : Except String Nat → Val
  | .error e => .ctor 0 [.str e]
  | .ok v => .ctor 1 [.nat v]

section
variable (ext : Nat → List (Option Val) → Option Val) (prim : Prim)

/-- What the helpers of the runtime used here compute: hypotheses, as in Proved.lean. -/
structure Helpers (prim : Prim) : Prop where
  natEq : ∀ a b, prim "leanrt_nat_deceq" [.nat a, .nat b] = some (.nat (if a = b then 1 else 0))
  strEq : ∀ a b, prim "leanrt_string_eq" [.str a, .str b] = some (.nat (decide (a = b)).toNat)
  strLength : ∀ a, prim "leanrt_string_length" [.str a] = some (.nat a.length)
  /-- `String.Internal.isPrefixOf p a` is what `a.startsWith p` was for two strings: Lean's runtime function
  `lean_string_isprefixof`, which has no definition to unfold. -/
  strStartsWith : ∀ a p, prim "leanrt_string_startswith" [.str a, .str p] =
    some (.nat (String.Internal.isPrefixOf p a).toNat)

local macro "eval_src" " [" ls:Lean.Parser.Tactic.simpLemma,* "]" : tactic =>
  `(tactic| simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
      Env.bindFields, Env.bindAll, Jps.set, BinOp.eval, BinOp.evalNat, Val.field, Val.tag, Val.asNat, Val.apply,
      Val.beqVia, encPt, encList, encExcept, $ls,*])

local macro "enter" fuel:ident : tactic =>
  `(tactic| (cases $fuel:ident; (· omega); rename_i $fuel:ident; rw [Prog.run_succ]))

/-- The value `fv` is a closure for the Lean function `f`, where calls nest at least `c` deep: applying it to a
number gives what `f` gives. -/
def Closes (fv : Val) (f : Nat → Nat) (c : Nat) : Prop :=
  ∀ fuel, c ≤ fuel → ∀ n, Val.apply (Prog.run ext prim (Prog.ofList prog) fuel) 2 fv [some (.nat n)] = some (.nat (f n))

theorem pick_src (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 9 [some (.nat c.toNat), some (.nat a), some (.nat b)] =
      some (.nat (pick c a b)) := by
  enter fuel
  cases c <;> eval_src [pick]

theorem addK_src (k x fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 4 [some (.nat k), some (.nat x)] = some (.nat (addK k x)) := by
  enter fuel
  eval_src [addK]

/-- The closure of `addK` over `k` is a closure for `addK k`. -/
theorem addK_closes (k : Nat) : Closes ext prim (.clo 4 2 [some (.nat k)]) (addK k) 1 := by
  intro fuel h n
  simp [Val.apply, addK_src ext prim k n fuel (by omega)]

/-! A closure that is called. -/

theorem applyTwice_src (f : Nat → Nat) (fv : Val) (c : Nat) (hf : Closes ext prim fv f c) (x fuel : Nat)
    (h : c < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 19 [some fv, some (.nat x)] = some (.nat (applyTwice f x)) := by
  enter fuel
  have hf' := hf fuel (by omega)
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at hf' ⊢
  eval_src [applyTwice, hf']

theorem useTwice_src (k x fuel : Nat) (h : 2 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 8 [some (.nat k), some (.nat x)] = some (.nat (useTwice k x)) := by
  enter fuel
  have h1 := applyTwice_src ext prim (addK k) _ 1 (addK_closes ext prim k) x fuel (by omega)
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at h1 ⊢
  eval_src [useTwice, h1]

theorem sumWith_src (f : Nat → Nat) (fv : Val) (c : Nat) (hf : Closes ext prim fv f c) (l : List Nat) (fuel : Nat)
    (h : c + l.length < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 12 [some fv, some (encList l)] = some (.nat (sumWith f l)) := by
  induction l generalizing fuel with
  | nil =>
    enter fuel
    eval_src [sumWith]
  | cons x xs ih =>
    enter fuel
    have hrec := ih fuel (by simp only [List.length_cons] at h; omega)
    have hf' := hf fuel (by omega)
    generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at hrec hf' ⊢
    eval_src [sumWith, hrec, hf']

/-! `==` through an instance that is a value: the `DecidableEq Pt` above (function 20), given as a closure to
`eqVia` (function 15; its first argument is the type, which is erased). -/

theorem instDecEqPt_src (hp : Helpers prim) (p q : Pt) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 20 [some (encPt p), some (encPt q)] =
      some (.nat (decide (p = q)).toNat) := by
  enter fuel
  obtain ⟨px, py⟩ := p
  obtain ⟨qx, qy⟩ := q
  eval_src [hp.natEq]
  by_cases hx : px = qx <;> by_cases hy : py = qy <;> simp [hx, hy]

theorem eqViaPt_src (hp : Helpers prim) (p q : Pt) (fuel : Nat) (h : 1 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 15 [none, some (.clo 20 2 []), some (encPt p), some (encPt q)] =
      some (.nat (decide (p = q)).toNat) := by
  enter fuel
  have h1 := instDecEqPt_src ext prim hp p q fuel (by omega)
  simp only [encPt] at h1
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at h1 ⊢
  eval_src [h1]

theorem samePt_src (hp : Helpers prim) (p q : Pt) (fuel : Nat) (h : 2 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 7 [some (encPt p), some (encPt q)] =
      some (.nat (samePt p q).toNat) := by
  enter fuel
  have h1 := eqViaPt_src ext prim hp p q fuel (by omega)
  simp only [encPt] at h1
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at h1 ⊢
  eval_src [samePt, eqVia, h1]
  rfl

/-! `!=` and `¬`. -/

theorem strNe_src (hp : Helpers prim) (a b : String) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 10 [some (.str a), some (.str b)] = some (.nat (strNe a b).toNat) := by
  enter fuel
  eval_src [strNe, hp.strEq]
  by_cases hab : a = b
  · simp [hab]
  · have hf : (a == b) = false := beq_eq_false_iff_ne.mpr hab
    simp [hab, bne, hf]

theorem notLt_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 6 [some (.nat a), some (.nat b)] = some (.nat (notLt a b).toNat) := by
  enter fuel
  eval_src [notLt]
  by_cases hab : b ≤ a <;> simp [hab]

/-! `throw` and `pure` of `Except`. -/

theorem safeDiv_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 14 [some (.nat a), some (.nat b)] = some (encExcept (safeDiv a b)) := by
  enter fuel
  eval_src [safeDiv]
  by_cases hb : b = 0 <;> simp [hb, encExcept, throw, throwThe, MonadExceptOf.throw, pure, Except.pure]

theorem getOk_src (r : Except String Nat) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 11 [some (encExcept r)] = some (.nat (getOk r)) := by
  enter fuel
  cases r <;> eval_src [getOk]

/-! `()` given to a closure, and helpers on strings. -/

theorem force_src (f : Unit → Nat) (fv : Val) (c : Nat)
    (hf : ∀ fuel, c ≤ fuel →
      Val.apply (Prog.run ext prim (Prog.ofList prog) fuel) 2 fv [some (.nat 0)] = some (.nat (f ())))
    (fuel : Nat) (h : c < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 5 [some fv] = some (.nat (force f)) := by
  enter fuel
  have hf' := hf fuel (by omega)
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at hf' ⊢
  eval_src [force, hf']

theorem lenPlus_src (hp : Helpers prim) (s : String) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 13 [some (.str s)] = some (.nat (lenPlus s)) := by
  enter fuel
  eval_src [lenPlus, hp.strLength, hp.strStartsWith]
  cases hs : String.Internal.isPrefixOf "0" s <;> simp [hs]

/-! A function on more arguments than it takes: the instance `instMixNat` (function 17) takes none and returns
the closure of `mixNat` (function 21), which `useMix` (function 3) applies to the two operands of `Mix.mix`. -/

theorem mixNat_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 21 [some (.nat a), some (.nat b)] = some (.nat (mixNat a b)) := by
  enter fuel
  eval_src [mixNat]

theorem instMixNat_src (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 17 [] = some (.clo 21 2 []) := by
  enter fuel
  eval_src []

theorem useMix_src (a b fuel : Nat) (h : 1 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 3 [some (.nat a), some (.nat b)] = some (.nat (useMix a b)) := by
  enter fuel
  have h1 := instMixNat_src ext prim fuel (by omega)
  have h2 := mixNat_src ext prim a b fuel (by omega)
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at h1 h2 ⊢
  eval_src [useMix, Mix.mix, instMixNat, h1, h2]

/-- `konst` (function 1), whose closure over `k` `entry` gives to `force`: the `()` it is applied to is 0. -/
theorem konst_src (k fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 1 [some (.nat k), some (.nat 0)] = some (.nat k) := by
  enter fuel
  eval_src []

theorem entry_src (hp : Helpers prim) (fuel : Nat) (h : 5 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 0 [] = some (.nat entry) := by
  enter fuel
  have h1 := useTwice_src ext prim 3 4 fuel (by omega)
  have h2 := sumWith_src ext prim (addK 1) _ 1 (addK_closes ext prim 1) [1, 2, 3] fuel (by simp; omega)
  have h3 := samePt_src ext prim hp ⟨1, 2⟩ ⟨1, 2⟩ fuel (by omega)
  have h4 := pick_src ext prim (samePt ⟨1, 2⟩ ⟨1, 2⟩) 1 0 fuel (by omega)
  have h5 := strNe_src ext prim hp "a" "b" fuel (by omega)
  have h6 := pick_src ext prim (strNe "a" "b") 1 0 fuel (by omega)
  have h7 := notLt_src ext prim 3 2 fuel (by omega)
  have h8 := pick_src ext prim (notLt 3 2) 1 0 fuel (by omega)
  have h9 := safeDiv_src ext prim 100 5 fuel (by omega)
  have h10 := getOk_src ext prim (safeDiv 100 5) fuel (by omega)
  have h11 := lenPlus_src ext prim hp "012" fuel (by omega)
  have h12 := force_src ext prim (konst 5) (.clo 1 2 [some (.nat 5)]) 1
    (fun fu hfu => by simp [Val.apply, konst_src ext prim 5 fu (by omega), konst]) fuel (by omega)
  have h13 := useMix_src ext prim 3 4 fuel (by omega)
  simp only [encPt, encList] at h2 h3
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at h1 h2 h3 h4 h5 h6 h7 h8 h9 h10 h11 h12 h13 ⊢
  simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
    Env.bindAll, Jps.set, BinOp.eval, BinOp.evalNat, Val.apply, entry,
    h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13]

/-! The dump side: the same statements about `compileProg prog`, the module the dump holds. A hypothesis about a
closure is about the lowered module there; it is the same hypothesis, since the two modules run alike. -/

theorem run_eq : IR.Prog.run ext prim (compileProg prog) = Prog.run ext prim (Prog.ofList prog) :=
  funext fun fuel => funext fun i => funext fun args => compileProg_ofList_correct ext prim prog prog_lowered fuel i args

/-- `Closes` for the lowered module. -/
def ClosesEmitted (fv : Val) (f : Nat → Nat) (c : Nat) : Prop :=
  ∀ fuel, c ≤ fuel → ∀ n, Val.apply (IR.Prog.run ext prim (compileProg prog) fuel) 2 fv [some (.nat n)] = some (.nat (f n))

local macro "emitted" t:term : tactic =>
  `(tactic| (rw [run_eq ext prim]; exact $t))

/-- A closure that is called: for every value that is a closure for `f`, the dump computes `applyTwice f`. -/
theorem applyTwice_emitted (f : Nat → Nat) (fv : Val) (c : Nat) (hf : ClosesEmitted ext prim fv f c) (x fuel : Nat)
    (h : c < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 19 [some fv, some (.nat x)] = some (.nat (applyTwice f x)) := by
  have hf' : Closes ext prim fv f c := by
    intro fu hfu n
    have := hf fu hfu n
    rwa [run_eq ext prim] at this
  emitted applyTwice_src ext prim f fv c hf' x fuel h

theorem sumWith_emitted (f : Nat → Nat) (fv : Val) (c : Nat) (hf : ClosesEmitted ext prim fv f c) (l : List Nat)
    (fuel : Nat) (h : c + l.length < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 12 [some fv, some (encList l)] = some (.nat (sumWith f l)) := by
  have hf' : Closes ext prim fv f c := by
    intro fu hfu n
    have := hf fu hfu n
    rwa [run_eq ext prim] at this
  emitted sumWith_src ext prim f fv c hf' l fuel h

/-- The closure of `addK` over `k`, as `useTwice` and `entry` make it, is a closure for `addK k`. -/
theorem addK_closes_emitted (k : Nat) : ClosesEmitted ext prim (.clo 4 2 [some (.nat k)]) (addK k) 1 := by
  intro fu hfu n
  rw [run_eq ext prim]
  exact addK_closes ext prim k fu hfu n

theorem useTwice_emitted (k x fuel : Nat) (h : 2 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 8 [some (.nat k), some (.nat x)] = some (.nat (useTwice k x)) := by
  emitted useTwice_src ext prim k x fuel h

/-- `==` on `Pt` through its `DecidableEq`, a closure. -/
theorem samePt_emitted (hp : Helpers prim) (p q : Pt) (fuel : Nat) (h : 2 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 7 [some (encPt p), some (encPt q)] =
      some (.nat (samePt p q).toNat) := by
  emitted samePt_src ext prim hp p q fuel h

theorem strNe_emitted (hp : Helpers prim) (a b : String) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 10 [some (.str a), some (.str b)] =
      some (.nat (strNe a b).toNat) := by
  emitted strNe_src ext prim hp a b fuel h

theorem notLt_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 6 [some (.nat a), some (.nat b)] =
      some (.nat (notLt a b).toNat) := by
  emitted notLt_src ext prim a b fuel h

theorem safeDiv_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 14 [some (.nat a), some (.nat b)] =
      some (encExcept (safeDiv a b)) := by
  emitted safeDiv_src ext prim a b fuel h

theorem getOk_emitted (r : Except String Nat) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 11 [some (encExcept r)] = some (.nat (getOk r)) := by
  emitted getOk_src ext prim r fuel h

theorem force_emitted (f : Unit → Nat) (fv : Val) (c : Nat)
    (hf : ∀ fuel, c ≤ fuel →
      Val.apply (IR.Prog.run ext prim (compileProg prog) fuel) 2 fv [some (.nat 0)] = some (.nat (f ())))
    (fuel : Nat) (h : c < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 5 [some fv] = some (.nat (force f)) := by
  have hf' : ∀ fuel, c ≤ fuel →
      Val.apply (Prog.run ext prim (Prog.ofList prog) fuel) 2 fv [some (.nat 0)] = some (.nat (f ())) := by
    intro fu hfu
    have := hf fu hfu
    rwa [run_eq ext prim] at this
  emitted force_src ext prim f fv c hf' fuel h

theorem lenPlus_emitted (hp : Helpers prim) (s : String) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 13 [some (.str s)] = some (.nat (lenPlus s)) := by
  emitted lenPlus_src ext prim hp s fuel h

/-- The whole program: the entry of the dump returns `entry`. -/
theorem entry_emitted (hp : Helpers prim) (fuel : Nat) (h : 5 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 0 [] = some (.nat entry) := by
  emitted entry_src ext prim hp fuel h

end
end Wx

/-! The same statements for the simplest functions (numbers and booleans in and out, no call), stated and proved
by the command (`pathb_proved_theorem`, lean/LeanPathB/ProvedCmd.lean). -/
pathb_proved_theorem Wx.pick in Wx.prog as Wx.pick_auto
pathb_proved_theorem Wx.addK in Wx.prog as Wx.addK_auto
pathb_proved_theorem Wx.notLt in Wx.prog as Wx.notLt_auto
pathb_proved_theorem Wx.mixNat in Wx.prog as Wx.mixNat_auto

-- run.sh reads what follows.
#print axioms PathBProved.compileProg_correct
#print axioms Wx.entry_emitted
#print axioms Wx.applyTwice_emitted
#print axioms Wx.sumWith_emitted
#print axioms Wx.addK_closes_emitted
#print axioms Wx.useTwice_emitted
#print axioms Wx.samePt_emitted
#print axioms Wx.strNe_emitted
#print axioms Wx.notLt_emitted
#print axioms Wx.safeDiv_emitted
#print axioms Wx.getOk_emitted
#print axioms Wx.lenPlus_emitted
#print axioms Wx.force_emitted
#print axioms Wx.pick_auto
#print axioms Wx.addK_auto
#print axioms Wx.notLt_auto
#print axioms Wx.mixNat_auto
#eval IO.println s!"entry {Wx.entry}"
#eval Wx.prog.forM fun (i, f) => do
  match compileFun f with
  | some g => IO.println s!"@@ {i}\n{g.text}"
  | none => IO.println s!"@@ {i} not lowered"
