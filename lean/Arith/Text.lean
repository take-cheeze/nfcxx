import Arith.Poly
import Arith.Accum
import Arith.Affine
import Arith.Close
import Arith.Graph
import Arith.Loop
import Arith.Plan
import Arith.Reach
import Arith.Requant
import Arith.Rounded
import Arith.View
import Autograd

/-!
The text interface of the arithmetic, and the entry of the library that carries it together with the autograd.

A request is `arith OP ARG...` on the first line and its operands on the lines after it. An answer starts with `ok`, or
is one line `error: REASON`.

Polynomials (`Poly.lean`): one a line, terms separated by `,`, each a coefficient and the numbers of its dimensions
(`512 0 1 1,-3` is `512*x0*x1^2 - 3`); the empty line is 0. Two operands `a` and `b`.

    add, sub, mul     the polynomial
    divide            the polynomial, or `none`
    equal             `true`, `false` or `none`
    compare           `le`, `eq`, `ge` or `none`, for sizes of at least 1
    nonneg            (one operand) `true` or `none`, for sizes of at least 1

Accumulators (`Accum.lean`): a line `P N B` for each output channel, the sum of its positive weights, minus the sum of
its negative ones, and its bias; one line back for each. `W` is 1 when the 32-bit accumulator cannot wrap.

    range LO HI       `MIN MAX W`
    padded LO HI      `MIN MAX W A B`; A and B: whether a window inside reaches MIN and MAX
    dynamic TOP Z1 Z2 `MIN Z MAX Z W`; Z: a zero point that gives it
    depth W D         (no lines) the longest sum that cannot wrap with `|w| ≤ W` and `|d| ≤ D`

Rescaling (`Requant.lean`), `requant QMIN QMAX ZY`: a line `M K P Q LO HI` for each output channel: the runtime's
multiplier is the float `M / K` (from 2^-64 to 2^64), the exact one `P / Q`, and the accumulators are those from `LO` to
`HI`, 32-bit ones. One line back for each: 1 when no output is off by more than one, else 0, and then `A B` for each
interval of accumulators, ends included, whose output is not the ideal one. An accumulator can be in two intervals.
`product TOP`: the relative error `N D`, for `N / D`, of `fl (fl acc * fl s)` for accumulators within ±TOP.

A loop (`Loop.lean`), `trips LIMIT` with `-` for no trip count: a line for the condition before the loop, one for that
after a pass, and one `FIRST;NEXT` for each carried value. The answer is the number of passes, or `none`. Terms are
written operator first: a value is a number, `i` (the pass), `c0`, `c1`... (carried values), `+ A B`, `- A B` or an
unknown `?`, `?1`, `?2`...; a condition is `true`, `false`, `same`, `< A B`, `<= A B` or an unknown.

Memory (`Plan.lean`), `plan N`: a line `SIZE FIRST LAST DONOR...` for each of N tensors, which are numbered from 0 in
this order; donors are such numbers. The answer is the size of the arena and a line `NUMBER OFFSET` for each tensor.

Chains (`View.lean`), `fold MOST`: the shape of the input, then a line for each operator: `i`, `t PERM`, `r SHAPE`,
`e SHAPE` (Expand), `s AXIS START END STEP`. The sizes of a shape are polynomials separated by `;`. The answer is
`none`, or a line `identity`, `reshape`, `transpose PERM` or `irreducible` and the shape of the result.

Values computed the same way (`Graph.lean`), `graph C A`: C lines `OP CLASS...`, the operator and the classes of the
arguments of each class, which are numbered from 0; then A lines for the values of one graph and the rest for those of the
other. A value is `CLASS OP VALUE...`, or `CLASS = VALUE` for a copy; values are numbered from 0 in each graph. The
answer is `true` when every value is what its class says, else `false`.

