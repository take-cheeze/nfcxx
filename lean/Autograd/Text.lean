import Autograd.Graph

/-!
The text interface of `onnx_autograd`: a forward program in, the instructions of its gradient out.

Input, one item per line (`#` starts a comment line):

    input NAME DIM...           a tensor the gradient is taken against, with its shape
    node NAME OP ARG...         NAME = OP(ARG...); OP is an ONNX operator name
    output NAME                 the tensor to differentiate
    prefix P                    the prefix of the names of emitted tensors (default `grad_`)

OP is `Add`, `Sub`, `Mul`, `Div` (the two operands broadcast as in ONNX), `Neg`, `Identity`, `Exp`, `Tanh`, `Sigmoid`,
`Relu`, `Sign`, `Reciprocal`, `Sqrt`, `Log`, `MatMul` and `Transpose` (matrices), and, with their attributes after a
colon:

    Expand:D1,D2,...            broadcast to that shape
    SumTo:D1,D2,...             sum down to that shape (`ReduceSum` over leading axes, and, keeping the axis, over
                                each axis where the target has size 1)
    Gemm, Gemm:tA, Gemm:tB, Gemm:tAtB     A' · B' (+ C), with `transA` / `transB`; `alpha` and `beta` are 1
    ReduceSum:K,A1,A2,...       sum over those axes; K is `keepdims` (0 or 1)
    ReduceMean:K,A1,A2,...      the same sum times the constant 1/n
    Squeeze:A1,...  Unsqueeze:A1,...      remove or insert axes of size 1
    Softmax:A  LogSoftmax:A     along axis A
    Transpose:P1,P2,...         a permutation that swaps the last two axes and keeps the others
    LayerNormalization:A,EPS    operands X, scale and (optionally) bias; over the axes from A on
    InstanceNormalization:EPS   operands X, scale, bias
    BatchNormalization:EPS      operands X, scale, bias, mean, var (inference form)

`MatMul` also takes operands with leading batch axes, which broadcast. Axes are counted from 0.

Output:

    seed NAME DIM...            the tensor the caller supplies: the adjoint of the output
    node NAME OP ARG...         an ONNX node (`Transpose` swaps the two axes of a matrix)
    ones NAME DIM...            a tensor of ones (`ConstantOfShape`)
    expand NAME SRC P D... / F...  NAME = SRC, of shape D, broadcast to shape F (`Expand`): the first P axes of F are
                                new, and axis i of D is repeated where D[i] = 1
    sumto NAME SRC P D... / E...   NAME = SRC, of shape (P leading axes) ++ E, summed down to shape D: over the P
                                leading axes, and over each axis i with D[i] = 1, which is kept
    reshape NAME SRC DIM...     NAME = SRC with axes of size 1 removed or inserted, which gives that shape
    const NAME VALUE            a scalar constant: `recip:N` is 1/N, `float:TEXT` is the number TEXT
    swaplast NAME SRC RANK      NAME = SRC, of that rank, with its last two axes swapped (`Transpose`)
    grad INPUT NAME             the gradient of INPUT is tensor NAME; `-` when the output does not depend on it

A program is rewritten into the instructions of `Autograd/Graph.lean` before it is differentiated: an operand that has
to broadcast gets an `expand` instruction of its own, `Gemm` becomes transposes, a matrix product and a sum,
`ReduceMean` a sum times a constant, and each normalization the subtractions, means, square root and division it is
defined by. Those are forward values without a name in the caller's graph; the ones the gradient reads are printed first, as nodes
named `P` `h` number.

This file only reads names and prints them. The instructions come from `backward`, and a program is differentiated
only when it passes `wfProg`, which is the hypothesis of `backward_correct`.
-/

namespace Nfcxx.Autograd

/-- The number of the value called `s`. -/
def findName : List String → String → Nat → Option Nat
  | [], _, _ => none
  | n :: ns, s, i => if n == s then some i else findName ns s (i + 1)

def shpOf (shapes : List Shape) : Nat → Shape := fun j => shapes.getD j []

/-- The shape with an axis of size 1 inserted at each marked place of the mask. -/
def unsqShape : List Bool → Shape → Shape
  | true :: m, ds => 1 :: unsqShape m ds
  | false :: m, d :: ds => d :: unsqShape m ds
  | _, _ => []

