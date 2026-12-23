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

Output:

    seed NAME DIM...            the tensor the caller supplies: the adjoint of the output
    node NAME OP ARG...         an ONNX node (`Transpose` swaps the two axes of a matrix)
    ones NAME DIM...            a tensor of ones (`ConstantOfShape`)
    expand NAME SRC DIM...      NAME = SRC broadcast to that shape (`Expand`)
    sumto NAME SRC P D... / E...   NAME = SRC, of shape (P leading axes) ++ E, summed down to shape D: over the P
                                leading axes, and over each axis i with D[i] = 1, which is kept
    grad INPUT NAME             the gradient of INPUT is tensor NAME; `-` when the output does not depend on it

A program is rewritten into the instructions of `Autograd/Graph.lean` before it is differentiated: an operand that has
to broadcast gets an `expand` instruction of its own, and `Gemm` becomes transposes, a matrix product and a sum. Those
are forward values without a name in the caller's graph; the ones the gradient reads are printed first, as nodes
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
    | "MatMul", [a, b] => addGemmProduct p name false false a b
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

def opLine (nm : Nat → String) (out : Nat) : Op → String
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
  | .expand pre _ t a => "expand " ++ nm out ++ " " ++ nm a ++ dimsText (pre ++ t)
  | .sumTo pre sa t a =>
    "sumto " ++ nm out ++ " " ++ nm a ++ " " ++ toString pre.length ++ dimsText sa ++ " /" ++ dimsText t

def codeLines (nm : Nat → String) : List Op → Nat → List String
  | [], _ => []
  | op :: ops, n => opLine nm n op :: codeLines nm ops (n + 1)

/-- Every value the instructions read. -/
def readBy : List Op → List Nat
  | [] => []
  | op :: ops => op.args ++ readBy ops

/--
The added forward values (those without a name) the gradient needs, as lines. `ops` is the forward program reversed,
`n` the number of its first (that is, the program's last) value, and `need` the values read so far.
-/
def hiddenLines (p : Parsed) (nm : Nat → String) : List Op → Nat → List Nat → List String → List String
  | [], _, _, acc => acc
  | op :: ops, n, need, acc =>
    if (p.names.getD n "") == "" && need.contains n then
      hiddenLines p nm ops (n - 1) (op.args ++ need) (opLine nm n op :: acc)
    else hiddenLines p nm ops (n - 1) need acc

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
  let p ← parseLines { names := [], shapes := [], nin := 0, ops := [], out := none, pfx := "grad_" }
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
        pure (("seed " ++ nm N ++ dimsText (shp out)) ::
          (hiddenLines p nm p.ops.reverse (N - 1) (readBy st.code) [] ++ codeLines nm st.code (N + 1) ++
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