Two layers (`Affine.lean`), `affine TOL` or `affine TOL LO HI`, for any input or one in a box. Four lines for each output
channel: the biases `B B'`; what comes after the first layer, `S T` for each `y * S + T`; the same for the second; and
`W W'` for each weight. A number here is `M E`, for `M / 2^E`. One line back for each channel: 1 when the outputs are
within TOL of each other, else 0.

How far apart two networks can be (`Reach.lean`). A fact is a line `M E`, the greatest difference, or `M E M E M E`, with
the range after it. `reach layer`, with a fact about the input and four lines for each output channel as above;
`reach max M E` and `reach min M E`, for `max x c` and `min x c`; `reach negate`; `reach add` and `reach join`, with one
fact or more; `reach gentle M E M E` for a function with outputs between two numbers that never makes a difference
greater (`Close.lean`). The answer is a fact, or `none`. `reach within M E` says whether a fact's difference is at most that.

Rounding alone (`Rounded.lean`), `rounded M E`: four lines for each output channel as for `affine`. The answer is `true`
when no constant of the second layer is further from that of the first than `M / 2^E` times what it is made of.

This file is not proved. It reads the operands, calls the proved functions and prints what they return.
-/

namespace Nfcxx.Arith

def words (s : String) : List String := (s.splitOn " ").filter (fun w => w != "")

def readDims : List String → Mono → Option Mono
  | [], acc => some acc.reverse
  | w :: ws, acc => match w.toNat? with
    | some n => readDims ws (n :: acc)
    | none => none

def readTerms : List String → Poly → Option Poly
  | [], acc => some (revOnto acc [])
  | t :: ts, acc =>
    match words t with
    | [] => none
    | c :: ds =>
      match c.toInt?, readDims ds [] with
      | some c, some m => readTerms ts ((m, c) :: acc)
      | _, _ => none

def readPoly (s : String) : Option Poly := if s = "" then some [] else readTerms (s.splitOn ",") []

def printDims : Mono → String → String
  | [], s => s
  | x :: m, s => printDims m (s ++ " " ++ toString x)

def printTerms : Poly → String → String
  | [], s => s
  | (m, c) :: p, s => printTerms p (printDims m ((if s = "" then s else s ++ ",") ++ toString c))

def answer (p : Poly) : String :=
  if canonical p then "ok\n" ++ printTerms p "" else "error: a coefficient is not a 64-bit number"

def polyOp (op : String) (a b : Poly) : String :=
  if op = "add" then answer (add a b)
  else if op = "sub" then answer (sub a b)
  else if op = "mul" then answer (mul a b)
  else if op = "divide" then
    match divide a b with
    | some q => answer q
    | none => "ok\nnone"
  else if op = "equal" then
    match equal a b with
    | some true => "ok\ntrue"
    | some false => "ok\nfalse"
    | none => "ok\nnone"
  else if op = "compare" then
    match compare a b with
    | .le => "ok\nle"
    | .eq => "ok\neq"
    | .ge => "ok\nge"
    | .unknown => "ok\nnone"
  else "error: unknown operation " ++ op

def readInts : List String → List Int → Option (List Int)
  | [], acc => some acc.reverse
  | w :: ws, acc => match w.toInt? with
    | some n => readInts ws (n :: acc)
    | none => none

def bit (b : Bool) : String := if b then " 1" else " 0"

def showRange (r : Int × Int) : String := toString r.1 ++ " " ++ toString r.2 ++ bit (fits r)

def accumLine (op : String) (args : List Int) (P N b : Int) : Option String :=
  match args with
  | [lo, hi] =>
    if op = "range" then some (showRange (accRange P N lo hi b))
    else if op = "padded" then
      some (showRange (paddedRange P N lo hi b) ++ bit (minAttained P N lo hi) ++ bit (maxAttained P N lo hi))
    else none
  | [top, zl, zh] =>
    if op = "dynamic" then
      match dynamicRange P N top zl zh b with
      | (l, h) => some (toString l.1 ++ " " ++ toString l.2 ++ " " ++ toString h.1 ++ " " ++ toString h.2 ++
          bit (fits (l.1, h.1)))
    else none
  | _ => none