/-- The shape an instruction's value has, when its operands fit. `wfProg` checks the result. -/
def shapeOf (shp : Nat → Shape) : Op → Shape
  | .add a _ | .sub a _ | .mul a _ | .div a _ => shp a
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a | .recip a | .sqrt a | .log a => shp a
  | .ones s => s
  | .matmul _ a b =>
    match shp a, shp b with
    | [m, _], [_, c] => [m, c]
    | _, _ => []
  | .transpose a =>
    match shp a with
    | [m, c] => [c, m]
    | _ => []
  | .expand pre _ t _ => pre ++ t
  | .sumTo _ sa _ _ => sa
  | .konst _ s => s
  | .squeeze m a =>
    match sqShape m (shp a) with
    | some r => r
    | none => []
  | .unsqueeze m a => unsqShape m (shp a)
  | .softmax _ t _ | .logsoftmax _ t _ => t
  | .bmatmul bs m _ c _ _ => bs ++ [m, c]
  | .btranspose bs m c _ => bs ++ [c, m]

/-- `s` with each axis listed in `axes` set to 1; `i` is the number of the first axis of `s`. -/
def setAxes1 : Shape → List Nat → Nat → Shape
  | [], _, _ => []
  | d :: ds, axes, i => (if axes.contains i then 1 else d) :: setAxes1 ds axes (i + 1)

/-- A mask of `n` axes, numbered from `i`, marking those listed in `axes`. -/
def maskAxes : Nat → List Nat → Nat → List Bool
  | 0, _, _ => []
  | n + 1, axes, i => axes.contains i :: maskAxes n axes (i + 1)

/-- The number of entries along the axes listed in `axes`. -/
def prodAxes : Shape → List Nat → Nat → Nat
  | [], _, _ => 1
  | d :: ds, axes, i => (if axes.contains i then d else 1) * prodAxes ds axes (i + 1)

/-- The places a mask marks, numbered from `i`. -/
def markedAxes : List Bool → Nat → List Nat
  | [], _ => []
  | true :: m, i => i :: markedAxes m (i + 1)
  | false :: m, i => markedAxes m (i + 1)

/-- The axes `a, a + 1, ..., a + n - 1`. -/
def axesFrom : Nat → Nat → List Nat
  | _, 0 => []
  | a, n + 1 => a :: axesFrom (a + 1) n

/-- Whether the permutation keeps the first `n` axes (numbered from `i`) and swaps the two after them. -/
def swapsLastTwo : List Nat → Nat → Bool
  | [a, b], i => a == i + 1 && b == i
  | a :: rest, i => a == i && swapsLastTwo rest (i + 1)
  | [], _ => false

/-- The shape two reversed shapes broadcast to, reversed. -/
def bshapeRev : Shape → Shape → Option Shape
  | [], ys => some ys
  | xs, [] => some xs
  | x :: xs, y :: ys =>
    match bshapeRev xs ys with
    | none => none
    | some r => if x = y then some (x :: r) else if x = 1 then some (y :: r) else if y = 1 then some (x :: r) else none

/-- The shape two shapes broadcast to, aligned at their last axes. -/
def bshape (a b : Shape) : Option Shape :=
  match bshapeRev a.reverse b.reverse with
  | some r => some r.reverse
  | none => none

structure Parsed where
  /-- The name of each value; empty for a value the rewriting added. -/
  names : List String
  shapes : List Shape
  nin : Nat
  ops : List Op
  out : Option String
  pfx : String
  /-- The constants, by number: what each one is (`recip:12`, `float:1e-05`). -/
  consts : List String

/-- Append an instruction; its value gets the name `name` and the next number. -/
def addOp (p : Parsed) (name : String) (op : Op) : Parsed :=
  { p with names := p.names ++ [name], shapes := p.shapes ++ [shapeOf (shpOf p.shapes) op], ops := p.ops ++ [op] }

