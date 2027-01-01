import Autograd.Text

/-!
An ONNX slice as a program.

`Text.lean` reads a program whose instructions are already the ones the proof has. Getting there from ONNX nodes --
reading attributes and constant operands, their defaults and their corner cases, turning a slice or a pad into an
index table, a convolution over three axes into a table and a matrix product -- was the caller's work: 900 lines of
Python in onnxsim, and as many again for any other caller. This file does it here. The caller hands over the slice as
it is:

    tensor NAME DIM...                     the shape of a tensor (a dimension may be symbolic)
    ints NAME DIMS V...                    the value of an integer or boolean constant; DIMS is `s` for a scalar, else
                                           its shape with commas
    onnx OP NOUT NIN NAME... ATTR...       a node: its outputs, then its inputs (`~` for one left out), then its
                                           attributes as `name=i:INT`, `name=is:INT,INT`, `name=f:TEXT`, `name=s:TEXT`
    fresh PREFIX                           the prefix of tensors this adds to the caller's graph

and the nodes become instructions of the program, in the order given; what they read that no node defines becomes an
input. Some translations need a tensor the caller's graph does not have (the 0/1 form of a `Where`'s condition, the
one-hot matrix of a `Gather` whose indices are only known when the graph runs): those are written as nodes of their
own, which the answer starts with (`Emit.lean`).

None of this is proved; `docs/proved-grad.md` in onnxsim lists it as such.
-/

namespace Nfcxx.Autograd

/-! ### Signed numbers and attributes -/

def zNat (z : Z) : Option Nat := if z.1 && z.2 != 0 then none else some z.2

/-- An axis counted from the end when negative; `none` when out of range. -/
def normAxis (rank : Nat) (z : Z) : Option Nat :=
  if z.1 then (if z.2 ≤ rank && z.2 != 0 then some (rank - z.2) else (if z.2 = 0 then some 0 else none))
  else if z.2 < rank then some z.2 else none

def normAxes (rank : Nat) : List Z → List Nat → Option (List Nat)
  | [], acc => some acc.reverse
  | z :: zs, acc =>
    match normAxis rank z with
    | some a => if acc.contains a then none else normAxes rank zs (a :: acc)
    | none => none

def insNat (x : Nat) : List Nat → List Nat
  | [] => [x]
  | y :: ys => if x ≤ y then x :: y :: ys else y :: insNat x ys

def sortNat : List Nat → List Nat → List Nat
  | [], acc => acc
  | x :: xs, acc => sortNat xs (insNat x acc)

def attrFind : List String → String → Option String
  | [], _ => none
  | w :: ws, key => if w.startsWith (key ++ "=") then some ((w.drop (key.length + 1)).copy) else attrFind ws key

def attrName (w : String) : String := (w.splitOn "=").headD ""

/-- Every attribute of the node is one the translation knows what to do with. -/
def attrsOk (op : String) (allowed : List String) : List String → Except String Unit
  | [] => .ok ()
  | w :: ws =>
    if allowed.contains (attrName w) then attrsOk op allowed ws
    else .error (op ++ " with attribute " ++ attrName w ++ " has no proved rule")

def attrInt (attrs : List String) (key : String) (dflt : Z) : Z :=
  match attrFind attrs key with
  | some v => if v.startsWith "i:" then (zParse (v.drop 2).copy).getD dflt else dflt
  | none => dflt

def attrInts (attrs : List String) (key : String) : Option (List Z) :=
  match attrFind attrs key with
  | some v =>
    if v.startsWith "is:" then zParseAll ((v.drop 3).copy.splitOn "," |>.filter (fun w => w != "")) []
    else if v.startsWith "i:" then zParseAll [(v.drop 2).copy] []
    else none
  | none => none

def attrFloat (attrs : List String) (key dflt : String) : String :=
  match attrFind attrs key with
  | some v => if v.startsWith "f:" then (v.drop 2).copy else dflt
  | none => dflt

def attrStr (attrs : List String) (key dflt : String) : String :=
  match attrFind attrs key with
  | some v => if v.startsWith "s:" then (v.drop 2).copy else dflt
  | none => dflt

def allZeroChars : List Char → Bool
  | [] => true
  | c :: cs => if c == '0' then allZeroChars cs else false

/-- Whether a float written as text is 1 (`1`, `1.0`, `1.00`). -/
def isOneText (t : String) : Bool :=
  match t.splitOn "." with
  | [a] => a == "1"
  | [a, b] => a == "1" && allZeroChars b.toList
  | _ => false

def natsOf : List Z → List Nat → Option (List Nat)
  | [], acc => some acc.reverse
  | z :: zs, acc =>
    match zNat z with
    | some n => natsOf zs (n :: acc)
    | none => none

/-! ### What the caller said about a tensor -/

def findTens : List (String × List String) → String → Option (List String)
  | [], _ => none
  | (n, d) :: r, s => if n == s then some d else findTens r s

def tensWords (p : Parsed) (name : String) : Option (List String) :=
  findTens (p.ox.tens.getD (nameHash name) []) name

def setTens (p : Parsed) (name : String) (dims : List String) : Parsed :=
  let h := nameHash name
  let old := p.ox.tens.getD h []
  { p with ox := { p.ox with tens := p.ox.tens.set! h ((name, dims) :: old) } }

/-- The shape of a tensor, its symbolic sizes as codes. -/
def tensShape (p : Parsed) (name : String) : Except String (Parsed × Shape) :=
  match tensWords p name with
  | none => .error ("no static shape for " ++ name)
  | some words => parseShape p words

def findInts : List (String × List Nat × List Z) → String → Option (List Nat × List Z)
  | [], _ => none
  | (n, v) :: r, s => if n == s then some v else findInts r s

def intsOf (p : Parsed) (name what : String) : Except String (List Nat × List Z) :=
  match findInts p.ox.ints name with
  | some v => .ok v
  | none => .error (what ++ " " ++ name ++ " is not a constant of the builder")

def freshReal (p : Parsed) : Parsed × String :=
  ({ p with ox := { p.ox with count := p.ox.count + 1 } }, p.ox.fresh ++ toString p.ox.count)

def freshTemp (p : Parsed) : Parsed × String :=
  ({ p with ox := { p.ox with count := p.ox.count + 1 } }, "?t" ++ toString p.ox.count)

def pre (p : Parsed) (line : String) : Parsed := { p with ox := { p.ox with prelude := line :: p.ox.prelude } }

def numbers : Shape → Bool
  | [] => true
  | d :: ds => if isSym d then false else numbers ds

/-- The number of leading axes up to the last symbolic one: what an index table leaves alone. -/
def keepOf : Shape → Nat → Nat → Nat
  | [], _, k => k
  | d :: ds, i, k => keepOf ds (i + 1) (if isSym d then i + 1 else k)

/-! ### Index tables

A table is built for the axes after the kept ones, from, for each axis of the result, the coordinate along one axis
of the source that each place reads (`none`: nothing) and the stride of that axis in the source.
-/

def stridesOf : Shape → List Nat
  | [] => []
  | _ :: ds => prod ds :: stridesOf ds

def sepLoop (stride : Nat) (rest : Option Nat → List (Option Nat) → List (Option Nat)) (base : Option Nat) :
    List (Option Nat) → List (Option Nat) → List (Option Nat)
  | [], acc => acc
  | v :: vs, acc =>
    let b :=
      match base, v with
      | some x, some y => some (x + y * stride)
      | _, _ => none
    sepLoop stride rest base vs (rest b acc)

/-- The table, last entry first. -/
def sepGo : List (List (Option Nat) × Nat) → Option Nat → List (Option Nat) → List (Option Nat)
  | [], base, acc => base :: acc
  | (m, s) :: ms, base, acc => sepLoop s (fun b a => sepGo ms b a) base m acc

def sepTable (axes : List (List (Option Nat) × Nat)) : List (Option Nat) := (sepGo axes (some 0) []).reverse

def iota : Nat → Nat → List (Option Nat) → List (Option Nat)
  | 0, _, acc => acc.reverse
  | n + 1, i, acc => iota n (i + 1) (some i :: acc)

def nones : Nat → List (Option Nat) → List (Option Nat)
  | 0, acc => acc
  | n + 1, acc => nones n (none :: acc)

/-- The identity on every axis of `src`. -/
def idAxes : Shape → List Nat → List (List (Option Nat) × Nat) → List (List (Option Nat) × Nat)
  | d :: ds, s :: ss, acc => idAxes ds ss ((iota d 0 [], s) :: acc)
  | _, _, acc => acc.reverse

def setAxis : List (List (Option Nat) × Nat) → Nat → List (Option Nat) → List (List (Option Nat) × Nat)
  | [], _, _ => []
  | (m, s) :: r, 0, m' => (m', s) :: r
  | x :: r, n + 1, m' => x :: setAxis r n m'

def axisLens : List (List (Option Nat) × Nat) → List Nat
  | [] => []
  | (m, _) :: r => m.length :: axisLens r

/-- The places a slice reads along an axis of that size, as numpy (and ONNX) clamp it. -/
def sliceUp : Nat → Nat → Nat → Nat → List (Option Nat) → List (Option Nat)
  | 0, _, _, _, acc => acc.reverse
  | fuel + 1, i, stop, step, acc => if i < stop then sliceUp fuel (i + step) stop step (some i :: acc) else acc.reverse

