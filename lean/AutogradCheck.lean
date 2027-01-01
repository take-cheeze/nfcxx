import Autograd
import Std.Data.HashMap

/-!
`onnx_autograd_check FILE...`: the two unproved ends of the proved autograd, each run against the proved middle.

`backward_correct` is about a list of instructions: for a program of them, the instructions `backward` emits compute
the adjoint. A caller has ONNX nodes and gets ONNX nodes. The way in (`Autograd/Onnx.lean`, `Text.lean`) rewrites
the caller's nodes into instructions, and the way out (`Emit.lean`) writes the emitted instructions as nodes; no
theorem covers either, and neither can be compared with the instructions as text: one node is several instructions,
one instruction several nodes, a broadcast is left to the node that reads it, a constant is shared, and what no
wanted gradient reads is left out. So both are compared by what they compute.

For a program, with integers chosen for its inputs and for the seed:

1. the forward instructions and then the instructions of `backward` are run by `evalOp`, the meaning the theorem
   gives them (`Autograd/Graph.lean`), over the integers;
2. the lines of `emitOnnx` are run by the evaluator below, which knows ONNX's rules for the nodes the emitter uses
   (broadcasting, `Reshape`'s 0 and -1, `ReduceSum`, `Gather`, `Slice`, `Pad`, `Concat`, `MatMul` on stacks of
   matrices) and nothing of the instructions. It reads the caller's tensors (the forward values that have a name)
   and the seed from run 1;
3. each `grad INPUT NAME` line must name a tensor equal, entry by entry, to the adjoint of INPUT in run 1; `grad
   INPUT -` must be an input no adjoint reaches.
4. each of the caller's nodes (the `onnx` lines) is run as ONNX defines its operator, on the program's own values
   of its operands, and what it gives must be equal to the program's value of that name ("The way in", below).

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

/-- The stand-in for `exp`. It is 1 at 0: `Elu` is read as `relu x + alpha * (exp (-relu (-x)) - 1)`. -/
def expZ (x : Int) : Int := if x = 0 then 1 else mix 3 2 x

/-- The stand-in for `1 / x`. It is 1 at 1: the emitter divides by a count that is 1 when no two entries tie. -/
def recipZ (x : Int) : Int := if x = 1 then 1 else mix 37 11 x

def textHash (s : String) : Int :=
  mix 1 0 (Int.ofNat (s.foldl (fun a ch => (a * 131 + ch.toNat) % 1000003) 7))

/-- The integer a constant's description stands for, in both runs. -/
def constZ (desc : String) : Int :=
  if desc.startsWith "recip:" then
    match (desc.drop 6).copy.toNat? with
    | some n => recipZ n
    | none => textHash desc
  else if desc == "float:3.4028234663852886e+38" then 1000000000000000
  else if desc.startsWith "float:" then
    match (desc.drop 6).copy.toInt? with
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
  exp := expZ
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
    if kv.startsWith (key ++ "=") then some (kv.drop (key.length + 1)).copy else none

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
  (s.zipIdx.filter fun (_, i) => !axes.contains i).map (·.1)

def insertZeros : Nat → List Nat → Idx → Nat → Idx
  | 0, _, _, _ => []
  | rank + 1, axes, ix, i =>
    if axes.contains i then 0 :: insertZeros rank axes ix (i + 1)
    else ix.headD 0 :: insertZeros rank axes ix.tail (i + 1)

def reduce (f : List Int → Int) (a : Ten) (axes : List Nat) (keep : Bool) : Ten :=
  let kept := (a.shape.zipIdx.map fun (d, i) => if axes.contains i then 1 else d)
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
    a.at ((List.range a.shape.length).map fun q => ix.getD (perm.idxOf q) 0)

def reshape (a : Ten) (want : List Int) : Except String Ten :=
  let fixed := want.zipIdx.map fun (w, i) => if w = 0 then Int.ofNat (a.shape.getD i 1) else w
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
  | "Exp", [a] => pure (unary expZ a)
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
    let t ← (node env op ins tail).mapError (· ++ " (" ++ (l.take 80).copy ++ ")")
    pure (env.insert out t, grads)
  | ["init", name, "ones", dims] =>
    let s ← dimsOf dims
    pure (env.insert name { shape := s, data := Array.replicate (count s) 1 }, grads)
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
  | _ => throw ("a line this check does not know: " ++ (l.take 80).copy)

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

