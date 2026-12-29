import Autograd
import Std.Data.HashMap

/-!
`onnx_autograd_check FILE...`: the ONNX nodes `Autograd/Emit.lean` writes for a gradient, run and compared with the
gradient they are written from.

`backward_correct` is about the instructions `backward` emits. What a caller gets, with an `emit` line, is those
instructions turned into ONNX nodes by `emitOnnx`: 900 lines no theorem covers, where one instruction becomes several
nodes, a broadcast is left to the node that reads it, a constant is shared, and what no wanted gradient reads is left
out. So there is no reading the nodes back into the instructions and comparing: the two are compared by what they
compute.

For a program, with integers chosen for its inputs and for the seed:

1. the forward instructions and then the instructions of `backward` are run by `evalOp`, the meaning the theorem
   gives them (`Autograd/Graph.lean`), over the integers;
2. the lines of `emitOnnx` are run by the evaluator below, which knows ONNX's rules for the nodes the emitter uses
   (broadcasting, `Reshape`'s 0 and -1, `ReduceSum`, `Gather`, `Slice`, `Pad`, `Concat`, `MatMul` on stacks of
   matrices) and nothing of the instructions. It reads the caller's tensors (the forward values that have a name)
   and the seed from run 1;
3. each `grad INPUT NAME` line must name a tensor equal, entry by entry, to the adjoint of INPUT in run 1; `grad
   INPUT -` must be an input no adjoint reaches.

The integers are exact, so equal means equal. The functions the theorem leaves open (`exp`, `tanh`, `recip`, the
constants, `softmax`, ...) are given arbitrary integer values, the same in both runs: `backward_correct` holds for any
choice of them, and the emitter writes each as the node of that name, so nothing is lost but the check that `Tanh` is
the hyperbolic tangent. `relu`, `sign`, `abs` and the maximum are the real ones, since the emitter builds them out of
comparisons.

This is a test at one point, not a proof: a wrong node that agrees with the right one for these inputs passes. It is
not in the answer's path either: `onnx_autograd` and the library do not run it. A size only known at run time is given
a number (`sizes`): the instructions are run with it in place of the size's code (`Op.mapDims`, as in
`backward_correct_sym`), and the nodes read it off the tensors.
-/

namespace Nfcxx.Autograd.Check

open Nfcxx.Autograd

/-! ### The integers, and the functions left open -/

instance : CRing Int where
  zero := 0
  one := 1
  add := Int.add
  mul := Int.mul
  neg := Int.neg
  add_assoc := Int.add_assoc
  add_comm := Int.add_comm
  add_zero := Int.add_zero
  add_neg := Int.add_right_neg
  mul_assoc := Int.mul_assoc
  mul_comm := Int.mul_comm
  mul_one := Int.mul_one
  mul_add := Int.mul_add

/-- An arbitrary function of an integer, with small values. -/
def mix (c k x : Int) : Int := (x * c + k) % 2003 - 1001

/-- The stand-in for `1 / x`. It is 1 at 1: the emitter divides by a count that is 1 when no two entries tie. -/
def recipZ (x : Int) : Int := if x = 1 then 1 else mix 37 11 x

def textHash (s : String) : Int :=
  mix 1 0 (Int.ofNat (s.foldl (fun a ch => (a * 131 + ch.toNat) % 1000003) 7))

/-- The integer a constant's description stands for, in both runs. -/
def constZ (desc : String) : Int :=
  if desc.startsWith "recip:" then
    match (desc.drop 6).toNat? with
    | some n => recipZ n
    | none => textHash desc
  else if desc.startsWith "float:" then
    match (desc.drop 6).toInt? with
    | some n => n
    | none => textHash desc
  else if desc.startsWith "cast:" then 1
  else if desc == "min" then -1000000007
  else
    match desc.toInt? with
    | some n => n
    | none => textHash desc

def setAt : List Nat → Nat → Nat → List Nat
  | [], _, _ => []
  | _ :: xs, 0, v => v :: xs
  | x :: xs, i + 1, v => x :: setAt xs i v