def sliceDown : Nat → Nat → Nat → Nat → List (Option Nat) → List (Option Nat)
  | 0, _, _, _, acc => acc.reverse
  | fuel + 1, i, stop1, step, acc =>
    -- `i` and `stop1` are one more than the place and the bound, so that "before the first" is 0.
    if i > stop1 then sliceDown fuel (i - step) stop1 step (some (i - 1) :: acc) else acc.reverse

def sliceAxis (size : Nat) (start stop step : Z) : List (Option Nat) :=
  if step.1 then
    -- Backwards: both ends clamp to [-1, size - 1]; kept here one higher.
    let clamp := fun (z : Z) =>
      if z.1 then (if z.2 > size then 0 else size - z.2 + 1) else (if z.2 ≥ size then size else z.2 + 1)
    sliceDown size (clamp start) (clamp stop) step.2 []
  else
    let clamp := fun (z : Z) => if z.1 then (if z.2 > size then 0 else size - z.2) else (if z.2 > size then size else z.2)
    sliceUp size (clamp start) (clamp stop) step.2 []

/-- What place `j` of a padded axis reads; `j` counts from the first padded place, and the source starts at
`before`. `mode` is 0 for a constant, 1 for the edge, 2 for wrapping around and 3 for a reflection. -/
def padPlace (mode size before j : Nat) : Option Nat :=
  if j < before then
    if size = 0 then none
    else if mode = 0 then none
    else if mode = 1 then some 0
    else if size = 1 then some 0
    else if mode = 2 then some ((j + size * before - before) % size)
    else
      -- A period of 2 (size - 1), mirrored.
      let period := 2 * (size - 1)
      let m := (j + period * before - before) % period
      some (if m < size then m else period - m)
  else if j < before + size then some (j - before)
  else if size = 0 then none
  else if mode = 0 then none
  else if mode = 1 then some (size - 1)
  else if size = 1 then some 0
  else if mode = 2 then some ((j - before) % size)
  else
    let period := 2 * (size - 1)
    let m := (j - before) % period
    some (if m < size then m else period - m)

def padPlaces (mode size before : Nat) : Nat → Nat → List (Option Nat) → List (Option Nat)
  | 0, _, acc => acc.reverse
  | n + 1, j, acc => padPlaces mode size before n (j + 1) (padPlace mode size before j :: acc)

def padAxis (mode size before after : Nat) : List (Option Nat) :=
  padPlaces mode size before (before + size + after) 0 []

def gatherAxis (size : Nat) : List Z → List (Option Nat) → Option (List (Option Nat))
  | [], acc => some acc.reverse
  | z :: zs, acc =>
    if z.1 then (if z.2 ≤ size && z.2 != 0 then gatherAxis size zs (some (size - z.2) :: acc) else none)
    else if z.2 < size then gatherAxis size zs (some z.2 :: acc) else none

def permAxes (src : Shape) (strides : List Nat) : List Nat → List (List (Option Nat) × Nat) → List (List (Option Nat) × Nat)
  | [], acc => acc.reverse
  | a :: as, acc => permAxes src strides as ((iota (src.getD a 0) 0 [], strides.getD a 0) :: acc)

def subAll (k : Nat) : List Nat → List Nat → List Nat
  | [], acc => acc.reverse
  | a :: as, acc => subAll k as ((a - k) :: acc)

def anyBelow (k : Nat) : List Nat → Bool
  | [] => false
  | a :: as => if a < k then true else anyBelow k as

/-- One item of the translation: a name, and either an operator word with its operands (what `addNode` reads) or an
index table over the axes after the first `keep`. -/
structure Item where
  name : String
  word : String
  args : List String
  table : Option (Nat × List Nat × List (Option Nat))

def wordItem (name word : String) (args : List String) : Item := { name := name, word := word, args := args, table := none }

/-- The item for an operation that moves entries around: `touched` are the axes it works on, and `axes` describes
the result for the source without its first `keep` axes. -/
def tableItem (what name arg : String) (source : Shape) (touched : List Nat) (dims : Option (List Nat))
    (mk : Nat → Shape → List (List (Option Nat) × Nat)) : Except String Item :=
  let keep := keepOf source 0 0
  if anyBelow keep touched then .error (what ++ " along a symbolic axis")
  else
    let axes := mk keep (source.drop keep)
    let tb := sepTable axes
    .ok { name := name, word := "", args := [arg], table := some (keep, dims.getD (axisLens axes), tb) }

/-! ### One node -/

structure ONode where
  op : String
  outs : List String
  ins : List String
  attrs : List String

def unTilde : List String → List String → List String
  | [], acc => acc.reverse
  | w :: ws, acc => unTilde ws ((if w == "~" then "" else w) :: acc)

def decodeNode : List String → Option ONode
  | op :: nout :: nin :: rest =>
    match nout.toNat?, nin.toNat? with
    | some a, some b =>
      if rest.length < a + b then none
      else some { op := op, outs := unTilde (rest.take a) [], ins := unTilde ((rest.drop a).take b) [],
                  attrs := rest.drop (a + b) }
    | _, _ => none
  | _ => none

def supportedOps : List String :=
  ["Abs", "Add", "AveragePool", "BatchNormalization", "Cast", "Clip", "Concat", "Conv", "DepthToSpace",
   "DequantizeLinear", "Div", "Dropout", "Elu", "Erf", "Exp", "Expand", "Flatten", "Gather", "Gemm",
   "GlobalAveragePool", "Identity", "InstanceNormalization", "LayerNormalization", "LeakyRelu", "Log", "LogSoftmax",
   "MatMul", "Max", "MaxPool", "Min", "Mul", "Neg", "PRelu", "Pad", "QuantizeLinear", "Reciprocal", "ReduceMax",
   "ReduceMean", "ReduceMin", "ReduceSum", "Relu", "Reshape", "Sigmoid", "Slice", "Softmax", "Softplus", "Split",
   "Sqrt", "Squeeze", "Sub", "Tanh", "Transpose", "Unsqueeze", "Where"]

def booleanOps : List String :=
  ["IsNaN", "Greater", "Less", "GreaterOrEqual", "LessOrEqual", "Equal", "Not", "And", "Or", "Xor", "IsInf"]

def arg (n : ONode) (i : Nat) : String := n.ins.getD i ""

def has (n : ONode) (i : Nat) : Bool := arg n i != ""

def out0 (n : ONode) : String := n.outs.getD 0 ""

def dimsWord (p : Parsed) (s : Shape) : String := commaJoin (s.map (dimName p)) ""
where
  commaJoin : List String → String → String
    | [], acc => acc
    | w :: ws, acc => commaJoin ws (if acc == "" then w else acc ++ "," ++ w)

def natsWordGo : List Nat → String → String
  | [], acc => acc
  | n :: ns, acc => natsWordGo ns (if acc == "" then toString n else acc ++ "," ++ toString n)

def natsWord (l : List Nat) : String := natsWordGo l ""

def countMono (p : Parsed) : Shape → Mono → Mono
  | [], acc => acc
  | d :: ds, acc => countMono p ds (acc.mul (monoOf p d))

def removeOne (x : Nat) : List Nat → List Nat → Option (List Nat)
  | [], _ => none
  | y :: ys, acc => if x = y then some (acc.reverse ++ ys) else removeOne x ys (y :: acc)

def removeAll : List Nat → List Nat → Option (List Nat)
  | [], have_ => some have_
  | x :: xs, have_ =>
    match removeOne x have_ [] with
    | some r => removeAll xs r
    | none => none

/-- `a / b` for monomials, when it is one. -/
def monoDiv (a b : Mono) : Option Mono :=
  match removeAll b.2 a.2 with
  | none => none
  | some vars => if b.1 = 0 || a.1 % b.1 != 0 then none else some (a.1 / b.1, vars)

def isSwapLast (perm : List Nat) (rank : Nat) : Bool :=
  natListEq perm (List.range (rank - 2) ++ [rank - 1, rank - 2])

def isPermutation (perm : List Nat) (rank : Nat) : Bool := natListEq (sortNat perm []) (List.range rank)

def touchedBy : List Nat → Nat → List Nat → List Nat
  | [], _, acc => acc.reverse
  | a :: as, i, acc => touchedBy as (i + 1) (if a = i then acc else i :: acc)

def stretch (before size after : Nat) : List (Option Nat) := nones before [] ++ iota size 0 [] ++ nones after []

def sumNat : List Nat → Nat
  | [] => 0
  | x :: xs => x + sumNat xs

def takeNat : List Nat → Nat → Nat
  | l, i => l.getD i 0

def ceilDiv (a b : Nat) : Nat := if b = 0 then 0 else (a + b - 1) / b