def accumLines (op : String) (args : List Int) : List String → String → String
  | [], out => out
  | l :: ls, out =>
    match readInts (words l) [] with
    | some [P, N, b] =>
      if P < 0 ∨ N < 0 then "error: a sum of weights is negative: " ++ l
      else match accumLine op args P N b with
        | some s => accumLines op args ls (out ++ "\n" ++ s)
        | none => "error: unknown operation " ++ op
    | _ => "error: expected `P N B`: " ++ l

/-- The hypotheses of the theorems on the arguments. -/
def argsOk : List Int → Bool
  | [lo, hi] => decide (lo ≤ hi)
  | [top, zl, zh] => decide (0 ≤ top) && decide (zl ≤ zh)
  | _ => false

def accumOp (op : String) (args : List String) (lines : List String) : String :=
  match readInts args [] with
  | none => "error: expected integers after " ++ op
  | some as =>
    if op = "depth" then
      match as with
      | [w, d] => if 0 < w ∧ 0 < d then "ok\n" ++ toString (maxDepth w d) else "error: the bounds must be positive"
      | _ => "error: depth takes two bounds"
    else if argsOk as then accumLines op as lines "ok"
    else "error: bad bounds for " ++ op

/-! ### Rescaling -/

/-- The hypotheses of the theorems, and of the model of a float. -/
def scaleOk (c : Requant.Scale) (lo hi : Int) : Bool :=
  let most : Int := 4294967296 * 4294967296
  decide (0 < c.M) && decide (0 < c.K) && decide (0 < c.P) && decide (0 < c.Q) && decide (c.qmin < c.qmax) &&
    decide (c.K ≤ c.M * most) && decide (c.M ≤ c.K * most) &&
    decide (int32Min ≤ lo) && decide (lo ≤ hi) && decide (hi ≤ int32Max)

def showGaps : List (Int × Int) → String → String
  | [], out => out
  | g :: gs, out => showGaps gs (out ++ " " ++ toString g.1 ++ " " ++ toString g.2)

def requantLines (qmin qmax zy : Int) : List String → String → String
  | [], out => out
  | l :: ls, out =>
    match readInts (words l) [] with
    | some [m, k, p, q, lo, hi] =>
      let c : Requant.Scale := ⟨m, k, p, q, zy, qmin, qmax⟩
      if scaleOk c lo hi then
        match Requant.compare c lo hi with
        | (gaps, one) => requantLines qmin qmax zy ls (showGaps gaps (out ++ "\n" ++ (if one then "1" else "0")))
      else "error: bad bounds for a rescaling: " ++ l
    | _ => "error: expected `M K P Q LO HI`: " ++ l

def requantOp (args lines : List String) : String :=
  match readInts args [] with
  | some [qmin, qmax, zy] => requantLines qmin qmax zy lines "ok"
  | _ => "error: requant takes QMIN QMAX ZY"

def productOp : List String → String
  | [w] => match w.toNat? with
    | some top => match Requant.productError top with
      | (n, d) => "ok\n" ++ toString n ++ " " ++ toString d
    | none => "error: product takes a size"
  | _ => "error: product takes a size"

/-! ### Loops -/

def unknownNumber (w : String) : Nat := match (w.drop 1).copy.toNat? with
  | some k => k
  | none => 0

def readVal : Nat → List String → Option (Val × List String)
  | 0, _ => none
  | _, [] => none
  | n + 1, w :: ws =>
    if "?".isPrefixOf w then some (.unknown (unknownNumber w), ws)
    else if w = "i" then some (.iter, ws)
    else if w = "+" then readTwo n ws Val.add
    else if w = "-" then readTwo n ws Val.sub
    else if "c".isPrefixOf w then
      match (w.drop 1).copy.toNat? with
      | some j => some (.carried j, ws)
      | none => none
    else match w.toInt? with
      | some k => some (.num k, ws)
      | none => none