/-- The same for the way in: the program's value against what the ONNX operator gives. -/
def differenceFrom (program onnx : Ten) : String :=
  if program.shape != onnx.shape then "shape " ++ toString program.shape ++ ", by ONNX " ++ toString onnx.shape
  else
    match (List.range program.data.size).find? (fun i => program.data.getD i 0 != onnx.data.getD i 0) with
    | some i => "entry " ++ toString (unflat program.shape.reverse i []) ++ " is " ++
        toString (program.data.getD i 0) ++ ", by ONNX " ++ toString (onnx.data.getD i 0)
    | none => "nothing"

/-! ### The way in: the caller's ONNX nodes, by ONNX's rules

`Onnx.lean` and `Text.lean` turn the caller's nodes into the instructions: a `Gemm` into transposes, a product and a
sum, a `Conv` into a read through the table of its windows and a product, a slice into a table. Nothing proved is
about that. Here each `onnx` line is run as ONNX defines the operator, on the tensors of run 1, and every tensor a
node gives that the program has under the same name must be equal to the program's.

The conventions of the integers are the ones above: `a / b` is `a * recip b`, a mean is the sum times `recip n`, and
`Sqrt`, `Exp` and the others are the arbitrary functions. An operator or attribute with no rule here is not checked,
and said so.
-/

structure ONode where
  op : String
  outs : List String
  ins : List String
  attrs : List String

/-- A reason that starts with this is "not checked", not a difference. -/
def noRule (what : String) : String := "norule: " ++ what

def aFind (n : ONode) (key : String) : Option String :=
  n.attrs.findSome? fun w => if w.startsWith (key ++ "=") then some (w.drop (key.length + 1)).copy else none

def aInts (n : ONode) (key : String) : Except String (Option (List Int)) :=
  match aFind n key with
  | none => pure none
  | some v =>
    let body := if v.startsWith "is:" then some (v.drop 3).copy else if v.startsWith "i:" then some (v.drop 2).copy else none
    match body with
    | none => throw (noRule ("attribute " ++ key ++ "=" ++ v))
    | some t =>
      match ((t.splitOn ",").filter (· != "")).mapM String.toInt? with
      | some l => pure (some l)
      | none => throw (noRule ("attribute " ++ key ++ "=" ++ v))

def aInt (n : ONode) (key : String) (dflt : Int) : Except String Int := do
  match ← aInts n key with
  | none => pure dflt
  | some [v] => pure v
  | some _ => throw (noRule ("attribute " ++ key))

def aText (n : ONode) (key dflt : String) : String :=
  match aFind n key with
  | some v => if v.startsWith "f:" || v.startsWith "s:" then (v.drop 2).copy else v
  | none => dflt

/-- Only these attributes are understood here. -/
def only (n : ONode) (keys : List String) : Except String Unit :=
  n.attrs.forM fun w =>
    let name := (w.splitOn "=").headD ""
    if keys.contains name then pure () else throw (noRule (n.op ++ " with attribute " ++ name))

def decode (ws : List String) : Option ONode :=
  match ws with
  | op :: nout :: nin :: rest =>
    match nout.toNat?, nin.toNat? with
    | some a, some b =>
      let blank := fun (w : String) => if w == "~" then "" else w
      some { op := op, outs := (rest.take a).map blank, ins := ((rest.drop a).take b).map blank,
             attrs := rest.drop (a + b) }
    | _, _ => none
  | _ => none

def gatherAx (a idx : Ten) (axis : Nat) : Ten :=
  let lead := a.shape.take axis
  let r := idx.shape.length
  tab (lead ++ idx.shape ++ a.shape.drop (axis + 1)) fun ix =>
    let i := idx.at ((ix.drop axis).take r)
    a.at (ix.take axis ++ [axisOf (a.shape.getD axis 1) i] ++ ix.drop (axis + r))

/-- ONNX's `Slice` along one axis, with a step of either sign. -/
def sliceStep (a : Ten) (start stop step : Int) (axis : Nat) : Ten :=
  let d := Int.ofNat (a.shape.getD axis 1)
  let clamp := fun (v lo hi : Int) =>
    let w := if v < 0 then v + d else v
    if w < lo then lo else if hi < w then hi else w
  let (b, e) := if 0 < step then (clamp start 0 d, clamp stop 0 d) else (clamp start 0 (d - 1), clamp stop (-1) (d - 1))
  let span := if 0 < step then e - b else b - e
  let by_ := if 0 < step then step else -step
  let n := if span ≤ 0 then 0 else ((span + by_ - 1) / by_).toNat
  tab (setAt a.shape axis n) fun ix => a.at (setAt ix axis (b + Int.ofNat (ix.getD axis 0) * step).toNat)