/-- The eleven numbers of a `Conv` or a pool over one or two spatial axes, as `Text.lean` takes them. -/
def windowWord (p : Parsed) (n : ONode) : Except String (Parsed × String) := do
  let op := n.op
  let allowed :=
    if op == "Conv" then ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "group"]
    else if op == "AveragePool" then ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "ceil_mode", "count_include_pad"]
    else ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "ceil_mode", "storage_order"]
  attrsOk op allowed n.attrs
  let (p, source0) ← tensShape p (arg n 0)
  if !(numbers (source0.drop 1)) then
    throw (op ++ " over a symbolic channel or spatial size has no proved rule")
  if source0.length != 3 && source0.length != 4 then
    throw (op ++ " over " ++ toString (source0.length - 2) ++ " spatial axes has no proved rule (one or two have)")
  let lifted := source0.length == 3
  let source := if lifted then source0.take 2 ++ [1] ++ source0.drop 2 else source0
  if (attrInt n.attrs "ceil_mode" (false, 0)).2 != 0 || (attrInt n.attrs "storage_order" (false, 0)).2 != 0 then
    throw (op ++ " with ceil_mode or storage_order has no proved rule")
  let spatial := if lifted then 1 else 2
  let lift := fun (l : List Nat) => if lifted then 1 :: l else l
  let (p, kernel) ←
    match attrInts n.attrs "kernel_shape" with
    | some ks =>
      match natsOf ks [] with
      | some l => pure (p, lift l)
      | none => throw (op ++ " with a negative kernel")
    | none =>
      if op == "Conv" then do
        let (p1, w) ← tensShape p (arg n 1)
        if !(numbers w) then throw "Conv with a symbolic kernel"
        pure (p1, lift (w.drop 2))
      else throw (op ++ " without kernel_shape")
  let ones := List.replicate spatial 1
  let strides := lift (((attrInts n.attrs "strides").bind (natsOf · [])).getD ones)
  let dilations := lift (((attrInts n.attrs "dilations").bind (natsOf · [])).getD ones)
  if kernel.length != 2 || strides.length != 2 || dilations.length != 2 then
    throw (op ++ ": only two spatial axes have a proved rule")
  let autoPad := attrStr n.attrs "auto_pad" "NOTSET"
  let pads ←
    if autoPad == "NOTSET" then
      match ((attrInts n.attrs "pads").bind (natsOf · [])) with
      | some l =>
        if lifted then (if l.length == 2 then pure [0, takeNat l 0, 0, takeNat l 1] else throw (op ++ " with pads that do not fit"))
        else if l.length == 4 then pure l else throw (op ++ " with pads that do not fit")
      | none => pure [0, 0, 0, 0]
    else if autoPad == "VALID" then pure [0, 0, 0, 0]
    else if autoPad == "SAME_UPPER" || autoPad == "SAME_LOWER" then
      let one := fun (i : Nat) =>
        let size := takeNat source (i + 2)
        let stride := takeNat strides i
        let total := (ceilDiv size stride - 1) * stride + takeNat dilations i * (takeNat kernel i - 1) + 1 - size
        (total / 2, total - total / 2)
      let a := one 0
      let b := one 1
      if autoPad == "SAME_UPPER" then pure [a.1, b.1, a.2, b.2] else pure [a.2, b.2, a.1, b.1]
    else throw (op ++ " with auto_pad " ++ autoPad)
  if op == "Conv" then
    match zNat (attrInt n.attrs "group" (false, 1)) with
    | some g => pure (p, "Conv:" ++ natsWord (kernel ++ strides ++ dilations ++ pads ++ [g]))
    | none => throw "Conv with a negative group"
  else
    let c := if (attrInt n.attrs "count_include_pad" (false, 0)).2 != 0 then 1 else 0
    pure (p, op ++ ":" ++ natsWord (kernel ++ strides ++ pads ++ dilations ++ [c]))

def tableFull : List (Option Nat) → Bool
  | [] => true
  | some _ :: r => tableFull r
  | none :: _ => false

/-! ### Tensors added to the caller's graph -/

def joinSpaced : List String → String → String
  | [], acc => acc
  | w :: ws, acc => joinSpaced ws (acc ++ " " ++ w)

def joinCommas : List String → String → String
  | [], acc => acc
  | w :: ws, acc => joinCommas ws (if acc == "" then w else acc ++ "," ++ w)

def prNode (p : Parsed) (op : String) (ins : List String) (attrs : String) : Parsed × String :=
  let (p1, name) := freshReal p
  (pre p1 (joinSpaced ins ("node " ++ op ++ " " ++ name) ++ "|" ++ attrs), name)

def prInit (p : Parsed) (kind : String) (dims : List Nat) (vals : List String) : Parsed × String :=
  let (p1, name) := freshReal p
  (pre p1 (joinSpaced vals ("init " ++ name ++ " " ++ kind ++ " " ++ natsWord dims ++ "|")), name)

/-! ### Windows over three or more spatial axes

Written out in instructions the program has: the windows are read with an index table (one row per kernel place, one
column per output place), and then a convolution is a matrix product with the reshaped weight, an average a mean and
a maximum a maximum over the kernel places.
-/

def unflatAt : List Nat → Nat → List Nat
  | [], _ => []
  | s :: ss, k => (if s = 0 then 0 else k / s) :: unflatAt ss (if s = 0 then 0 else k % s)

/-- The place of the source a window reads, or none in the padding: `ks` and `ps` are the kernel and output places. -/
def windowAt : List Nat → List Nat → List Nat → List Nat → List Nat → List Nat → List Nat → Nat → Option Nat
  | size :: sizes, st :: sts, d :: ds, b :: bs, k :: ks, q :: qs, stride :: strides, acc =>
    let x := q * st + k * d
    if x ≥ b && x - b < size then windowAt sizes sts ds bs ks qs strides (acc + (x - b) * stride) else none
  | _, _, _, _, _, _, _, acc => some acc

def windowRows (spatial strides dil begin srcStrides idxStrides : List Nat) (rank : Nat) :
    Nat → Nat → List (Option Nat) → List (Option Nat)
  | 0, _, acc => acc.reverse
  | fuel + 1, i, acc =>
    let idx := unflatAt idxStrides i
    windowRows spatial strides dil begin srcStrides idxStrides rank fuel (i + 1)
      (windowAt spatial strides dil begin (idx.take rank) (idx.drop rank) srcStrides 0 :: acc)

def falses : Nat → Array Bool → Array Bool
  | 0, a => a
  | n + 1, a => falses n (a.push false)

/-- For each output place, how many kernel places read the source there. -/
def realCounts (places : Nat) : List (Option Nat) → Nat → Array Nat → Array Nat
  | [], _, a => a
  | some _ :: r, i, a =>
    let j := i % places
    realCounts places r (i + 1) (a.set! j (a.getD j 0 + 1))
  | none :: r, i, a => realCounts places r (i + 1) a

def zerosN : Nat → Array Nat → Array Nat
  | 0, a => a
  | n + 1, a => zerosN n (a.push 0)

def anyZeroNat : List Nat → Bool
  | [] => false
  | x :: xs => if x = 0 then true else anyZeroNat xs

def outSizes : List Nat → List Nat → List Nat → List Nat → List Nat → List Nat → Option (List Nat)
  | [], _, _, _, _, acc => some acc.reverse
  | size :: sizes, e :: es, st :: sts, b :: bs, en :: ens, acc =>
    if size + b + en < e || st = 0 then none else outSizes sizes es sts bs ens (((size + b + en - e) / st + 1) :: acc)
  | _, _, _, _, _, _ => none

def shapedWord (batch : String) (outs : List Nat) (c : Nat) : String :=
  "Reshape:" ++ batch ++ "," ++ toString c ++ "," ++ natsWord outs

def recipWord (c : Nat) : String := "recip:" ++ toString c

def maskWord (e : Option Nat) : String := if e.isSome then "0" else "min"

def windowItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  let op := n.op
  let allowed :=
    if op == "Conv" then ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "group"]
    else if op == "AveragePool" then ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "ceil_mode", "count_include_pad"]
    else ["kernel_shape", "strides", "pads", "auto_pad", "dilations", "ceil_mode", "storage_order"]
  attrsOk op allowed n.attrs
  if n.outs.length != 1 then throw (op ++ " with " ++ toString n.outs.length ++ " outputs")
  let (p, source) ← tensShape p (arg n 0)
  if !(numbers (source.drop 1)) then
    throw (op ++ " over a symbolic channel or spatial size has no proved rule")
  if (attrInt n.attrs "ceil_mode" (false, 0)).2 != 0 || (attrInt n.attrs "storage_order" (false, 0)).2 != 0 then
    throw (op ++ " with ceil_mode or storage_order has no proved rule")
  let batch := dimName p (source.getD 0 0)
  let channels := source.getD 1 0
  let spatial := source.drop 2
  let rank := spatial.length
  let (p, weight) ←
    if op == "Conv" then do
      let (p1, w) ← tensShape p (arg n 1)
      if !(numbers w) then throw "Conv with a symbolic weight"
      pure (p1, w)
    else pure (p, [])
  let kernel ←
    match attrInts n.attrs "kernel_shape" with
    | some ks =>
      match natsOf ks [] with
      | some l => pure l
      | none => throw (op ++ " with a negative kernel")
    | none => if op == "Conv" then pure (weight.drop 2) else throw (op ++ " without kernel_shape")
  if op == "Conv" && (weight.length != rank + 2 || !(natListEq (weight.drop 2) kernel)) then
    throw "Conv: the weight does not fit its input"
  let ones := List.replicate rank 1
  let strides := ((attrInts n.attrs "strides").bind (natsOf · [])).getD ones
  let dilations := ((attrInts n.attrs "dilations").bind (natsOf · [])).getD ones
  if kernel.length != rank || strides.length != rank || dilations.length != rank then
    throw (op ++ ": attributes do not fit its spatial axes")
  let extent := (kernel.zip dilations).map (fun kd => kd.2 * (kd.1 - 1) + 1)
  let autoPad := attrStr n.attrs "auto_pad" "NOTSET"
  let (begin_, end_) ←
    if autoPad == "NOTSET" then
      match (attrInts n.attrs "pads").bind (natsOf · []) with
      | some l => if l.length == 2 * rank then pure (l.take rank, l.drop rank) else throw (op ++ " with pads that do not fit")
      | none => pure (List.replicate rank 0, List.replicate rank 0)
    else if autoPad == "VALID" then pure (List.replicate rank 0, List.replicate rank 0)
    else if autoPad == "SAME_UPPER" || autoPad == "SAME_LOWER" then
      let totals := (spatial.zip (extent.zip strides)).map (fun x =>
        (ceilDiv x.1 x.2.2 - 1) * x.2.2 + x.2.1 - x.1)
      let small := totals.map (fun t => t / 2)
      let large := totals.map (fun t => t - t / 2)
      if autoPad == "SAME_UPPER" then pure (small, large) else pure (large, small)
    else throw (op ++ " with auto_pad " ++ autoPad)
  let outs ←
    match outSizes spatial extent strides begin_ end_ [] with
    | some l => pure l
    | none => throw (op ++ ": the kernel does not fit its input")
  let places := prod outs
  let taps := prod kernel
  let table := windowRows spatial strides dilations begin_ (stridesOf spatial) (stridesOf (kernel ++ outs)) rank
    (taps * places) 0 []
  let counts := (realCounts places table 0 (zerosN places (Array.mkEmpty places))).toList
  if anyZeroNat counts then throw "refused: a window lies entirely in the padding"
  let allReal := tableFull table
  let (p, read) := freshTemp p
  let first : Item := { name := read, word := "", args := [arg n 0], table := some (2, [taps, places], table) }
  let shaped := shapedWord batch outs
  if op == "Conv" then
    let made := weight.getD 0 0
    let per := weight.getD 1 0
    match zNat (attrInt n.attrs "group" (false, 1)) with
    | none => throw "Conv with a negative group"
    | some groups =>
      if groups = 0 || channels % groups != 0 || made % groups != 0 || per * groups != channels then
        throw "refused: the weight of Conv does not fit its input and group count"
      let (p, columns) := freshTemp p
      let (p, matrix) := freshTemp p
      let (p, product) := freshTemp p
      let items := [first,
        wordItem columns ("Reshape:" ++ batch ++ "," ++ natsWord [groups, per * taps, places]) [read],
        wordItem matrix ("Reshape:" ++ natsWord [groups, made / groups, per * taps]) [arg n 1],
        wordItem product "MatMul" [matrix, columns]]
      if has n 2 then
        let (p, bshape) ← tensShape p (arg n 2)
        if !(natListEq bshape [made]) then throw "Conv: the bias does not fit the weight"
        let (p, plain) := freshTemp p
        let (p, bias) := freshTemp p
        pure (p, items ++ [wordItem plain (shaped made) [product],
          wordItem bias ("Reshape:" ++ natsWord ([1, made] ++ ones)) [arg n 2],
          wordItem (out0 n) "Add" [plain, bias]])
      else pure (p, items ++ [wordItem (out0 n) (shaped made) [product]])
  else
    let (p, reduced) := freshTemp p
    if op == "MaxPool" then
      if allReal then
        pure (p, [first, wordItem reduced "ReduceMax:1,2" [read], wordItem (out0 n) (shaped channels) [reduced]])
      else
        -- Padding must never be the maximum: it reads as 0 from the table, and gets the most negative float added.
        let (p, low) := prInit p "f32" [1, 1, taps, places] (table.map maskWord)
        let p := setTens p low ["1", "1", toString taps, toString places]
        let (p, lifted) := freshTemp p
        pure (p, [first, wordItem lifted "Add" [read, low], wordItem reduced "ReduceMax:1,2" [lifted],
          wordItem (out0 n) (shaped channels) [reduced]])
    else if (attrInt n.attrs "count_include_pad" (false, 0)).2 != 0 || allReal then
      pure (p, [first, wordItem reduced "ReduceMean:1,2" [read], wordItem (out0 n) (shaped channels) [reduced]])
    else
      -- The padded places read as 0, so the sum is right; each output place divides by its number of real places.
      let (p, total) := freshTemp p
      let (p, share) := prInit p "f32" [1, 1, 1, places] (counts.map recipWord)
      let p := setTens p share ["1", "1", "1", toString places]
      pure (p, [first, wordItem total "ReduceSum:1,2" [read], wordItem reduced "Mul" [total, share],
        wordItem (out0 n) (shaped channels) [reduced]])

/-! ### `Gather` with indices only known when the graph runs

An embedding lookup, as a matrix product: entry `l` of the result along the axis is row `indices[l]` of the data,
which is `onehot @ data` with `onehot[l, n] = 1` where `indices[l]` is `n`. The program differentiates the product;
its adjoint is the scatter-add a repeated index needs. The one-hot matrix is built from the indices with comparisons,
in the caller's graph, and is to the program an input like any other.
-/
def gatherItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  attrsOk "Gather" ["axis"] n.attrs
  let (p, data) ← tensShape p (arg n 0)
  let (p, looked) ← tensShape p (arg n 1)
  let axis ←
    match normAxis data.length (attrInt n.attrs "axis" (false, 0)) with
    | some a => pure a
    | none => throw "Gather: its axis does not fit its operand"
  let size := data.getD axis 0
  if isSym size then throw "Gather along a symbolic axis"
  if looked.length > 1 then
    throw "Gather with indices of rank above 1 that are only known when the graph runs (rank 0 or 1 has a proved rule)"
  let (p, one) := prInit p "f32" [] ["float:1"]
  let (p, places) := prInit p "f32" [1, size] ((List.range size).map toString)
  let (p, asFloat) := prNode p "Cast" [arg n 1] "to=1"
  let (p, colShape) := prInit p "i64" [2] ["-1", "1"]
  let (p, column) := prNode p "Reshape" [asFloat, colShape] ""
  let equal := fun (p : Parsed) (value : String) =>
    let (p, g) := prNode p "Greater" [value, places] ""
    let (p, above) := prNode p "Cast" [g] "to=1"
    let (p, l) := prNode p "Less" [value, places] ""
    let (p, below) := prNode p "Cast" [l] "to=1"
    let (p, a) := prNode p "Sub" [one, above] ""
    let (p, b) := prNode p "Sub" [one, below] ""
    prNode p "Mul" [a, b] ""
  -- A negative index counts from the end: it is `n` where index + size is.
  let (p, sizeF) := prInit p "f32" [] ["float:" ++ toString size]
  let (p, wrapped) := prNode p "Add" [column, sizeF] ""
  let (p, e1) := equal p column
  let (p, e2) := equal p wrapped
  let (p, onehot) := prNode p "Add" [e1, e2] ""
  let count := if looked.isEmpty then "1" else dimName p (looked.getD 0 1)
  let p := setTens p onehot [count, toString size]
  let before := data.take axis
  let after := data.drop (axis + 1)
  let (p, bc) := internMono p (countMono p before (1, []))
  let (p, ac) := internMono p (countMono p after (1, []))
  let (p, flat) := freshTemp p
  let (p, product) := freshTemp p
  let result := before.map (dimName p) ++ (if looked.isEmpty then [] else [count]) ++ after.map (dimName p)
  pure (p, [wordItem flat ("Reshape:" ++ dimName p bc ++ "," ++ toString size ++ "," ++ dimName p ac) [arg n 0],
    wordItem product "MatMul" [onehot, flat],
    wordItem (out0 n) ("Reshape:" ++ joinCommas result "") [product]])

/-! ### Every other node -/

def intsArg (p : Parsed) (n : ONode) (i : Nat) (what : String) : Except String (List Z) :=
  match intsOf p (arg n i) what with
  | .ok v => .ok v.2
  | .error e => .error e

def axesOrRefuse (what : String) (rank : Nat) (zs : List Z) : Except String (List Nat) :=
  match normAxes rank zs [] with
  | some l => .ok l
  | none => .error (what ++ ": its axes do not fit rank " ++ toString rank)

def defaultSteps : Nat → List Z → List Z
  | 0, acc => acc
  | n + 1, acc => defaultSteps n ((false, 1) :: acc)

def zRange : Nat → Nat → List Z → List Z
  | 0, _, acc => acc.reverse
  | n + 1, i, acc => zRange n (i + 1) ((false, i) :: acc)

/-- The axes of a slice with what is read along each. -/
def sliceMaps (tail : Shape) (keep : Nat) :
    List Z → List Z → List Nat → List Z → List (List (Option Nat) × Nat) → Except String (List (List (Option Nat) × Nat))
  | s :: ss, e :: es, a :: as, st :: sts, axes =>
    if st.2 = 0 then .error "Slice with a step of 0"
    else sliceMaps tail keep ss es as sts (setAxis axes (a - keep) (sliceAxis (tail.getD (a - keep) 0) s e st))
  | _, _, _, _, axes => .ok axes

def setAt : Shape → Nat → Nat → Shape
  | [], _, _ => []
  | _ :: ds, 0, x => x :: ds
  | d :: ds, i + 1, x => d :: setAt ds i x

/-- The end of a slice that means "to the end of the axis", whatever its size. -/
def isOpenEnd (z : Z) : Bool := !z.1 && z.2 ≥ 2147483647

/--
What a slice with step 1 is along an axis whose size is not known. Each end is counted from one end of the axis or the
other; a place counted from the start is taken to be one the axis has.
-/
def openSliceWord (axis : Nat) (start stop : Z) : Except String String :=
  let crop := fun (b n e : String) => "Crop:" ++ toString axis ++ "," ++ b ++ "," ++ n ++ "," ++ e
  let empty := "Slice that leaves nothing of an axis"
  if start.1 then
    if isOpenEnd stop then .ok (crop "*" (toString start.2) "0")
    else if stop.1 then
      if stop.2 < start.2 then .ok (crop "*" (toString (start.2 - stop.2)) (toString stop.2)) else .error empty
    else .error "Slice from the end of a symbolic axis to a place counted from its start"
  else if isOpenEnd stop then .ok (crop (toString start.2) "*" "0")
  else if stop.1 then .ok (crop (toString start.2) "*" (toString stop.2))
  else if start.2 < stop.2 then .ok (crop (toString start.2) (toString (stop.2 - start.2)) "*")
  else .error empty