/-- Value `a` at shape `s`: itself, or a new `expand` of it. -/
def toShape (p : Parsed) (a : Nat) (s : Shape) : Parsed × Nat :=
  let sa := shpOf p.shapes a
  if sa = s then (p, a)
  else
    let k := s.length - sa.length
    (addOp p "" (.expand (s.take k) sa (s.drop k) a), p.names.length)

/-- Append an instruction without a name; its value's number comes back. -/
def addHidden (p : Parsed) (op : Op) : Parsed × Nat := (addOp p "" op, p.names.length)

/-- Give the last value its name. -/
def renameLast (p : Parsed) (name : String) : Parsed :=
  { p with names := p.names.take (p.names.length - 1) ++ [name] }

/-- A scalar constant described by `desc`, as a new value. -/
def addConst (p : Parsed) (desc : String) : Parsed × Nat :=
  match findName p.consts desc 0 with
  | some i => addHidden p (.konst i [])
  | none => addHidden { p with consts := p.consts ++ [desc] } (.konst p.consts.length [])

def parseDims : List String → Except String Shape
  | [] => pure []
  | d :: ds =>
    match d.toNat? with
    | some n => do
      let rest ← parseDims ds
      pure (n :: rest)
    | none => throw ("bad dimension " ++ d)

def lookupAll (names : List String) : List String → Except String (List Nat)
  | [] => pure []
  | a :: as =>
    match findName names a 0 with
    | some i => do
      let rest ← lookupAll names as
      pure (i :: rest)
    | none => throw ("unknown tensor " ++ a)

/-- An elementwise instruction of two operands, which broadcast to a common shape first. -/
def addBinary (p : Parsed) (name : String) (mk : Nat → Nat → Op) (a b : Nat) : Except String Parsed :=
  match bshape (shpOf p.shapes a) (shpOf p.shapes b) with
  | none => throw "refused: the shapes of the two operands do not broadcast"
  | some s =>
    let (p1, a1) := toShape p a s
    let (p2, b1) := toShape p1 b s
    pure (addOp p2 name (mk a1 b1))

/-- A hidden elementwise instruction of two operands; its value's number comes back. -/
def hiddenBinary (p : Parsed) (mk : Nat → Nat → Op) (a b : Nat) : Except String (Parsed × Nat) := do
  let p1 ← addBinary p "" mk a b
  pure (p1, p1.names.length - 1)

/-- The sum (or, with `mean`, the mean) of `a` over `axes`, as a hidden value; the reduced axes are kept. -/
def hiddenReduce (p : Parsed) (mean : Bool) (axes : List Nat) (a : Nat) : Except String (Parsed × Nat) :=
  let s := shpOf p.shapes a
  if axes.any (fun x => x ≥ s.length) then throw "refused: a reduction axis is out of range"
  else
    let (p1, r) := addHidden p (.sumTo [] (setAxes1 s axes 0) s a)
    if mean then
      let (p2, c) := addConst p1 ("recip:" ++ toString (prodAxes s axes 0))
      hiddenBinary p2 .mul r c
    else pure (p1, r)

/-- `(x - mean) / sqrt (var + eps)`, as a hidden value; `mean` and `var` broadcast against `x`. -/
def hiddenNormalize (p : Parsed) (eps : String) (x mean var : Nat) : Except String (Parsed × Nat) := do
  let (p1, d) ← hiddenBinary p .sub x mean
  let (p2, e) := addConst p1 ("float:" ++ eps)
  let (p3, ve) ← hiddenBinary p2 .add var e
  let (p4, sd) := addHidden p3 (.sqrt ve)
  hiddenBinary p4 .div d sd

/-- `x` centred and scaled by its own mean and variance over `axes`: `(x - m) / sqrt (mean ((x - m)²) + eps)`. -/
def hiddenStandardize (p : Parsed) (eps : String) (axes : List Nat) (x : Nat) : Except String (Parsed × Nat) := do
  let (p1, m) ← hiddenReduce p true axes x
  let (p2, d) ← hiddenBinary p1 .sub x m
  let (p3, dd) ← hiddenBinary p2 .mul d d
  let (p4, v) ← hiddenReduce p3 true axes dd
  let (p5, e) := addConst p4 ("float:" ++ eps)
  let (p6, ve) ← hiddenBinary p5 .add v e
  let (p7, sd) := addHidden p6 (.sqrt ve)
  hiddenBinary p7 .div d sd