/-- ONNX's `Pad`: zeros, the entries mirrored at the border, or the border entry. -/
def padMode (a : Ten) (pads : List Int) (mode : String) : Ten :=
  let r := a.shape.length
  let before := (pads.take r).map Int.toNat
  let after := (pads.drop r).map Int.toNat
  let shape := (List.zip a.shape (List.zip before after)).map fun (d, b, e) => b + d + e
  tab shape fun ix =>
    let src := (List.zip ix (List.zip before a.shape)).map fun (i, b, d) =>
      let pos := Int.ofNat i - Int.ofNat b
      let last := Int.ofNat d - 1
      if 0 ≤ pos && pos ≤ last then some pos.toNat
      else if mode == "edge" then some (if pos < 0 then 0 else last.toNat)
      else if mode == "reflect" then some (if pos < 0 then (-pos).toNat else (2 * last - pos).toNat)
      else none
    if src.all Option.isSome then a.at (src.map (·.getD 0)) else 0

def meanOf (l : List Int) : Int := l.foldl (· + ·) 0 * recipZ (Int.ofNat l.length)

def minOf (l : List Int) : Int := -(maxOf (l.map (- ·)))

/-- A place of the input along one axis, or none in the padding. -/
def place (o k s d p size : Nat) : Option Nat :=
  let at_ := o * s + k * d
  if at_ < p then none else if at_ - p < size then some (at_ - p) else none

def places (os ks ss ds ps sizes : List Nat) : Option (List Nat) :=
  match os, ks, ss, ds, ps, sizes with
  | o :: os, k :: ks, s :: ss, d :: ds, p :: ps, n :: ns =>
    match place o k s d p n, places os ks ss ds ps ns with
    | some i, some r => some (i :: r)
    | _, _ => none
  | _, _, _, _, _, _ => some []

structure Window where
  kernel : List Nat
  strides : List Nat
  dils : List Nat
  before : List Nat
  out : List Nat

def window (n : ONode) (spatial : List Nat) (kernel : List Nat) : Except String Window := do
  let r := spatial.length
  let nat := fun (l : Option (List Int)) (d : List Nat) => (l.map (·.map Int.toNat)).getD d
  let strides := nat (← aInts n "strides") (List.replicate r 1)
  let dils := nat (← aInts n "dilations") (List.replicate r 1)
  let pads := nat (← aInts n "pads") (List.replicate (2 * r) 0)
  if aText n "auto_pad" "NOTSET" != "NOTSET" then throw (noRule "auto_pad")
  if (← aInt n "ceil_mode" 0) != 0 then throw (noRule "ceil_mode")
  let before := pads.take r
  let after := pads.drop r
  let out := (List.range r).map fun i =>
    (spatial.getD i 0 + before.getD i 0 + after.getD i 0 - (dils.getD i 1 * (kernel.getD i 1 - 1) + 1)) /
      strides.getD i 1 + 1
  pure { kernel := kernel, strides := strides, dils := dils, before := before, out := out }

def conv (n : ONode) (x w : Ten) (bias : Option Ten) : Except String Ten := do
  only n ["kernel_shape", "strides", "dilations", "pads", "group", "auto_pad"]
  let g := (← aInt n "group" 1).toNat
  let spatial := x.shape.drop 2
  let kernel := w.shape.drop 2
  let wd ← window n spatial kernel
  let m := w.shape.headD 1
  let cg := w.shape.getD 1 1
  if g = 0 || cg * g != x.shape.getD 1 0 then throw "Conv: the channels do not fit the weight and the group count"
  let taps := indices (cg :: kernel)
  pure (tab (x.shape.headD 1 :: m :: wd.out) fun ix =>
    let b := ix.headD 0
    let o := ix.getD 1 0
    let os := ix.drop 2
    let first := (o / (m / g)) * cg
    taps.foldl (fun acc t =>
      match places os (t.drop 1) wd.strides wd.dils wd.before spatial with
      | some at_ => acc + x.at (b :: (first + t.headD 0) :: at_) * w.at (o :: t)
      | none => acc) (match bias with | some bt => bt.at [o] | none => 0))