/-- The word that cuts places `lo` up to `hi` out of an axis, all counted from the start or all (`atEnd`, where place 1
is the last) from the end. -/
def windowCrop (axis : Nat) (atEnd : Bool) (lo hi : Nat) : String :=
  let n := toString (hi - lo + 1)
  if atEnd then "Crop:" ++ toString axis ++ ",*," ++ n ++ "," ++ toString (lo - 1)
  else "Crop:" ++ toString axis ++ "," ++ toString lo ++ "," ++ n ++ ",*"

/-- Whether all the places are counted from the same end as the first, and the least and greatest of them. -/
def placeSpan : List Z → Option (Bool × Nat × Nat)
  | [] => none
  | z :: zs => placeSpanMore z.1 zs z.2 z.2
where
  placeSpanMore (atEnd : Bool) : List Z → Nat → Nat → Option (Bool × Nat × Nat)
    | [], lo, hi => some (atEnd, lo, hi)
    | z :: zs, lo, hi =>
      if z.1 == atEnd then placeSpanMore atEnd zs (if z.2 < lo then z.2 else lo) (if z.2 > hi then z.2 else hi)
      else none

/-- The places within the window `windowCrop` cuts out. -/
def shiftPlaces (atEnd : Bool) (lo hi : Nat) : List Z → List Z → List Z
  | [], acc => acc.reverse
  | z :: zs, acc => shiftPlaces atEnd lo hi zs ((false, if atEnd then hi - z.2 else z.2 - lo) :: acc)

/-- The words of a slice of a shape with symbolic sizes, one for each axis it changes. -/
def sliceWords (source : Shape) : List Z → List Z → List Nat → List Z → List String → Except String (List String)
  | s :: ss, e :: es, a :: as, st :: sts, acc =>
    if st.1 || st.2 != 1 then .error "Slice with a step other than 1 along or before a symbolic axis"
    else
      let size := source.getD a 0
      if isSym size then
        match openSliceWord a s e with
        | .error x => .error x
        | .ok w => sliceWords source ss es as sts (w :: acc)
      else
        match sliceAxis size s e st with
        | some b :: r =>
          let left := size - b - (r.length + 1)
          sliceWords source ss es as sts
            (if b + left = 0 then acc
              else ("Crop:" ++ toString a ++ "," ++ toString b ++ ",*," ++ toString left) :: acc)
        | _ => .error "Slice that leaves nothing of an axis"
  | _, _, _, _, acc => .ok acc.reverse

def padWords : List Nat → List Nat → Nat → Nat → List String → List String
  | [], _, _, _, acc => acc.reverse
  | a :: as, pads, i, count, acc =>
    let b := pads.getD i 0
    let e := pads.getD (i + count) 0
    padWords as pads (i + 1) count
      (if b + e = 0 then acc else ("PadZeros:" ++ toString a ++ "," ++ toString b ++ "," ++ toString e) :: acc)

/-- One item after the other, each reading the one before; the last has the node's name. -/
def chainItems (p : Parsed) (name : String) : String → List String → List Item → Parsed × List Item
  | source, [], acc => (p, (wordItem name "Identity" [source] :: acc).reverse)
  | source, [w], acc => (p, (wordItem name w [source] :: acc).reverse)
  | source, w :: ws, acc =>
    let (p1, t) := freshTemp p
    chainItems p1 name t ws (wordItem t w [source] :: acc)

def padMaps (mode : Nat) (source : Shape) : List Nat → List Nat → Nat → Nat →
    List (List (Option Nat) × Nat) → List (List (Option Nat) × Nat)
  | [], _, _, _, axes => axes
  | a :: as, pads, i, count, axes =>
    padMaps mode source as pads (i + 1) count
      (setAxis axes a (padAxis mode (source.getD a 0) (pads.getD i 0) (pads.getD (i + count) 0)))

def broadcastTo : Shape → List Nat → Shape → Option Shape
  | h :: hs, w :: ws, acc =>
    if w = 1 || h = w then broadcastTo hs ws (h :: acc)
    else if h = 1 then broadcastTo hs ws (w :: acc)
    else none
  | [], [], acc => some acc.reverse
  | _, _, _ => none

def reshapeTarget (source : Shape) : List Z → Nat → List (Option Nat) → Option (List (Option Nat))
  | [], _, acc => some acc.reverse
  | z :: zs, i, acc =>
    if z.1 then (if z.2 = 1 then reshapeTarget source zs (i + 1) (none :: acc) else none)
    else if z.2 = 0 && i < source.length then reshapeTarget source zs (i + 1) (some (source.getD i 0) :: acc)
    else reshapeTarget source zs (i + 1) (some z.2 :: acc)

def knownDims : List (Option Nat) → Shape → Shape
  | [], acc => acc.reverse
  | some d :: r, acc => knownDims r (d :: acc)
  | none :: r, acc => knownDims r acc

def countNone : List (Option Nat) → Nat
  | [] => 0
  | none :: r => 1 + countNone r
  | some _ :: r => countNone r

def fillNone (x : Nat) : List (Option Nat) → Shape → Shape
  | [], acc => acc.reverse
  | some d :: r, acc => fillNone x r (d :: acc)
  | none :: r, acc => fillNone x r (x :: acc)

def wordOnly (p : Parsed) (n : ONode) (word : String) (args : List String) : Except String (Parsed × List Item) :=
  .ok (p, [wordItem (out0 n) word args])

def plainOps : List String :=
  ["Add", "Sub", "Mul", "Div", "Neg", "Identity", "Exp", "Tanh", "Sigmoid", "Relu", "Reciprocal", "Sqrt", "Log",
   "MatMul", "Abs", "Erf", "Softplus", "PRelu", "Max", "Min"]