/-- Every index that agrees with `ix` off the axes `axes`, the sizes being `s`. -/
def fibre (s : Shape) : List Nat → Idx → List Idx
  | [], ix => [ix]
  | a :: as, ix => (List.range (s.getD a 1)).flatMap fun j => fibre s as (setAt ix a j)

def maxOf : List Int → Int
  | [] => 0
  | x :: xs => xs.foldl (fun m y => if m < y then y else m) x

def softmaxZ (c k : Int) (axis n : Nat) (x : T Int) : T Int := fun ix =>
  (List.range n).foldl (fun acc j => acc + mix c k (x (setAt ix axis j))) (2 * x ix)

def rmaxZ (sa t : Shape) (x : T Int) : T Int := fun ix =>
  maxOf ((fibre t (reducedAxes sa t 0 []) ix).map x)

/-- 1 where the maximum is attained, shared between the places that attain it, as the emitter writes it. -/
def rmaxselZ (sa t : Shape) (x : T Int) : T Int := fun ix =>
  let axes := reducedAxes sa t 0 []
  let vals := (fibre t axes ix).map x
  let m := maxOf vals
  let equal : Int := if x ix < m then 0 else 1
  if axes.isEmpty then equal
  else equal * recipZ (Int.ofNat (vals.filter (fun v => !(v < m))).length)

def fnsZ (konst : Nat → Int) : Fns Int where
  exp := mix 3 2
  tanh := mix 5 1
  sigmoid := mix 7 4
  relu := fun x => if 0 < x then x else 0
  sign := fun x => if 0 < x then 1 else if x < 0 then -1 else 0
  recip := recipZ
  sqrt := mix 11 3
  log := mix 13 5
  konst := konst
  softmax := fun sa t x => softmaxZ 17 6 (firstDiff sa t 0) (t.getD (firstDiff sa t 0) 1) x
  logsoftmax := fun sa t x => softmaxZ 19 8 (firstDiff sa t 0) (t.getD (firstDiff sa t 0) 1) x
  rmax := rmaxZ
  rmaxsel := rmaxselZ
  abs := fun x => if x < 0 then -x else x
  erf := mix 23 9
  softplus := mix 29 10

/-! ### Tensors with their entries written out -/

structure Ten where
  shape : Shape
  data : Array Int
  deriving BEq, Inhabited

def count (s : Shape) : Nat := s.foldl (· * ·) 1

def flat : Shape → Idx → Nat → Nat
  | d :: ds, i :: ix, acc => flat ds ix (acc * d + i)
  | _, _, acc => acc

def unflat : List Nat → Nat → Idx → Idx
  | [], _, acc => acc
  | d :: ds, n, acc => unflat ds (n / d) ((n % d) :: acc)

def inShape : Shape → Idx → Bool
  | [], [] => true
  | d :: ds, i :: ix => decide (i < d) && inShape ds ix
  | _, _ => false

/-- Every index of a shape, the last axis fastest. -/
def indices (s : Shape) : List Idx := (List.range (count s)).map fun n => unflat s.reverse n []

def tab (s : Shape) (f : T Int) : Ten := { shape := s, data := ((indices s).map f).toArray }

def Ten.at (t : Ten) : T Int := fun ix => if inShape t.shape ix then t.data.getD (flat t.shape ix 0) 0 else 0

/-! ### Run 1: the instructions, by `evalOp` -/

def runOps (F : Fns Int) (shp : Nat → Shape) : List Op → Nat → Array Ten → Array Ten
  | [], _, vals => vals
  | op :: ops, n, vals =>
    let env : Nat → T Int := fun j => (vals.getD j default).at
    runOps F shp ops (n + 1) (vals.push (tab (shp n) (evalOp F env op)))

/-- The entries chosen for input (or seed) `j`. -/
def chosen (j : Nat) (s : Shape) : Ten :=
  { shape := s
    data := ((List.range (count s)).map fun i =>
      (Int.ofNat ((j * 7919 + i * 104729 + 13) * 2654435761 % 1999) - 999 : Int)).toArray }

/-! ### Run 2: the lines of `emitOnnx`, by ONNX's rules -/

abbrev Env := Std.HashMap String Ten