/-- A per-channel parameter of shape `[C]`, as a value of shape `[C, 1, ..., 1]` that broadcasts against `x`. -/
def channelParam (p : Parsed) (rank : Nat) (a : Nat) : Parsed × Nat :=
  if rank ≤ 2 then (p, a) else addHidden p (.unsqueeze (false :: maskAxes (rank - 2) (axesFrom 0 (rank - 2)) 0) a)

/-- The matrix product, with leading batch axes that broadcast. -/
def addMatMul (p : Parsed) (name : String) (a b : Nat) : Except String Parsed :=
  let sa := shpOf p.shapes a
  let sb := shpOf p.shapes b
  if sa.length < 2 || sb.length < 2 then throw "refused: an operand of MatMul has rank below 2"
  else
    let ma := sa.drop (sa.length - 2)
    let mb := sb.drop (sb.length - 2)
    match bshape (sa.take (sa.length - 2)) (sb.take (sb.length - 2)), ma, mb with
    | some bs, [m, k], [_, c] =>
      if bs.isEmpty then pure (addOp p name (.matmul k a b))
      else
        let (p1, a1) := toShape p a (bs ++ ma)
        let (p2, b1) := toShape p1 b (bs ++ mb)
        pure (addOp p2 name (.bmatmul bs m k c a1 b1))
    | _, _, _ => throw "refused: the batch axes of the operands of MatMul do not broadcast"

/-- `A' · B'`, with the transposes `Gemm` asks for. -/
def addGemmProduct (p : Parsed) (name : String) (tA tB : Bool) (a b : Nat) : Except String Parsed :=
  let (p1, a1) := if tA then (addOp p "" (.transpose a), p.names.length) else (p, a)
  let (p2, b1) := if tB then (addOp p1 "" (.transpose b), p1.names.length) else (p1, b)
  match shpOf p2.shapes a1 with
  | [_, k] => pure (addOp p2 name (.matmul k a1 b1))
  | _ => throw "refused: the first operand of the product is not a matrix"