def pool (n : ONode) (x : Ten) (isMax : Bool) : Except String Ten := do
  only n ["kernel_shape", "strides", "dilations", "pads", "auto_pad", "ceil_mode", "count_include_pad",
    "storage_order"]
  let some kernel := (← aInts n "kernel_shape") | throw (noRule "a pool without kernel_shape")
  let kernel := kernel.map Int.toNat
  let spatial := x.shape.drop 2
  let wd ← window n spatial kernel
  let all := (← aInt n "count_include_pad" 0) != 0
  let taps := indices kernel
  pure (tab (x.shape.take 2 ++ wd.out) fun ix =>
    let real := taps.filterMap fun t => places (ix.drop 2) t wd.strides wd.dils wd.before spatial
    let vals := real.map fun at_ => x.at (ix.take 2 ++ at_)
    if isMax then maxOf vals
    else vals.foldl (· + ·) 0 * recipZ (Int.ofNat (if all then taps.length else vals.length)))

def squeezeShape (s : Shape) (axes : List Nat) : Shape := dropAxes s axes

def unsqueezeShape : Nat → List Nat → Shape → Nat → Shape
  | 0, _, _, _ => []
  | rank + 1, axes, s, i =>
    if axes.contains i then 1 :: unsqueezeShape rank axes s (i + 1)
    else s.headD 1 :: unsqueezeShape rank axes s.tail (i + 1)

/-- The axes of a reduction or a squeeze: an attribute, or an input of constants. -/
def axesOf (n : ONode) (extra : Option Ten) (rank : Nat) : Except String (Option (List Nat)) := do
  match ← aInts n "axes", extra with
  | some l, _ => pure (some (l.map (axisOf rank)))
  | none, some t => pure (some ((intsOf t).map (axisOf rank)))
  | none, none => pure none

def normalize (x : Ten) (axes : List Nat) (eps : String) : Ten :=
  let mean := reduce meanOf x axes true
  let centred := binary (· - ·) x mean
  let var := reduce meanOf (binary (· * ·) centred centred) axes true
  let e := constZ ("float:" ++ eps)
  binary (fun c v => c * recipZ (mix 11 3 (v + e))) centred var

/-- A per-channel tensor against (N, C, ...). -/
def channelwise (t : Ten) (rank : Nat) : Ten := { shape := t.shape ++ List.replicate (rank - 2) 1, data := t.data }