def bshape (a b : Shape) : Shape :=
  let n := max a.length b.length
  let pa := List.replicate (n - a.length) 1 ++ a
  let pb := List.replicate (n - b.length) 1 ++ b
  List.zipWith (fun x y => if x = 1 then y else x) pa pb

/-- Entry `ix` of `t` broadcast to a shape of the rank of `ix`. -/
def bget (t : Ten) (ix : Idx) : Int :=
  let own := ix.drop (ix.length - t.shape.length)
  t.at (List.zipWith (fun d i => if d = 1 then 0 else i) t.shape own)

def binary (f : Int → Int → Int) (a b : Ten) : Ten :=
  tab (bshape a.shape b.shape) fun ix => f (bget a ix) (bget b ix)

def unary (f : Int → Int) (a : Ten) : Ten := { shape := a.shape, data := a.data.map f }

def attr (attrs : String) (key : String) : Option String :=
  (attrs.splitOn ";").findSome? fun kv =>
    if kv.startsWith (key ++ "=") then some (kv.drop (key.length + 1)) else none

def attrInts (attrs key : String) : Except String (List Int) :=
  match attr attrs key with
  | none => .error ("no attribute " ++ key)
  | some v =>
    (v.splitOn ",").mapM fun w =>
      match w.toInt? with
      | some n => .ok n
      | none => .error ("attribute " ++ key ++ "=" ++ v)

def axisOf (rank : Nat) (a : Int) : Nat := if a < 0 then (a + Int.ofNat rank).toNat else a.toNat

def dropAxes (s : Shape) (axes : List Nat) : Shape :=
  (s.enum.filter fun (i, _) => !axes.contains i).map (·.2)

def insertZeros : Nat → List Nat → Idx → Nat → Idx
  | 0, _, _, _ => []
  | rank + 1, axes, ix, i =>
    if axes.contains i then 0 :: insertZeros rank axes ix (i + 1)
    else ix.headD 0 :: insertZeros rank axes ix.tail (i + 1)

def reduce (f : List Int → Int) (a : Ten) (axes : List Nat) (keep : Bool) : Ten :=
  let kept := (a.shape.enum.map fun (i, d) => if axes.contains i then 1 else d)
  let value := fun (ix : Idx) => f ((fibre a.shape axes ix).map a.at)
  if keep then tab kept value
  else tab (dropAxes a.shape axes) fun ix => value (insertZeros a.shape.length axes ix 0)

def matmul (a b : Ten) : Except String Ten :=
  if a.shape.length < 2 || b.shape.length < 2 then .error "MatMul of a vector"
  else
    let ra := a.shape.length
    let rb := b.shape.length
    let batch := bshape (a.shape.take (ra - 2)) (b.shape.take (rb - 2))
    let m := a.shape.getD (ra - 2) 1
    let k := a.shape.getD (ra - 1) 1
    let c := b.shape.getD (rb - 1) 1
    if b.shape.getD (rb - 2) 1 != k then .error "MatMul: the inner sizes differ"
    else
      let nb := batch.length
      .ok (tab (batch ++ [m, c]) fun ix =>
        let bi := ix.take nb
        let i := ix.getD nb 0
        let j := ix.getD (nb + 1) 0
        (List.range k).foldl (fun acc l => acc + bget a (bi ++ [i, l]) * bget b (bi ++ [l, j])) 0)

def transpose (a : Ten) (perm : List Nat) : Ten :=
  tab (perm.map fun q => a.shape.getD q 1) fun ix =>
    a.at ((List.range a.shape.length).map fun q => ix.getD (perm.indexOf q) 0)

def reshape (a : Ten) (want : List Int) : Except String Ten :=
  let fixed := want.enum.map fun (i, w) => if w = 0 then Int.ofNat (a.shape.getD i 1) else w
  let known := (fixed.filter (· ≥ 0)).foldl (fun acc w => acc * w.toNat) 1
  let shape := fixed.map fun w => if w < 0 then (if known = 0 then 0 else count a.shape / known) else w.toNat
  if count shape != count a.shape then .error "Reshape: the sizes do not multiply to the same count"
  else .ok { shape := shape, data := a.data }

