import Autograd.Graph
import Autograd.Symbolic

/-!
The text interface of `onnx_autograd`: a forward program in, the instructions of its gradient out.

Input, one item per line (`#` starts a comment line):

    input NAME DIM...           a tensor the gradient is taken against, with its shape
    node NAME OP ARG...         NAME = OP(ARG...); OP is an ONNX operator name. A NAME starting with `?` is a tensor
                                the caller's graph does not have (a step of the caller's own rewriting)
    output NAME                 the tensor to differentiate
    prefix P                    the prefix of the names of emitted tensors (default `grad_`)
    unify                       sizes that must agree and are not known to (`N` and `M`, `N` and `5`) are taken to be
                                equal instead of refusing the program; the answer then starts with a line
                                `assume A B` for each pair, in the order they were met (`Emit.lean`, `analyzeLoop`)

OP is `Add`, `Sub`, `Mul`, `Div` (the two operands broadcast as in ONNX), `Neg`, `Identity`, `Exp`, `Tanh`, `Sigmoid`,
`Relu`, `Sign`, `Reciprocal`, `Sqrt`, `Log`, `MatMul` and `Transpose` (matrices), and, with their attributes after a
colon:

    Expand:D1,D2,...            broadcast to that shape
    SumTo:D1,D2,...             sum down to that shape (`ReduceSum` over leading axes, and, keeping the axis, over
                                each axis where the target has size 1)
    Crop:A,B,N,E                part of axis A: B places left out before it, N in it, E left out after it. One of the
                                three is `*` and worked out; the size of the axis may be symbolic, and then so is that
                                one, written `L-1` (as `L+1` is, both also accepted in a shape)
    PadZeros:A,B,E              B zeros before and E after the places of axis A
    ConcatOpen:A                the operands one after the other along axis A; the size of one of them may be symbolic
    Gemm, Gemm:tA, Gemm:tB, Gemm:tAtB     A' · B' (+ C), with `transA` / `transB`; `alpha` and `beta` are 1
    ReduceSum:K,A1,A2,...       sum over those axes; K is `keepdims` (0 or 1)
    ReduceMean:K,A1,A2,...      the same sum times the constant 1/n
    Squeeze:A1,...  Unsqueeze:A1,...      remove or insert axes of size 1
    Softmax:A  LogSoftmax:A     along axis A
    Transpose:P1,P2,...         a permutation that swaps the last two axes and keeps the others
    LayerNormalization:A,EPS    operands X, scale and (optionally) bias; over the axes from A on
    InstanceNormalization:EPS   operands X, scale, bias
    BatchNormalization:EPS      operands X, scale, bias, mean, var (inference form)

    Reshape:D1,D2,...           the same entries in that shape
    Conv:KH,KW,SH,SW,DH,DW,PT,PL,PB,PR   operands X (N, C, H, W), W (CO, C, KH, KW) and (optionally) the bias;
                                kernel, strides, dilations, and the padding at the top, left, bottom and right
    AveragePool:KH,KW,SH,SW[,PT,PL,PB,PR[,DH,DW,C]]   the mean over each window; C says whether the padding counts
    MaxPool:KH,KW,SH,SW[,PT,PL,PB,PR[,DH,DW,C]]       the maximum over each window; padding never wins
    Index:D1,D2,...|J0,J1,...   a result of shape D whose entry k (row-major) is entry J[k] of the operand (row-major),
                                or 0 where J[k] is `-`: a slice, a pad, a gather, a permutation of the axes
    Index:K|D1,...|J0,J1,...    the same over the axes after the first K, which stay as they are (a batch, possibly
                                symbolic): the table and D describe one entry of the batch
    LeakyRelu:ALPHA  Elu:ALPHA  PRelu (operands X, slope)   Abs  Erf  Softplus
    Cast:T                      a cast between float types, where T names the type of the operand: the value times
                                the constant 1 (`scale NAME SRC cast:T` in the answer is the cast of the gradient
                                back to T)
    Max, Min                    of two operands, which broadcast
    Clip:lo, Clip:hi, Clip:lohi operands X and the bounds named
    ReduceMax:K,A1,...  ReduceMin:K,A1,...
    Where                       operands C, X, Y, with C already cast to 0 and 1

`Conv` takes an eleventh number, the group count.

`MatMul` also takes operands with leading batch axes, which broadcast. Axes are counted from 0.

Output:

    A dimension is a number, a name (`N`: a size only known when the program runs) or a product of those (`8*N*L`).

    seed NAME DIM...            the tensor the caller supplies: the adjoint of the output
    shape NAME DIM...           the shape the program gives the node NAME, for the caller to compare with its own
    node NAME OP ARG...         an ONNX node (`Transpose` swaps the two axes of a matrix)
    ones NAME DIM...            a tensor of ones (`ConstantOfShape`)
    expand NAME SRC P D... / F...  NAME = SRC, of shape D, broadcast to shape F (`Expand`): the first P axes of F are
                                new, and axis i of D is repeated where D[i] = 1
    sumto NAME SRC P D... / E...   NAME = SRC, of shape (P leading axes) ++ E, summed down to shape D: over the P
                                leading axes, and over each axis i with D[i] = 1, which is kept
    reshape NAME SRC DIM...     NAME = SRC with axes of size 1 removed or inserted, which gives that shape
    const NAME VALUE            a scalar constant: `recip:N` is 1/N, `float:TEXT` is the number TEXT
                                (`recip:8*N` with a symbolic size)
    reshapes NAME SRC T... / S...  NAME = SRC, of shape S, in shape T, when T has a symbolic size
    scale NAME SRC VALUE        NAME = SRC times that constant; `shift` adds it
    take NAME SRC N J...        along the last axis, of size N: entry j of NAME is entry J[j] of SRC, or 0 where
                                J[j] is `-` (`Gather`, then a mask)
    put NAME SRC N J...         along the last axis: NAME has size N there, and entry j of SRC is added into entry
                                J[j] of NAME
    maxsel NAME SRC MAX P D... / E...   where SRC (of shape E) equals MAX (of shape D, its maximum along the axes
                                with D[i] = 1): 1 divided by the number of such places along those axes, so that a
                                tie shares the adjoint; 0 elsewhere
    swaplast NAME SRC RANK      NAME = SRC, of that rank, with its last two axes swapped (`Transpose`)
    grad INPUT NAME             the gradient of INPUT is tensor NAME; `-` when the output does not depend on it

A program is rewritten into the instructions of `Autograd/Graph.lean` before it is differentiated: an operand that has
to broadcast gets an `expand` instruction of its own, `Gemm` becomes transposes, a matrix product and a sum,
`ReduceMean` a sum times a constant, each normalization the subtractions, means, square root and division it is
defined by, and `Conv` and the pools a `take` through the table of their windows followed by a matrix product, a mean
or a maximum. Those are forward values without a name in the caller's graph; the ones the gradient reads are printed first, as nodes
named `P` `h` number.

This file only reads names and prints them. The instructions come from `backward`, and a program is differentiated
only when it passes `wfProg`, which is the hypothesis of `backward_correct`.
-/

namespace Nfcxx.Autograd

/-- The number of the value called `s`. -/
def findName : List String → String → Nat → Option Nat
  | [], _, _ => none
  | n :: ns, s, i => if n == s then some i else findName ns s (i + 1)

def shpOf (shapes : Array Shape) : Nat → Shape := fun j => shapes.getD j []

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
  | .reshape _ s' _ => s'
  | .take bs _ tb _ => bs ++ [tb.length]
  | .put bs n _ _ => bs ++ [n]
  | .drop bs _ n _ _ post _ => bs ++ n :: post
  | .pad bs m _ _ _ post _ => bs ++ m :: post
  | .rmax sa _ _ => sa
  | .rmaxsel _ t _ _ => t
  | .abs a | .erf _ a | .softplus a | .scale _ a | .shift _ a => shp a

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

/-- A signed number, as an ONNX attribute or an integer constant has them: whether it is negative, and its size. -/
abbrev Z := Bool × Nat

/--
An ONNX slice as the caller hands it over (`Onnx.lean` turns it into the program): the shapes it has, the values of
its integer constants, its nodes, and what the translation adds to the caller's graph.
-/
structure OnnxSide where
  /-- `tensor NAME DIM...`: shapes by name, in hash buckets. -/
  tens : Array (List (String × List String))
  /-- `ints NAME DIMS V...`: integer (or boolean) constants, with their shape. -/
  ints : List (String × List Nat × List Z)
  /-- `onnx OP NOUT NIN NAME... ATTR...`, newest first. -/
  nodes : List (List String)
  /-- The prefix of the names of tensors the translation adds to the caller's graph, and how many there are. -/
  fresh : String
  count : Nat
  /-- The nodes and initializers that define those tensors, newest first. -/
  prelude : List String