/-- A node with one output that becomes one instruction of the program (`Text.lean`'s operator words). -/
def singleItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  let op := n.op
  if n.outs.length != 1 then throw (op ++ " with " ++ toString n.outs.length ++ " outputs")
  if plainOps.contains op then
    attrsOk op [] n.attrs
    if (op == "Max" || op == "Min") && n.ins.length != 2 then
      throw (op ++ " of " ++ toString n.ins.length ++ " operands has no proved rule")
    wordOnly p n op n.ins
  else if op == "Transpose" then
    attrsOk op ["perm"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let rank := source.length
    let perm ←
      match attrInts n.attrs "perm" with
      | some zs =>
        match natsOf zs [] with
        | some l => pure l
        | none => throw "Transpose with a negative perm"
      | none => pure (List.range rank).reverse
    if !(isPermutation perm rank) then throw ("Transpose with a perm that does not fit rank " ++ toString rank)
    if rank ≥ 2 && isSwapLast perm rank then
      wordOnly p n (if rank = 2 then "Transpose" else "Transpose:" ++ natsWord perm) [arg n 0]
    else
      let item ← tableItem "Transpose" (out0 n) (arg n 0) source (touchedBy perm 0 []) none
        (fun keep tail => permAxes tail (stridesOf tail) (subAll keep (perm.drop keep) []) [])
      pure (p, [item])
  else if op == "LeakyRelu" then
    attrsOk op ["alpha"] n.attrs
    wordOnly p n ("LeakyRelu:" ++ attrFloat n.attrs "alpha" "0.01") n.ins
  else if op == "Elu" then
    attrsOk op ["alpha"] n.attrs
    wordOnly p n ("Elu:" ++ attrFloat n.attrs "alpha" "1.0") n.ins
  else if op == "Clip" then
    attrsOk op [] n.attrs
    let lo := has n 1
    let hi := has n 2
    let which := (if lo then "lo" else "") ++ (if hi then "hi" else "")
    wordOnly p n (if which == "" then "Identity" else "Clip:" ++ which)
      ([arg n 0] ++ (if lo then [arg n 1] else []) ++ (if hi then [arg n 2] else []))
  else if op == "Slice" then
    attrsOk op [] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let starts ← intsArg p n 1 "Slice's starts"
    let ends ← intsArg p n 2 "Slice's ends"
    let axesZ ← if has n 3 then intsArg p n 3 "Slice's axes" else pure (zRange starts.length 0 [])
    let steps ← if has n 4 then intsArg p n 4 "Slice's steps" else pure (defaultSteps starts.length [])
    let axes ← axesOrRefuse "Slice" source.length axesZ
    let keep := keepOf source 0 0
    if anyBelow keep axes then
      let words ← sliceWords source starts ends axes steps []
      return (chainItems p (out0 n) (arg n 0) words [])
    let tail := source.drop keep
    let maps ← sliceMaps tail keep starts ends axes steps (idAxes tail (stridesOf tail) [])
    pure (p, [{ name := out0 n, word := "", args := [arg n 0], table := some (keep, axisLens maps, sepTable maps) }])
  else if op == "Pad" then
    attrsOk op ["mode"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let modeName := attrStr n.attrs "mode" "constant"
    let mode ←
      if modeName == "constant" then pure 0
      else if modeName == "edge" then pure 1
      else if modeName == "wrap" then pure 2
      else if modeName == "reflect" then pure 3
      else throw ("Pad with mode " ++ modeName)
    let padsZ ← intsArg p n 1 "Pad's pads"
    let pads ←
      match natsOf padsZ [] with
      | some l => pure l
      | none => throw "Pad with negative pads"
    let axes ←
      if has n 3 then do
        let zs ← intsArg p n 3 "Pad's axes"
        axesOrRefuse "Pad" source.length zs
      else pure (List.range source.length)
    if pads.length != 2 * axes.length then throw "Pad with pads that do not fit its axes"
    if !(numbers source) then
      if mode ≠ 0 then throw "Pad of a tensor with a symbolic shape, other than with a constant"
      return (chainItems p (out0 n) (arg n 0) (padWords axes pads 0 axes.length []) [])
    let maps := padMaps mode source axes pads 0 axes.length (idAxes source (stridesOf source) [])
    pure (p, [{ name := out0 n, word := "", args := [arg n 0], table := some (0, axisLens maps, sepTable maps) }])
  else if op == "Gather" then
    attrsOk op ["axis"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let axis ←
      match normAxis source.length (attrInt n.attrs "axis" (false, 0)) with
      | some a => pure a
      | none => throw "Gather: its axis does not fit its operand"
    let size := source.getD axis 0
    let (idims, ivals) ← intsOf p (arg n 1) "Gather's indices"
    if isSym size then
      -- The stretch of the axis the places are in, which is of a known size; then the places in it.
      match placeSpan ivals with
      | none => throw "Gather along a symbolic axis of places counted from both ends"
      | some (atEnd, lo, hi) =>
        let word := windowCrop axis atEnd lo hi
        match ivals, idims with
        | [_], [] =>
          return (chainItems p (out0 n) (arg n 0) [word, "Squeeze:" ++ toString axis] [])
        | [_], [_] => return (p, [wordItem (out0 n) word [arg n 0]])
        | _, _ =>
          let source := setAt source axis (hi - lo + 1)
          let keep := keepOf source 0 0
          if axis < keep then throw "Gather of several places along an axis before a symbolic one"
          let tail := source.drop keep
          match gatherAxis (hi - lo + 1) (shiftPlaces atEnd lo hi ivals []) [] with
          | none => throw "Gather with an index out of range"
          | some m =>
            let maps := setAxis (idAxes tail (stridesOf tail) []) (axis - keep) m
            let dims := tail.take (axis - keep) ++ idims ++ tail.drop (axis - keep + 1)
            let (p, t) := freshTemp p
            return (p, [wordItem t word [arg n 0],
              { name := out0 n, word := "", args := [t], table := some (keep, dims, sepTable maps) }])
    let keep := keepOf source 0 0
    if axis < keep then throw "Gather along a symbolic axis"
    let tail := source.drop keep
    match gatherAxis size ivals [] with
    | none => throw "Gather with an index out of range"
    | some m =>
      let maps := setAxis (idAxes tail (stridesOf tail) []) (axis - keep) m
      let dims := tail.take (axis - keep) ++ idims ++ tail.drop (axis - keep + 1)
      pure (p, [{ name := out0 n, word := "", args := [arg n 0], table := some (keep, dims, sepTable maps) }])
  else if op == "DepthToSpace" then
    attrsOk op ["blocksize", "mode"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let block := (attrInt n.attrs "blocksize" (false, 0)).2
    let mode := attrStr n.attrs "mode" "DCR"
    match source with
    | [nb, c, h, w] =>
      if !(numbers source) || block = 0 || c % (block * block) != 0 || !(mode == "DCR" || mode == "CRD") then
        throw "DepthToSpace of that shape, blocksize or mode has no proved rule"
      let c' := c / (block * block)
      let (shape6, perm) :=
        if mode == "DCR" then ([nb, block, block, c', h, w], [0, 3, 4, 1, 5, 2])
        else ([nb, c', block, block, h, w], [0, 1, 4, 2, 5, 3])
      let maps := permAxes shape6 (stridesOf shape6) perm []
      pure (p, [{ name := out0 n, word := "", args := [arg n 0],
                  table := some (0, [nb, c', h * block, w * block], sepTable maps) }])
    | _ => throw "DepthToSpace of a value that is not of rank 4"
  else if op == "Gemm" then
    attrsOk op ["alpha", "beta", "transA", "transB"] n.attrs
    let flags := (if (attrInt n.attrs "transA" (false, 0)).2 != 0 then "tA" else "") ++
      (if (attrInt n.attrs "transB" (false, 0)).2 != 0 then "tB" else "")
    let alpha := attrFloat n.attrs "alpha" "1.0"
    let beta := attrFloat n.attrs "beta" "1.0"
    if isOneText alpha && isOneText beta then wordOnly p n (if flags == "" then "Gemm" else "Gemm:" ++ flags) n.ins
    else wordOnly p n ("Gemm:" ++ flags ++ ";" ++ alpha ++ ";" ++ beta) n.ins
  else if op == "Expand" then
    attrsOk op [] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let reqZ ← intsArg p n 1 "Expand's shape"
    let requested ←
      match natsOf reqZ [] with
      | some l => pure l
      | none => throw "Expand to a negative size"
    let rank := if source.length > requested.length then source.length else requested.length
    let padded := List.replicate (rank - source.length) 1 ++ source
    let wanted := List.replicate (rank - requested.length) 1 ++ requested
    match broadcastTo padded wanted [] with
    | some target => wordOnly p n ("Expand:" ++ dimsWord p target) [arg n 0]
    | none => throw "Expand: the shapes do not broadcast"
  else if op == "ReduceSum" || op == "ReduceMean" || op == "ReduceMax" || op == "ReduceMin" then
    attrsOk op ["keepdims", "noop_with_empty_axes", "axes"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let rank := source.length
    let given ← if has n 1 then intsArg p n 1 (op ++ "'s axes") else pure ((attrInts n.attrs "axes").getD [])
    let axesZ ←
      if given.isEmpty then
        if (attrInt n.attrs "noop_with_empty_axes" (false, 0)).2 != 0 then throw (op ++ " as a no-op has no proved rule")
        else pure (zRange rank 0 [])
      else pure given
    let axes ← axesOrRefuse op rank axesZ
    let keep := if (attrInt n.attrs "keepdims" (false, 1)).2 != 0 then "1" else "0"
    wordOnly p n (op ++ ":" ++ keep ++ "," ++ natsWord (sortNat axes [])) [arg n 0]
  else if op == "GlobalAveragePool" then
    attrsOk op [] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    if source.length < 3 then throw "GlobalAveragePool of a value of rank below 3"
    wordOnly p n ("ReduceMean:1," ++ natsWord ((List.range source.length).drop 2)) n.ins
  else if op == "Squeeze" || op == "Unsqueeze" then
    attrsOk op ["axes"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let given ←
      if has n 1 then intsArg p n 1 (op ++ "'s axes")
      else
        match attrInts n.attrs "axes" with
        | some zs => pure zs
        | none => throw (op ++ " without axes has no proved rule")
    let rank := if op == "Unsqueeze" then source.length + given.length else source.length
    let axes ← axesOrRefuse op rank given
    wordOnly p n (op ++ ":" ++ natsWord (sortNat axes [])) [arg n 0]
  else if op == "Softmax" || op == "LogSoftmax" then
    attrsOk op ["axis"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    match normAxis source.length (attrInt n.attrs "axis" (true, 1)) with
    | some a => wordOnly p n (op ++ ":" ++ toString a) n.ins
    | none => throw (op ++ ": its axis does not fit its operand")
  else if op == "LayerNormalization" then
    attrsOk op ["axis", "epsilon", "stash_type"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    match normAxis source.length (attrInt n.attrs "axis" (true, 1)) with
    | some a => wordOnly p n (op ++ ":" ++ toString a ++ "," ++ attrFloat n.attrs "epsilon" "1e-05") n.ins
    | none => throw (op ++ ": its axis does not fit its operand")
  else if op == "InstanceNormalization" then
    attrsOk op ["epsilon"] n.attrs
    wordOnly p n (op ++ ":" ++ attrFloat n.attrs "epsilon" "1e-05") n.ins
  else if op == "BatchNormalization" then
    attrsOk op ["epsilon", "momentum", "training_mode"] n.attrs
    if (attrInt n.attrs "training_mode" (false, 0)).2 != 0 then
      throw "BatchNormalization in training mode has no proved rule"
    wordOnly p n (op ++ ":" ++ attrFloat n.attrs "epsilon" "1e-05") n.ins
  else if op == "Reshape" then
    attrsOk op ["allowzero"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let requested ← intsArg p n 1 "Reshape's shape"
    if (attrInt n.attrs "allowzero" (false, 0)).2 != 0 then throw "Reshape with allowzero has no proved rule"
    match reshapeTarget source requested 0 [] with
    | none => throw "Reshape to a negative size"
    | some target =>
      if countNone target = 0 then wordOnly p n ("Reshape:" ++ dimsWord p (knownDims target [])) [arg n 0]
      else if countNone target > 1 then throw "Reshape with more than one size to work out"
      else
        -- The size worked out from the others: a division of monomials.
        match monoDiv (countMono p source (1, [])) (countMono p (knownDims target []) (1, [])) with
        | none => throw "Reshape: the sizes do not divide"
        | some m =>
          let (p, d) := internMono p m
          wordOnly p n ("Reshape:" ++ dimsWord p (fillNone d target [])) [arg n 0]
  else if op == "Flatten" then
    attrsOk op ["axis"] n.attrs
    let (p, source) ← tensShape p (arg n 0)
    let z := attrInt n.attrs "axis" (false, 1)
    let axis := if z.1 then source.length - z.2 else z.2
    let (p, head) := internMono p (countMono p (source.take axis) (1, []))
    let (p, tail) := internMono p (countMono p (source.drop axis) (1, []))
    wordOnly p n ("Reshape:" ++ dimsWord p [head, tail]) [arg n 0]
  else if op == "Conv" || op == "AveragePool" || op == "MaxPool" then
    let (p, word) ← windowWord p n
    wordOnly p n word n.ins
  else throw ("no proved gradient rule for ai.onnx::" ++ op)

/-- The first two sizes in which the kept leading axes of the operands of a `Concat` differ. -/
def keptClash : List Shape → Shape → Nat → Option (Nat × Nat)
  | [], _, _ => none
  | s :: rest, first, keep =>
    match shapeClash (s.take keep) first with
    | some c => some c
    | none => keptClash rest first keep

def concatItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  attrsOk "Concat" ["axis"] n.attrs
  let rec shapesOf (p : Parsed) : List String → List Shape → Except String (Parsed × List Shape)
    | [], acc => .ok (p, acc.reverse)
    | name :: names, acc =>
      match tensShape p name with
      | .error e => .error e
      | .ok (p1, s) => shapesOf p1 names (s :: acc)
  let (p, sources) ← shapesOf p n.ins []
  let first := sources.headD []
  let axis ←
    match normAxis first.length (attrInt n.attrs "axis" (false, 0)) with
    | some a => pure a
    | none => throw "Concat: its axis does not fit its operands"
  let keep := sources.foldl (fun k s => let k2 := keepOf s 0 0; if k2 > k then k2 else k) 0
  if keep > 0 && axis < keep then return (p, [wordItem (out0 n) ("ConcatOpen:" ++ toString axis) n.ins])
  match keptClash sources (first.take keep) keep with
  | some (x, y) => throw (clash p x y "Concat along or across a symbolic axis")
  | none => pure ()
  let tails := sources.map (fun s => s.drop keep)
  let sizes := tails.map (fun t => t.getD (axis - keep) 0)
  let total := sumNat sizes
  -- Each operand lands in its own stretch of the result and reads nothing elsewhere; the result is their sum.
  let rec pieces (p : Parsed) : List String → List Shape → Nat → List Item → Parsed × List Item
    | name :: names, t :: ts, offset, acc =>
      let size := t.getD (axis - keep) 0
      let maps := setAxis (idAxes t (stridesOf t) []) (axis - keep) (stretch offset size (total - offset - size))
      let (p1, temp) := freshTemp p
      pieces p1 names ts (offset + size)
        ({ name := temp, word := "", args := [name], table := some (keep, axisLens maps, sepTable maps) } :: acc)
    | _, _, _, acc => (p, acc.reverse)
  let (p, parts) := pieces p n.ins tails 0 []
  let rec sums (p : Parsed) (total : String) : List Item → List Item → Parsed × List Item
    | [], acc => (p, acc.reverse)
    | [piece], acc => (p, (wordItem (out0 n) "Add" [total, piece.name] :: acc).reverse)
    | piece :: rest, acc =>
      let (p1, added) := freshTemp p
      sums p1 added rest (wordItem added "Add" [total, piece.name] :: acc)
  match parts with
  | [] => throw "Concat of nothing"
  | [only] => pure (p, [{ only with name := out0 n }])
  | firstPart :: rest =>
    let (p, adds) := sums p firstPart.name rest []
    pure (p, parts ++ adds)

/-- A split of a known size before a symbolic axis: no table, a part of the axis for each output. -/
def splitCrops (axis : Nat) (source : String) : List String → List Nat → Nat → List Item → List Item
  | name :: names, size :: rest, offset, acc =>
    splitCrops axis source names rest (offset + size)
      (if name == "" then acc
       else wordItem name ("Crop:" ++ toString axis ++ "," ++ toString offset ++ "," ++ toString size ++ ",*") [source]
        :: acc)
  | _, _, _, acc => acc.reverse

def splitItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  attrsOk "Split" ["axis", "split", "num_outputs"] n.attrs
  let (p, source) ← tensShape p (arg n 0)
  let axis ←
    match normAxis source.length (attrInt n.attrs "axis" (false, 0)) with
    | some a => pure a
    | none => throw "Split: its axis does not fit its operand"
  let keep := keepOf source 0 0
  let along := source.getD axis 0
  if isSym along then throw "Split along a symbolic axis"
  let tail := source.drop keep
  let sizes ←
    if has n 1 then do
      let zs ← intsArg p n 1 "Split's sizes"
      match natsOf zs [] with
      | some l => pure l
      | none => throw "Split into negative sizes"
    else
      match (attrInts n.attrs "split").bind (natsOf · []) with
      | some l => pure l
      | none =>
        let count := (attrInt n.attrs "num_outputs" (false, n.outs.length)).2
        let size := ceilDiv along count
        pure (List.replicate (count - 1) size ++ [along - size * (count - 1)])
  if sumNat sizes != along || sizes.length != n.outs.length then throw "Split into sizes that do not fit"
  if axis < keep then return (p, splitCrops axis (arg n 0) n.outs sizes 0 [])
  let rec pieces : List String → List Nat → Nat → List Item → List Item
    | name :: names, size :: rest, offset, acc =>
      if name == "" then pieces names rest (offset + size) acc
      else
        let maps := setAxis (idAxes tail (stridesOf tail) []) (axis - keep) (iota size offset [])
        pieces names rest (offset + size)
          ({ name := name, word := "", args := [arg n 0], table := some (keep, axisLens maps, sepTable maps) } :: acc)
    | _, _, _, acc => acc.reverse
  pure (p, pieces n.outs sizes 0 [])

/-- The instructions a node becomes. -/
def nodeItems (p : Parsed) (n : ONode) : Except String (Parsed × List Item) := do
  let op := n.op
  if (op.splitOn "::").length > 1 then throw ("no proved gradient rule for " ++ op)
  -- A boolean, read by a `Where` (or another of these) only: nothing to differentiate. A constant is a tensor like
  -- any other the slice reads from outside.
  if booleanOps.contains op || op == "Constant" then return (p, [])
  if !(supportedOps.contains op) then throw ("no proved gradient rule for ai.onnx::" ++ op)
  if op == "Dropout" then
    -- In inference mode an identity; the optional mask is not a float.
    attrsOk op ["seed"] n.attrs
    if has n 2 then
      let flag ← intsArg p n 2 "Dropout's training_mode"
      match flag with
      | [(_, 0)] => pure ()
      | _ => throw "Dropout in training mode has no proved rule"
    return (p, [wordItem (out0 n) "Identity" [arg n 0]])
  if op == "Where" then
    -- The program takes the condition as a tensor of 0 and 1.
    attrsOk op [] n.attrs
    match tensWords p (arg n 0) with
    | none => throw ("no static shape for " ++ arg n 0)
    | some words =>
      let (p, cond) := prNode p "Cast" [arg n 0] "to=1"
      return (setTens p cond words, [wordItem (out0 n) "Where" [cond, arg n 1, arg n 2]])
  if op == "Concat" then return (← concatItems p n)
  if op == "Split" then return (← splitItems p n)
  if op == "QuantizeLinear" || op == "DequantizeLinear" then
    -- The straight-through convention: the pair is differentiated as the identity on its first operand. This is a
    -- training convention, not the derivative, and the proof says nothing about it.
    attrsOk op ["axis", "saturate", "block_size", "output_dtype"] n.attrs
    return (p, [wordItem (out0 n) "Identity" [arg n 0]])
  if op == "Cast" then
    -- Between float types the value is the same number, and the gradient is cast back. The operand is taken to be
    -- float32, which cannot be checked for a cast to float32 itself.
    attrsOk op ["to", "saturate"] n.attrs
    let to := (attrInt n.attrs "to" (false, 0)).2
    if to = 11 || to = 10 || to = 16 then return (p, [wordItem (out0 n) "Cast:1" [arg n 0]])
    throw ("Cast to " ++ toString to ++ " is not differentiated: only a Cast to a float type other than float32 is")
  if op == "Gather" && (findInts p.ox.ints (arg n 1)).isNone then return (← gatherItems p n)
  if op == "Conv" || op == "AveragePool" || op == "MaxPool" then
    match tensWords p (arg n 0) with
    | some words => if words.length > 4 then return (← windowItems p n)
    | none => pure ()
  singleItems p n

/-! ### The whole slice -/

def translateNodes : Parsed → List (List String) → List Item → Except String (Parsed × List Item)
  | p, [], acc => .ok (p, acc.reverse)
  | p, words :: rest, acc =>
    match decodeNode words with
    | none => .error "bad onnx line"
    | some n =>
      match nodeItems p n with
      | .error e => .error e
      | .ok (p1, items) => translateNodes p1 rest (items.reverse ++ acc)

def inSet (set : Array (List String)) (name : String) : Bool := (set.getD (nameHash name) []).contains name

def addSet (set : Array (List String)) (name : String) : Array (List String) :=
  let h := nameHash name
  let old := set.getD h []
  (set.set! h []).set! h (name :: old)

/-- What the items read that none of them defines, in the order met. -/
def findInputs : List Item → Array (List String) → List String → List String
  | [], _, acc => acc.reverse
  | it :: rest, seen, acc =>
    let rec args (seen : Array (List String)) (acc : List String) : List String → Array (List String) × List String
      | [] => (seen, acc)
      | a :: as => if inSet seen a then args seen acc as else args (addSet seen a) (a :: acc) as
    let (seen1, acc1) := args seen acc it.args
    findInputs rest (addSet seen1 it.name) acc1

def addInputs : Parsed → List String → Except String Parsed
  | p, [] => .ok p
  | p, name :: names =>
    match tensShape p name with
    | .error e => .error e
    | .ok (p1, s) =>
      match p1 with
      | { names := ns, shapes, nin, ops, index, syms, monos, out, pfx, consts, aliases, emit, wants, declared, ox, subst } =>
        let i := ns.size
        addInputs { names := ns.push name, shapes := shapes.push s, nin := nin + 1, ops := ops,
                    index := indexName index name i, syms := syms, monos := monos, out := out, pfx := pfx,
                    consts := consts, aliases := aliases, emit := emit, wants := wants, declared := declared,
                    ox := ox, subst := subst } names

def addItems : Parsed → List Item → Except String Parsed
  | p, [] => .ok p
  | p, it :: rest =>
    match lookupAll p it.args with
    | .error e => .error e
    | .ok ids =>
      match it.table with
      | none =>
        match addNode p it.name it.word ids with
        | .error e => .error e
        | .ok p1 => addItems p1 rest
      | some (keep, dims, tb) =>
        let a := ids.headD 0
        let s := shpOf p.shapes a
        let lead := s.take keep
        let tail := s.drop keep
        if anySym tail then .error "refused: an index table over a symbolic shape"
        else
          let (p1, x1) := addHidden p (.reshape s (lead ++ [prod tail]) a)
          let (p2, x2) := addHidden p1 (.take lead (prod tail) tb x1)
          addItems (addOp p2 it.name (.reshape (lead ++ [tb.length]) (lead ++ dims) x2)) rest

/-- The size a factor of a dimension is about: `L` for `L` and `L-1`; nothing for a number. -/
def addSizes : List String → List String → List String
  | [], acc => acc
  | w :: ws, acc =>
    match w.toNat? with
    | some _ => addSizes ws acc
    | none =>
      let u := (atomOf w).1
      addSizes ws (if acc.contains u then acc else u :: acc)

def addDimSizes : List String → List String → List String
  | [], acc => acc
  | d :: ds, acc =>
    match d.toNat? with
    | some _ => addDimSizes ds acc
    | none => addDimSizes ds (addSizes (d.splitOn "*") acc)

def allKnown (known : List String) : List String → Bool
  | [] => true
  | u :: us => if known.contains u then allKnown known us else false

/-- Whether a dimension names a size none of the slice's inputs has. -/
def dimOpen (known : List String) (d : String) : Bool :=
  match d.toNat? with
  | some _ => false
  | none => !(allKnown known (addSizes (d.splitOn "*") []))

def anyDimOpen (known : List String) : List String → Bool
  | [] => false
  | d :: ds => if dimOpen known d then true else anyDimOpen known ds

/-- Whether the caller has no shape for `name`, or one that names a size none of the slice's inputs has. -/
def shapeOpen (p : Parsed) (known : List String) (name : String) : Bool :=
  if name == "" then false
  else
    match tensWords p name with
    | none => true
    | some words => anyDimOpen known words

def anyOpen (p : Parsed) (known : List String) : List String → Bool
  | [] => false
  | n :: ns => if shapeOpen p known n then true else anyOpen p known ns

def anyNodeOpen (p : Parsed) (known : List String) : List (List String) → Bool
  | [] => false
  | words :: rest =>
    match decodeNode words with
    | some n =>
      if !(booleanOps.contains n.op) && n.op != "Constant" && anyOpen p known n.outs then true
      else anyNodeOpen p known rest
    | none => anyNodeOpen p known rest

def nodeOuts : List (List String) → Array (List String) → Array (List String)
  | [], set => set
  | words :: rest, set =>
    match decodeNode words with
    | some n => nodeOuts rest (n.outs.foldl addSet set)
    | none => nodeOuts rest set

def argSizes (p : Parsed) (made : Array (List String)) : List String → List String → List String
  | [], acc => acc
  | a :: as, acc =>
    if inSet made a then argSizes p made as acc
    else
      match tensWords p a with
      | some words => argSizes p made as (addDimSizes words acc)
      | none => argSizes p made as acc

/-- The sizes named in the shapes of what the nodes read and none of them makes. -/
def inputSizes (p : Parsed) (made : Array (List String)) : List (List String) → List String → List String
  | [], acc => acc
  | words :: rest, acc =>
    match decodeNode words with
    | some n => inputSizes p made rest (argSizes p made n.ins acc)
    | none => inputSizes p made rest acc

/-- The arguments the program does not have yet. -/
def missingArgs (q : Parsed) : List Item → List String → List String → List String
  | [], _, acc => acc.reverse
  | it :: rest, made, acc =>
    let rec args : List String → List String → List String
      | [], acc => acc
      | a :: as, acc =>
        if (lookupName q a).isSome || made.contains a || acc.contains a then args as acc else args as (a :: acc)
    missingArgs q rest (it.name :: made) (args it.args acc)

/-- `words` with each open size replaced by the one worked out, and what each such name stands for. -/
def closeDims (q : Parsed) (known : List String) : List String → Shape → List String → List (String × String) →
    List String × List (String × String)
  | w :: ws, d :: ds, acc, named =>
    if dimOpen known w then
      let t := dimName q d
      closeDims q known ws ds (t :: acc)
        (if isSizeAtom w && !(w.startsWith "u") && (substOf named w).isNone then (w, t) :: named else named)
    else closeDims q known ws ds (w :: acc) named
  | _, _, acc, named => (acc.reverse, named)
where
  isSizeAtom (w : String) : Bool := (w.splitOn "*").length = 1 && (atomOf w).1 == w

def dimWordsOf (q : Parsed) : Shape → List String → List String
  | [], acc => acc.reverse
  | d :: ds, acc => dimWordsOf q ds (dimName q d :: acc)

/-- `p` with the sizes `q` has worked out for the tensors the caller could not say them for. A shape of another rank is
left as it is, to be refused. -/
def learnShapes (q : Parsed) (known : List String) : Parsed → List String → Parsed
  | p, [] => p
  | p, name :: names =>
    if shapeOpen p known name then
      match lookupName q name with
      | some i =>
        let s := shpOf q.shapes i
        match tensWords p name with
        | none => learnShapes q known (setTens p name (dimWordsOf q s [])) names
        | some words =>
          if words.length = s.length then
            let (closed, named) := closeDims q known words s [] p.subst
            learnShapes q known (setTens { p with subst := named } name closed) names
          else learnShapes q known p names
      | none => learnShapes q known p names
    else learnShapes q known p names

/--
`translateNodes` where the caller could not say every size. What a slice leaves of an axis `L` has no name in ONNX,
or one that shape inference made up (`unk__0`); the next node's translation wants the size. So the program is written
along, in `q` (its inputs where they are met, which only its numbering minds), and a size that no input of the slice
has is read as the one the program has. Nothing is assumed: such a name says no more than that. A name an input has
is a claim about that input, and is checked like any other.
-/
def translateOpen (known : List String) :
    Parsed → Parsed → List (List String) → List Item → Except String (Parsed × List Item)
  | p, _, [], acc => .ok (p, acc.reverse)
  | p, q, words :: rest, acc =>
    match decodeNode words with
    | none => .error "bad onnx line"
    | some n =>
      match nodeItems p n with
      | .error e => .error e
      | .ok (p1, items) =>
        match addInputs { q with ox := p1.ox, subst := p1.subst } (missingArgs q items [] []) with
        | .error e => .error e
        | .ok q1 =>
          match addItems q1 items with
          | .error e => .error e
          | .ok q2 => translateOpen known (learnShapes q2 known p1 n.outs) q2 rest (items.reverse ++ acc)

def declareItems (p : Parsed) : List Item → List (List String) → List (List String)
  | [], acc => acc
  | it :: rest, acc =>
    if it.name.startsWith "?" then declareItems p rest acc
    else
      match tensWords p it.name with
      | some words => declareItems p rest ((it.name :: words) :: acc)
      | none => declareItems p rest acc

/-
Each set of names below is made in a function of its own, which is not inlined: the empty table is then that
function's alone and is filled in place. Written out in `translateAll`, the compiler shares one empty table between
the uses, and each use starts by copying its 4096 buckets.
-/
/-- The names the nodes define. -/
@[noinline] def madeNames (nodes : List (List String)) : Array (List String) :=
  nodeOuts nodes (Array.replicate nameBuckets [])

/-- `findInputs` from nothing seen. -/
@[noinline] def inputNames (items : List Item) : List String :=
  findInputs items (Array.replicate nameBuckets []) []

/-- The ONNX nodes of the slice as the program: inputs first (what the nodes read that none defines, and the output
itself when no node defines it), then the instructions. -/
def translateAll (p : Parsed) : Except String Parsed :=
  let nodes := p.ox.nodes.reverse
  let made := madeNames nodes
  let known := inputSizes p made nodes []
  match (if anyNodeOpen p known nodes then translateOpen known p p nodes [] else translateNodes p nodes []) with
  | .error e => .error e
  | .ok (p1, items) =>
    let inputs := inputNames items
    -- The output is its own input when nothing defines it: one question, so the two lists are asked, not a table.
    let more :=
      match p1.out with
      | some o => if inputs.contains o || items.any (fun it => it.name == o) then [] else [o]
      | none => []
    match addInputs p1 (inputs ++ more) with
    | .error e => .error e
    | .ok p2 =>
      match addItems p2 items with
      | .error e => .error e
      | .ok p3 => .ok { p3 with declared := declareItems p3 items p3.declared }

end Nfcxx.Autograd