def gather (a idx : Ten) : Ten :=
  let lead := a.shape.dropLast
  tab (lead ++ idx.shape) fun ix =>
    let i := idx.at (ix.drop lead.length)
    let n := a.shape.getLastD 1
    a.at (ix.take lead.length ++ [axisOf n i])

def slice (a : Ten) (start stop : Int) (axis : Nat) : Ten :=
  let d := Int.ofNat (a.shape.getD axis 1)
  let clamp := fun (v : Int) => let w := if v < 0 then v + d else v; if w < 0 then 0 else if d < w then d else w
  let b := (clamp start).toNat
  let e := (clamp stop).toNat
  tab (setAt a.shape axis (e - b)) fun ix => a.at (setAt ix axis (ix.getD axis 0 + b))

def pad (a : Ten) (pads : List Int) : Ten :=
  let r := a.shape.length
  let before := (pads.take r).map Int.toNat
  let after := (pads.drop r).map Int.toNat
  let shape := (List.zip a.shape (List.zip before after)).map fun (d, b, e) => b + d + e
  tab shape fun ix =>
    if (List.zip ix before).all (fun (i, b) => decide (b ≤ i)) then a.at (List.zipWith (· - ·) ix before) else 0

def concat (ts : List Ten) (axis : Nat) : Except String Ten :=
  match ts with
  | [] => .error "Concat of nothing"
  | t :: rest =>
    .ok (rest.foldl (fun acc u =>
      let n := acc.shape.getD axis 1
      tab (setAt acc.shape axis (n + u.shape.getD axis 1)) fun ix =>
        let i := ix.getD axis 0
        if i < n then acc.at ix else u.at (setAt ix axis (i - n))) t)

def need (env : Env) (name : String) : Except String Ten :=
  match env.get? name with
  | some t => .ok t
  | none => .error ("a node reads " ++ name ++ ", which nothing gives")

def intsOf (t : Ten) : List Int := t.data.toList

def node (env : Env) (op : String) (ins : List String) (attrs : String) : Except String Ten := do
  let ts ← ins.mapM (need env)
  let truth := fun (b : Bool) => (if b then 1 else 0 : Int)
  match op, ts with
  | "Add", [a, b] => pure (binary (· + ·) a b)
  | "Sub", [a, b] => pure (binary (· - ·) a b)
  | "Mul", [a, b] => pure (binary (· * ·) a b)
  | "Div", [a, b] => pure (binary (fun x y => x * recipZ y) a b)
  | "Greater", [a, b] => pure (binary (fun x y => truth (decide (y < x))) a b)
  | "Less", [a, b] => pure (binary (fun x y => truth (decide (x < y))) a b)
  | "Neg", [a] => pure (unary (- ·) a)
  | "Identity", [a] => pure a
  | "Cast", [a] => pure a
  | "Exp", [a] => pure (unary (mix 3 2) a)
  | "Tanh", [a] => pure (unary (mix 5 1) a)
  | "Sigmoid", [a] => pure (unary (mix 7 4) a)
  | "Sqrt", [a] => pure (unary (mix 11 3) a)
  | "Log", [a] => pure (unary (mix 13 5) a)
  | "Erf", [a] => pure (unary (mix 23 9) a)
  | "Softplus", [a] => pure (unary (mix 29 10) a)
  | "Abs", [a] => pure (unary (fun x => if x < 0 then -x else x) a)
  | "MatMul", [a, b] => matmul a b
  | "Transpose", [a] => do
    let perm ← attrInts attrs "perm"
    pure (transpose a (perm.map Int.toNat))
  | "Reshape", [a, s] => reshape a (intsOf s)
  | "ReduceSum", [a, ax] =>
    pure (reduce (fun l => l.foldl (· + ·) 0) a ((intsOf ax).map (axisOf a.shape.length))
      (attr attrs "keepdims" != some "0"))
  | "ReduceMax", [a] => do
    let ax ← attrInts attrs "axes"
    pure (reduce maxOf a (ax.map (axisOf a.shape.length)) (attr attrs "keepdims" != some "0"))
  | "Gather", [a, idx] =>
    if attr attrs "axis" != some "-1" then throw "Gather along another axis than the last" else pure (gather a idx)
  | "Slice", [a, starts, ends, axes] =>
    match intsOf starts, intsOf ends, intsOf axes with
    | [s], [e], [ax] => pure (slice a s e (axisOf a.shape.length ax))
    | _, _, _ => throw "Slice of more than one axis"
  | "Pad", [a, pads] => pure (pad a (intsOf pads))
  | "Concat", ts => do
    let ax ← attrInts attrs "axis"
    concat ts (axisOf (ts.headD default).shape.length (ax.headD 0))
  | "Softmax", [a] => do
    let ax ← attrInts attrs "axis"
    let axis := axisOf a.shape.length (ax.headD 0)
    pure (tab a.shape (softmaxZ 17 6 axis (a.shape.getD axis 1) a.at))
  | "LogSoftmax", [a] => do
    let ax ← attrInts attrs "axis"
    let axis := axisOf a.shape.length (ax.headD 0)
    pure (tab a.shape (softmaxZ 19 8 axis (a.shape.getD axis 1) a.at))
  | _, _ => throw ("no rule here for the node " ++ op ++ " of " ++ toString ins.length ++ " inputs")