/-- The shape two shapes broadcast to, aligned at their last axes. -/
def bshape (a b : Shape) : Option Shape :=
  match bshapeRev a.reverse b.reverse with
  | some r => some r.reverse
  | none => none

structure Parsed where
  /-- The name of each value; empty for a value the rewriting added. -/
  names : Array String
  shapes : Array Shape
  nin : Nat
  ops : Array Op
  /-- `names` by hash (`nameHash`): each bucket lists (name, number). Looking a name up in `names` itself is a walk
  over every value, twice a node. -/
  index : Array (List (String × Nat))
  /-- The sizes only known when the program runs, by number: their names (`N`). -/
  syms : Array String
  /-- What each code from `symBase` up stands for: code `symBase + i` is the monomial `monos[i]` (`Symbolic.lean`). -/
  monos : Array Mono
  out : Option String
  pfx : String
  /-- The constants, by number: what each one is (`recip:12`, `float:1e-05`). -/
  consts : List String
  /--
  Added values that are a reshape of another value (or of its negation), as (added value, other value, negated): the
  added value is printed as that reshape, so that the caller's own tensor is read and nothing is computed twice.
  -/
  aliases : List (Nat × Nat × Bool)
  /-- With an `emit SEED` line the answer is ONNX nodes (`Emit.lean`), and SEED the tensor holding the adjoint of the
  output; `wants` are the inputs whose gradients are asked for. -/
  emit : Option String
  wants : List String
  /-- `declare NAME DIM...`: a shape the caller has for a value, checked against the one worked out here. -/
  declared : List (List String)
  ox : OnnxSide
  /--
  Sizes taken to be equal (`unify`, see `Emit.lean`): a symbol and what is read in its place, a number or a product
  of other symbols. No right-hand side mentions a symbol that has an entry.
  -/
  subst : List (String × String) := []

/--
Whether a value is one the caller's graph does not have: one the rewriting here added (no name), or one the caller
itself introduced while rewriting (a name starting with `?`). Such a value is printed, when the gradient reads it,
as a node named with the prefix.
-/
/-
The parser's state is arrays, not lists: a program of n nodes reads a shape or a name by number, appends a value and
looks a name up some ten times a node, and on a list each of those is a walk or a copy of the whole list. That was
quadratic: 85 s for a chain of 20000 nodes.
-/
def nameBuckets : Nat := 4096

def nameHash (s : String) : Nat := s.toList.foldl (fun h c => (h * 31 + c.toNat) % nameBuckets) 7

def emptyIndex : Nat → Array (List (String × Nat)) → Array (List (String × Nat))
  | 0, a => a
  | n + 1, a => emptyIndex n (a.push [])

def findPair : List (String × Nat) → String → Option Nat
  | [], _ => none
  | (n, i) :: r, s => if n == s then some i else findPair r s

/-- The number of the value named `s`. -/
def lookupName (p : Parsed) (s : String) : Option Nat := findPair (p.index.getD (nameHash s) []) s

/-- `index` with `name` for value `i`; an added value (no name of its own) is not looked up by name. -/
def indexName (index : Array (List (String × Nat))) (name : String) (i : Nat) : Array (List (String × Nat)) :=
  if name == "" then index
  else
    let h := nameHash name
    let bucket := index.getD h []
    -- The bucket is taken out before it is put back longer, so that the array is not the second holder of it.
    (index.set! h []).set! h ((name, i) :: bucket)