where
  readTwo (n : Nat) (ws : List String) (f : Val → Val → Val) : Option (Val × List String) :=
    match readVal n ws with
    | some (a, ws) => match readVal n ws with
      | some (b, ws) => some (f a b, ws)
      | none => none
    | none => none

def readOne (ws : List String) : Option Val := match readVal ws.length ws with
  | some (v, []) => some v
  | _ => none

def readBoth (ws : List String) (f : Val → Val → Cond) : Option Cond := match readVal ws.length ws with
  | some (a, ws) => match readOne ws with
    | some b => some (f a b)
    | none => none
  | none => none

def readCond (l : String) : Option Cond := match words l with
  | [] => none
  | w :: ws =>
    if w = "true" then some (.num true)
    else if w = "false" then some (.num false)
    else if w = "same" then some .same
    else if "?".isPrefixOf w then some (.unknown (unknownNumber w))
    else if w = "<" then readBoth ws Cond.less
    else if w = "<=" then readBoth ws Cond.lessEq
    else none

def readCarried : List String → List (Val × Val) → Option (List (Val × Val))
  | [], acc => some acc.reverse
  | l :: ls, acc => match l.splitOn ";" with
    | [a, b] => match readOne (words a), readOne (words b) with
      | some a, some b => readCarried ls ((a, b) :: acc)
      | _, _ => none
    | _ => none

def tripsOp (limit : String) (lines : List String) : String :=
  match lines with
  | s :: n :: cs =>
    match readCond s, readCond n, readCarried cs [] with
    | some s, some n, some cs =>
      let answer := fun (l : Option Int) => match trips { limit := l, start := s, next := n, carried := cs } with
        | some k => "ok\n" ++ toString k
        | none => "ok\nnone"
      if limit = "-" then answer none
      else match limit.toInt? with
        | some l => answer (some l)
        | none => "error: not a trip count: " ++ limit
    | _, _, _ => "error: not a loop"
  | _ => "error: a loop has two conditions"

/-! ### Memory -/

def readTensors : List String → Nat → List Tensor → Option (List Tensor)
  | [], _, acc => some acc.reverse
  | l :: ls, id, acc => match readInts (words l) [] with
    | some (size :: first :: last :: donors) =>
      readTensors ls (id + 1)
        ({ id := id, size := size, first := first, last := last, donors := donors.map (fun j => j.toNat) } :: acc)
    | _ => none

def showMembers (off : String) : List Tensor → String → String
  | [], s => s
  | t :: ts, s => showMembers off ts (s ++ "\n" ++ toString t.id ++ " " ++ off)

def showBlocks : List Block → String → String
  | [], s => s
  | b :: bs, s => showBlocks bs (showMembers (toString b.off) b.group.members s)

def planOp (lines : List String) : String := match readTensors lines 0 [] with
  | some ts =>
    let bs := plan ts
    showBlocks bs ("ok\n" ++ toString (arena bs 0))
  | none => "error: expected `SIZE FIRST LAST DONOR...`"

/-! ### Chains -/

def readShapeGo : List String → List Poly → Option (List Poly)
  | [], acc => some acc.reverse
  | w :: ws, acc => match readPoly w with
    | some p => readShapeGo ws (p :: acc)
    | none => none

def readShape (s : String) : Option (List Poly) := if s = "" then some [] else readShapeGo (s.splitOn ";") []

def readOp (l : String) : Option (View.Op Poly) :=
  let rest := (l.drop 2).copy
  if l = "i" then some .identity
  else if "t".isPrefixOf l then match readInts (words rest) [] with
    | some p => if p.all (fun j => decide (0 ≤ j)) then some (.transpose (p.map (fun j => j.toNat))) else none
    | none => none
  else if "r".isPrefixOf l then match readShape rest with
    | some ds => some (.reshape ds)
    | none => none
  else if "e".isPrefixOf l then match readShape rest with
    | some ds => some (.expand ds)
    | none => none
  else if "s".isPrefixOf l then match readInts (words rest) [] with
    | some [a, first, last, step] => if 0 ≤ a then some (.slice a.toNat first last step) else none
    | _ => none
  else none

