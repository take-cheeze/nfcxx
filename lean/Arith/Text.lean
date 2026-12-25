import Arith.Poly
import Arith.Accum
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
      else accumOp op args lines
    | _ => "error: no operation"

end Nfcxx.Arith

/-- The library entry (`leanrt_call_string`): a request of the arithmetic, or else a program to differentiate. -/
def Nfcxx.provedCall (text : String) : String :=
  if "arith ".isPrefixOf text then Nfcxx.Arith.run text else Nfcxx.Autograd.differentiateText text