def addNode (p : Parsed) (name opName : String) (args : List Nat) : Except String Parsed :=
  let shp := shpOf p.shapes
  match opName.splitOn ":" with
  | [base] =>
    match base, args with
    | "Add", [a, b] => addBinary p name .add a b
    | "Sub", [a, b] => addBinary p name .sub a b
    | "Mul", [a, b] => addBinary p name .mul a b
    | "Div", [a, b] => addBinary p name .div a b
    | "Neg", [a] => pure (addOp p name (.neg a))
    | "Identity", [a] => pure (addOp p name (.ident a))
    | "Exp", [a] => pure (addOp p name (.exp a))
    | "Tanh", [a] => pure (addOp p name (.tanh a))
    | "Sigmoid", [a] => pure (addOp p name (.sigmoid a))
    | "Relu", [a] => pure (addOp p name (.relu a))
    | "Sign", [a] => pure (addOp p name (.sign a))
    | "Reciprocal", [a] => pure (addOp p name (.recip a))
    | "Sqrt", [a] => pure (addOp p name (.sqrt a))
    | "Log", [a] => pure (addOp p name (.log a))
    | "Transpose", [a] => pure (addOp p name (.transpose a))
    | "MatMul", [a, b] => addMatMul p name a b
    | "Gemm", [a, b] => addGemmProduct p name false false a b
    | "Gemm", [a, b, c] => do
      let p1 ← addGemmProduct p "" false false a b
      addBinary p1 name .add p.names.length c
    | _, _ => throw ("no gradient rule for " ++ opName ++ " with " ++ toString args.length ++ " operands")
  | [base, attr] =>
    match base, args with
    | "Expand", [a] => do
      let s ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      let sa := shp a
      if s.length < sa.length then throw "refused: Expand to a shape of lower rank"
      else
        let k := s.length - sa.length
        pure (addOp p name (.expand (s.take k) sa (s.drop k) a))
    | "SumTo", [a] => do
      let sa ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      let s := shp a
      if s.length < sa.length then throw "refused: SumTo a shape of higher rank"
      else
        let k := s.length - sa.length
        pure (addOp p name (.sumTo (s.take k) sa (s.drop k) a))
    | "ReduceSum", [a] | "ReduceMean", [a] => do
      match ← parseDims ((attr.splitOn ",").filter (fun w => w != "")) with
      | keep :: axes =>
        let (p1, r) ← hiddenReduce p (base == "ReduceMean") axes a
        if keep == 0 then
          pure (addOp p1 name (.squeeze (maskAxes (shp a).length axes 0) r))
        else pure (renameLast p1 name)
      | [] => throw ("bad attributes of " ++ opName)
    | "Squeeze", [a] => do
      let axes ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      pure (addOp p name (.squeeze (maskAxes (shp a).length axes 0) a))
    | "Unsqueeze", [a] => do
      let axes ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      pure (addOp p name (.unsqueeze (maskAxes ((shp a).length + axes.length) axes 0) a))
    | "Softmax", [a] | "LogSoftmax", [a] => do
      match ← parseDims ((attr.splitOn ",").filter (fun w => w != "")) with
      | [axis] =>
        let s := shp a
        if axis ≥ s.length then throw "refused: the axis is out of range"
        else if base == "Softmax" then pure (addOp p name (.softmax (setAxes1 s [axis] 0) s a))
        else pure (addOp p name (.logsoftmax (setAxes1 s [axis] 0) s a))
      | _ => throw ("bad attributes of " ++ opName)
    | "Transpose", [a] => do
      let perm ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      let s := shp a
      if perm.length != s.length || !(swapsLastTwo perm 0) then
        throw "refused: a Transpose that does more than swap the last two axes"
      else
        match s.drop (s.length - 2) with
        | [m, c] =>
          if s.length == 2 then pure (addOp p name (.transpose a))
          else pure (addOp p name (.btranspose (s.take (s.length - 2)) m c a))
        | _ => throw "refused: Transpose of a value of rank below 2"
    | "LayerNormalization", x :: scale :: rest =>
      match attr.splitOn "," with
      | [axisText, eps] =>
        match axisText.toNat? with
        | none => throw ("bad attributes of " ++ opName)
        | some axis => do
          let rank := (shp x).length
          if axis ≥ rank then throw "refused: the axis is out of range"
          else
            let (p1, n) ← hiddenStandardize p eps (axesFrom axis (rank - axis)) x
            match rest with
            | [] => addBinary p1 name .mul n scale
            | [bias] => do
              let (p2, y) ← hiddenBinary p1 .mul n scale
              addBinary p2 name .add y bias
            | _ => throw "LayerNormalization takes two or three operands"
      | _ => throw ("bad attributes of " ++ opName)
    | "InstanceNormalization", [x, scale, bias] => do
      let rank := (shp x).length
      if rank < 3 then throw "refused: InstanceNormalization of a value of rank below 3"
      else
        let (p1, n) ← hiddenStandardize p attr (axesFrom 2 (rank - 2)) x
        let (p2, sc) := channelParam p1 rank scale
        let (p3, bi) := channelParam p2 rank bias
        let (p4, y) ← hiddenBinary p3 .mul n sc
        addBinary p4 name .add y bi
    | "BatchNormalization", [x, scale, bias, mean, var] => do
      let rank := (shp x).length
      if rank < 2 then throw "refused: BatchNormalization of a value of rank below 2"
      else
        let (p1, me) := channelParam p rank mean
        let (p2, va) := channelParam p1 rank var
        let (p3, n) ← hiddenNormalize p2 attr x me va
        let (p4, sc) := channelParam p3 rank scale
        let (p5, bi) := channelParam p4 rank bias
        let (p6, y) ← hiddenBinary p5 .mul n sc
        addBinary p6 name .add y bi
    | "Gemm", a :: b :: rest =>
      let tA := attr == "tA" || attr == "tAtB"
      let tB := attr == "tB" || attr == "tAtB"
      if !(tA || tB) then throw ("bad Gemm attributes " ++ attr)
      else
        match rest with
        | [] => addGemmProduct p name tA tB a b
        | [c] => do
          let p1 ← addGemmProduct p "" tA tB a b
          addBinary p1 name .add (p1.names.length - 1) c
        | _ => throw "Gemm takes two or three operands"
    | _, _ => throw ("no gradient rule for " ++ opName ++ " with " ++ toString args.length ++ " operands")
  | _ => throw ("bad operator " ++ opName)

