import NfcxxIR
import Std.Data.HashMap
import Std.Data.HashSet
import Lean.Data.Name

-- Proof-carrying Lean 4 programs and theorems verified by Lean's kernel
-- and executed end-to-end through LeanPathB -> lean_lower -> QBE.

theorem mod3_refl (a : Nat) : a % 3 = a % 3 := rfl

theorem mod3_symm {a b : Nat} (h : a % 3 = b % 3) : b % 3 = a % 3 := h.symm

theorem mod3_trans {a b c : Nat} (h1 : a % 3 = b % 3) (h2 : b % 3 = c % 3) : a % 3 = c % 3 :=
  h1.trans h2

def setoidMod3 : Setoid Nat where
  r a b := a % 3 = b % 3
  iseqv := ⟨mod3_refl, mod3_symm, mod3_trans⟩

theorem double_pos {n : Nat} (h : n > 0) : n + n > 0 := by omega

def decComb (a b : Nat) : Nat :=
  (if ¬(a = b) then 1 else 0) +
  (if (a < 5 ↔ b < 5) then 2 else 0) +
  (if Nat.beq a b then 4 else 0) +
  (if Nat.blt a b then 8 else 0)

def runDecComb : Nat :=
  decComb 3 4 * 100 + decComb 4 4 * 10 + decComb 3 7

def runQuant : Nat :=
  let a := if ∀ i < 5, i * 2 < 10 then 1 else 0
  let b := if ∀ i < 6, i * 2 < 10 then 2 else 0
  let c := if ∃ i < 5, i * i = 9 then 4 else 0
  let d := if ∃ i < 3, i * i = 9 then 8 else 0
  let e := if ∀ i ≤ 4, i < 5 then 16 else 0
  let f := if ∃ i ≤ 3, i = 3 then 32 else 0
  let g := if ∀ i : Fin 4, i.val < 4 then 64 else 0
  a + b + c + d + e + f + g

def runQuot : Nat :=
  let q1 : Quot (fun (a b : Nat) => a % 5 = b % 5) := Quot.mk _ 17
  let r1 := Quot.lift (fun x => x % 5) (fun _ _ h => h) q1
  let q2 : Quotient setoidMod3 := Quotient.mk setoidMod3 14
  let r2 := Quotient.liftOn q2 (fun x => x % 3) (fun _ _ h => h)
  r1 * 10 + r2

def intCmpAll (a b : Int) : Nat :=
  (if a < b then 1 else 0) +
  (if a ≤ b then 2 else 0) +
  (if a > b then 4 else 0) +
  (if a ≥ b then 8 else 0) +
  (if a = b then 16 else 0) +
  (if a ≠ b then 32 else 0)

def runIntCmp : Nat :=
  intCmpAll 3 5 * 10000 + intCmpAll 5 5 * 100 + intCmpAll 7 2

def runFinDiv : Nat :=
  let a : Fin 10 := 9
  let b : Fin 10 := 4
  let d := (a / b).val
  let m := (a % b).val
  let c := (if a < b then 1 else 0) + (if a ≤ b then 2 else 0) + (if a = b then 4 else 0) + (if a ≠ b then 8 else 0)
  d * 100 + m * 10 + c