def dimsOf (w : String) : Except String Shape :=
  if w == "" then .ok []
  else (w.splitOn ",").mapM fun d => match d.toNat? with
    | some n => .ok n
    | none => .error ("a size that is not a number: " ++ d)

def words (s : String) : List String := (s.splitOn " ").filter (· != "")

/-- One line of the answer; a `grad` line is kept for the end. -/
def line (st : Env × List (String × String)) (l : String) : Except String (Env × List (String × String)) := do
  let (env, grads) := st
  let bar := l.splitOn "|"
  let head := words (bar.headD "")
  let tail := "|".intercalate bar.tail
  match head with
  | "node" :: op :: out :: ins =>
    let t ← (node env op ins tail).mapError (· ++ " (" ++ l.take 80 ++ ")")
    pure (env.insert out t, grads)
  | ["init", name, "ones", dims] =>
    let s ← dimsOf dims
    pure (env.insert name { shape := s, data := mkArray (count s) 1 }, grads)
  | ["init", name, "i64", dims] =>
    let s ← dimsOf dims
    let vals ← (words tail).mapM fun w => match w.toInt? with
      | some n => pure n
      | none => throw ("an int64 that is not a number: " ++ w)
    if vals.length != count s then throw ("init " ++ name ++ ": " ++ toString vals.length ++ " values") else
    pure (env.insert name { shape := s, data := vals.toArray }, grads)
  | "init" :: name :: "f32" :: dims =>
    let s ← dimsOf (dims.headD "")
    let vals := (words tail).map constZ
    if vals.length != count s then throw ("init " ++ name ++ ": " ++ toString vals.length ++ " values") else
    pure (env.insert name { shape := s, data := vals.toArray }, grads)
  | ["grad", input, name] => pure (env, (input, name) :: grads)
  | "assume" :: _ => pure st
  | [] => pure st
  | _ => throw ("a line this check does not know: " ++ l.take 80)

/-! ### The comparison -/

inductive Outcome where
  | checked (grads nodes : Nat)
  | skipped (why : String)

def firstDifference (a b : Ten) : String :=
  if a.shape != b.shape then "shape " ++ toString a.shape ++ ", proved " ++ toString b.shape
  else
    match (List.range a.data.size).find? (fun i => a.data.getD i 0 != b.data.getD i 0) with
    | some i => "entry " ++ toString (unflat a.shape.reverse i []) ++ " is " ++ toString (a.data.getD i 0) ++
        ", proved " ++ toString (b.data.getD i 0)
    | none => "nothing"

/-- The size chosen for each size only known at run time: 2 or more, and `L-1` one less than `L`. -/
def sizes (syms : Array String) : Nat → Nat :=
  let atoms := syms.toList.map atomOf
  let room := atoms.foldl (fun m a => max m a.2.2) 0
  fun x =>
    let (u, plus, minus) := atomOf (syms.getD x "")
    let base := (findSym syms.toList u 0).getD x
    2 + room + base % 3 + plus - minus