/-
Symbolic sizes. A dimension written as a name (`N`) or as a product (`8*N*L`) is a size only known when the program
runs. In the shapes it is a *code*: a number from `symBase` up that stands for a monomial (`Parsed.monos`), where
every number below `symBase` is the size it says. The proved sweep only copies dimensions, so it works on codes as it
stands; `wfProgS` is the shape check, and `backward_correct_sym` what it buys. Here, a code must never be computed
with: what needs the number of entries along an axis (a convolution's tables) refuses a code.
-/
def symBase : Nat := 1000000000000

def isSym (d : Nat) : Bool := decide (symBase ≤ d)

def natListEq : List Nat → List Nat → Bool
  | [], [] => true
  | a :: as, b :: bs => if a = b then natListEq as bs else false
  | _, _ => false

def monoOf (p : Parsed) (d : Nat) : Mono := if d < symBase then (d, []) else p.monos.getD (d - symBase) (0, [])

def findMono : List Mono → Mono → Nat → Option Nat
  | [], _, _ => none
  | m :: ms, x, i => if m.1 = x.1 && natListEq m.2 x.2 then some i else findMono ms x (i + 1)

/-- The code of a monomial: the number itself when it has no sizes in it. -/
def internMono (p : Parsed) (m0 : Mono) : Parsed × Nat :=
  let m := m0.norm
  match m.2 with
  | [] => (p, m.1)
  | _ :: _ =>
    match findMono p.monos.toList m 0 with
    | some i => (p, symBase + i)
    | none =>
      let i := p.monos.size
      ({ p with monos := p.monos.push m }, symBase + i)

def findSym : List String → String → Nat → Option Nat
  | [], _, _ => none
  | n :: ns, s, i => if n == s then some i else findSym ns s (i + 1)

def internSym (p : Parsed) (name : String) : Parsed × Nat :=
  match findSym p.syms.toList name 0 with
  | some i => (p, i)
  | none =>
    let i := p.syms.size
    ({ p with syms := p.syms.push name }, i)

/-- A size that is another one plus or less a number (`L-1`, `L+2`), as the other and the two numbers; any other name
is itself, plus 0 less 0. -/
def atomOf (w : String) : String × Nat × Nat :=
  let less := w.splitOn "-"
  match less.reverse with
  | k :: r :: rs =>
    match k.toNat? with
    | some n => ("-".intercalate (r :: rs).reverse, 0, n)
    | none => (w, 0, 0)
  | _ =>
    let more := w.splitOn "+"
    match more.reverse with
    | k :: r :: rs =>
      match k.toNat? with
      | some n => ("+".intercalate (r :: rs).reverse, n, 0)
      | none => (w, 0, 0)
    | _ => (w, 0, 0)

def atomText (base : String) (plus minus : Nat) : String :=
  if plus = minus then base
  else if plus > minus then base ++ "+" ++ toString (plus - minus)
  else base ++ "-" ++ toString (minus - plus)

/-- The size `t` plus and less a number, where that is a number or one name again. -/
def shiftText (t : String) (plus minus : Nat) : Option String :=
  if plus = minus then some t
  else
    match t.toNat? with
    | some n => if n + plus ≥ minus then some (toString (n + plus - minus)) else none
    | none =>
      if (t.splitOn "*").length = 1 then
        let (u, a, b) := atomOf t
        some (atomText u (a + plus) (b + minus))
      else none

/-- The number of a size; one that is another plus or less a number comes after the other, so that `shiftOf` finds it. -/
def internAtom (p : Parsed) (w : String) : Parsed × Nat :=
  let (u, plus, minus) := atomOf w
  let (p1, i) := internSym p u
  if plus = minus then (p1, i) else internSym p1 (atomText u plus minus)

/-- What size `x` is besides itself, for the shape check (`Symbolic.lean`'s `Shift`). -/
def shiftOf (syms : Array String) (x : Nat) : Nat × Nat × Nat :=
  let (u, plus, minus) := atomOf (syms.getD x "")
  match findSym syms.toList u 0 with
  | some i => if plus = minus then (x, 0, 0) else (i, plus, minus)
  | none => (x, 0, 0)

def substOf : List (String × String) → String → Option String
  | [], _ => none
  | (a, b) :: r, w => if a == w then some b else substOf r w

/-- The factors of what a symbol is read as (`subst`): numbers and symbols that are read as themselves. -/
def rawFactors (p : Parsed) : List String → Mono → Parsed × Mono
  | [], acc => (p, acc)
  | w :: ws, acc =>
    match w.toNat? with
    | some n => rawFactors p ws (acc.1 * n, acc.2)
    | none =>
      let (p1, i) := internAtom p w
      rawFactors p1 ws (acc.1, i :: acc.2)

/-- The factors of one dimension (`8`, `N`, `8*N*L` split at `*`), multiplied into `acc`. -/
def parseFactors (p : Parsed) : List String → Mono → Except String (Parsed × Mono)
  | [], acc => .ok (p, acc)
  | w :: ws, acc =>
    match w.toNat? with
    | some n => parseFactors p ws (acc.1 * n, acc.2)
    | none =>
      if w == "" || w.startsWith "-" || w.startsWith "?" then .error ("bad dimension " ++ w)
      else
        let (u, plus, minus) := atomOf w
        match substOf p.subst u with
        | some r =>
          match shiftText r plus minus with
          | some r1 =>
            let (p1, acc1) := rawFactors p (r1.splitOn "*") acc
            parseFactors p1 ws acc1
          | none => .error ("refused: the size " ++ w ++ " where " ++ u ++ " is " ++ r)
        | none =>
          let (p1, i) := internAtom p w
          parseFactors p1 ws (acc.1, i :: acc.2)

def parseDim (p : Parsed) (w : String) : Except String (Parsed × Nat) :=
  match parseFactors p (w.splitOn "*") (1, []) with
  | .error e => .error e
  | .ok (p1, m) =>
    if m.2.isEmpty && symBase ≤ m.1 then .error ("dimension " ++ w ++ " is too large")
    else .ok (internMono p1 m)

/-- A shape whose dimensions may be symbolic. -/
def parseShapeAux (p : Parsed) : List String → Shape → Except String (Parsed × Shape)
  | [], acc => .ok (p, acc.reverse)
  | w :: ws, acc =>
    match parseDim p w with
    | .error e => .error e
    | .ok (p1, d) => parseShapeAux p1 ws (d :: acc)

def parseShape (p : Parsed) (ws : List String) : Except String (Parsed × Shape) := parseShapeAux p ws []

def symsText (syms : Array String) : List Nat → String → String
  | [], acc => acc
  | v :: vs, acc => symsText syms vs (if acc == "" then syms.getD v "?" else acc ++ "*" ++ syms.getD v "?")

def monoText (syms : Array String) (m : Mono) : String :=
  match m.2 with
  | [] => toString m.1
  | _ :: _ => if m.1 = 1 then symsText syms m.2 "" else symsText syms m.2 (toString m.1)

/-- A dimension as it is printed: its number, or its monomial (`8*N`). -/
def dimName (p : Parsed) (d : Nat) : String := monoText p.syms (monoOf p d)

/--
A refusal because two sizes that must agree are not known to: the two, then the refusal. Where the caller allows it
(`unify`), `Emit.lean` takes them to be equal and starts again; otherwise it reports the refusal alone.
-/
def clash (p : Parsed) (a b : Nat) (msg : String) : String :=
  "unify\t" ++ dimName p a ++ "\t" ++ dimName p b ++ "\t" ++ msg

/-- The first two sizes that keep two shapes, reversed, from broadcasting. -/
def broadcastClash : Shape → Shape → Option (Nat × Nat)
  | x :: xs, y :: ys => if x = y then broadcastClash xs ys else if x = 1 then broadcastClash xs ys
      else if y = 1 then broadcastClash xs ys else some (x, y)
  | _, _ => none

def broadcastError (p : Parsed) (a b : Shape) (msg : String) : String :=
  match broadcastClash a.reverse b.reverse with
  | some (x, y) => clash p x y msg
  | none => msg

/-- The first two sizes in which two shapes of one rank differ. -/
def shapeClash : Shape → Shape → Option (Nat × Nat)
  | x :: xs, y :: ys => if x = y then shapeClash xs ys else some (x, y)
  | _, _ => none

/-- The number of entries along `axes` of a shape, as a monomial. -/
def axesMono (p : Parsed) : Shape → List Nat → Nat → Mono
  | [], _, _ => (1, [])
  | d :: ds, axes, i =>
    if axes.contains i then (monoOf p d).mul (axesMono p ds axes (i + 1)) else axesMono p ds axes (i + 1)

def anySym : Shape → Bool
  | [] => false
  | d :: ds => isSym d || anySym ds

def isAdded (name : String) : Bool := name == "" || name.startsWith "?"

/-- Append an instruction; its value gets the name `name` and the next number. -/
def addOp (p : Parsed) (name : String) (op : Op) : Parsed :=
  -- Taken apart first: an array is extended in place only when nothing else holds it, and `p` would.
  match p with
  | { names, shapes, nin, ops, index, syms, monos, out, pfx, consts, aliases, emit, wants, declared, ox, subst } =>
    let s := shapeOf (shpOf shapes) op
    let i := names.size
    { names := names.push name, shapes := shapes.push s, nin := nin, ops := ops.push op,
      index := indexName index name i, syms := syms, monos := monos, out := out, pfx := pfx, consts := consts, aliases := aliases, emit := emit, wants := wants, declared := declared, ox := ox, subst := subst }

/-- The code of dimension `d` plus and less a number. -/
def shiftDim (p : Parsed) (d plus minus : Nat) : Except String (Parsed × Nat) :=
  if !isSym d then
    if d + plus ≥ minus then .ok (p, d + plus - minus) else .error "refused: more left out of an axis than it has"
  else
    match monoOf p d with
    | (1, [x]) =>
      match shiftText (p.syms.getD x "?") plus minus with
      | some t =>
        let (p1, i) := internAtom p t
        .ok (internMono p1 (1, [i]))
      | none => .error "refused: part of an axis whose size is a product"
    | _ => .error "refused: part of an axis whose size is a product"

/-- Value `a` at shape `s`: itself, or a new `expand` of it. -/
def toShape (p : Parsed) (a : Nat) (s : Shape) : Parsed × Nat :=
  let sa := shpOf p.shapes a
  if sa = s then (p, a)
  else
    let k := s.length - sa.length
    -- The number first: read after `addOp`, it would keep `p` alive through it, and its arrays would be copied.
    let i := p.names.size
    (addOp p "" (.expand (s.take k) sa (s.drop k) a), i)

/-- Append an instruction without a name; its value's number comes back. -/
def addHidden (p : Parsed) (op : Op) : Parsed × Nat :=
  let i := p.names.size
  (addOp p "" op, i)

/-- Give the last value its name. -/
def renameLast (p : Parsed) (name : String) : Parsed :=
  match p with
  | { names, shapes, nin, ops, index, syms, monos, out, pfx, consts, aliases, emit, wants, declared, ox, subst } =>
    let i := names.size - 1
    { names := names.set! i name, shapes := shapes, nin := nin, ops := ops, index := indexName index name i,
      syms := syms, monos := monos, out := out, pfx := pfx, consts := consts, aliases := aliases, emit := emit, wants := wants, declared := declared, ox := ox, subst := subst }

/-- The number of the constant described by `desc`. -/
def constId (p : Parsed) (desc : String) : Parsed × Nat :=
  match findName p.consts desc 0 with
  | some i => (p, i)
  | none => ({ p with consts := p.consts ++ [desc] }, p.consts.length)

/-- A scalar constant described by `desc`, as a new value. -/
def addConst (p : Parsed) (desc : String) : Parsed × Nat :=
  match findName p.consts desc 0 with
  | some i => addHidden p (.konst i [])
  | none => addHidden { p with consts := p.consts ++ [desc] } (.konst p.consts.length [])

/- Loops, with the result collected in reverse: a table has an entry per element of a tensor. -/
def parseDimsAux : List String → Shape → Except String Shape
  | [], acc => .ok acc.reverse
  | d :: ds, acc =>
    match d.toNat? with
    | some n => parseDimsAux ds (n :: acc)
    | none => .error ("bad dimension " ++ d)

def parseDims (ds : List String) : Except String Shape := parseDimsAux ds []

def lookupAll (p : Parsed) : List String → Except String (List Nat)
  | [] => pure []
  | a :: as =>
    match lookupName p a with
    | some i => do
      let rest ← lookupAll p as
      pure (i :: rest)
    | none => throw ("unknown tensor " ++ a)

/-- An elementwise instruction of two operands, which broadcast to a common shape first. -/
def addBinary (p : Parsed) (name : String) (mk : Nat → Nat → Op) (a b : Nat) : Except String Parsed :=
  match bshape (shpOf p.shapes a) (shpOf p.shapes b) with
  | none =>
    throw (broadcastError p (shpOf p.shapes a) (shpOf p.shapes b)
      "refused: the shapes of the two operands do not broadcast")
  | some s =>
    let (p1, a1) := toShape p a s
    let (p2, b1) := toShape p1 b s
    pure (addOp p2 name (mk a1 b1))

/-- `d` less two sizes of which at most one is not a number: that one may be all there is besides a number. -/
def lessSize (p : Parsed) (m x y : Nat) : Except String (Parsed × Nat) :=
  if isSym x || isSym y then .error "refused: a part of an axis between two sizes that are not known"
  else shiftDim p m 0 (x + y)

/--
Part of `axis` of `a`: `b` places are left out before it, `n` are in it and `e` left out after it. One of the three is
worked out from the size of the axis (`none`), which may be symbolic, and so may be that one.
-/
def addCrop (p : Parsed) (name : String) (axis : Nat) (b n e : Option Nat) (a : Nat) : Except String Parsed :=
  let s := shpOf p.shapes a
  if axis ≥ s.length then .error "refused: the axis is out of range"
  else
    let m := s.getD axis 0
    let add := fun (p1 : Parsed) (b n e : Nat) => addOp p1 name (.drop (s.take axis) m n b e (s.drop (axis + 1)) a)
    match b, n, e with
    | some b, none, some e =>
      if b = 0 && e = 0 then .ok (addOp p name (.ident a))
      else
        match lessSize p m b e with
        | .error x => .error x
        | .ok (p1, n) => .ok (add p1 b n e)
    | some b, some n, none =>
      match lessSize p m b n with
      | .error x => .error x
      | .ok (p1, e) => .ok (add p1 b n e)
    | none, some n, some e =>
      match lessSize p m n e with
      | .error x => .error x
      | .ok (p1, b) => .ok (add p1 b n e)
    | _, _, _ => .error "bad attributes of Crop"

/-- `a` with `b` zeros before and `e` after its places along `axis`; at most one of the two sizes, and of the size of
the axis, is not a number. -/
def addPadZeros (p : Parsed) (name : String) (axis b e a : Nat) : Except String Parsed :=
  let s := shpOf p.shapes a
  if axis ≥ s.length then .error "refused: the axis is out of range"
  else if b = 0 && e = 0 then .ok (addOp p name (.ident a))
  else
    let n := s.getD axis 0
    let sum :=
      if isSym b then (if isSym n || isSym e then none else some (b, n + e))
      else if isSym e then (if isSym n then none else some (e, b + n))
      else some (n, b + e)
    match sum with
    | none => .error "refused: more than one size along an axis that is not known"
    | some (x, more) =>
      match shiftDim p x more 0 with
      | .error x => .error x
      | .ok (p1, m) => .ok (addOp p1 name (.pad (s.take axis) m n b e (s.drop (axis + 1)) a))

/-- The sum of two sizes of which at most one is not a number. -/
def addSizes2 (p : Parsed) (x y : Nat) : Except String (Parsed × Nat) :=
  if isSym y then (if isSym x then .error "refused: a Concat of two operands of unknown size" else shiftDim p y x 0)
  else shiftDim p x y 0

def sumSizes : Parsed → List Nat → Nat → Except String (Parsed × Nat)
  | p, [], acc => .ok (p, acc)
  | p, d :: ds, acc =>
    match addSizes2 p acc d with
    | .error e => .error e
    | .ok (p1, t) => sumSizes p1 ds t

/-- `Concat` where a size is not known: each operand with zeros in the place of the others, and their sum. -/
def concatPieces (axis : Nat) (first : Shape) : Parsed → List Nat → Nat → List Nat → Except String (Parsed × List Nat)
  | p, [], _, acc => .ok (p, acc.reverse)
  | p, a :: as, before, acc =>
    let s := shpOf p.shapes a
    if s.length ≠ first.length then .error "Concat of operands of different ranks"
    else
      match shapeClash (setAxes1 s [axis] 0) (setAxes1 first [axis] 0) with
      | some (x, y) => .error (clash p x y "Concat of operands whose other axes differ")
      | none =>
        match sumSizes p (as.map (fun i => (shpOf p.shapes i).getD axis 0)) 0 with
        | .error e => .error e
        | .ok (p1, after) =>
          match addPadZeros p1 "" axis before after a with
          | .error e => .error e
          | .ok p2 =>
            let i := p2.names.size - 1
            match addSizes2 p2 before (s.getD axis 0) with
            | .error e => .error e
            | .ok (p3, next) => concatPieces axis first p3 as next (i :: acc)

def sumAll : Parsed → String → Nat → List Nat → Parsed
  | p, name, a, [] => addOp p name (.ident a)
  | p, name, a, [b] => addOp p name (.add a b)
  | p, name, a, b :: bs =>
    let i := p.names.size
    sumAll (addOp p "" (.add a b)) name i bs

def addConcatOpen (p : Parsed) (name : String) (axis : Nat) (as : List Nat) : Except String Parsed :=
  match as with
  | [] => .error "Concat of nothing"
  | a :: _ =>
    let first := shpOf p.shapes a
    if axis ≥ first.length then .error "refused: the axis is out of range"
    else
      match concatPieces axis first p as 0 [] with
      | .error e => .error e
      | .ok (p1, x :: xs) => .ok (sumAll p1 name x xs)
      | .ok (_, []) => .error "Concat of nothing"

/-- A hidden elementwise instruction of two operands; its value's number comes back. -/
def hiddenBinary (p : Parsed) (mk : Nat → Nat → Op) (a b : Nat) : Except String (Parsed × Nat) := do
  let p1 ← addBinary p "" mk a b
  pure (p1, p1.names.size - 1)

/-- The sum (or, with `mean`, the mean) of `a` over `axes`, as a hidden value; the reduced axes are kept. -/
def hiddenReduce (p : Parsed) (mean : Bool) (axes : List Nat) (a : Nat) : Except String (Parsed × Nat) :=
  let s := shpOf p.shapes a
  if axes.any (fun x => x ≥ s.length) then throw "refused: a reduction axis is out of range"
  else
    let (p1, r) := addHidden p (.sumTo [] (setAxes1 s axes 0) s a)
    if mean then
      let (p2, c) := addConst p1 ("recip:" ++ monoText p1.syms (axesMono p1 s axes 0).norm)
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

/-- The source position of each entry of the windows of a 2-D kernel, or none in the padding.

Entry `(u * kw + v) * (P * Q) + (p * Q + q)` is the input position that kernel offset `(u, v)` reads for output position
`(p, q)`: row `p * sh + u * dh - pt`, column `q * sw + v * dw - pl`, as `row * W + column`. -/
def windowEntry (H W kw sh sw dh dw pt pl Q : Nat) (k r : Nat) : Option Nat :=
  let row := (r / Q) * sh + (k / kw) * dh
  let col := (r % Q) * sw + (k % kw) * dw
  if row ≥ pt && row - pt < H && col ≥ pl && col - pl < W then some ((row - pt) * W + (col - pl)) else none

def windowTable (H W kw sh sw dh dw pt pl P Q : Nat) (count : Nat) : List (Option Nat) :=
  (List.range count).map fun j => windowEntry H W kw sh sw dh dw pt pl Q (j / (P * Q)) (j % (P * Q))

/-- Whether every window reads at least one place of the input. -/
def windowsReal (H W kh kw sh sw dh dw pt pl P Q : Nat) : Bool :=
  (List.range (P * Q)).all fun r =>
    (List.range (kh * kw)).any fun k => (windowEntry H W kw sh sw dh dw pt pl Q k r).isSome

/-- The number of window positions along an axis of size `n`. -/
def outSize (n k s d before after : Nat) : Option Nat :=
  let span := d * (k - 1) + 1
  if k = 0 || s = 0 || d = 0 || n + before + after < span then none
  else some ((n + before + after - span) / s + 1)

/-- The windows of `x` (N, C, H, W) as a value of shape (N, C, KH * KW * P * Q); with it, P and Q. -/
def hiddenWindows (p : Parsed) (x kh kw sh sw dh dw pt pl pb pr : Nat) :
    Except String (Parsed × Nat × Nat × Nat) :=
  match shpOf p.shapes x with
  | [n, c, h, w] =>
    if isSym c || isSym h || isSym w then throw "refused: a symbolic channel or spatial size under a window" else
    match outSize h kh sh dh pt pb, outSize w kw sw dw pl pr with
    | some P, some Q =>
      if !(windowsReal h w kh kw sh sw dh dw pt pl P Q) then
        throw "refused: a window lies entirely in the padding"
      else
      let (p1, x1) := addHidden p (.reshape [n, c, h, w] [n, c, h * w] x)
      let (p2, x2) := addHidden p1
        (.take [n, c] (h * w) (windowTable h w kw sh sw dh dw pt pl P Q (kh * kw * P * Q)) x1)
      pure (p2, x2, P, Q)
    | _, _ => throw "refused: the kernel does not fit the input"
  | _ => throw "refused: only inputs of shape (N, C, H, W) have a rule for Conv and the pools"

/-- A value of shape (N, C, L) as one of shape (N, C, 1, L); `true` says it was. Other values are left alone. -/
def liftSpatial (p : Parsed) (x : Nat) : Parsed × Nat × Bool :=
  match shpOf p.shapes x with
  | [n, c, l] =>
    let (p1, x1) := addHidden p (.reshape [n, c, l] [n, c, 1, l] x)
    (p1, x1, true)
  | _ => (p, x, false)

/-- The shape of the result: (N, C, P, Q), or (N, C, Q) when the input had one spatial axis. -/
def spatialOut (one : Bool) (n c P Q : Nat) : Shape := if one then [n, c, Q] else [n, c, P, Q]

def addConv4 (p : Parsed) (name : String) (one : Bool) (a : List Nat) (x w : Nat) (bias : Option Nat) :
    Except String Parsed :=
  match a, shpOf p.shapes x, shpOf p.shapes w with
  | [kh, kw, sh, sw, dh, dw, pt, pl, pb, pr, g], [n, c, _, _], [co, ci, wh, ww] =>
    if isSym c || isSym co || isSym ci || isSym wh || isSym ww then
      throw "refused: a symbolic channel or kernel size under Conv"
    else if g == 0 || c % g != 0 || co % g != 0 || ci * g != c || wh != kh || ww != kw then
      throw "refused: the weight of Conv does not fit its input and group count"
    else do
      -- With `g` groups, group `i` of the output channels reads group `i` of the input channels: one matrix
      -- product per sample and group, over (channels of the group) * (kernel positions).
      let k := ci * (kh * kw)
      let (p2, x2, P, Q) ← hiddenWindows p x kh kw sh sw dh dw pt pl pb pr
      let (p3, x3) := addHidden p2 (.reshape [n, c, kh * kw * P * Q] [n, g, k, P * Q] x2)
      let (p4, w1) := addHidden p3 (.reshape [co, ci, wh, ww] [g, co / g, k] w)
      let (p5, w2) := toShape p4 w1 [n, g, co / g, k]
      let (p6, y) := addHidden p5 (.bmatmul [n, g] (co / g) k (P * Q) w2 x3)
      match bias with
      | none => pure (addOp p6 name (.reshape [n, g, co / g, P * Q] (spatialOut one n co P Q) y))
      | some b =>
        let (p7, y1) := addHidden p6 (.reshape [n, g, co / g, P * Q] (spatialOut one n co P Q) y)
        let (p8, b1) := addHidden p7 (.unsqueeze (if one then [false, true] else [false, true, true]) b)
        addBinary p8 name .add y1 b1
  | _, _, _ => throw "bad attributes or operands of Conv"

/-- `Conv` over two spatial axes, or over one: then input and weight get a first spatial axis of size 1. -/
def addConv (p : Parsed) (name : String) (a : List Nat) (x w : Nat) (bias : Option Nat) : Except String Parsed :=
  let (p1, x1, one) := liftSpatial p x
  let (p2, w1, _) := liftSpatial p1 w
  addConv4 p2 name one a x1 w1 bias

def addPool4 (p : Parsed) (name : String) (one isMax : Bool) (a : List Nat) (x : Nat) : Except String Parsed :=
  match a, shpOf p.shapes x with
  | [kh, kw, sh, sw, pt, pl, pb, pr, dh, dw, countPad], [n, c, h, w] => do
    let (p2, x2, P, Q) ← hiddenWindows p x kh kw sh sw dh dw pt pl pb pr
    if isMax then
      -- Padding must never be the maximum: the padded places get the most negative float instead of 0. They are
      -- where the same table, read from a tensor of ones, gives 0.
      let (p3, x3) ←
        if pt + pl + pb + pr == 0 then pure (p2, x2)
        else do
          let (q1, o) := addHidden p2 (.ones [1, 1, h * w])
          let (q2, v) := addHidden q1
            (.take [1, 1] (h * w) (windowTable h w kw sh sw dh dw pt pl P Q (kh * kw * P * Q)) o)
          let (q3, minus) := constId q2 "float:-1"
          let (q4, v1) := addHidden q3 (.shift minus v)
          let (q5, big) := constId q4 "float:3.4028234663852886e+38"
          let (q6, pen) := addHidden q5 (.scale big v1)
          hiddenBinary q6 .add x2 pen
      let (p4, x4) := addHidden p3 (.reshape [n, c, kh * kw * P * Q] [n, c, kh * kw, P * Q] x3)
      let (p5, m) := addHidden p4 (.rmax [n, c, 1, P * Q] [n, c, kh * kw, P * Q] x4)
      let p6 := addOp p5 name (.reshape [n, c, 1, P * Q] (spatialOut one n c P Q) m)
      pure { p6 with aliases := (m, p6.names.size - 1, false) :: p6.aliases }
    else
      let (p3, x3) := addHidden p2 (.reshape [n, c, kh * kw * P * Q] [n, c, kh * kw, P * Q] x2)
      if countPad != 0 || pt + pl + pb + pr == 0 then
        let (p4, m) ← hiddenReduce p3 true [2] x3
        pure (addOp p4 name (.reshape [n, c, 1, P * Q] (spatialOut one n c P Q) m))
      else
        -- The padding is left out of the count: each window's sum is divided by the number of its places that lie
        -- inside the input, which is what the same table reads from a tensor of ones, summed over the window.
        let (p4, sm) ← hiddenReduce p3 false [2] x3
        let (p5, o) := addHidden p4 (.ones [1, 1, h * w])
        let (p6, v) := addHidden p5
          (.take [1, 1] (h * w) (windowTable h w kw sh sw dh dw pt pl P Q (kh * kw * P * Q)) o)
        let (p7, v2) := addHidden p6 (.reshape [1, 1, kh * kw * P * Q] [1, 1, kh * kw, P * Q] v)
        let (p8, cnt) ← hiddenReduce p7 false [2] v2
        let (p9, rc) := addHidden p8 (.recip cnt)
        let (p10, y) ← hiddenBinary p9 .mul sm rc
        pure (addOp p10 name (.reshape [n, c, 1, P * Q] (spatialOut one n c P Q) y))
  | _, _ => throw "bad attributes or operands of a pool"

def addPool (p : Parsed) (name : String) (isMax : Bool) (a : List Nat) (x : Nat) : Except String Parsed :=
  let (p1, x1, one) := liftSpatial p x
  addPool4 p1 name one isMax a x1

/-- The matrix product, with leading batch axes that broadcast. -/
def addMatMul (p : Parsed) (name : String) (a b : Nat) : Except String Parsed :=
  let sa := shpOf p.shapes a
  let sb := shpOf p.shapes b
  if sa.length < 2 || sb.length < 2 then throw "refused: an operand of MatMul has rank below 2"
  else
    let ma := sa.drop (sa.length - 2)
    let mb := sb.drop (sb.length - 2)
    match bshape (sa.take (sa.length - 2)) (sb.take (sb.length - 2)), ma, mb with
    | some bs, [m, k], [r, c] =>
      if k ≠ r then throw (clash p k r "refused: an operand's shape does not fit its node")
      else if bs.isEmpty then pure (addOp p name (.matmul k a b))
      else
        let (p1, a1) := toShape p a (bs ++ ma)
        let (p2, b1) := toShape p1 b (bs ++ mb)
        pure (addOp p2 name (.bmatmul bs m k c a1 b1))
    | _, _, _ =>
      throw (broadcastError p (sa.take (sa.length - 2)) (sb.take (sb.length - 2))
        "refused: the batch axes of the operands of MatMul do not broadcast")

/-- `relu x` and `relu (-x)`, as hidden values: the positive and the negative part of `x`. -/
def hiddenParts (p : Parsed) (x : Nat) : Parsed × Nat × Nat :=
  let (p1, r) := addHidden p (.relu x)
  let (p2, nx) := addHidden p1 (.neg x)
  let (p3, rn) := addHidden p2 (.relu nx)
  (p3, r, rn)

/--
`max a b = (a + b + |a - b|) / 2` or `min a b = (a + b - |a - b|) / 2`, as a hidden value; the operands broadcast.
With `abs' = sign` (0 at 0) a tie gives each operand half of the adjoint.
-/
def hiddenExtreme (p : Parsed) (isMax : Bool) (a b : Nat) : Except String (Parsed × Nat) := do
  let (p1, d) ← hiddenBinary p .sub a b
  let (p2, ad) := addHidden p1 (.abs d)
  let (p3, sm) ← hiddenBinary p2 .add a b
  let (p4, t) ← if isMax then hiddenBinary p3 .add sm ad else hiddenBinary p3 .sub sm ad
  let (p5, half) := constId p4 "float:0.5"
  pure (addHidden p5 (.scale half t))

/--
`x` kept above `lo` (`lo + relu (x - lo)`) or below `hi` (`hi - relu (hi - x)`), as a hidden value. With `relu' = 0` at
0, an `x` exactly on the bound passes no adjoint: the gradient of a clip is 1 strictly inside the bounds only.
-/
def hiddenBound (p : Parsed) (isLower : Bool) (x bound : Nat) : Except String (Parsed × Nat) := do
  let (p1, d) ← if isLower then hiddenBinary p .sub x bound else hiddenBinary p .sub bound x
  let (p2, r) := addHidden p1 (.relu d)
  if isLower then hiddenBinary p2 .add bound r else hiddenBinary p2 .sub bound r

/-- The maximum (or minimum) of `a` over `axes`; with `keep = false` the axes are removed. -/
def addReduceExtreme (p : Parsed) (name : String) (isMax keep : Bool) (axes : List Nat) (a : Nat) :
    Except String Parsed :=
  let s := shpOf p.shapes a
  if axes.any (fun x => x ≥ s.length) then throw "refused: a reduction axis is out of range"
  else
    let sa := setAxes1 s axes 0
    let mask := maskAxes s.length axes 0
    -- The value the maximum is taken of: `a`, or `-a` for a minimum.
    let (p1, src) := if isMax then (p, a) else addHidden p (.neg a)
    let (p2, m) := addHidden p1 (.rmax sa s src)
    -- `m` is hidden; what follows gives it back from the named result, so the gradient reads that.
    match isMax, keep with
    | true, true => pure (renameLast p2 name)
    | true, false =>
      let p3 := addOp p2 name (.squeeze mask m)
      pure { p3 with aliases := (m, p3.names.size - 1, false) :: p3.aliases }
    | false, true =>
      let p3 := addOp p2 name (.neg m)
      pure { p3 with aliases := (m, p3.names.size - 1, true) :: p3.aliases }
    | false, false =>
      let (p3, q) := addHidden p2 (.squeeze mask m)
      let p4 := addOp p3 name (.neg q)
      pure { p4 with aliases := (m, q, false) :: (q, p4.names.size - 1, true) :: p4.aliases }

/-- An index table: numbers, with `-` where there is no index. -/
def parseTableAux : List String → List (Option Nat) → Except String (List (Option Nat))
  | [], acc => .ok acc.reverse
  | w :: ws, acc =>
    if w == "-" then parseTableAux ws (none :: acc)
    else
      match w.toNat? with
      | some n => parseTableAux ws (some n :: acc)
      | none => .error ("bad table entry " ++ w)

def parseTable (ws : List String) : Except String (List (Option Nat)) := parseTableAux ws []

/-- `A' · B'`, with the transposes `Gemm` asks for. -/
def addGemmProduct (p : Parsed) (name : String) (tA tB : Bool) (a b : Nat) : Except String Parsed :=
  let (p1, a1) := if tA then addHidden p (.transpose a) else (p, a)
  let (p2, b1) := if tB then addHidden p1 (.transpose b) else (p1, b)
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
    | "Abs", [a] => pure (addOp p name (.abs a))
    | "Softplus", [a] => pure (addOp p name (.softplus a))
    | "Erf", [a] =>
      let (p1, kid) := constId p "float:1.1283791670955126"
      pure (addOp p1 name (.erf kid a))
    | "PRelu", [x, slope] => do
      -- slope * x where x is negative, x elsewhere: relu x - slope * relu (-x)
      let (p1, r, rn) := hiddenParts p x
      let (p2, m) ← hiddenBinary p1 .mul slope rn
      addBinary p2 name .sub r m
    | "Max", [a, b] => do
      let (p1, _) ← hiddenExtreme p true a b
      pure (renameLast p1 name)
    | "Min", [a, b] => do
      let (p1, _) ← hiddenExtreme p false a b
      pure (renameLast p1 name)
    | "Where", [cnd, x, y] => do
      -- y + c * (x - y), with c the condition as 0 and 1
      let (p1, d) ← hiddenBinary p .sub x y
      let (p2, m) ← hiddenBinary p1 .mul cnd d
      addBinary p2 name .add y m
    | "Reciprocal", [a] => pure (addOp p name (.recip a))
    | "Sqrt", [a] => pure (addOp p name (.sqrt a))
    | "Log", [a] => pure (addOp p name (.log a))
    | "Transpose", [a] => pure (addOp p name (.transpose a))
    | "MatMul", [a, b] => addMatMul p name a b
    | "Gemm", [a, b] => addGemmProduct p name false false a b
    | "Gemm", [a, b, c] => do
      let i := p.names.size
      let p1 ← addGemmProduct p "" false false a b
      addBinary p1 name .add i c
    | _, _ => throw ("no gradient rule for " ++ opName ++ " with " ++ toString args.length ++ " operands")
  | [base, attr] =>
    match base, args with
    | "Expand", [a] => do
      let (p, s) ← parseShape p ((attr.splitOn ",").filter (fun w => w != ""))
      let sa := shpOf p.shapes a
      if s.length < sa.length then throw "refused: Expand to a shape of lower rank"
      else
        let k := s.length - sa.length
        pure (addOp p name (.expand (s.take k) sa (s.drop k) a))
    | "SumTo", [a] => do
      let (p, sa) ← parseShape p ((attr.splitOn ",").filter (fun w => w != ""))
      let s := shpOf p.shapes a
      if s.length < sa.length then throw "refused: SumTo a shape of higher rank"
      else
        let k := s.length - sa.length
        pure (addOp p name (.sumTo (s.take k) sa (s.drop k) a))
    | "ReduceSum", [a] | "ReduceMean", [a] => do
      match ← parseDims ((attr.splitOn ",").filter (fun w => w != "")) with
      | keep :: axes =>
        -- Read from `p` before it is extended (see `toShape`).
        let rank := (shp a).length
        let (p1, r) ← hiddenReduce p (base == "ReduceMean") axes a
        if keep == 0 then
          pure (addOp p1 name (.squeeze (maskAxes rank axes 0) r))
        else pure (renameLast p1 name)
      | [] => throw ("bad attributes of " ++ opName)
    | "LeakyRelu", [x] =>
      -- alpha * x where x is negative, x elsewhere: relu x - alpha * relu (-x)
      let (p1, r, rn) := hiddenParts p x
      let (p2, kid) := constId p1 ("float:" ++ attr)
      let (p3, sc) := addHidden p2 (.scale kid rn)
      pure (addOp p3 name (.sub r sc))
    | "Elu", [x] =>
      -- alpha * (exp x - 1) where x is negative, x elsewhere: relu x + alpha * (exp (-relu (-x)) - 1)
      let (p1, r, rn) := hiddenParts p x
      let (p2, nn) := addHidden p1 (.neg rn)
      let (p3, e) := addHidden p2 (.exp nn)
      let (p4, minus) := constId p3 "float:-1"
      let (p5, e1) := addHidden p4 (.shift minus e)
      let (p6, kid) := constId p5 ("float:" ++ attr)
      let (p7, sc) := addHidden p6 (.scale kid e1)
      pure (addOp p7 name (.add r sc))
    | "Clip", x :: bounds => do
      match attr, bounds with
      | "lo", [lo] => do
        let (p1, _) ← hiddenBound p true x lo
        pure (renameLast p1 name)
      | "hi", [hi] => do
        let (p1, _) ← hiddenBound p false x hi
        pure (renameLast p1 name)
      | "lohi", [lo, hi] => do
        let (p1, m) ← hiddenBound p true x lo
        let (p2, _) ← hiddenBound p1 false m hi
        pure (renameLast p2 name)
      | _, _ => throw ("bad attributes of " ++ opName)
    | "ReduceMax", [a] | "ReduceMin", [a] => do
      match ← parseDims ((attr.splitOn ",").filter (fun w => w != "")) with
      | keep :: axes => addReduceExtreme p name (base == "ReduceMax") (keep != 0) axes a
      | [] => throw ("bad attributes of " ++ opName)
    | "Index", [a] =>
      match attr.splitOn "|" with
      | [dimsText', tableText'] => do
        let dims ← parseDims ((dimsText'.splitOn ",").filter (fun w => w != ""))
        let tb ← parseTable ((tableText'.splitOn ",").filter (fun w => w != ""))
        let s := shp a
        if anySym s then throw "refused: an index table over a symbolic shape" else
        let (p1, x1) := addHidden p (.reshape s [prod s] a)
        let (p2, x2) := addHidden p1 (.take [] (prod s) tb x1)
        pure (addOp p2 name (.reshape [tb.length] dims x2))
      | [keepText, dimsText', tableText'] =>
        -- The first `keep` axes stay as they are (a batch, which may be symbolic); the table is over the rest.
        match keepText.toNat? with
        | none => throw ("bad attributes of " ++ opName)
        | some keep => do
          let dims ← parseDims ((dimsText'.splitOn ",").filter (fun w => w != ""))
          let tb ← parseTable ((tableText'.splitOn ",").filter (fun w => w != ""))
          let s := shp a
          let pre := s.take keep
          let rest := s.drop keep
          if anySym rest then throw "refused: an index table over a symbolic shape" else
          let (p1, x1) := addHidden p (.reshape s (pre ++ [prod rest]) a)
          let (p2, x2) := addHidden p1 (.take pre (prod rest) tb x1)
          pure (addOp p2 name (.reshape (pre ++ [tb.length]) (pre ++ dims) x2))
      | _ => throw ("bad attributes of " ++ opName)
    | "Cast", [a] =>
      -- Between float types the value is the same number: a multiplication by the constant 1. Its adjoint is that
      -- multiplication of the gradient, which the caller writes as a cast back to the type the attribute names.
      let (p1, kid) := constId p ("cast:" ++ attr)
      pure (addOp p1 name (.scale kid a))
    | "Reshape", [a] => do
      let (p, s') ← parseShape p ((attr.splitOn ",").filter (fun w => w != ""))
      let p1 := addOp p name (.reshape (shpOf p.shapes a) s' a)
      -- A value the caller's graph does not have, reshaped into one it has: where the gradient needs the first, it
      -- is read back from the second (`aliases`) instead of being computed again.
      if isAdded (p.names.getD a "") && !isAdded name then
        pure { p1 with aliases := (a, p1.names.size - 1, false) :: p1.aliases }
      else pure p1
    | "Conv", [x, w] => do
      let a ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      addConv p name (if a.length == 10 then a ++ [1] else a) x w none
    | "Conv", [x, w, b] => do
      let a ← parseDims ((attr.splitOn ",").filter (fun w => w != ""))
      addConv p name (if a.length == 10 then a ++ [1] else a) x w (some b)
    | "AveragePool", [x] | "MaxPool", [x] => do
      -- kernel, strides, then optionally the padding, then optionally the dilations and whether an average
      -- counts the padding
      let isMax := base == "MaxPool"
      match ← parseDims ((attr.splitOn ",").filter (fun w => w != "")) with
      | [kh, kw, sh, sw] => addPool p name isMax [kh, kw, sh, sw, 0, 0, 0, 0, 1, 1, 1] x
      | [kh, kw, sh, sw, pt, pl, pb, pr] => addPool p name isMax [kh, kw, sh, sw, pt, pl, pb, pr, 1, 1, 1] x
      | a => addPool p name isMax a x
    | "Crop", [a] =>
      match attr.splitOn "," with
      | [axis, b, n, e] =>
        match axis.toNat? with
        | some axis => addCrop p name axis b.toNat? n.toNat? e.toNat? a
        | none => throw ("bad attributes of " ++ opName)
      | _ => throw ("bad attributes of " ++ opName)
    | "PadZeros", [a] => do
      match ← parseDims (attr.splitOn ",") with
      | [axis, b, e] => addPadZeros p name axis b e a
      | _ => throw ("bad attributes of " ++ opName)
    | "ConcatOpen", as =>
      match attr.toNat? with
      | some axis => addConcatOpen p name axis as
      | none => throw ("bad attributes of " ++ opName)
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
      -- FLAGS or FLAGS;ALPHA;BETA: alpha * (A' · B') + beta * C
      let parts := attr.splitOn ";"
      let flags := parts.getD 0 ""
      let alpha := parts.getD 1 "1.0"
      let beta := parts.getD 2 "1.0"
      let tA := flags == "tA" || flags == "tAtB"
      let tB := flags == "tB" || flags == "tAtB"
      let alphaOne := alpha == "1.0"
      let betaOne := beta == "1.0"
      if !(tA || tB || flags == "") then throw ("bad Gemm attributes " ++ attr)
      else do
        let p1 ← addGemmProduct p "" tA tB a b
        let m := p1.names.size - 1
        let (p2, m1) :=
          if alphaOne then (p1, m)
          else
            let (q, kid) := constId p1 ("float:" ++ alpha)
            addHidden q (.scale kid m)
        match rest with
        | [] => pure (addOp p2 name (.ident m1))
        | [c] =>
          let (p3, c1) :=
            if betaOne then (p2, c)
            else
              let (q, kid) := constId p2 ("float:" ++ beta)
              addHidden q (.scale kid c)
          addBinary p3 name .add m1 c1
        | _ => throw "Gemm takes two or three operands"
    | _, _ => throw ("no gradient rule for " ++ opName ++ " with " ++ toString args.length ++ " operands")
  | _ => throw ("bad operator " ++ opName)

/-- A signed integer; one too long for a machine word is a very large one (an "until the end" in a `Slice`). -/
def zParse (w : String) : Option Z :=
  let neg := w.startsWith "-"
  let digits := if neg then w.drop 1 else w
  match digits.toNat? with
  | none => none
  | some n => if digits.length > 15 then some (neg, 1000000000000000) else some (neg, n)

def emptyTens : Nat → Array (List (String × List String)) → Array (List (String × List String))
  | 0, a => a
  | n + 1, a => emptyTens n (a.push [])

def zParseAll : List String → List Z → Option (List Z)
  | [], acc => some acc.reverse
  | w :: ws, acc =>
    match zParse w with
    | some z => zParseAll ws (z :: acc)
    | none => none

def parseLine (p : Parsed) (line : String) : Except String Parsed :=
  match (line.splitOn " ").filter (fun w => w != "") with
  | [] => pure p
  | "input" :: name :: dims =>
    if 0 < p.ops.size then throw ("input " ++ name ++ " comes after a node")
    else if (lookupName p name).isSome then throw ("tensor " ++ name ++ " is defined twice")
    else
      -- A match, not a bind: its continuation would hold `p` while the arrays are extended.
      match parseShape p dims with
      | .error e => .error e
      | .ok (p, s) =>
        match p with
        | { names, shapes, nin, ops, index, syms, monos, out, pfx, consts, aliases, emit, wants, declared, ox, subst } =>
          let i := names.size
          .ok { names := names.push name, shapes := shapes.push s, nin := nin + 1, ops := ops,
                index := indexName index name i, syms := syms, monos := monos, out := out, pfx := pfx, consts := consts, aliases := aliases, emit := emit, wants := wants, declared := declared, ox := ox, subst := subst }
  | "node" :: name :: opName :: args =>
    if (lookupName p name).isSome then throw ("tensor " ++ name ++ " is defined twice")
    else do
      let ids ← lookupAll p args
      addNode p name opName ids
  | ["output", name] => pure { p with out := some name }
  | ["prefix", s] => pure { p with pfx := s }
  | ["emit", s] => pure { p with emit := some s }
  | "want" :: names => pure { p with wants := p.wants ++ names }
  | "declare" :: words => pure { p with declared := words :: p.declared }
  | "tensor" :: name :: dims =>
    let h := nameHash name
    let old := p.ox.tens.getD h []
    pure { p with ox := { p.ox with tens := p.ox.tens.set! h ((name, dims) :: old) } }
  | "ints" :: name :: dims :: vals =>
    match parseDims (if dims == "s" then [] else dims.splitOn ","), zParseAll vals [] with
    | .ok ds, some vs => pure { p with ox := { p.ox with ints := (name, ds, vs) :: p.ox.ints } }
    | _, _ => throw ("bad line: " ++ line)
  | "onnx" :: words => pure { p with ox := { p.ox with nodes := words :: p.ox.nodes } }
  | ["fresh", f] => pure { p with ox := { p.ox with fresh := f } }
  | ["unify"] => pure p
  | w :: _ => if w.startsWith "#" then pure p else throw ("bad line: " ++ line)

def parseLines (p : Parsed) : List String → Except String Parsed
  | [] => pure p
  | l :: ls =>
    -- A match, not a bind: the call of itself is then the last thing done, and compiles to a loop.
    match parseLine p l with
    | .error e => .error e
    | .ok p' => parseLines p' ls

def dimsText (dn : Nat → String) (s : Shape) : String :=
  s.foldl (fun acc d => acc ++ " " ++ dn d) ""

/--
The name of value `j`: forward values keep theirs, and the ones the rewriting added, the seed and the emitted values
get the prefix.
-/
def valName (p : Parsed) (N : Nat) (j : Nat) : String :=
  if j < N then
    let n := p.names.getD j ""
    if isAdded n then p.pfx ++ "h" ++ toString j else n
  else if j = N then p.pfx ++ "seed"
  else p.pfx ++ toString (j - N - 1)

/- A loop of its own, not a `foldl`: there the text so far reaches the function while the fold still holds it, so
every append copies it, and a table has an entry per element of a tensor (1.8 s for a 96x96 convolution). -/
def tableTextAux : List (Option Nat) → String → String
  | [], acc => acc
  | some i :: r, acc => tableTextAux r (acc ++ " " ++ toString i)
  | none :: r, acc => tableTextAux r (acc ++ " -")

def tableText (tb : List (Option Nat)) : String := tableTextAux tb ""

/-- The named value an added value is a reshape of, if any. -/
def aliasOf : List (Nat × Nat × Bool) → Nat → Option (Nat × Bool)
  | [], _ => none
  | (h, o, neg) :: rest, n => if h == n then some (o, neg) else aliasOf rest n

/--
The value `n` can be read back from, when that does not go in a circle: the other value has to be one of the caller's
own tensors, or itself be read back from another.
-/
def usableAlias (p : Parsed) (n : Nat) : Option (Nat × Bool) :=
  match aliasOf p.aliases n with
  | some (o, neg) =>
    if isAdded (p.names.getD o "") && (aliasOf p.aliases o).isNone then none else some (o, neg)
  | none => none

/-- The first axis where the two shapes differ, numbered from `i`. -/
def firstDiff : Shape → Shape → Nat → Nat
  | d :: ds, e :: es, i => if d = e then firstDiff ds es (i + 1) else i
  | _, _, i => i

/-- A reshape of `a`, of shape `src`, to `tgt`. With a symbolic size in the target the line carries the source shape
too (`reshapes NAME SRC T... / S...`): an ONNX `Reshape` cannot be given a size it does not know, only told to copy
one from the same place in its input or to work one out, and choosing between those takes both shapes. -/
def reshapeLine (dn : Nat → String) (nm : Nat → String) (out a : Nat) (src tgt : Shape) : String :=
  if anySym tgt then "reshapes " ++ nm out ++ " " ++ nm a ++ dimsText dn tgt ++ " /" ++ dimsText dn src
  else "reshape " ++ nm out ++ " " ++ nm a ++ dimsText dn tgt

def opLine (consts : List String) (dn : Nat → String) (shp : Nat → Shape) (nm : Nat → String) (out : Nat) : Op → String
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
  | .ones s => "ones " ++ nm out ++ dimsText dn s
  | .matmul _ a b => "node " ++ nm out ++ " MatMul " ++ nm a ++ " " ++ nm b
  | .transpose a => "node " ++ nm out ++ " Transpose " ++ nm a
  | .expand pre sa t a =>
    "expand " ++ nm out ++ " " ++ nm a ++ " " ++ toString pre.length ++ dimsText dn sa ++ " /" ++
      dimsText dn (pre ++ t)
  | .sumTo pre sa t a =>
    "sumto " ++ nm out ++ " " ++ nm a ++ " " ++ toString pre.length ++ dimsText dn sa ++ " /" ++ dimsText dn t
  | .konst id _ => "const " ++ nm out ++ " " ++ consts.getD id "?"
  | .squeeze _ a | .unsqueeze _ a => reshapeLine dn nm out a (shp a) (shp out)
  | .softmax sa t a => "softmax " ++ nm out ++ " " ++ nm a ++ " " ++ toString (firstDiff sa t 0)
  | .logsoftmax sa t a => "logsoftmax " ++ nm out ++ " " ++ nm a ++ " " ++ toString (firstDiff sa t 0)
  | .bmatmul _ _ _ _ a b => "node " ++ nm out ++ " MatMul " ++ nm a ++ " " ++ nm b
  | .btranspose bs _ _ a => "swaplast " ++ nm out ++ " " ++ nm a ++ " " ++ toString (bs.length + 2)
  | .reshape s s' a => reshapeLine dn nm out a s s'
  | .take _ n tb a => "take " ++ nm out ++ " " ++ nm a ++ " " ++ dn n ++ tableText tb
  | .put _ n tb a => "put " ++ nm out ++ " " ++ nm a ++ " " ++ dn n ++ tableText tb
  | .drop bs _ _ b e _ a =>
    "crop " ++ nm out ++ " " ++ nm a ++ " " ++ toString bs.length ++ " " ++ dn b ++ " " ++ dn e
  | .pad bs _ _ b e _ a =>
    "pad " ++ nm out ++ " " ++ nm a ++ " " ++ toString bs.length ++ " " ++ dn b ++ " " ++ dn e
  | .rmax sa t a =>
    "rmax " ++ nm out ++ " " ++ nm a ++ " 0" ++ dimsText dn sa ++ " /" ++ dimsText dn t
  | .rmaxsel sa t a y =>
    "maxsel " ++ nm out ++ " " ++ nm a ++ " " ++ nm y ++ " 0" ++ dimsText dn sa ++ " /" ++ dimsText dn t
  | .abs a => "node " ++ nm out ++ " Abs " ++ nm a
  | .erf _ a => "node " ++ nm out ++ " Erf " ++ nm a
  | .softplus a => "node " ++ nm out ++ " Softplus " ++ nm a
  | .scale kid a => "scale " ++ nm out ++ " " ++ nm a ++ " " ++ consts.getD kid "?"
  | .shift kid a => "shift " ++ nm out ++ " " ++ nm a ++ " " ++ consts.getD kid "?"

/-
The walks over a whole program below collect into an accumulator and reverse it at the end, so that each compiles to
a loop: written the direct way (`line :: rest of the walk`) they hold one stack frame per instruction, and a program
of a few thousand instructions is then too deep for a host with a small stack (WebAssembly).
-/
def codeLinesAux (consts : List String) (dn : Nat → String) (shp : Nat → Shape) (nm : Nat → String) :
    List Op → Nat → List String → List String
  | [], _, acc => acc.reverse
  | op :: ops, n, acc => codeLinesAux consts dn shp nm ops (n + 1) (opLine consts dn shp nm n op :: acc)

def codeLines (consts : List String) (dn : Nat → String) (shp : Nat → Shape) (nm : Nat → String) (ops : List Op)
    (n : Nat) : List String :=
  codeLinesAux consts dn shp nm ops n []

/-- The shapes of the values `ops` define, after those in `shapes`. -/
def codeShapes : Array Shape → List Op → Array Shape
  | shapes, [] => shapes
  | shapes, op :: ops => codeShapes (shapes.push (shapeOf (shpOf shapes) op)) ops

/-- Every value the instructions read. -/
def readBy (ops : List Op) : List Nat :=
  (ops.foldl (fun acc op => op.args.reverse ++ acc) []).reverse

/--
The added forward values (those without a name) the gradient needs, as lines. `ops` is the forward program reversed,
`n` the number of its first (that is, the program's last) value, and `need` the values read so far.
-/
def mark (need : Array Bool) (a : Nat) : Array Bool := if a < need.size then need.set! a true else need

def markAll (need : Array Bool) : List Nat → Array Bool
  | [] => need
  | a :: as => markAll (mark need a) as

def noMarks : Nat → Array Bool → Array Bool
  | 0, a => a
  | n + 1, a => noMarks n (a.push false)

def hiddenLines (p : Parsed) (shp : Nat → Shape) (nm : Nat → String) : List Op → Nat → Array Bool → List String → List String
  | [], _, _, acc => acc
  | op :: ops, n, need, acc =>
    if isAdded (p.names.getD n "") && need.getD n false then
      match usableAlias p n with
      | some (o, false) =>
        -- Read the caller's own tensor instead of computing this value again.
        hiddenLines p shp nm ops (n - 1) (mark need o)
          (reshapeLine (dimName p) nm n o (shp o) (shp n) :: acc)
      | some (o, true) =>
        hiddenLines p shp nm ops (n - 1) (mark need o) (("node " ++ nm n ++ " Neg " ++ nm o) :: acc)
      | none => hiddenLines p shp nm ops (n - 1) (markAll need op.args) (opLine p.consts (dimName p) shp nm n op :: acc)
    else hiddenLines p shp nm ops (n - 1) need acc

/-- The values `hiddenLines` would read, given `need`: the same walk, keeping the set. -/
def hiddenNeed (p : Parsed) : List Op → Nat → Array Bool → Array Bool
  | [], _, need => need
  | op :: ops, n, need =>
    if isAdded (p.names.getD n "") && need.getD n false then
      match usableAlias p n with
      | some (o, _) => hiddenNeed p ops (n - 1) (mark need o)
      | none => hiddenNeed p ops (n - 1) (markAll need op.args)
    else hiddenNeed p ops (n - 1) need

def gradLinesAux (p : Parsed) (N : Nat) (adj : Nat → Option Nat) : List String → Nat → List String → List String
  | [], _, acc => acc.reverse
  | name :: names, j, acc =>
    if j < p.nin then
      gradLinesAux p N adj names (j + 1)
        ((match adj j with
          | some a => "grad " ++ name ++ " " ++ valName p N a
          | none => "grad " ++ name ++ " -") :: acc)
    else acc.reverse

def gradLines (p : Parsed) (N : Nat) (adj : Nat → Option Nat) (names : List String) (j : Nat) : List String :=
  gradLinesAux p N adj names j []

/-- The shape of each named node (the values from number `nin` on), for the caller to check its own against. -/
def shapeLinesAux (dn : Nat → String) (nin : Nat) : List String → List Shape → Nat → List String → List String
  | name :: names, s :: shapes, j, acc =>
    if j < nin || isAdded name then shapeLinesAux dn nin names shapes (j + 1) acc
    else shapeLinesAux dn nin names shapes (j + 1) (("shape " ++ name ++ dimsText dn s) :: acc)
  | _, _, _, acc => acc.reverse

def shapeLines (dn : Nat → String) (nin : Nat) (names : List String) (shapes : List Shape) (j : Nat) : List String :=
  shapeLinesAux dn nin names shapes j []

end Nfcxx.Autograd
