import Autograd.Onnx

/-!
The gradient as ONNX nodes.

`Text.lean` prints the instructions `backward` emits in a format of its own, and a caller had to turn each into ONNX
nodes: 600 lines of Python in onnxsim, which a second caller (C++) would have had to write again. This file does it
here, once. With an `emit SEED` line in the program, the answer is made of

    init NAME i64 D1,D2|V ...      an int64 tensor
    init NAME f32 D1,D2|T ...      a float32 tensor; a value T is a number, `recip:N` (1/N), `float:TEXT`, or `min`
                                   (the most negative float)
    init NAME ones D1,D2           a float32 tensor of ones
    node OP OUT IN ...|K=V;K=V     a node; attribute values are integers, or lists of them with commas
    assume A B                     with `unify`: sizes A and B were taken to be equal (B is read as A, or A as B)
    grad INPUT NAME                where the gradient of an input the program `want`s is; `-` when nothing reaches it

and a caller only has to write those down. Only what the wanted gradients depend on is emitted.

None of this is proved. What it must keep to is in the comments: the nodes may only be ones a gradient graph is
allowed (onnxsim's `BACKWARD_OPS`: no `Expand`, no `Sign`, no `Shape`), which is why a broadcast is a multiplication
by ones, a sign two comparisons, and a size only known at run time read off a tensor that has it.
-/

namespace Nfcxx.Autograd

/-- What has been emitted: the lines (newest first), a counter for names, and what can be shared. -/
structure Em where
  pfx : String
  next : Nat
  out : List String
  /-- A vector of ones as long as a symbolic size, by symbol. -/
  vecs : List (Nat × String)
  /-- Scalar constants, by what they are. -/
  shared : List (String × String)

def Em.fresh (e : Em) : Em × String :=
  match e with
  | { pfx, next, out, vecs, shared } =>
    ({ pfx := pfx, next := next + 1, out := out, vecs := vecs, shared := shared }, pfx ++ "e" ++ toString next)

def Em.line (e : Em) (l : String) : Em :=
  match e with
  | { pfx, next, out, vecs, shared } => { pfx := pfx, next := next, out := l :: out, vecs := vecs, shared := shared }

def spaced : List String → String → String
  | [], acc => acc
  | w :: ws, acc => spaced ws (acc ++ " " ++ w)

def commas : List String → String → String
  | [], acc => acc
  | w :: ws, acc => commas ws (if acc == "" then w else acc ++ "," ++ w)

def natWords : List Nat → List String → List String
  | [], acc => acc.reverse
  | n :: ns, acc => natWords ns (toString n :: acc)

/-- A node with a given output. -/
def Em.node (e : Em) (op out : String) (ins : List String) (attrs : String) : Em :=
  e.line (spaced ins ("node " ++ op ++ " " ++ out) ++ "|" ++ attrs)

/-- A node with a new output. -/
def Em.op (e : Em) (op : String) (ins : List String) (attrs : String) : Em × String :=
  let (e1, name) := e.fresh
  (e1.node op name ins attrs, name)

def Em.ints (e : Em) (dims : List Nat) (vals : List String) : Em × String :=
  let (e1, name) := e.fresh
  (e1.line (spaced vals ("init " ++ name ++ " i64 " ++ commas (natWords dims []) "" ++ "|")), name)

def Em.vector (e : Em) (vals : List String) : Em × String := e.ints [vals.length] vals

def Em.floats (e : Em) (dims : List Nat) (vals : List String) : Em × String :=
  let (e1, name) := e.fresh
  (e1.line (spaced vals ("init " ++ name ++ " f32 " ++ commas (natWords dims []) "" ++ "|")), name)

def Em.onesConst (e : Em) (dims : List Nat) : Em × String :=
  let (e1, name) := e.fresh
  (e1.line ("init " ++ name ++ " ones " ++ commas (natWords dims []) ""), name)

def findShared : List (String × String) → String → Option String
  | [], _ => none
  | (d, n) :: r, s => if d == s then some n else findShared r s

/-- A scalar constant, written once. -/
def Em.scalar (e : Em) (desc : String) : Em × String :=
  match findShared e.shared desc with
  | some n => (e, n)
  | none =>
    match e with
    | { pfx, next, out, vecs, shared } =>
      let name := pfx ++ "e" ++ toString next
      ({ pfx := pfx, next := next + 1, out := ("init " ++ name ++ " f32 | " ++ desc) :: out, vecs := vecs,
         shared := (desc, name) :: shared }, name)

def cast1 (e : Em) (x : String) : Em × String := e.op "Cast" [x] "to=1"

/-- Where a symbolic size can be read: a tensor of the caller's graph with that size along one axis. -/
abbrev SymSrc := List (Nat × String × Nat × Nat)

def findSrc : SymSrc → Nat → Option (String × Nat × Nat)
  | [], _ => none
  | (s, t) :: r, x => if s = x then some t else findSrc r x

def findVec : List (Nat × String) → Nat → Option String
  | [], _ => none
  | (s, n) :: r, x => if s = x then some n else findVec r x

def rangeWords : Nat → Nat → List String → List String
  | 0, _, acc => acc.reverse
  | n + 1, i, acc => rangeWords n (i + 1) (toString i :: acc)

def othersWords : Nat → Nat → Nat → List String → List String
  | 0, _, _, acc => acc.reverse
  | n + 1, i, skip, acc => othersWords n (i + 1) skip (if i = skip then acc else toString i :: acc)

/-- Ones, one for each entry along the axis of that size: `x < x` is false everywhere, so its cast is zeros of the
shape of `x`; summed over the other axes, plus one. -/
def symVectorAt (srcs : SymSrc) (e : Em) (sym : Nat) : Except String (Em × String) :=
  match findVec e.vecs sym with
  | some n => .ok (e, n)
  | none =>
    match findSrc srcs sym with
    | none => .error "refused: no tensor of the program has a symbolic size along an axis of its own"
    | some (tensor, axis, rank) =>
      let (e1, less) := e.op "Less" [tensor, tensor] ""
      let (e2, zeros) := cast1 e1 less
      let (e3, flat) :=
        if rank ≤ 1 then (e2, zeros)
        else
          let (e2a, axes) := e2.vector (othersWords rank 0 axis [])
          e2a.op "ReduceSum" [zeros, axes] "keepdims=0"
      let (e4, one) := e3.scalar "float:1"
      let (e5, v) := e4.op "Add" [flat, one] ""
      match e5 with
      | { pfx, next, out, vecs, shared } =>
        .ok ({ pfx := pfx, next := next, out := out, vecs := (sym, v) :: vecs, shared := shared }, v)

/-- Ones along a size, which may be one no tensor has: `L-3` is then the ones of `L` without three of them, and `L+3`
those with three more. -/
def symVector (p : Parsed) (srcs : SymSrc) (e : Em) (sym : Nat) : Except String (Em × String) :=
  match symVectorAt srcs e sym with
  | .ok r => .ok r
  | .error x =>
    let (base, plus, minus) := shiftOf p.syms sym
    if base = sym then .error x
    else
      match symVectorAt srcs e base with
      | .error x => .error x
      | .ok (e1, v) =>
        let (e2, w) :=
          if plus > minus then
            let (e1a, more) := e1.onesConst [plus - minus]
            e1a.op "Concat" [v, more] "axis=0"
          else
            let (e1a, starts) := e1.vector [toString (minus - plus)]
            let (e1b, ends) := e1a.vector ["9223372036854775807"]
            let (e1c, axes) := e1b.vector ["0"]
            e1c.op "Slice" [v, starts, ends, axes] ""
        match e2 with
        | { pfx, next, out, vecs, shared } =>
          .ok ({ pfx := pfx, next := next, out := out, vecs := (sym, w) :: vecs, shared := shared }, w)

/-- `a` and `b` (vectors) as one vector with an entry for each pair. -/
def outer (e : Em) (a b : String) : Em × String :=
  let (e1, col) := e.vector ["-1", "1"]
  let (e2, row) := e1.vector ["1", "-1"]
  let (e3, a2) := e2.op "Reshape" [a, col] ""
  let (e4, b2) := e3.op "Reshape" [b, row] ""
  let (e5, grid) := e4.op "Mul" [a2, b2] ""
  let (e6, flat) := e5.vector ["-1"]
  e6.op "Reshape" [grid, flat] ""

def symLineMore (p : Parsed) (srcs : SymSrc) : Em → String → List Nat → Except String (Em × String)
  | e, v, [] => .ok (e, v)
  | e, v, s :: ss =>
    match symVector p srcs e s with
    | .error x => .error x
    | .ok (e1, w) =>
      let (e2, v2) := outer e1 v w
      symLineMore p srcs e2 v2 ss

/-- Ones along one axis whose size is the monomial `m` (which has a size in it). -/
def symLine (p : Parsed) (srcs : SymSrc) (e : Em) (m : Mono) : Except String (Em × String) :=
  match m.2 with
  | [] => .error "internal: a number where a symbolic size was expected"
  | s :: ss =>
    match symVector p srcs e s with
    | .error x => .error x
    | .ok (e1, v) =>
      match symLineMore p srcs e1 v ss with
      | .error x => .error x
      | .ok (e2, v2) =>
        if m.1 = 1 then .ok (e2, v2)
        else
          let (e3, c) := e2.onesConst [m.1]
          .ok (outer e3 v2 c)

def numberOr1 : Shape → List Nat → List Nat
  | [], acc => acc.reverse
  | d :: ds, acc => numberOr1 ds ((if isSym d then 1 else d) :: acc)

def axisShape : Nat → Nat → Nat → List String → List String
  | 0, _, _, acc => acc.reverse
  | n + 1, i, axis, acc => axisShape n (i + 1) axis ((if i = axis then "-1" else "1") :: acc)

def symOnesAxes (p : Parsed) (srcs : SymSrc) (rank : Nat) : Em → String → Shape → Nat → Except String (Em × String)
  | e, acc, [], _ => .ok (e, acc)
  | e, acc, d :: ds, axis =>
    if isSym d then
      match symLine p srcs e (monoOf p d) with
      | .error x => .error x
      | .ok (e1, v) =>
        let (e2, shape) := e1.vector (axisShape rank 0 axis [])
        let (e3, along) := e2.op "Reshape" [v, shape] ""
        let (e4, acc2) := e3.op "Mul" [acc, along] ""
        symOnesAxes p srcs rank e4 acc2 ds (axis + 1)
    else symOnesAxes p srcs rank e acc ds (axis + 1)

/-- A tensor of ones of a shape with symbolic sizes in it. -/
def symOnes (p : Parsed) (srcs : SymSrc) (e : Em) (dims : Shape) : Except String (Em × String) :=
  let (e1, base) := e.onesConst (numberOr1 dims [])
  symOnesAxes p srcs dims.length e1 base dims 0

def symCount (p : Parsed) (srcs : SymSrc) : Em → String → List Nat → Except String (Em × String)
  | e, total, [] => .ok (e, total)
  | e, total, s :: ss =>
    match symVector p srcs e s with
    | .error x => .error x
    | .ok (e1, v) =>
      let (e2, n) := e1.op "ReduceSum" [v] "keepdims=0"
      let (e3, t) := e2.op "Mul" [total, n] ""
      symCount p srcs e3 t ss

def allOnes : List Nat → Bool
  | [] => true
  | d :: ds => if d = 1 then allOnes ds else false

def replicateStr : Nat → String → List String → List String
  | 0, _, acc => acc
  | n + 1, s, acc => replicateStr n s (s :: acc)

/-- The sizes a broadcast repeats: `e` where the source has 1 and the result has not, 1 elsewhere. -/
def repeated : Shape → Shape → Shape → Shape
  | d :: ds, e :: es, acc => repeated ds es ((if d = 1 && e != 1 then e else 1) :: acc)
  | _, _, acc => acc.reverse

/-- The axes a reduction sums over, numbered from `i`: where the small shape has 1 and the full one has not. -/
def reducedAxes : Shape → Shape → Nat → List Nat → List Nat
  | d :: ds, e :: es, i, acc => reducedAxes ds es (i + 1) (if d = 1 && e != 1 then i :: acc else acc)
  | _, _, _, acc => acc.reverse

def dimWords (s : Shape) : List String := natWords s []

/-- The shape an ONNX `Reshape` is given to take `src` to `tgt` when sizes are symbolic: 0 copies the size at the same
place of the input, and one -1 is worked out. `none` when more than one size would have to be worked out. -/
def reshapeWords : Shape → Shape → Nat → List String → Nat → Option (List String)
  | _, [], _, acc, unknown => if unknown ≤ 1 then some acc.reverse else none
  | src, d :: ds, i, acc, unknown =>
    if !isSym d then reshapeWords src ds (i + 1) (toString d :: acc) unknown
    else if i < src.length && src.getD i 0 = d then reshapeWords src ds (i + 1) ("0" :: acc) unknown
    else reshapeWords src ds (i + 1) ("-1" :: acc) (unknown + 1)

def without1 : Shape → Shape → Shape
  | [], acc => acc.reverse
  | d :: ds, acc => without1 ds (if d = 1 then acc else d :: acc)

def placesOf (one : Bool) : Shape → Nat → List Nat → List Nat
  | [], _, acc => acc.reverse
  | d :: ds, i, acc => placesOf one ds (i + 1) (if (d = 1) == one then i :: acc else acc)

def isIota : List Nat → Nat → Bool
  | [], _ => true
  | x :: xs, i => if x = i then isIota xs (i + 1) else false

/-- Where each axis of the target comes from, once the source is its sizes other than 1 followed by its 1s. -/
def backPerm : Shape → Nat → Nat → List Nat → List Nat
  | [], _, _, acc => acc.reverse
  | d :: ds, place, spare, acc =>
    if d = 1 then backPerm ds place (spare + 1) (spare :: acc) else backPerm ds (place + 1) spare (place :: acc)

/-- Reshape `source` (of shape `src`) to `tgt`, into `out`. -/
def emReshape (e : Em) (out source : String) (src tgt : Shape) : Except String Em :=
  if !anySym tgt then
    let (e1, shape) := e.vector (dimWords tgt)
    .ok (e1.node "Reshape" out [source, shape] "")
  else
    match reshapeWords src tgt 0 [] 0 with
    | some words =>
      let (e1, shape) := e.vector words
      .ok (e1.node "Reshape" out [source, shape] "")
    | none =>
      -- Only axes of size 1 come or go (a squeeze, an unsqueeze): move the 1s to the end, where the other sizes can
      -- be copied, and back.
      let core := without1 src []
      if !natListEq core (without1 tgt []) then
        .error "refused: a reshape needs a size that is only known when the graph runs"
      else
        let order := placesOf false src 0 [] ++ placesOf true src 0 []
        let (e1, s1) :=
          if isIota order 0 then (e, source)
          else e.op "Transpose" [source] ("perm=" ++ commas (natWords order []) "")
        let ones := tgt.length - core.length
        let (e2, s2) :=
          if ones = src.length - core.length then (e1, s1)
          else
            let (e1a, shape) := e1.vector (replicateStr core.length "0" (replicateStr ones "1" []))
            e1a.op "Reshape" [s1, shape] ""
        let back := backPerm tgt 0 core.length []
        if isIota back 0 then .ok (e2.node "Identity" out [s2] "")
        else .ok (e2.node "Transpose" out [s2] ("perm=" ++ commas (natWords back []) ""))

def tableIndex : List (Option Nat) → List String → List String
  | [], acc => acc.reverse
  | some i :: r, acc => tableIndex r (toString i :: acc)
  | none :: r, acc => tableIndex r ("0" :: acc)

def tableMask : List (Option Nat) → List String → List String
  | [], acc => acc.reverse
  | some _ :: r, acc => tableMask r ("1" :: acc)
  | none :: r, acc => tableMask r ("0" :: acc)

def emptyLists : Nat → Array (List Nat) → Array (List Nat)
  | 0, a => a
  | n + 1, a => emptyLists n (a.push [])

/-- For each entry of the target, the entries of the source that are added into it (newest first). -/
def readersOf : List (Option Nat) → Nat → Array (List Nat) → Array (List Nat)
  | [], _, a => a
  | some i :: r, j, a =>
    if i < a.size then
      let old := a.getD i []
      readersOf r (j + 1) ((a.set! i []).set! i (j :: old))
    else readersOf r (j + 1) a
  | none :: r, j, a => readersOf r (j + 1) a

def maxLen : List (List Nat) → Nat → Nat
  | [], m => m
  | l :: ls, m => maxLen ls (if l.length > m then l.length else m)

def padZeros : Nat → List String → List String → List String × List String
  | 0, idx, msk => (idx, msk)
  | n + 1, idx, msk => padZeros n ("0" :: idx) ("0" :: msk)

def padRow (width : Nat) : List Nat → Nat → List String → List String → List String × List String
  | [], n, idx, msk => padZeros (width - n) idx msk
  | j :: js, n, idx, msk => padRow width js (n + 1) (toString j :: idx) ("1" :: msk)

/-- The rows of readers as an index matrix and its mask, both row-major (built reversed). -/
def padRows (width : Nat) : List (List Nat) → List String → List String → List String × List String
  | [], idx, msk => (idx.reverse, msk.reverse)
  | l :: ls, idx, msk =>
    let (i2, m2) := padRow width l.reverse 0 idx msk
    padRows width ls i2 m2

def anyZero : List String → Bool
  | [] => false
  | w :: ws => if w == "0" then true else anyZero ws

/-- What emitting needs to know of the program. -/
structure EmCtx where
  p : Parsed
  shp : Nat → Shape
  /-- The name of a value in the caller's graph. -/
  nm : Nat → String
  srcs : SymSrc
  /-- For a broadcast that is not written out, how many leading axes it would have added; 0 otherwise. -/
  lazy : Array Nat

def emExpand (c : EmCtx) (e : Em) (out source : String) (pre sa t : Shape) : Except String Em :=
  let lead := pre.length
  let ones := pre ++ repeated sa t []
  if anySym sa || anySym pre || anySym t then
    if lead = 0 && allOnes ones then .ok (e.node "Identity" out [source] "")
    else
      match symOnes c.p c.srcs e ones with
      | .error x => .error x
      | .ok (e1, o) => .ok (e1.node "Mul" out [source, o] "")
  else
    let (e1, s1) :=
      if lead = 0 then (e, source)
      else
        let (e0, shape) := e.vector (replicateStr lead "1" (dimWords sa))
        e0.op "Reshape" [source, shape] ""
    if allOnes ones then .ok (e1.node "Identity" out [s1] "")
    else
      let (e2, o) := e1.onesConst ones
      .ok (e2.node "Mul" out [s1, o] "")

def shiftAxes (lead : Nat) : List Nat → List Nat → List Nat
  | [], acc => acc.reverse
  | a :: as, acc => shiftAxes lead as ((a + lead) :: acc)

def emSumTo (e : Em) (out source : String) (pre sa t : Shape) : Em :=
  let lead := pre.length
  let kept := shiftAxes lead (reducedAxes sa t 0 []) []
  let leading := List.range lead
  if lead > 0 && (anySym sa || anySym pre || anySym t) then
    let (e1, s1) :=
      if kept.isEmpty then (e, source)
      else
        let (e0, axes) := e.vector (natWords kept [])
        e0.op "ReduceSum" [source, axes] "keepdims=1"
    let (e2, axes) := e1.vector (natWords leading [])
    e2.node "ReduceSum" out [s1, axes] "keepdims=0"
  else if lead = 0 && kept.isEmpty then e.node "Identity" out [source] ""
  else if lead = 0 then
    let (e1, axes) := e.vector (natWords kept [])
    e1.node "ReduceSum" out [source, axes] "keepdims=1"
  else
    let (e1, axes) := e.vector (natWords (leading ++ kept) [])
    let (e2, summed) := e1.op "ReduceSum" [source, axes] "keepdims=1"
    let (e3, shape) := e2.vector (dimWords sa)
    e3.node "Reshape" out [summed, shape] ""

def emTake (e : Em) (out source : String) (tb : List (Option Nat)) : Em :=
  let (e1, idx) := e.vector (tableIndex tb [])
  if tableFull tb then e1.node "Gather" out [source, idx] "axis=-1"
  else
    let (e2, taken) := e1.op "Gather" [source, idx] "axis=-1"
    let (e3, mask) := e2.floats [tb.length] (tableMask tb [])
    e3.node "Mul" out [taken, mask] ""

def emPut (e : Em) (out source : String) (n : Nat) (tb : List (Option Nat)) : Em :=
  let rows := (readersOf tb 0 (emptyLists n (Array.mkEmpty n))).toList
  let width := maxLen rows 1
  let (idxWords, maskWords) := padRows width rows [] []
  let (e1, idx) := e.ints [n, width] idxWords
  let (e2, gathered) := e1.op "Gather" [source, idx] "axis=-1"
  let (e3, g2) :=
    if anyZero maskWords then
      let (e2a, mask) := e2.floats [n, width] maskWords
      e2a.op "Mul" [gathered, mask] ""
    else (e2, gathered)
  let (e4, axes) := e3.vector ["-1"]
  e4.node "ReduceSum" out [g2, axes] "keepdims=0"

/-- The monomial a printed count (`8*N*L`) is. -/
def monoOfText (p : Parsed) : List String → Mono → Mono
  | [], acc => acc
  | w :: ws, acc =>
    match w.toNat? with
    | some n => monoOfText p ws (acc.1 * n, acc.2)
    | none =>
      match findSym p.syms.toList w 0 with
      | some i => monoOfText p ws (acc.1, i :: acc.2)
      | none => monoOfText p ws acc

def constDesc (c : EmCtx) (kid : Nat) : String := c.p.consts.getD kid "?"

def isDigits (s : String) : Bool := (s.toNat?).isSome

/-- The bounds of the slice that leaves out `b` places, has `n` and leaves out `e`: from the ends that are numbers. -/
def sliceBounds (b n e : Nat) : Option (String × String) :=
  let toEnd := fun (e : Nat) => if e = 0 then "9223372036854775807" else "-" ++ toString e
  if !isSym b && !isSym e then some (toString b, toEnd e)
  else if !isSym b && !isSym n then some (toString b, toString (b + n))
  else if !isSym n && !isSym e then some ("-" ++ toString (n + e), toEnd e)
  else none

/-- A tensor of zeros of that shape, as the operand of a `Concat` it is (or, unless `wanted`, no operand). -/
def zerosAround (c : EmCtx) (e : Em) (s : Shape) (wanted : Bool) : Except String (Em × List String) :=
  if !wanted then .ok (e, [])
  else
    match symOnes c.p c.srcs e s with
    | .error x => .error x
    | .ok (e1, ones) =>
      let (e2, zero) := e1.scalar "float:0"
      let (e3, z) := e2.op "Mul" [ones, zero] ""
      .ok (e3, [z])

/-- One instruction as ONNX nodes; `k` is the value it defines. -/
def emitOp (c : EmCtx) (e : Em) (k : Nat) (op : Op) : Except String Em :=
  let out := c.nm k
  let nm := c.nm
  match op with
  | .add a b => .ok (e.node "Add" out [nm a, nm b] "")
  | .sub a b => .ok (e.node "Sub" out [nm a, nm b] "")
  | .mul a b => .ok (e.node "Mul" out [nm a, nm b] "")
  | .div a b => .ok (e.node "Div" out [nm a, nm b] "")
  | .neg a => .ok (e.node "Neg" out [nm a] "")
  | .ident a => .ok (e.node "Identity" out [nm a] "")
  | .exp a => .ok (e.node "Exp" out [nm a] "")
  | .tanh a => .ok (e.node "Tanh" out [nm a] "")
  | .sigmoid a => .ok (e.node "Sigmoid" out [nm a] "")
  | .sqrt a => .ok (e.node "Sqrt" out [nm a] "")
  | .log a => .ok (e.node "Log" out [nm a] "")
  | .abs a => .ok (e.node "Abs" out [nm a] "")
  | .erf _ a => .ok (e.node "Erf" out [nm a] "")
  | .softplus a => .ok (e.node "Softplus" out [nm a] "")
  | .relu a =>
    -- The input times its own "is positive" mask.
    let (e1, zero) := e.scalar "float:0"
    let (e2, g) := e1.op "Greater" [nm a, zero] ""
    let (e3, m) := cast1 e2 g
    .ok (e3.node "Mul" out [nm a, m] "")
  | .sign a =>
    -- (x > 0) - (x < 0), each comparison as a float 0 or 1.
    let (e1, zero) := e.scalar "float:0"
    let (e2, g) := e1.op "Greater" [nm a, zero] ""
    let (e3, above) := cast1 e2 g
    let (e4, l) := e3.op "Less" [nm a, zero] ""
    let (e5, below) := cast1 e4 l
    .ok (e5.node "Sub" out [above, below] "")
  | .recip a =>
    let (e1, one) := e.scalar "float:1"
    .ok (e1.node "Div" out [one, nm a] "")
  | .ones s =>
    if anySym s then
      match symOnes c.p c.srcs e s with
      | .error x => .error x
      | .ok (e1, o) => .ok (e1.node "Identity" out [o] "")
    else .ok (e.line ("init " ++ out ++ " ones " ++ commas (dimWords s) ""))
  | .matmul _ a b => .ok (e.node "MatMul" out [nm a, nm b] "")
  | .bmatmul _ _ _ _ a b => .ok (e.node "MatMul" out [nm a, nm b] "")
  | .transpose a => .ok (e.node "Transpose" out [nm a] "perm=1,0")
  | .btranspose bs _ _ a =>
    -- A broadcast that was not written out is read at its own rank.
    let rank := bs.length + 2 - c.lazy.getD a 0
    let perm := List.range (rank - 2) ++ [rank - 1, rank - 2]
    .ok (e.node "Transpose" out [nm a] ("perm=" ++ commas (natWords perm []) ""))
  | .expand pre sa t a =>
    if c.lazy.getD k 0 > 0 then .ok e else emExpand c e out (nm a) pre sa t
  | .sumTo pre sa t a => .ok (emSumTo e out (nm a) pre sa t)
  | .konst id _ =>
    let desc := constDesc c id
    if desc.startsWith "recip:" && !isDigits (desc.drop 6) then
      -- 1 over a count with a symbolic size in it: the count, from the sizes at run time.
      let m := monoOfText c.p ((desc.drop 6).splitOn "*") (1, [])
      let (e1, start) := e.scalar ("float:" ++ toString m.1)
      match symCount c.p c.srcs e1 start m.2 with
      | .error x => .error x
      | .ok (e2, total) =>
        let (e3, one) := e2.scalar "float:1"
        .ok (e3.node "Div" out [one, total] "")
    else .ok (e.line ("init " ++ out ++ " f32 | " ++ desc))
  | .squeeze _ a | .unsqueeze _ a => emReshape e out (nm a) (c.shp a) (c.shp k)
  | .reshape s s' a => emReshape e out (nm a) s s'
  | .softmax sa t a => .ok (e.node "Softmax" out [nm a] ("axis=" ++ toString (firstDiff sa t 0)))
  | .logsoftmax sa t a => .ok (e.node "LogSoftmax" out [nm a] ("axis=" ++ toString (firstDiff sa t 0)))
  | .take _ _ tb a => .ok (emTake e out (nm a) tb)
  | .put _ n tb a => .ok (emPut e out (nm a) n tb)
  | .drop bs _ n b l _ a =>
    match sliceBounds b n l with
    | none => .error "refused: a slice whose ends are not numbers"
    | some (start, stop) =>
      let (e1, starts) := e.vector [start]
      let (e2, ends) := e1.vector [stop]
      let (e3, axes) := e2.vector [toString bs.length]
      .ok (e3.node "Slice" out [nm a, starts, ends, axes] "")
  | .pad bs _ _ b l post a =>
    if isSym b || isSym l then
      -- How many zeros is not a number: a tensor of them, of the sizes the graph has.
      match zerosAround c e (bs ++ b :: post) (b != 0) with
      | .error x => .error x
      | .ok (e1, before) =>
        match zerosAround c e1 (bs ++ l :: post) (l != 0) with
        | .error x => .error x
        | .ok (e2, after) =>
          .ok (e2.node "Concat" out (before ++ nm a :: after) ("axis=" ++ toString bs.length))
    else
      let zerosBefore := replicateStr bs.length "0" []
      let zerosAfter := replicateStr post.length "0" []
      let (e1, pads) :=
        e.vector (zerosBefore ++ toString b :: zerosAfter ++ zerosBefore ++ toString l :: zerosAfter)
      .ok (e1.node "Pad" out [nm a, pads] "")
  | .rmax sa t a =>
    let axes := reducedAxes sa t 0 []
    if axes.isEmpty then .ok (e.node "Identity" out [nm a] "")
    else .ok (e.node "ReduceMax" out [nm a] ("axes=" ++ commas (natWords axes []) "" ++ ";keepdims=1"))
  | .rmaxsel sa t a y =>
    -- Nothing exceeds a maximum, so "not below it" is "equal to it"; a tie shares the adjoint evenly.
    let axes := reducedAxes sa t 0 []
    let (e1, l) := e.op "Less" [nm a, nm y] ""
    let (e2, below) := cast1 e1 l
    let (e3, one) := e2.scalar "float:1"
    if axes.isEmpty then .ok (e3.node "Sub" out [one, below] "")
    else
      let (e4, equal) := e3.op "Sub" [one, below] ""
      let (e5, ax) := e4.vector (natWords axes [])
      let (e6, count) := e5.op "ReduceSum" [equal, ax] "keepdims=1"
      .ok (e6.node "Div" out [equal, count] "")
  | .scale kid a =>
    let desc := constDesc c kid
    if desc.startsWith "cast:" then .ok (e.node "Cast" out [nm a] ("to=" ++ desc.drop 5))
    else
      let (e1, k1) := e.scalar desc
      .ok (e1.node "Mul" out [nm a, k1] "")
  | .shift kid a =>
    let (e1, k1) := e.scalar (constDesc c kid)
    .ok (e1.node "Add" out [nm a, k1] "")

/-! ### The driver -/

/-- A program read, checked and differentiated. -/
structure Diff where
  p : Parsed
  N : Nat
  out : Nat
  st : St
  code : List Op
  /-- The shape of every value: the forward ones, the seed, the emitted ones. -/
  all : Array Shape
  /-- The sizes taken to be equal on the way (`unify`), in the order they were met. -/
  assumed : List (String × String) := []

def anyUnnamed : List String → Bool
  | [] => false
  | w :: ws => if w.startsWith "u" then true else anyUnnamed ws

/-- The shapes the caller declared must be the ones the program gives: a caller whose own shape for a value differs
is describing another graph. A size without a name (`u...`) is not compared. -/
def checkDeclared (p : Parsed) : List (List String) → Except String Parsed
  | [] => .ok p
  | [] :: r => checkDeclared p r
  | (name :: dims) :: r =>
    match lookupName p name with
    | none => checkDeclared p r
    | some j =>
      if anyUnnamed dims then checkDeclared p r
      else
        match parseShape p dims with
        | .error e => .error e
        | .ok (p1, s) =>
          if natListEq s (shpOf p1.shapes j) then checkDeclared p1 r
          else
            let msg := "refused: the shape given for " ++ name ++ " does not follow from the slice, which gives" ++
              dimsText (dimName p1) (shpOf p1.shapes j)
            if s.length = (shpOf p1.shapes j).length then
              match shapeClash s (shpOf p1.shapes j) with
              | some (x, y) => .error (clash p1 x y msg)
              | none => .error msg
            else .error msg

def analyzeOnce (lines : List String) (subst : List (String × String)) : Except String Diff :=
  match parseLines
      { names := #[], shapes := #[], nin := 0, ops := #[], index := emptyIndex nameBuckets (Array.mkEmpty nameBuckets),
        syms := #[], monos := #[], out := none, pfx := "grad_", consts := [], aliases := [], emit := none, wants := [], declared := [],
        ox := { tens := emptyTens nameBuckets (Array.mkEmpty nameBuckets), ints := [], nodes := [], fresh := "pvin_",
                count := 0, prelude := [] },
        subst := subst }
      lines with
  | .error e => .error e
  | .ok pRead =>
  -- An ONNX slice (`onnx` lines; or nothing at all but an output, which is then its own input) becomes the program
  -- first.
  match (if pRead.ox.nodes.isEmpty && pRead.names.size > 0 then .ok pRead else translateAll pRead) with
  | .error e => .error e
  | .ok p0 =>
  match checkDeclared p0 p0.declared with
  | .error e => .error e
  | .ok p =>
    let N := p.names.size
    let shp := shpOf p.shapes
    let ops := p.ops.toList
    match p.out with
    | none => .error "no output line"
    | some outName =>
      match lookupName p outName with
      | none => .error ("unknown output " ++ outName)
      | some out =>
        if p.names.any (fun n => n.startsWith p.pfx) then
          .error ("a tensor name starts with the prefix " ++ p.pfx)
        else if !(wfProgS symBase (fun n => p.monos.getD (n - symBase) (0, [])) (shiftOf p.syms) shp ops p.nin) then
          .error "refused: an operand's shape does not fit its node"
        else
          let st := backward shp p.nin ops out
          let code := st.code
          .ok { p := p, N := N, out := out, st := st, code := code,
                all := codeShapes (p.shapes.push (shp out)) code }

def hasLine : List String → String → Bool
  | [], _ => false
  | l :: ls, w => if l == w then true else hasLine ls w

/-- The factors `ws` with the size `v` read as `t` (and `v-1` as `t` less 1). -/
def replaceSize : List String → String → String → List String → Option (List String)
  | [], _, _, acc => some acc.reverse
  | w :: ws, v, t, acc =>
    let (u, plus, minus) := atomOf w
    if u == v then
      match shiftText t plus minus with
      | some t1 => replaceSize ws v t (t1 :: acc)
      | none => none
    else replaceSize ws v t (w :: acc)

/-- `subst` with `v` read as `t` from here on, in the right-hand sides it already has too. -/
def bindSize : List (String × String) → String → String → List (String × String) → Option (List (String × String))
  | [], v, t, acc => some ((v, t) :: acc.reverse)
  | (a, r) :: rest, v, t, acc =>
    match replaceSize (r.splitOn "*") v t [] with
    | some ws => bindSize rest v t ((a, "*".intercalate ws) :: acc)
    | none => none

/-- Whether size `v` is one of the factors, itself or plus or less a number. -/
def hasSize : List String → String → Bool
  | [], _ => false
  | w :: ws, v => if (atomOf w).1 == v then true else hasSize ws v

/-- `v` (one name, perhaps plus or less a number) made equal to `t`, when `t` does not mention it. -/
def solveOne (subst : List (String × String)) (v t : String) : Option (List (String × String)) :=
  let (u, plus, minus) := atomOf v
  if hasSize (t.splitOn "*") u then none
  else
    match shiftText t minus plus with
    | some t1 => bindSize subst u t1 []
    | none => none

def isSizeName (w : String) : Bool :=
  match w.toNat? with
  | some _ => false
  | none => (w.splitOn "*").length = 1

/--
Two sizes that must agree, made equal: one of them is a symbol the other does not mention, and is read as the other
from here on. A symbol gives way to a number, and of two symbols the second to the first. `N` against `2*N`, or one
product against another, has no such reading and stays refused.
-/
def solveSizes (subst : List (String × String)) (ta tb : String) : Option (List (String × String)) :=
  let first := if isSizeName tb then solveOne subst tb ta else none
  match first with
  | some s => some s
  | none => if isSizeName ta then solveOne subst ta tb else none

/--
Read, check and differentiate; where two sizes that must agree are not known to, and the program has a `unify` line,
take them to be equal and read it again. What was assumed comes back with the result, for the caller to accept or
not: the gradient is that of the program for the runs in which the assumptions hold. The proof is unchanged -- it is
about the program with one name for the two sizes.
-/
def analyzeLoop : Nat → List String → Bool → List (String × String) → List (String × String) → Except String Diff
  | 0, _, _, _, _ => .error "refused: too many sizes had to be taken as equal"
  | fuel + 1, lines, unify, subst, log =>
    match analyzeOnce lines subst with
    | .ok d => .ok { d with assumed := log.reverse }
    | .error e =>
      match e.splitOn "\t" with
      | ["unify", ta, tb, msg] =>
        if unify then
          match solveSizes subst ta tb with
          | some s2 => analyzeLoop fuel lines unify s2 ((ta, tb) :: log)
          | none => .error msg
        else .error msg
      | _ => .error e

def analyze (text : String) : Except String Diff :=
  let lines := text.splitOn "\n"
  analyzeLoop 256 lines (hasLine lines "unify") [] []

def assumeLines : List (String × String) → List String → List String
  | [], acc => acc.reverse
  | (a, b) :: r, acc => assumeLines r (("assume " ++ a ++ " " ++ b) :: acc)

/-- The answer in the format of `Text.lean`. -/
def render (d : Diff) : List String :=
  let p := d.p
  let N := d.N
  let nm := valName p N
  let all := shpOf d.all
  -- An added value can be read back from a later one (`aliases`), which a walk from the last value down meets
  -- too early: walk again with what the earlier walks found, as deep as such chains go.
  let rev := p.ops.toList.reverse
  let read := markAll (noMarks N (Array.mkEmpty N)) (readBy d.code)
  let need := hiddenNeed p rev (N - 1) (hiddenNeed p rev (N - 1) (hiddenNeed p rev (N - 1) read))
  let dn := dimName p
  ("seed " ++ nm N ++ dimsText dn (shpOf p.shapes d.out)) ::
    (shapeLines dn p.nin p.names.toList p.shapes.toList 0 ++ hiddenLines p all nm rev (N - 1) need [] ++
      codeLines p.consts dn all nm d.code (N + 1) ++ gradLines p N d.st.adj p.names.toList 0)

/-- Mark what the marked values of the emitted code read; `k` is the value the first instruction of the reversed
code defines. -/
def markCode : List Op → Nat → Array Bool → Array Bool
  | [], _, m => m
  | op :: r, k, m => if m.getD k false then markCode r (k - 1) (markAll m op.args) else markCode r (k - 1) m

/-- The needed added forward values, last first: those read back from another value, and the others. -/
def forwardItems (p : Parsed) (need : Array Bool) :
    List Op → Nat → List (Nat × Nat × Bool) → List (Nat × Op) → List (Nat × Nat × Bool) × List (Nat × Op)
  | [], _, al, it => (al.reverse, it)
  | op :: ops, n, al, it =>
    if isAdded (p.names.getD n "") && need.getD n false then
      match usableAlias p n with
      | some (o, neg) => forwardItems p need ops (n - 1) ((n, o, neg) :: al) it
      | none => forwardItems p need ops (n - 1) al ((n, op) :: it)
    else forwardItems p need ops (n - 1) al it

def codeItems (m : Array Bool) : List Op → Nat → List (Nat × Op) → List (Nat × Op)
  | [], _, acc => acc.reverse
  | op :: ops, k, acc => codeItems m ops (k + 1) (if m.getD k false then (k, op) :: acc else acc)

def isProduct : Op → Bool
  | .matmul _ _ _ => true
  | .bmatmul _ _ _ _ _ _ => true
  | _ => false

/-- The values read by something other than a matrix product. -/
def otherReaders : List (Nat × Op) → Array Bool → Array Bool
  | [], m => m
  | (_, op) :: r, m => otherReaders r (if isProduct op then m else markAll m op.args)

/-- The values a broadcast must be written out for: read by something that is neither a matrix product nor a swap
of the last two axes that only matrix products read. -/
def mustWrite (other : Array Bool) : List (Nat × Op) → Array Bool → Array Bool
  | [], m => m
  | (k, op) :: r, m =>
    if isProduct op then mustWrite other r m
    else
      match op with
      | .btranspose _ _ _ a => mustWrite other r (if other.getD k false then mark m a else m)
      | _ => mustWrite other r (markAll m op.args)

def zeros : Nat → Array Nat → Array Nat
  | 0, a => a
  | n + 1, a => zeros n (a.push 0)

/--
A broadcast over new leading axes that only matrix products read (the weight of a batched product, which the proof
has at the rank of the batch) is not written out: ONNX `MatMul` broadcasts those axes itself. `lead[k]` is the number
of axes, and `from[k]` one more than the value read in its place.
-/
def lazyOf (must : Array Bool) : List (Nat × Op) → Array Nat → Array Nat → Array Nat × Array Nat
  | [], lead, src => (lead, src)
  | (k, op) :: r, lead, src =>
    match op with
    | .expand pre sa t a =>
      if pre.length > 0 && natListEq sa t && !(must.getD k false) && k < lead.size then
        lazyOf must r (lead.set! k pre.length) (src.set! k (a + 1))
      else lazyOf must r lead src
    | _ => lazyOf must r lead src

def symSources (p : Parsed) : Shape → String → Nat → Nat → SymSrc → SymSrc
  | [], _, _, _, acc => acc
  | d :: ds, name, axis, rank, acc =>
    if isSym d then
      match monoOf p d with
      | (1, [s]) => symSources p ds name (axis + 1) rank ((s, name, axis, rank) :: acc)
      | _ => symSources p ds name (axis + 1) rank acc
    else symSources p ds name (axis + 1) rank acc

def allSources (p : Parsed) : List String → List Shape → SymSrc → SymSrc
  | name :: names, s :: shapes, acc =>
    if isAdded name then allSources p names shapes acc
    else allSources p names shapes (symSources p s name 0 s.length acc)
  | _, _, acc => acc.reverse

def emitAliases (c : EmCtx) : Em → List (Nat × Nat × Bool) → Except String Em
  | e, [] => .ok e
  | e, (n, o, neg) :: r =>
    if neg then emitAliases c (e.node "Neg" (c.nm n) [c.nm o] "") r
    else
      match emReshape e (c.nm n) (c.nm o) (c.shp o) (c.shp n) with
      | .error x => .error x
      | .ok e1 => emitAliases c e1 r

def emitItems (c : EmCtx) : Em → List (Nat × Op) → Except String Em
  | e, [] => .ok e
  | e, (k, op) :: r =>
    match emitOp c e k op with
    | .error x => .error x
    | .ok e1 => emitItems c e1 r

/-- The inputs the wanted names are; a name the program does not read gets no gradient. -/
def wantedIds (p : Parsed) : List String → List (String × Option Nat) → List (String × Option Nat)
  | [], acc => acc.reverse
  | w :: ws, acc =>
    match lookupName p w with
    | some j => wantedIds p ws ((w, if j < p.nin then some j else none) :: acc)
    | none => wantedIds p ws ((w, none) :: acc)

def adjValues (adj : Nat → Option Nat) : List (String × Option Nat) → List Nat → List Nat
  | [], acc => acc
  | (_, some j) :: js, acc =>
    match adj j with
    | some a => adjValues adj js (a :: acc)
    | none => adjValues adj js acc
  | (_, none) :: js, acc => adjValues adj js acc

def gradOut (nm : Nat → String) (adj : Nat → Option Nat) : List (String × Option Nat) → List String → List String
  | [], acc => acc.reverse
  | (w, some j) :: js, acc =>
    gradOut nm adj js (("grad " ++ w ++ " " ++ (match adj j with | some a => nm a | none => "-")) :: acc)
  | (w, none) :: js, acc => gradOut nm adj js (("grad " ++ w ++ " -") :: acc)

/-- The gradients the program `want`s, as ONNX nodes; `seed` names the tensor that holds the adjoint of the output. -/
def emitOnnx (d : Diff) (seed : String) : Except String (List String) :=
  let p := d.p
  let N := d.N
  match (Except.ok (wantedIds p p.wants []) : Except String (List (String × Option Nat))) with
  | .error x => .error x
  | .ok wanted =>
    let total := N + 1 + d.code.length
    let roots := adjValues d.st.adj wanted []
    let marks := markCode d.code.reverse (total - 1) (markAll (noMarks total (Array.mkEmpty total)) roots)
    let rev := p.ops.toList.reverse
    let need := hiddenNeed p rev (N - 1) (hiddenNeed p rev (N - 1) (hiddenNeed p rev (N - 1) marks))
    let (aliases, forward) := forwardItems p need rev (N - 1) [] []
    let items := forward ++ codeItems marks d.code (N + 1) []
    -- What a broadcast must be written out for: any reader but a matrix product, a wanted gradient, a read-back.
    let other := otherReaders items (noMarks total (Array.mkEmpty total))
    let aliasReads := aliases.foldl (fun acc a => a.2.1 :: acc) roots
    let must := mustWrite other items (markAll (noMarks total (Array.mkEmpty total)) aliasReads)
    let (lead, src) := lazyOf must items (zeros total (Array.mkEmpty total)) (zeros total (Array.mkEmpty total))
    let base := fun j => if j = N then seed else valName p N j
    let through := fun j => (let s := src.getD j 0; if s = 0 then j else s - 1)
    let nm := fun j => base (through (through j))
    let c : EmCtx :=
      { p := p, shp := shpOf d.all, nm := nm, srcs := allSources p p.names.toList p.shapes.toList [], lazy := lead }
    match emitAliases c { pfx := p.pfx, next := 0, out := [], vecs := [], shared := [] } aliases with
    | .error x => .error x
    | .ok e1 =>
      match emitItems c e1 items with
      | .error x => .error x
      | .ok e2 =>
        .ok (assumeLines d.assumed [] ++ p.ox.prelude.reverse ++ e2.out.reverse ++ gradOut nm d.st.adj wanted [])

/-- Read a forward program and print the instructions of its gradient: in the format of `Text.lean`, or, when the
program has an `emit` line, as ONNX nodes. -/
def differentiate (text : String) : Except String (List String) :=
  match analyze text with
  | .error e => .error e
  | .ok d =>
    match d.p.emit with
    | none => .ok (assumeLines d.assumed [] ++ render d)
    | some seed => emitOnnx d seed

/--
The library entry (`leanrt_call_string`): the gradient of the program in `text`, as the output lines joined by
newlines after a first line `ok`; or one line `error: REASON`.
-/
def differentiateText (text : String) : String :=
  match differentiate text with
  | .ok lines => "\n".intercalate ("ok" :: lines)
  | .error e => "error: " ++ e

end Nfcxx.Autograd