def zInt (z : Z) : Int := if z.1 then -Int.ofNat z.2 else Int.ofNat z.2

/-- Run 2 and the comparison; an error here is a difference. -/
def compare (d : Diff) (seed : String) (lines : List String) : Except String Outcome := do
  let p := d.p
  let N := d.N
  let ρ := sizes p.syms
  let f := codeVal symBase (fun n => p.monos.getD (n - symBase) (0, [])) ρ
  let shp := fun j => (shpOf d.all j).map f
  let konst := fun kid =>
    let desc := p.consts.getD kid "?"
    if desc.startsWith "recip:" && !isDigits (desc.drop 6) then
      recipZ (Int.ofNat ((monoOfText p ((desc.drop 6).splitOn "*") (1, [])).eval ρ))
    else constZ desc
  let F := fnsZ konst
  -- The caller's integer constants, and the inputs; an input the translation added (the 0 and 1 of a condition) is
  -- what its nodes make it.
  let ints : Env := p.ox.ints.foldl (fun env (name, dims, vals) =>
    env.insert name { shape := dims, data := (vals.map zInt).toArray }) {}
  let firstInputs : Env := (List.range p.nin).foldl (fun env j => env.insert (p.names.getD j "") (chosen j (shp j))) ints
  let (added, _) ← p.ox.prelude.reverse.foldlM line (firstInputs, [])
  let inputs := ((List.range p.nin).map fun j => (added.get? (p.names.getD j "")).getD (chosen j (shp j))).toArray
  -- Run 1.
  let forward := runOps F shp (p.ops.toList.map (Op.mapDims f)) p.nin inputs
  let vals := runOps F shp (d.code.map (Op.mapDims f)) (N + 1) (forward.push (chosen N (shp N)))
  -- Run 2: the caller's tensors are the forward values that have a name.
  let named : Env := (List.range N).foldl (fun env j =>
    let name := p.names.getD j ""
    if isAdded name then env else env.insert name (vals.getD j default)) ints
  let (env, grads) ← lines.foldlM line (named.insert seed (vals.getD N default), [])
  for (input, name) in grads do
    let some j := lookupName p input | throw ("grad of " ++ input ++ ", which the program does not have")
    match d.st.adj j, name with
    | none, "-" => pure ()
    | none, _ => throw ("grad " ++ input ++ " " ++ name ++ ": the proved sweep has no adjoint for it")
    | some _, "-" => throw ("grad " ++ input ++ " -: the proved sweep has an adjoint for it")
    | some a, _ =>
      let got ← need env name
      let want := vals.getD a default
      if got != want then
        throw ("the gradient of " ++ input ++ " (" ++ name ++ ") differs from the proved one: " ++
          firstDifference got want)
  return .checked grads.length (lines.filter (·.startsWith "node")).length

def check (text : String) : Except String Outcome :=
  match analyze text with
  | .error e => .ok (.skipped ("no answer (" ++ e ++ ")"))
  | .ok d =>
    match d.p.emit with
    | none => .ok (.skipped "no emit line: the answer is instructions, not ONNX nodes")
    | some seed =>
      match emitOnnx d seed with
      | .error e => .ok (.skipped ("no answer (" ++ e ++ ")"))
      | .ok lines => compare d seed lines

end Nfcxx.Autograd.Check

open Nfcxx.Autograd.Check in
def main (args : List String) : IO UInt32 := do
  if args.isEmpty then
    IO.eprintln "usage: onnx_autograd_check FILE..."
    return 2
  let mut bad := 0
  let mut done := 0
  let mut skipped := 0
  for file in args do
    match check (← IO.FS.readFile file) with
    | .ok (.checked g n) =>
      done := done + 1
      IO.println s!"ok {file}: {g} gradients from {n} nodes equal the proved ones"
    | .ok (.skipped why) =>
      skipped := skipped + 1
      IO.println s!"skipped {file}: {why}"
    | .error e =>
      bad := bad + 1
      IO.println s!"FAIL {file}: {e}"
  IO.println s!"{done} checked, {skipped} skipped, {bad} failed"
  return (if bad == 0 then 0 else 1)