def readOps : List String → List (View.Op Poly) → Option (List (View.Op Poly))
  | [], acc => some acc.reverse
  | l :: ls, acc => match readOp l with
    | some op => readOps ls (op :: acc)
    | none => none

def showShape : List Poly → String → String
  | [], s => s
  | [d], s => s ++ printTerms d ""
  | d :: ds, s => showShape ds (s ++ printTerms d "" ++ ";")

def showPerm : List Nat → String → String
  | [], s => s
  | j :: js, s => showPerm js (s ++ " " ++ toString j)

def foldOp (most : String) (lines : List String) : String := match most.toInt?, lines with
  | some most, shape :: ops => match readShape shape, readOps ops [] with
    | some shape, some ops => match View.fold most shape ops with
      | none => "ok\nnone"
      | some (out, r) =>
        if out.all canonical then
          let name := match r with
            | .identity => "identity"
            | .reshape => "reshape"
            | .transpose p => "transpose" ++ showPerm p ""
            | .irreducible => "irreducible"
          "ok\n" ++ name ++ "\n" ++ showShape out ""
        else "error: a coefficient is not a 64-bit number"
    | _, _ => "error: not a chain"
  | _, _ => "error: not a chain"

/-! ### Layers -/

def readPairs : List Int → List (Affine.Dyad × Affine.Dyad) → Option (List (Affine.Dyad × Affine.Dyad))
  | [], acc => some acc.reverse
  | m :: e :: m' :: e' :: rest, acc =>
    if 0 ≤ e ∧ 0 ≤ e' then readPairs rest ((⟨m, e.toNat⟩, ⟨m', e'.toNat⟩) :: acc) else none
  | _, _ => none

/-- `readInts (words s) []` in one pass, without a string for each word: a layer has a line of numbers for its weights.
`n` is more than the characters left, `d` whether the word has a digit yet, `k` its value so far. -/
def scanInts (s : String) : Nat → String.Pos.Raw → Bool → Bool → Nat → List Int → Option (List Int)
  | 0, _, _, _, _, _ => none
  | n + 1, p, minus, d, k, acc =>
    if s.atEnd p then
      if d then some ((if minus then -Int.ofNat k else Int.ofNat k) :: acc).reverse
      else if minus then none else some acc.reverse
    else
      let c := (s.get p).toNat
      let p := s.next p
      if c = 32 then
        if d then scanInts s n p false false 0 ((if minus then -Int.ofNat k else Int.ofNat k) :: acc)
        else if minus then none else scanInts s n p false false 0 acc
      else if 48 ≤ c ∧ c ≤ 57 then scanInts s n p minus true (10 * k + (c - 48)) acc
      else if c = 45 then if d then none else if minus then none else scanInts s n p true false 0 acc
      else none

def lineInts (l : String) : Option (List Int) := scanInts l (l.utf8ByteSize + 1) 0 false false 0 []

def readPairsLine (l : String) : Option (List (Affine.Dyad × Affine.Dyad)) := match lineInts l with
  | some ns => readPairs ns []
  | none => none