def onnxNode (get : String → Except String Ten) (n : ONode) : Except String (List Ten) := do
  let arg := fun (i : Nat) => get (n.ins.getD i "")
  let has := fun (i : Nat) => n.ins.getD i "" != ""
  let opt := fun (i : Nat) => if has i then (do pure (some (← arg i)) : Except String (Option Ten)) else pure none
  let plain := fun (f : Int → Int) => (do only n []; pure [unary f (← arg 0)] : Except String (List Ten))
  let two := fun (f : Int → Int → Int) =>
    (do only n []; pure [binary f (← arg 0) (← arg 1)] : Except String (List Ten))
  match n.op with
  | "Add" => two (· + ·)
  | "Sub" => two (· - ·)
  | "Mul" => two (· * ·)
  | "Div" => two (fun x y => x * recipZ y)
  | "PRelu" => two (fun x slope => if 0 < x then x else slope * x)
  -- The reader writes a maximum as half of `a + b + |a - b|`, and half an integer is not an integer: the half is
  -- the constant the program has for 0.5, here of twice the maximum.
  | "Max" =>
    if n.ins.length != 2 then throw (noRule "Max of other than two")
    else two (fun x y => constZ "float:0.5" * (2 * (if x < y then y else x)))
  | "Min" =>
    if n.ins.length != 2 then throw (noRule "Min of other than two")
    else two (fun x y => constZ "float:0.5" * (2 * (if y < x then y else x)))
  | "Clip" => do
    only n []
    let x ← arg 0
    let x := match ← opt 1 with
      | some lo => binary (fun v l => if v < l then l else v) x lo
      | none => x
    match ← opt 2 with
    | some hi => pure [binary (fun v h => if h < v then h else v) x hi]
    | none => pure [x]
  | "Elu" => do
    only n ["alpha"]
    let alpha := constZ ("float:" ++ aText n "alpha" "1.0")
    pure [unary (fun x => if 0 < x then x else alpha * (expZ x - 1)) (← arg 0)]
  | "Neg" => plain (- ·)
  | "Identity" => plain id
  | "Relu" => plain (fun x => if 0 < x then x else 0)
  | "Abs" => plain (fun x => if x < 0 then -x else x)
  | "Reciprocal" => plain recipZ
  | "Exp" => plain expZ
  | "Tanh" => plain (mix 5 1)
  | "Sigmoid" => plain (mix 7 4)
  | "Sqrt" => plain (mix 11 3)
  | "Log" => plain (mix 13 5)
  | "Erf" => plain (mix 23 9)
  | "Softplus" => plain (mix 29 10)
  | "LeakyRelu" => do
    only n ["alpha"]
    let alpha := constZ ("float:" ++ aText n "alpha" "0.01")
    pure [unary (fun x => if 0 < x then x else alpha * x) (← arg 0)]
  | "MatMul" => do only n []; pure [← matmul (← arg 0) (← arg 1)]
  | "Gemm" => do
    only n ["alpha", "beta", "transA", "transB"]
    if aText n "alpha" "1" != "1" && aText n "alpha" "1" != "1.0" then throw (noRule "Gemm with alpha")
    if aText n "beta" "1" != "1" && aText n "beta" "1" != "1.0" then throw (noRule "Gemm with beta")
    let a ← arg 0
    let b ← arg 1
    let a := if (← aInt n "transA" 0) != 0 then transpose a [1, 0] else a
    let b := if (← aInt n "transB" 0) != 0 then transpose b [1, 0] else b
    let y ← matmul a b
    match ← opt 2 with
    | some c => pure [binary (· + ·) y c]
    | none => pure [y]
  | "Transpose" => do
    only n ["perm"]
    let a ← arg 0
    let perm := ((← aInts n "perm").map (·.map Int.toNat)).getD (List.range a.shape.length).reverse
    pure [transpose a perm]
  | "Concat" => do
    only n ["axis"]
    let ts ← (n.ins.filter (· != "")).mapM get
    let some ax := (← aInts n "axis") | throw "Concat without axis"
    pure [← concat ts (axisOf (ts.headD default).shape.length (ax.headD 0))]
  | "Slice" => do
    only n []
    let a ← arg 0
    let starts := intsOf (← arg 1)
    let ends := intsOf (← arg 2)
    let axes := match ← opt 3 with
      | some t => (intsOf t).map (axisOf a.shape.length)
      | none => List.range starts.length
    let steps := match ← opt 4 with
      | some t => intsOf t
      | none => List.replicate starts.length 1
    if steps.any (· == 0) then throw "Slice with a step of 0"
    pure [(List.zip (List.zip axes steps) (List.zip starts ends)).foldl
      (fun acc ((ax, step), st, en) => sliceStep acc st en step ax) a]
  | "Pad" => do
    only n ["mode"]
    let mode := aText n "mode" "constant"
    if mode != "constant" && mode != "reflect" && mode != "edge" then throw (noRule ("Pad in mode " ++ mode))
    if has 2 || has 3 then throw (noRule "Pad with a value or axes")
    let pads := intsOf (← arg 1)
    if pads.any (· < 0) then throw (noRule "Pad with a negative count")
    pure [padMode (← arg 0) pads mode]
  | "Gather" => do
    only n ["axis"]
    let a ← arg 0
    pure [gatherAx a (← arg 1) (axisOf a.shape.length (← aInt n "axis" 0))]
  | "Squeeze" => do
    only n ["axes"]
    let a ← arg 0
    let axes := match ← axesOf n (← opt 1) a.shape.length with
      | some l => l
      | none => (a.shape.zipIdx.filter (·.1 == 1)).map (·.2)
    pure [{ shape := squeezeShape a.shape axes, data := a.data }]
  | "Unsqueeze" => do
    only n ["axes"]
    let a ← arg 0
    let raw ← match ← aInts n "axes", ← opt 1 with
      | some l, _ => pure l
      | none, some t => pure (intsOf t)
      | none, none => throw "Unsqueeze without axes"
    let rank := a.shape.length + raw.length
    pure [{ shape := unsqueezeShape rank (raw.map (axisOf rank)) a.shape 0, data := a.data }]
  | "Reshape" => do
    only n ["allowzero"]
    if (← aInt n "allowzero" 0) != 0 then throw (noRule "Reshape with allowzero")
    pure [← reshape (← arg 0) (intsOf (← arg 1))]
  | "Flatten" => do
    only n ["axis"]
    let a ← arg 0
    let ax := axisOf a.shape.length (← aInt n "axis" 1)
    pure [{ shape := [count (a.shape.take ax), count (a.shape.drop ax)], data := a.data }]
  | "Expand" => do
    only n []
    let shape := (intsOf (← arg 1)).map Int.toNat
    pure [binary (· * ·) (← arg 0) { shape := shape, data := Array.replicate (count shape) 1 }]
  | "Split" => do
    only n ["axis", "num_outputs", "split"]
    let a ← arg 0
    let ax := axisOf a.shape.length (← aInt n "axis" 0)
    let size := a.shape.getD ax 1
    let parts ← match ← aInts n "split", ← opt 1 with
      | some l, _ => pure (l.map Int.toNat)
      | none, some t => pure ((intsOf t).map Int.toNat)
      | none, none =>
        if size % n.outs.length != 0 then throw (noRule "Split into unequal parts")
        else pure (List.replicate n.outs.length (size / n.outs.length))
    let (_, rev) := parts.foldl (fun (from_, acc) len =>
      (from_ + len, slice a (Int.ofNat from_) (Int.ofNat (from_ + len)) ax :: acc)) (0, [])
    pure rev.reverse
  | "DepthToSpace" => do
    only n ["blocksize", "mode"]
    let a ← arg 0
    let b := (← aInt n "blocksize" 0).toNat
    if b = 0 then throw "DepthToSpace without blocksize"
    let dcr := aText n "mode" "DCR" == "DCR"
    match a.shape with
    | [bn, c, h, w] =>
      let c' := c / (b * b)
      pure [tab [bn, c', h * b, w * b] fun ix =>
        let k := ix.getD 1 0
        let y := ix.getD 2 0
        let x := ix.getD 3 0
        let ch := if dcr then (y % b * b + x % b) * c' + k else k * (b * b) + y % b * b + x % b
        a.at [ix.headD 0, ch, y / b, x / b]]
    | _ => throw (noRule "DepthToSpace of another rank")
  | "Where" => do
    only n []
    let c ← arg 0
    let x ← arg 1
    let y ← arg 2
    pure [tab (bshape c.shape (bshape x.shape y.shape)) fun ix => if bget c ix != 0 then bget x ix else bget y ix]
  | "ReduceSum" | "ReduceMean" | "ReduceMax" | "ReduceMin" => do
    only n ["axes", "keepdims", "noop_with_empty_axes"]
    let a ← arg 0
    let axes := match ← axesOf n (← opt 1) a.shape.length with
      | some l => l
      | none => List.range a.shape.length
    if (← aInt n "noop_with_empty_axes" 0) != 0 then throw (noRule "noop_with_empty_axes")
    let f := if n.op == "ReduceSum" then fun (l : List Int) => l.foldl (· + ·) 0
      else if n.op == "ReduceMean" then meanOf else if n.op == "ReduceMax" then maxOf else minOf
    pure [reduce f a axes ((← aInt n "keepdims" 1) != 0)]
  | "Softmax" | "LogSoftmax" => do
    only n ["axis"]
    let a ← arg 0
    let axis := axisOf a.shape.length (← aInt n "axis" (-1))
    let (c, k) := if n.op == "Softmax" then ((17 : Int), (6 : Int)) else (19, 8)
    pure [tab a.shape (softmaxZ c k axis (a.shape.getD axis 1) a.at)]
  | "Conv" => do pure [← conv n (← arg 0) (← arg 1) (← opt 2)]
  | "AveragePool" => do pure [← pool n (← arg 0) false]
  | "MaxPool" => do
    if n.outs.length > 1 then throw (noRule "MaxPool with indices")
    pure [← pool n (← arg 0) true]
  | "GlobalAveragePool" => do
    only n []
    let a ← arg 0
    pure [reduce meanOf a ((List.range a.shape.length).drop 2) true]
  | "LayerNormalization" => do
    only n ["axis", "epsilon"]
    let a ← arg 0
    let axis := axisOf a.shape.length (← aInt n "axis" (-1))
    let normal := normalize a ((List.range a.shape.length).drop axis) (aText n "epsilon" "1e-05")
    let y := binary (· * ·) normal (← arg 1)
    match ← opt 2 with
    | some b => pure [binary (· + ·) y b]
    | none => pure [y]
  | "InstanceNormalization" => do
    only n ["epsilon"]
    let a ← arg 0
    let r := a.shape.length
    let y := normalize a ((List.range r).drop 2) (aText n "epsilon" "1e-05")
    pure [binary (· + ·) (binary (· * ·) y (channelwise (← arg 1) r)) (channelwise (← arg 2) r)]
  | "BatchNormalization" => do
    only n ["epsilon", "momentum", "training_mode"]
    if (← aInt n "training_mode" 0) != 0 then throw (noRule "BatchNormalization in training mode")
    let a ← arg 0
    let r := a.shape.length
    let e := constZ ("float:" ++ aText n "epsilon" "1e-05")
    let centred := binary (· - ·) a (channelwise (← arg 3) r)
    let y := binary (fun c v => c * recipZ (mix 11 3 (v + e))) centred (channelwise (← arg 4) r)
    pure [binary (· + ·) (binary (· * ·) y (channelwise (← arg 1) r)) (channelwise (← arg 2) r)]
  | op => throw (noRule op)

/-- The size chosen for each size only known at run time: 2 or more, and `L-1` one less than `L`. -/
def sizes (syms : Array String) : Nat → Nat :=
  let atoms := syms.toList.map atomOf
  let room := atoms.foldl (fun m a => max m a.2.2) 0
  fun x =>
    let (u, plus, minus) := atomOf (syms.getD x "")
    let base := (findSym syms.toList u 0).getD x
    2 + room + base % 3 + plus - minus

def zInt (z : Z) : Int := if z.1 then -Int.ofNat z.2 else Int.ofNat z.2

/-- Run 1: the program and the instructions of its gradient, by `evalOp`. -/
structure Run where
  vals : Array Ten
  /-- The caller's integer constants, and the tensors of the caller the program does not have (see `run1`). -/
  given : Env

def run1 (d : Diff) : Except String Run := do
  let p := d.p
  let N := d.N
  let ρ := sizes p.syms
  let f := codeVal symBase (fun n => p.monos.getD (n - symBase) (0, [])) ρ
  let shp := fun j => (shpOf d.all j).map f
  let konst := fun kid =>
    let desc := p.consts.getD kid "?"
    if desc.startsWith "recip:" && !isDigits (desc.drop 6).copy then
      recipZ (Int.ofNat ((monoOfText p ((desc.drop 6).copy.splitOn "*") (1, [])).eval ρ))
    else constZ desc
  let F := fnsZ konst
  let ints : Env := p.ox.ints.foldl (fun env (name, dims, vals) =>
    env.insert name { shape := dims, data := (vals.map zInt).toArray }) {}
  -- A tensor the caller's nodes read that is neither a constant, nor given by a node, nor a value of the program
  -- (the condition of a `Where`, which the program has as the 0 and 1 the translation casts it to): 0s and 1s.
  let nodes := p.ox.nodes.filterMap decode
  let made := nodes.foldl (fun l n => n.outs ++ l) []
  let given ← nodes.foldlM (fun (env : Env) n => n.ins.foldlM (fun (env : Env) name =>
    if name == "" || env.contains name || made.contains name || (lookupName p name).isSome then pure env
    else
      match tensWords p name with
      | none => pure env
      | some ws =>
        match parseShape p ws with
        | .error e => throw e
        | .ok (_, s) =>
          let s := s.map f
          let bits := (List.range (count s)).map fun i => Int.ofNat ((i * 7 + name.length) % 3 % 2)
          pure (env.insert name { shape := s, data := bits.toArray })) env)
    ints
  -- The inputs; one the translation added is what its nodes make it.
  let firstInputs : Env :=
    (List.range p.nin).foldl (fun env j => env.insert (p.names.getD j "") (chosen j (shp j))) given
  let (added, _) ← p.ox.prelude.reverse.foldlM line (firstInputs, [])
  let inputs := ((List.range p.nin).map fun j => (added.get? (p.names.getD j "")).getD (chosen j (shp j))).toArray
  let forward := runOps F shp (p.ops.toList.map (Op.mapDims f)) p.nin inputs
  pure { vals := runOps F shp (d.code.map (Op.mapDims f)) (N + 1) (forward.push (chosen N (shp N))), given := given }

/-- Run 2 and the comparison; an error here is a difference. -/
def compare (d : Diff) (r : Run) (seed : String) (lines : List String) : Except String Outcome := do
  let p := d.p
  let N := d.N
  let vals := r.vals
  -- The caller's tensors are the forward values that have a name.
  let named : Env := (List.range N).foldl (fun env j =>
    let name := p.names.getD j ""
    if isAdded name then env else env.insert name (vals.getD j default)) r.given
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

/-- What became of the way in: how many of the caller's nodes were run and compared, and the ones with no rule. -/
structure Forward where
  compared : Nat
  unruled : List String

/-- The caller's nodes by ONNX's rules against the program's values; an error is a difference. -/
def compareForward (d : Diff) (r : Run) : Except String Forward := do
  let p := d.p
  -- A tensor is the program's value of that name where it has one: each node is checked on its own, from the
  -- program's operands, so that one node without a rule does not hide the ones after it.
  let nodes := (p.ox.nodes.filterMap decode).reverse
  let (_, fw) ← nodes.foldlM (fun ((own, fw) : Env × Forward) n => do
    let get := fun (name : String) =>
      match lookupName p name with
      | some j => pure (r.vals.getD j default)
      | none =>
        match own.get? name with
        | some t => pure t
        | none => throw (noRule ("the tensor " ++ name ++ ", which the program does not have"))
    match onnxNode get n with
    | .error e =>
      if e.startsWith "norule: " then pure (own, { fw with unruled := (e.drop 8).copy :: fw.unruled })
      else throw (n.op ++ " " ++ " ".intercalate n.outs ++ ": " ++ e)
    | .ok outs =>
      let pairs := List.zip n.outs outs
      let mut seen := 0
      for (name, t) in pairs do
        match lookupName p name with
        | some j =>
          let want := r.vals.getD j default
          if t != want then
            throw ("the program's " ++ name ++ " is not what " ++ n.op ++ " gives: " ++ differenceFrom want t)
          seen := seen + 1
        | none => pure ()
      let own := pairs.foldl (fun (env : Env) (name, t) => if name == "" then env else env.insert name t) own
      pure (own, if seen > 0 then { fw with compared := fw.compared + 1 } else fw))
    (r.given, { compared := 0, unruled := [] })
  pure fw

structure Report where
  nodes : Outcome
  forward : Option Forward

def check (text : String) : Except String Report :=
  match analyze text with
  | .error e => .ok { nodes := .skipped ("no answer (" ++ e ++ ")"), forward := none }
  | .ok d => do
    let r ← run1 d
    let forward ← if d.p.ox.nodes.isEmpty then pure none else (do pure (some (← compareForward d r)))
    match d.p.emit with
    | none => pure { nodes := .skipped "no emit line: the answer is instructions, not ONNX nodes", forward := forward }
    | some seed =>
      match emitOnnx d seed with
      | .error e => pure { nodes := .skipped ("no answer (" ++ e ++ ")"), forward := forward }
      | .ok lines => pure { nodes := ← compare d r seed lines, forward := forward }

end Nfcxx.Autograd.Check

open Nfcxx.Autograd.Check in
def main (args : List String) : IO UInt32 := do
  if args.isEmpty then
    IO.eprintln "usage: onnx_autograd_check FILE..."
    return 2
  let mut bad := 0
  let mut done := 0
  let mut skipped := 0
  let mut read := 0
  let mut unruled := 0
  for file in args do
    match check (← IO.FS.readFile file) with
    | .ok r =>
      match r.nodes with
      | .checked g n =>
        done := done + 1
        IO.println s!"ok {file}: {g} gradients from {n} nodes equal the proved ones"
      | .skipped why =>
        skipped := skipped + 1
        IO.println s!"skipped {file}: {why}"
      match r.forward with
      | some fw =>
        read := read + fw.compared
        IO.println s!"read {file}: {fw.compared} of the caller's nodes give what the program has"
        for u in fw.unruled.reverse do
          unruled := unruled + 1
          IO.println s!"unread {file}: no rule here for {u}"
      | none => pure ()
    | .error e =>
      bad := bad + 1
      IO.println s!"FAIL {file}: {e}"
  IO.println s!"{done} checked, {skipped} skipped, {read} nodes read, {unruled} not, {bad} failed"
  return (if bad == 0 then 0 else 1)
