import Autograd.Graph

/-!
The text interface of `onnx_autograd`: a forward program in, the instructions of its gradient out.

Input, one item per line (`#` starts a comment line):

    input NAME DIM...           a tensor the gradient is taken against, with its shape
    node NAME OP ARG...         NAME = OP(ARG...); OP is an ONNX operator name
    output NAME                 the tensor to differentiate
    prefix P                    the prefix of the names of emitted tensors (default `grad_`)

Output:

    seed NAME DIM...            the tensor the caller supplies: the adjoint of the output
    node NAME OP ARG...         an emitted ONNX node (`Transpose` swaps the two axes of a matrix)
    ones NAME DIM...            an emitted tensor of ones (`ConstantOfShape`)
    grad INPUT NAME             the gradient of INPUT is tensor NAME; `-` when the output does not depend on it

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
  | .add a _ | .sub a _ | .mul a _ => shp a
  | .neg a | .ident a | .exp a | .tanh a | .sigmoid a | .relu a | .sign a => shp a
  | .ones s => s
  | .matmul _ a b =>
    match shp a, shp b with
    | [m, _], [_, c] => [m, c]
    | _, _ => []
  | .transpose a =>
    match shp a with
    | [m, c] => [c, m]
    | _ => []

def opOfName (shp : Nat → Shape) (name : String) (args : List Nat) : Except String Op :=
  match name, args with
  | "Add", [a, b] => pure (.add a b)
  | "Sub", [a, b] => pure (.sub a b)
  | "Mul", [a, b] => pure (.mul a b)
  | "Neg", [a] => pure (.neg a)
  | "Identity", [a] => pure (.ident a)
  | "Exp", [a] => pure (.exp a)
  | "Tanh", [a] => pure (.tanh a)
  | "Sigmoid", [a] => pure (.sigmoid a)
  | "Relu", [a] => pure (.relu a)
  | "Sign", [a] => pure (.sign a)
  | "Transpose", [a] => pure (.transpose a)
  | "MatMul", [a, b] =>
    match shp a with
    | [_, k] => pure (.matmul k a b)
    | _ => throw "MatMul: the first operand is not a matrix"
  | _, _ => throw ("no gradient rule for " ++ name ++ " with " ++ toString args.length ++ " operands")

structure Parsed where
  names : List String
  shapes : List Shape
  nin : Nat
  ops : List Op
  out : Option String
  pfx : String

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
      let op ← opOfName (shpOf p.shapes) opName ids
      pure { p with names := p.names ++ [name], shapes := p.shapes ++ [shapeOf (shpOf p.shapes) op],
                    ops := p.ops ++ [op] }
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

/-- The name of value `j`: forward values keep theirs, the seed and the emitted values get the prefix. -/
def valName (p : Parsed) (N : Nat) (j : Nat) : String :=
  if j < N then p.names.getD j "?"
  else if j = N then p.pfx ++ "seed"
  else p.pfx ++ toString (j - N - 1)

def opLine (nm : Nat → String) (out : Nat) : Op → String
  | .add a b => "node " ++ nm out ++ " Add " ++ nm a ++ " " ++ nm b
  | .sub a b => "node " ++ nm out ++ " Sub " ++ nm a ++ " " ++ nm b
  | .mul a b => "node " ++ nm out ++ " Mul " ++ nm a ++ " " ++ nm b
  | .neg a => "node " ++ nm out ++ " Neg " ++ nm a
  | .ident a => "node " ++ nm out ++ " Identity " ++ nm a
  | .exp a => "node " ++ nm out ++ " Exp " ++ nm a
  | .tanh a => "node " ++ nm out ++ " Tanh " ++ nm a
  | .sigmoid a => "node " ++ nm out ++ " Sigmoid " ++ nm a
  | .relu a => "node " ++ nm out ++ " Relu " ++ nm a
  | .sign a => "node " ++ nm out ++ " Sign " ++ nm a
  | .ones s => "ones " ++ nm out ++ dimsText s
  | .matmul _ a b => "node " ++ nm out ++ " MatMul " ++ nm a ++ " " ++ nm b
  | .transpose a => "node " ++ nm out ++ " Transpose " ++ nm a

def codeLines (nm : Nat → String) : List Op → Nat → List String
  | [], _ => []
  | op :: ops, n => opLine nm n op :: codeLines nm ops (n + 1)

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
        pure (("seed " ++ nm N ++ dimsText (shp out)) :: (codeLines nm st.code (N + 1) ++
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