def nearChannels (tol : Affine.Dyad) (box : Option (Affine.Dyad × Affine.Dyad)) : List String → String → String
  | [], s => s
  | b :: p :: p' :: ws :: ls, s => match readPairsLine b, readPairsLine p, readPairsLine p', readPairsLine ws with
    | some [(b, b')], some p, some p', some ws =>
      nearChannels tol box ls
        (s ++ (if Affine.near tol box { weights := ws, bias := b, bias' := b', post := p, post' := p' } then "\n1" else "\n0"))
    | _, _, _, _ => "error: not a layer"
  | _, _ => "error: not a layer"

def affineOp (args lines : List String) : String := match readInts args [] with
  | some [m, e] => if 0 ≤ e then nearChannels ⟨m, e.toNat⟩ none lines "ok" else "error: bad tolerance"
  | some [m, e, a, b, c, d] =>
    if 0 ≤ e ∧ 0 ≤ b ∧ 0 ≤ d then nearChannels ⟨m, e.toNat⟩ (some (⟨a, b.toNat⟩, ⟨c, d.toNat⟩)) lines "ok"
    else "error: bad tolerance or box"
  | _ => "error: expected a tolerance and a box"

/-! ### The difference between networks -/

def showDyad (a : Affine.Dyad) : String := toString a.m ++ " " ++ toString a.e

def showFact : Option Affine.Fact → String
  | none => "ok\nnone"
  | some F => match F.box with
    | some (lo, hi) => "ok\n" ++ showDyad F.err ++ " " ++ showDyad lo ++ " " ++ showDyad hi
    | none => "ok\n" ++ showDyad F.err

def readFact (l : String) : Option Affine.Fact := match lineInts l with
  | some [m, e] => if 0 ≤ e then some ⟨none, ⟨m, e.toNat⟩⟩ else none
  | some [m, e, a, b, c, d] =>
    if 0 ≤ e ∧ 0 ≤ b ∧ 0 ≤ d then some ⟨some (⟨a, b.toNat⟩, ⟨c, d.toNat⟩), ⟨m, e.toNat⟩⟩ else none
  | _ => none

def readChannels : List String → List Affine.Pair → Option (List Affine.Pair)
  | [], acc => some acc.reverse
  | b :: p :: p' :: ws :: ls, acc => match readPairsLine b, readPairsLine p, readPairsLine p', readPairsLine ws with
    | some [(b, b')], some p, some p', some ws =>
      readChannels ls ({ weights := ws, bias := b, bias' := b', post := p, post' := p' } :: acc)
    | _, _, _, _ => none
  | _, _ => none

def reachAll (join : Bool) : List String → Affine.Fact → String
  | [], F => showFact (some F)
  | l :: ls, F => match readFact l with
    | some G => reachAll join ls (if join then Affine.join F G else Affine.add F G)
    | none => "error: not a fact"

def reachOne (op : String) (c : Affine.Dyad) (F : Affine.Fact) : String :=
  if op = "max" then showFact (Affine.floorAt c F)
  else if op = "min" then showFact (Affine.ceilAt c F)
  else if op = "within" then if Affine.atMost F.err c then "ok\ntrue" else "ok\nfalse"
  else "error: unknown operation"

def reachOp (args lines : List String) : String := match lines with
  | [] => "error: expected a fact"
  | l :: ls => match readFact l with
    | none => "error: not a fact"
    | some F => match args with
      | ["layer"] => match readChannels ls [] with
        | some ps => showFact (Affine.layer F ps)
        | none => "error: not a layer"
      | ["negate"] => showFact (some (Affine.negate F))
      | ["add"] => reachAll false ls F
      | ["join"] => reachAll true ls F
      | ["gentle", a, b, c, d] => match readInts [a, b, c, d] [] with
        | some [a, b, c, d] =>
          if 0 ≤ b ∧ 0 ≤ d then showFact (some (Affine.gentle ⟨a, b.toNat⟩ ⟨c, d.toNat⟩ F)) else "error: bad number"
        | _ => "error: bad number"
      | [op, m, e] => match m.toInt?, e.toNat? with
        | some m, some e => reachOne op ⟨m, e⟩ F
        | _, _ => "error: bad number"
      | _ => "error: unknown operation"

def roundedOp (args lines : List String) : String := match readInts args [], readChannels lines [] with
  | some [m, e], some ps =>
    if 0 ≤ e then if ps.all (Affine.rounded ⟨m, e.toNat⟩) then "ok\ntrue" else "ok\nfalse"
    else "error: bad number"
  | some [_, _], none => "error: not a layer"
  | _, _ => "error: expected a number"

/-! ### Graphs -/

def readNats : List String → List Nat → Option (List Nat)
  | [], acc => some acc.reverse
  | w :: ws, acc => match w.toNat? with
    | some n => readNats ws (n :: acc)
    | none => none

def readClass (l : String) : Option (Nat × List Nat) := match readNats (words l) [] with
  | some (op :: args) => some (op, args)
  | _ => none

def readStep (l : String) : Option (Graph.Step × Nat) := match words l with
  | [t, "=", a] => match t.toNat?, a.toNat? with
    | some t, some a => some (.copy a, t)
    | _, _ => none
  | ws => match readNats ws [] with
    | some (t :: op :: args) => some (.apply op args, t)
    | _ => none

/-- The first `n` lines are classes; the lines after them are returned too. -/
def readClasses : Nat → List String → Array (Nat × List Nat) → Option (Array (Nat × List Nat) × List String)
  | 0, ls, acc => some (acc, ls)
  | n + 1, l :: ls, acc => match readClass l with
    | some c => readClasses n ls (acc.push c)
    | none => none
  | _ + 1, [], _ => none

def readSteps : Nat → List String → List (Graph.Step × Nat) → Option (List (Graph.Step × Nat) × List String)
  | 0, ls, acc => some (acc.reverse, ls)
  | n + 1, l :: ls, acc => match readStep l with
    | some s => readSteps n ls (s :: acc)
    | none => none
  | _ + 1, [], _ => none

def graphWith (classes a : Nat) (lines : List String) : String := match readClasses classes lines #[] with
  | some (table, ls) => match readSteps a ls [] with
    | some (first, ls) => match readSteps ls.length ls [] with
      | some (second, _) => if Graph.checkBoth table first second then "ok\ntrue" else "ok\nfalse"
      | none => "error: not a graph"
    | none => "error: not a graph"
  | none => "error: not a graph"

def graphOp (args lines : List String) : String := match args with
  | [c, a] => match c.toNat?, a.toNat? with
    | some c, some a => graphWith c a lines
    | _, _ => "error: expected two numbers"
  | _ => "error: expected two numbers"

def run (request : String) : String :=
  match request.splitOn "\n" with
  | [] => "error: empty request"
  | head :: lines =>
    match words head with
    | _ :: op :: args =>
      if args.isEmpty then
        match lines with
        | [a] =>
          if op = "nonneg" then
            match readPoly a with
            | some p => if nonneg p then "ok\ntrue" else "ok\nnone"
            | none => "error: not a polynomial"
          else "error: " ++ op ++ " takes two operands"
        | [a, b] =>
          match readPoly a, readPoly b with
          | some p, some q => polyOp op p q
          | _, _ => "error: not a polynomial"
        | _ => "error: " ++ op ++ " takes two operands"
      else match args with
        | [a] =>
          if op = "trips" then tripsOp a lines
          else if op = "plan" then planOp (if a = "0" then [] else lines)
          else if op = "fold" then foldOp a lines
          else if op = "reach" then reachOp args lines
          else if op = "rounded" then roundedOp args lines
          else if op = "requant" then requantOp args lines
          else if op = "product" then productOp args
          else accumOp op args lines
        | _ => if op = "graph" then graphOp args lines
          else if op = "affine" then affineOp args lines
          else if op = "reach" then reachOp args lines
          else if op = "rounded" then roundedOp args lines
          else if op = "requant" then requantOp args lines
          else if op = "product" then productOp args
          else accumOp op args lines
    | _ => "error: no operation"

end Nfcxx.Arith

/-- The library entry (`leanrt_call_string`): a request of the arithmetic, or else a program to differentiate. -/
def Nfcxx.provedCall (text : String) : String :=
  if "arith ".isPrefixOf text then Nfcxx.Arith.run text else Nfcxx.Autograd.differentiateText text