def parseLine (p : Parsed) (line : String) : Except String Parsed :=
  match (line.splitOn " ").filter (fun w => w != "") with
  | [] => pure p
  | "input" :: name :: dims =>
    if !p.ops.isEmpty then throw ("input " ++ name ++ " comes after a node")
    else if (findName p.names name 0).isSome then throw ("tensor " ++ name ++ " is defined twice")
    else do
      let s ← parseDims dims
      pure { p with names := p.names ++ [name], shapes := p.shapes ++ [s], nin := p.nin + 1 }
  | "node" :: name :: opName :: args =>
    if (findName p.names name 0).isSome then throw ("tensor " ++ name ++ " is defined twice")
    else do
      let ids ← lookupAll p.names args
      addNode p name opName ids
  | ["output", name] => pure { p with out := some name }
  | ["prefix", s] => pure { p with pfx := s }
  | w :: _ => if w.startsWith "#" then pure p else throw ("bad line: " ++ line)

def parseLines (p : Parsed) : List String → Except String Parsed
  | [] => pure p
  | l :: ls => do
    let p' ← parseLine p l
    parseLines p' ls

def dimsText (s : Shape) : String :=
  s.foldl (fun acc d => acc ++ " " ++ toString d) ""

/--
The name of value `j`: forward values keep theirs, and the ones the rewriting added, the seed and the emitted values
get the prefix.
-/
def valName (p : Parsed) (N : Nat) (j : Nat) : String :=
  if j < N then
    let n := p.names.getD j ""
    if n == "" then p.pfx ++ "h" ++ toString j else n
  else if j = N then p.pfx ++ "seed"
  else p.pfx ++ toString (j - N - 1)

/-- The first axis where the two shapes differ, numbered from `i`. -/
def firstDiff : Shape → Shape → Nat → Nat
  | d :: ds, e :: es, i => if d = e then firstDiff ds es (i + 1) else i
  | _, _, i => i

def opLine (consts : List String) (shp : Nat → Shape) (nm : Nat → String) (out : Nat) : Op → String
  | .add a b => "node " ++ nm out ++ " Add " ++ nm a ++ " " ++ nm b
  | .sub a b => "node " ++ nm out ++ " Sub " ++ nm a ++ " " ++ nm b
  | .mul a b => "node " ++ nm out ++ " Mul " ++ nm a ++ " " ++ nm b
  | .div a b => "node " ++ nm out ++ " Div " ++ nm a ++ " " ++ nm b
  | .neg a => "node " ++ nm out ++ " Neg " ++ nm a
  | .ident a => "node " ++ nm out ++ " Identity " ++ nm a
  | .exp a => "node " ++ nm out ++ " Exp " ++ nm a
  | .tanh a => "node " ++ nm out ++ " Tanh " ++ nm a
  | .sigmoid a => "node " ++ nm out ++ " Sigmoid " ++ nm a
  | .relu a => "node " ++ nm out ++ " Relu " ++ nm a
  | .sign a => "node " ++ nm out ++ " Sign " ++ nm a
  | .recip a => "node " ++ nm out ++ " Reciprocal " ++ nm a
  | .sqrt a => "node " ++ nm out ++ " Sqrt " ++ nm a
  | .log a => "node " ++ nm out ++ " Log " ++ nm a
  | .ones s => "ones " ++ nm out ++ dimsText s
  | .matmul _ a b => "node " ++ nm out ++ " MatMul " ++ nm a ++ " " ++ nm b
  | .transpose a => "node " ++ nm out ++ " Transpose " ++ nm a
  | .expand pre sa t a =>
    "expand " ++ nm out ++ " " ++ nm a ++ " " ++ toString pre.length ++ dimsText sa ++ " /" ++
      dimsText (pre ++ t)
  | .sumTo pre sa t a =>
    "sumto " ++ nm out ++ " " ++ nm a ++ " " ++ toString pre.length ++ dimsText sa ++ " /" ++ dimsText t
  | .konst id _ => "const " ++ nm out ++ " " ++ consts.getD id "?"
  | .squeeze _ a | .unsqueeze _ a => "reshape " ++ nm out ++ " " ++ nm a ++ dimsText (shp out)
  | .softmax sa t a => "softmax " ++ nm out ++ " " ++ nm a ++ " " ++ toString (firstDiff sa t 0)
  | .logsoftmax sa t a => "logsoftmax " ++ nm out ++ " " ++ nm a ++ " " ++ toString (firstDiff sa t 0)
  | .bmatmul _ _ _ _ a b => "node " ++ nm out ++ " MatMul " ++ nm a ++ " " ++ nm b
  | .btranspose bs _ _ a => "swaplast " ++ nm out ++ " " ++ nm a ++ " " ++ toString (bs.length + 2)