def runOptSubEq : Nat :=
  let o1 : Option Nat := some 7
  let o2 : Option Nat := some 7
  let o3 : Option Nat := none
  let s1 : { x : Nat // x > 0 } := ⟨5, by decide⟩
  let s2 : { x : Nat // x > 0 } := ⟨s1.val + s1.val, double_pos s1.property⟩
  let s3 : { x : Nat // x > 0 } := ⟨10, by decide⟩
  (if o1 = o2 then 1 else 0) +
  (if o1 = o3 then 2 else 0) +
  (if o3 = o3 then 4 else 0) +
  (if s2 = s3 then 8 else 0) +
  (if s1 = s3 then 16 else 0)

def runArrSwap : Nat :=
  let a := #[10, 20, 30]
  if h : 2 < a.size then
    let b := a.swap 0 2 (by omega) h
    b[0]'(by rw [Array.size_swap]; omega) + b[2]'(by rw [Array.size_swap]; exact h)
  else 0

def runCharNat : Nat := 'A'.toNat + 'z'.toNat

def runNatBit : Nat :=
  ((5 <<< 3) + (19 >>> 2) + (12 &&& 10) + (12 ||| 10) + (12 ^^^ 10)) * 100 + Nat.gcd 48 18

def runProdListEq : Nat :=
  let p1 : Nat × Nat := (3, 4)
  let p2 : Nat × Nat := (3, 4)
  let p3 : Nat × Nat := (3, 5)
  let l1 : List Nat := [1, 2, 3]
  let l2 : List Nat := [1, 2, 3]
  let l3 : List Nat := [1, 2, 4]
  (if p1 = p2 then 1 else 0) + (if p1 = p3 then 2 else 0) +
  (if l1 = l2 then 4 else 0) + (if l1 = l3 then 8 else 0) +
  (if ([] : List Nat) = [] then 16 else 0)

def runUInt : Nat :=
  let a : UInt8 := 250
  let b : UInt8 := 10
  let u8v := (a + b).toNat + (b - a).toNat + (if b < a then 1 else 0)
  let c : UInt16 := 65530
  let d : UInt16 := 10
  let u16v := (c + d).toNat + (if c ≤ d then 1 else 0)
  let e : UInt32 := 100000
  let f : UInt32 := 7
  let u32v := (e * f / (f + 1) % 100).toNat + (if e = f then 1 else 0)
  u8v * 1000 + u16v * 100 + u32v

def runJitIntSelfhost : Nat :=
  let prog : Nfcxx.JitInt.Stmt :=
    .seq (.assign 0 (.lit 1))
         (.forN 5 (.assign 0 (.bin .add (.var 0) (.var 0))))
  let code := prog.compile
  match Nfcxx.JitInt.exec code (fun _ => 0, []) with
  | some m => (m.1 0).natAbs
  | none => 0

def runParseRoundtrip : Nat :=
  let src := "(ir-module \"test\" (function \"main\" (ret int) (params) (return (const int 42))))"
  match Nfcxx.IR.parseFile src with
  | .error _ => 0
  | .ok forms =>
    let out := " ".intercalate (forms.toList.map Nfcxx.IR.SExp.render)
    if out == src then forms.size else 999

def runDecodeSelfhost : Nat :=
  let src := "(ir-module \"m\" (layout (int 4))) (function \"f\" (ret int) (params (param %0 \"x\" int)) (slot \"s\" int 4 4) (store int $\"s\" %0) (let %1 int (load int $\"s\")) (return %1))"
  match Nfcxx.IR.parseFile src with
  | .error _ => 0
  | .ok forms =>
    let topOk := match Nfcxx.IR.decodeFile forms with
      | .ok (modName, counts) => if modName == "m" then counts.functions * 10 else 0
      | .error _ => 0
    let fnOk := match forms[1]? with
      | some fnForm =>
        match Nfcxx.IR.decodeFunc fnForm with
        | .ok fn => fn.params.length * 100 + fn.slots.length * 1000 + fn.body.length
        | .error _ => 0
      | _ => 0
    topOk + fnOk

def runSemSelfhost : Nat :=
  let src := "(function \"main\" (ret int) (params) (slot \"x\" int 4 4) (store int $\"x\" (const int 41)) (let %0 int (load int $\"x\")) (let %1 int (wadd int %0 (const int 1))) (return %1))"
  match Nfcxx.IR.parseFile src with
  | .error _ => 0
  | .ok forms =>
    match forms[0]? with
    | some fnForm =>
      match Nfcxx.IR.decodeFunc fnForm with
      | .ok fn =>
        match Nfcxx.IR.Sem.runNamed 100 [fn] [] "main" with
        | .value (some v) => v.natAbs
        | _ => 0
      | .error _ => 0
    | none => 0

def runJitTypedSelfhost : Nat :=
  let s : Nfcxx.JitTyped.Stmt :=
    .seq (.assign 0 (.bin .add (.lit (.int 3)) (.lit (.int 4))))
      (.seq (.assign 1 (.bin .div (.var 0) (.lit (.int 2))))
            (.assign 2 (.bin .pow (.var 1) (.lit (.int 2)))))
  let code := Nfcxx.JitTyped.Stmt.compile s
  match Nfcxx.JitTyped.exec code (fun _ => .int 0, []) with
  | .ok m =>
    match m.1 2 with
    | .flt x => if x == 12.25 then 1 else 2
    | .int _ => 3
  | .error _ => 4

def runSpecSelfhost : Nat :=
  let e : Nfcxx.Spec.Expr :=
    .ifE (.lt (.var "x") (.lit 10))
         (.arith 0 .add (.var "x") (.neg 1 (.lit 3)))
         (.lit 0)
  let ρ : Nfcxx.Spec.Env := fun k => if k == "x" then some (.int 7) else none
  let p : Nfcxx.Spec.Profile := fun i => if i == 0 then .int else .bool
  match Nfcxx.Spec.specEval p ρ e, Nfcxx.Spec.eval ρ e with
  | .ok (.int a), .ok (.int b) => if a == b then a.natAbs else 0
  | _, _ => 0

def runEncodeSelfhost : Nat :=
  let src := "(ir-module (version 1) (target \"x86_64-linux-gnu\")) (function \"f\" (ret int) (params) (slot \"x\" int 4 4) (store int $\"x\" (const int 7)) (let %0 int (load int $\"x\")) (return %0))"
  match Nfcxx.IR.parseFile src with
  | .error _ => 0
  | .ok forms =>
    match forms[1]? with
    | some fnForm =>
      match Nfcxx.IR.decodeFunc fnForm with
      | .ok fn =>
        let printed := (Nfcxx.IR.encFunc fn).render
        match Nfcxx.IR.parseFile printed with
        | .ok #[again] => if again.render == printed then 1 else 0
        | _ => 0
      | .error _ => 0
    | none => 0

def runHashMapSelfhost : Nat :=
  let m : Std.HashMap String Nat := ({} : Std.HashMap String Nat).insert "a" 10 |>.insert "b" 32 |>.insert "a" 11
  let s : Std.HashSet Nat := ({} : Std.HashSet Nat).insert 7 |>.insert 9
  (m.getD "a" 0) + (m.get? "b" |>.getD 0) + (if s.contains 7 && m.contains "a" && m.size == 2 && s.size == 2 then 1 else 0)

def runNameHashSelfhost : Nat :=
  let n1 := Lean.Name.mkSimple "Nfcxx" |>.str "IR" |>.num 3
  let n2 := Lean.Name.mkSimple "Nfcxx" |>.str "IR" |>.num 3
  let m : Std.HashMap Lean.Name Nat := ({} : Std.HashMap Lean.Name Nat).insert n1 42
  if n1 == n2 && n1.toString == "Nfcxx.IR.3" && n1.getPrefix.toString == "Nfcxx.IR" then m.getD n2 0 else 0

def runArrStrSelfhost : Nat :=
  let a := #[1, 2, 3, 4]
  let b := a.filter (· > 1)
  let c := if a.any (· == 3) then 10 else 0
  let d := (a.findIdx? (· == 4)).getD 0
  let s := ",".intercalate ["a", "b", "c"]
  b.size + c + d + s.length

def runHashIterSelfhost : Nat :=
  let m : Std.HashMap String Nat := ({} : Std.HashMap String Nat).insert "x" 10 |>.insert "y" 20
  let sum := m.fold (fun acc _ v => acc + v) 0
  let lst := m.toList.length
  sum + lst

def runStateMSelfhost : Nat :=
  let act : StateM Nat Nat := do
    modify (· + 5)
    let x ← get
    set (x + 1)
    let y ← get
    return x * 2 + y
  (act.run 10).1

-- `head!`, `getLast!` and `back!` take an `Inhabited` instance, a class the compiler never specializes on:
-- they are compiled with the instance as a parameter. On an empty list Lean prints the panic and goes on
-- with the default.
structure HeadInst where
  id : Nat
  w : Nat
  deriving Inhabited

def headId (l : List HeadInst) : Nat := l.head!.id

def runHeadBang : Nat :=
  headId [⟨7, 1⟩, ⟨9, 2⟩] + ([3, 4] : List Nat).head! + ([4, 6] : List Nat).getLast! + (#[4, 6] : Array Nat).back!

-- `l[i]?` and `l[i]!` of a list, which share their instance with those of an array.
def listAt (l : List HeadInst) (i : Nat) : Nat := match l[i]? with
  | some h => h.id
  | none => 100

def runListIndex : Nat :=
  let l : List HeadInst := [⟨7, 1⟩, ⟨9, 2⟩]
  let ps : List (Nat × Nat) := [(1, 2), (3, 4)]
  listAt l 0 + listAt l 1 + listAt l 2 + listAt [] 0 + (ps[1]?.getD (0, 0)).2 + ([5, 6] : List Nat)[1]! + l[0]!.w +
    (#[40, 50] : Array Nat)[1]!

def runListIndexPanic : Nat := ([5, 6] : List Nat)[2]! + 3

def runHeadPanic : Nat := headId [] + 5 + ([] : List Nat).head!

-- Arithmetic on `String.Pos.Raw`, which the exporter lowers to Nat operations where the instance is applied
-- (`String.Pos.Raw.unoffsetBy`, `String.instHAddRawChar`): the scans of `splitOn` (a separator of several characters steps back by
-- `i - j` after a partial match) and `isPrefixOf`, over text with characters of 1 to 4 bytes; a difference that
-- truncates at 0; and the subtraction inside a lambda that is passed on.
def posDiff (a b : Nat) : Nat := ((⟨a⟩ : String.Pos.Raw).unoffsetBy (⟨b⟩ : String.Pos.Raw)).byteIdx

def posFold (f : String.Pos.Raw → String.Pos.Raw → String.Pos.Raw) (l : List Nat) : Nat :=
  (l.foldl (fun acc n => f acc ⟨n⟩) ⟨100⟩).byteIdx

def runStrPos : Nat :=
  let parts := "aab-aaab€aab𝔸ab--aabé".splitOn "aab"
  let lens := parts.foldl (fun acc p => acc * 7 + p.length + p.utf8ByteSize) 0
  let pre := (if "é€".isPrefixOf "é€𝔸x" then 1 else 0) + (if "é€x".isPrefixOf "é€𝔸x" then 10 else 0) +
    (if "abc".isPrefixOf "ab" then 100 else 0)
  let step := ((⟨3⟩ : String.Pos.Raw) + 'é' + '€' + '𝔸' + 'a').byteIdx
  lens + parts.length * 1000000 + pre * 100000 + step * 1000 + posDiff 9 4 + posDiff 4 9 +
    posFold (·.unoffsetBy ·) [30, 50, 40]

-- `++` and `+` inside lambdas, with a generic definition of this module beside them. The generic definition makes
-- the exporter compile the entry a second time (then with it specialized); the lambdas lifted the first time come
-- back with their parent although nothing refers to them, and are left out: the instances reach them as parameters
-- no call names, so each was refused. The second function hands an instance down through nested lambdas.
@[noinline] def showTwice {α : Type} [ToString α] (x : α) : String := toString x ++ toString x

def runLamAppend : Nat :=
  let parts := [3, 14, 159].map (fun n => showTwice n ++ "-" ++ toString (n + 1))
  let all := parts.foldl (fun acc p => acc ++ p ++ ";") ""
  let sums := [1, 2, 3].map (fun a => ([10, 20].map (fun b => ([100, 200].map (fun c => a + b + c)).foldl (· + ·) 0)).foldl (· + ·) a)
  all.length * 10000 + sums.foldl (· + ·) 0 + (showTwice (parts.length + 4)).length

-- Int and Nat arithmetic around 2^63, where the runtime's word form of a number ends: sums, differences, products,
-- quotients, remainders and comparisons of every pair of values at and beside that edge (negative ones too, and a
-- divisor of 0), powers that just fit a word and just do not, and a scan of text of 1 to 4 byte characters by
-- `String.get` and `String.next`.
def intMix (acc x : Int) : Int := (acc * 31 + x) % 1000000007

@[noinline] def natPow (a b : Nat) : Nat := a ^ b

def edgeInts (k : Int) : List Int :=
  let b : Int := 2147483648 * 2147483648 * k  -- 2^63 when k = 2
  [0, 1, 5, b - 1, b, b - 2, b + 1, -1, -5, -b, 1 - b, 3037000499, 3037000500, 4294967296, b / 2, b / 2 - 1, -7]

def edgeFold (xs : List Int) : Int :=
  xs.foldl (fun acc x => xs.foldl (fun acc y =>
    let acc := intMix acc (x + y)
    let acc := intMix acc (x - y)
    let acc := intMix acc (x * y)
    let acc := intMix acc (x / y)
    let acc := intMix acc (x % y)
    intMix acc ((if x < y then 1 else 0) + (if x ≤ y then 2 else 0) + (if x = y then 4 else 0))) acc) 0

def scanChars (s : String) : Nat → String.Pos.Raw → Nat → Nat
  | 0, _, acc => acc
  | fuel + 1, p, acc => scanChars s fuel (String.Pos.Raw.next s p) ((acc * 33 + (String.Pos.Raw.get s p).toNat + p.byteIdx) % 1000003)

def runIntEdges : Nat :=
  let pows := [natPow 2 62, natPow 2 63, natPow 2 64, natPow 3 39, natPow 3 40, natPow 7 22, natPow 7 23, natPow 0 0,
    natPow 0 5, natPow 1 100, natPow 3037000499 2, natPow 3037000500 2, natPow 2097152 3, natPow 2097151 3, natPow 10 0]
  let ph := pows.foldl (fun acc p => (acc * 31 + p) % 1000000007) 0
  (edgeFold (edgeInts 2)).toNat + ph * 3 + scanChars "a€b𝔸é-z" 9 0 0 * 7 + scanChars "a€b𝔸é-z" 3 ⟨2⟩ 0

-- Tables. `Array.replicate n v` is one allocation whose slots share `v` (a list here, so it is counted n times, and not at
-- all for n = 0); a fold whose accumulator is an array, updated by the folded function; and a structure inside a
-- structure whose array is updated through `{ s with .. }`, where the exporter brings the projections together so
-- that the outer structures are given up before the update. The answers are what they are with or without the
-- updates in place; the autograd suite's instruction counts are what holds those.
structure TabInner where
  cells : Array (List Nat)
  tag : Nat
  note : String

structure TabOuter where
  name : String
  inner : TabInner
  count : Nat

def tabPut (t : TabOuter) (k v : Nat) : TabOuter :=
  let h := k % t.inner.cells.size
  let old := t.inner.cells.getD h []
  { t with inner := { t.inner with cells := t.inner.cells.set! h (v :: old) }, count := t.count + 1 }

def tabAdd (cells : Array (List Nat)) (k : Nat) : Array (List Nat) :=
  let h := k % cells.size
  let old := cells.getD h []
  (cells.set! h []).set! h (k :: old)

def runTables : Nat :=
  let shared : List Nat := [7, 8]
  let a := Array.replicate 5 shared
  let b := a.set! 2 (1 :: a.getD 2 [])
  let none : Array (List Nat) := Array.replicate 0 shared
  let t0 : TabOuter := { name := "t", inner := { cells := Array.replicate 16 [], tag := 3, note := "n" }, count := 0 }
  let t1 := (List.range 40).foldl (fun t k => tabPut t (k * 7) k) t0
  let c := (List.range 50).foldl tabAdd (Array.replicate 8 [])
  let sizes := c.toList.map List.length
  let sum (l : List (List Nat)) := l.foldl (fun acc x => acc * 3 + x.foldl (· + ·) x.length) 0
  (sum a.toList + sum b.toList * 5 + none.size + sum t1.inner.cells.toList % 1000003 + t1.count * 11 + t1.inner.tag +
    t1.name.length + t1.inner.note.length + sum c.toList % 1000003 + sizes.foldl (· + ·) 0 + shared.length) % 1000000007

-- A function that is generic in its monad, run in `StateM`: it reads the `Monad` dictionary it is handed (its
-- `bind`, `pure`, `map`, `<*>`, `<*`, `*>`), so the caller builds that dictionary as a value. `tickTwice` is a
-- `modify` applied to the state at once (the function takes the state as its last parameter).
@[noinline] def genStep {m : Type → Type} [Monad m] (tick : Nat → m Nat) (k : Nat) : m Nat := do
  let a ← tick k
  let b ← (· * 3) <$> tick (a + 1)
  let c ← (fun x y => x * 5 + y) <$> tick b <*> tick (b + 2)
  let d ← tick c <* tick 1
  let e ← tick 2 *> tick d
  pure (a + b + c + d + e)

@[noinline] def genLoop {m : Type → Type} [Monad m] (tick : Nat → m Nat) : Nat → Nat → m Nat
  | 0, acc => pure acc
  | n + 1, acc => do
    let v ← genStep tick n
    genLoop tick n ((acc * 31 + v) % 1000003)

@[noinline] def tickState (k : Nat) : StateM Nat Nat := fun s => ((s + k) % 1009, (s * 7 + k + 1) % 100003)

@[noinline] def tickTwice (k : Nat) : StateM Nat Unit := modify fun s => (s * 3 + k) % 100003

def runGenericMonad : Nat :=
  let act : StateM Nat Nat := do
    tickTwice 5
    let r ← genLoop tickState 6 0
    tickTwice r
    pure r
  let (r, s) := act 11
  r * 100003 + s

-- `==` and `!=` on `String.Pos.Raw` (a position is its byte index): the scan stops where two positions are equal.
def posScan (s : String) : Nat → String.Pos.Raw → Nat → Nat
  | 0, _, acc => acc
  | fuel + 1, p, acc =>
    if p == s.rawEndPos then acc * 2 + 1
    else if p != (s.find 'b').offset then posScan s fuel (String.Pos.Raw.next s p) (acc * 3 + 1)
    else posScan s fuel (String.Pos.Raw.next s p) (acc * 5 + 2)

-- `++` at an `Append` instance of the program, applied and as a function (folded over a list): the instance is
-- its `append` function.
structure Tally where
  n : Nat
  log : String

instance : Append Tally := ⟨fun a b => ⟨a.n * 10 + b.n, a.log ++ "+" ++ b.log⟩⟩

@[noinline] def tallyOf (k : Nat) : Tally := ⟨k % 10, toString k⟩

@[noinline] def tallyAll {α : Type} [Append α] (xs : List α) (z : α) : α := xs.foldl (· ++ ·) z

def runAppendInst : Nat :=
  let a := tallyOf 3 ++ tallyOf 14 ++ tallyOf 159
  let b := tallyAll ((List.range 5).map tallyOf) (tallyOf 7)
  a.n * 1000000 + b.n * 100 + a.log.length * 10 + b.log.length + posScan "aé€b𝔸c" 20 0 0 % 1000 * 1000000000

-- `repr`: Lean's own `Std.Format` and its pretty printer, lowered (the `MonadPrettyFormat` dictionary of `StateM`,
-- `Std.Format.be` generic in its monad, `++` on `Format`). The text is hashed; the differential suite compares it.
structure RPt where
  x : Nat
  y : Int
  deriving Repr

inductive RKind where
  | plain | wide (w : Nat) | boxed (inner : RKind)
  deriving Repr

def strHash (s : String) : Nat := s.foldl (fun acc c => (acc * 131 + c.toNat) % 1000000007) 7

def runRepr : Nat :=
  let pts := (List.range 30).map (fun k => RPt.mk (k * 1000003) ((k : Int) - 15))
  let parts := [reprStr 42, reprStr (-42 : Int), reprStr true, reprStr 'c', reprStr "a\"b\n", reprStr (some 3),
    reprStr (3, "x", false), reprStr [1, 2, 3], reprStr pts, reprStr (RKind.boxed (RKind.wide 9)), reprStr RKind.plain,
    (repr pts).pretty 50, reprStr ([] : List Nat), reprStr [some (-1 : Int), none]]
  parts.foldl (fun acc p => (acc * 1009 + strHash p + p.length) % 1000000007) 0