def codeLines (consts : List String) (shp : Nat → Shape) (nm : Nat → String) : List Op → Nat → List String
  | [], _ => []
  | op :: ops, n => opLine consts shp nm n op :: codeLines consts shp nm ops (n + 1)

/-- The shapes of the values `ops` define, after those in `shapes`. -/
def codeShapes : List Shape → List Op → List Shape
  | shapes, [] => shapes
  | shapes, op :: ops => codeShapes (shapes ++ [shapeOf (shpOf shapes) op]) ops

/-- Every value the instructions read. -/
def readBy : List Op → List Nat
  | [] => []
  | op :: ops => op.args ++ readBy ops

/--
The added forward values (those without a name) the gradient needs, as lines. `ops` is the forward program reversed,
`n` the number of its first (that is, the program's last) value, and `need` the values read so far.
-/
def hiddenLines (p : Parsed) (shp : Nat → Shape) (nm : Nat → String) : List Op → Nat → List Nat → List String → List String
  | [], _, _, acc => acc
  | op :: ops, n, need, acc =>
    if (p.names.getD n "") == "" && need.contains n then
      hiddenLines p shp nm ops (n - 1) (op.args ++ need) (opLine p.consts shp nm n op :: acc)
    else hiddenLines p shp nm ops (n - 1) need acc

def gradLines (p : Parsed) (N : Nat) (adj : Nat → Option Nat) : List String → Nat → List String
  | [], _ => []
  | name :: names, j =>
    if j < p.nin then
      (match adj j with
       | some a => "grad " ++ name ++ " " ++ valName p N a
       | none => "grad " ++ name ++ " -") :: gradLines p N adj names (j + 1)
    else []

/-- Read a forward program and print the instructions of its gradient. -/
def differentiate (text : String) : Except String (List String) := do
  let p ← parseLines
    { names := [], shapes := [], nin := 0, ops := [], out := none, pfx := "grad_", consts := [] }
    (text.splitOn "\n")
  let N := p.names.length
  let shp := shpOf p.shapes
  match p.out with
  | none => throw "no output line"
  | some outName =>
    match findName p.names outName 0 with
    | none => throw ("unknown output " ++ outName)
    | some out =>
      if p.names.any (fun n => n.startsWith p.pfx) then
        throw ("a tensor name starts with the prefix " ++ p.pfx)
      else if !(wfProg shp p.ops p.nin) then
        throw "refused: an operand's shape does not fit its node"
      else
        let st := backward shp p.nin p.ops out
        let nm := valName p N
        -- The shape of every value: the forward ones, the seed, the emitted ones.
        let all := shpOf (codeShapes (p.shapes ++ [shp out]) st.code)
        pure (("seed " ++ nm N ++ dimsText (shp out)) ::
          (hiddenLines p all nm p.ops.reverse (N - 1) (readBy st.code) [] ++ codeLines p.consts all nm st.code (N + 1) ++
            gradLines p N st.adj p.names 0))

/--
The library entry (`leanrt_call_string`): the gradient of the program in `text`, as the output lines joined by
newlines after a first line `ok`; or one line `error: REASON`.
-/
def differentiateText (text : String) : String :=
  match differentiate text with
  | .ok lines => "\n".intercalate ("ok" :: lines)
  | .error e => "error: " ++ e

end Nfcxx.Autograd
