/-!
The dump the Lean front end writes (`lean/LeanPathB/Export.lean`, read by `tools/lean/lean_lower.cpp`), for the
first-order `Nat`/`Bool` fragment: its syntax as data, the text it is written as, and what it means.

The meaning here is a definition, not a theorem about `lean_lower.cpp`: it says what the lowering, the code
generator and the runtime are trusted to implement. It is deliberately narrow. A slot holds a natural number of any
size, or nothing; reading a slot that holds nothing is stuck (`none`), as is running off the end of a list of
operations, a switch with no matching arm, `(unreachable)`, and a call with the wrong number of arguments. So a
result `some v` is only ever given to a run that reads what was written, and every arm of which ends in a `return`.

Functions outside the fragment are not modelled. A call to one is given its result by `ext`, a parameter of
everything below: the statements hold for every `ext`.
-/

namespace PathBProved

/-- The two-operand operations of the dump: `(add D A B)` and the like. -/
inductive BinOp where
  | add | sub | mul | div | mod | eq | lt
  deriving Repr, DecidableEq, Inhabited

/-- What an operation computes on natural numbers: Lean's own `Nat` operations (truncated subtraction, `x / 0 = 0`,
`x % 0 = x`), with a comparison as 0 or 1. -/
def BinOp.eval : BinOp → Nat → Nat → Nat
  | .add, a, b => a + b
  | .sub, a, b => a - b
  | .mul, a, b => a * b
  | .div, a, b => a / b
  | .mod, a, b => a % b
  | .eq, a, b => if a = b then 1 else 0
  | .lt, a, b => if a < b then 1 else 0

def BinOp.name : BinOp → String
  | .add => "add" | .sub => "sub" | .mul => "mul" | .div => "div" | .mod => "mod" | .eq => "eq" | .lt => "lt"

namespace IR

mutual
/-- One operation of a function body. -/
inductive Op where
  /-- `(const D N)` -/
  | const (d n : Nat)
  /-- `(OP D A B)` -/
  | bin (op : BinOp) (d a b : Nat)
  /-- `(call D F ARGS...)`: function `F` of the module on the slots `ARGS`. -/
  | call (d f : Nat) (args : List Nat)
  /-- `(pap D F ARITY)`: a closure of function `F` with nothing captured. No number: `D` holds nothing after it. -/
  | pap (d f arity : Nat)
  /-- `(switch D (body (case K OPS...)... (default OPS...)))` -/
  | switch (d : Nat) (arms : Arms) (dflt : Ops)
  /-- `(switch D (body (case K OPS...)... (default (unreachable))))` -/
  | switchX (d : Nat) (arms : Arms)
  /-- `(return S)` -/
  | ret (s : Nat)
/-- A list of operations. -/
inductive Ops where
  | nil
  | cons (o : Op) (k : Ops)
/-- The arms of a switch: the value, and the operations. -/
inductive Arms where
  | nil
  | cons (key : Nat) (body : Ops) (rest : Arms)
end

/-- `l` and then `k`. -/
def Ops.prepend : List Op → Ops → Ops
  | [], k => k
  | o :: l, k => .cons o (Ops.prepend l k)

/-- A function of the dump. -/
structure Fun where
  name : String
  nparams : Nat
  nlocals : Nat
  /-- The `(unboxed)` mark: a hint to the lowering, with no meaning here. -/
  unboxed : Bool
  body : Ops

/-! ## Text

Line for line what `Export.lean` writes for the same operations (`emitLet`, `emitConst`, `emitCases`, `emitFun`). -/

def joinNats (l : List Nat) : String := " ".intercalate (l.map toString)

mutual
def Ops.lines : Ops → List String
  | .nil => []
  | .cons (.const d n) k => s!"(const {d} {n})" :: k.lines
  | .cons (.bin op d a b) k => s!"({op.name} {d} {a} {b})" :: k.lines
  | .cons (.call d f args) k => s!"(call {d} {f} {joinNats args})" :: k.lines
  | .cons (.pap d f arity) k => s!"(pap {d} {f} {arity})" :: k.lines
  | .cons (.switch d arms dflt) k =>
    arms.lines s!"(switch {d} (body" ++ (") (default" :: dflt.lines) ++ (")))" :: k.lines)
  | .cons (.switchX d arms) k => arms.lines s!"(switch {d} (body" ++ (") (default (unreachable))))" :: k.lines)
  | .cons (.ret s) k => s!"(return {s})" :: k.lines
/-- The arms, the first one after `head` on its line and each later one after the `)` that closes the one before. -/
def Arms.lines : Arms → String → List String
  | .nil, _ => []
  | .cons key body rest, head => s!"{head} (case {key}" :: (body.lines ++ rest.lines ")")
end

/-- The `(fun ...)` form. -/
def Fun.text (f : Fun) : String :=
  let ps := joinNats (List.range f.nparams)
  let ub := if f.unboxed then " (unboxed)" else ""
  s!"(fun {f.name} (params {ps}) (locals {f.nlocals}){ub}\n{"\n".intercalate f.body.lines}"  ++ ")"

/-! ## Meaning -/

/-- The slots of a running function. -/
abbrev Regs := Nat → Option Nat

def Regs.set (r : Regs) (d : Nat) (v : Option Nat) : Regs := fun i => if i = d then v else r i

/-- The values of the slots `l`, if every one holds a number. -/
def Regs.read (r : Regs) : List Nat → Option (List Nat)
  | [] => some []
  | a :: l => match r a, Regs.read r l with
    | some v, some vs => some (v :: vs)
    | _, _ => none

/-- The slots of a function entered with `args`: parameter `i` in slot `i`, nothing anywhere else. -/
def Regs.init (args : List Nat) : Regs := fun i => args[i]?

mutual
/-- Run a list of operations to its `return`. -/
def Ops.exec (ext : Nat → List Nat → Option Nat) : Ops → Regs → Option Nat
  | .nil, _ => none
  | .cons (.const d n) k, r => k.exec ext (r.set d (some n))
  | .cons (.bin op d a b) k, r =>
    match r a, r b with
    | some x, some y => k.exec ext (r.set d (some (op.eval x y)))
    | _, _ => none
  | .cons (.call d f args) k, r =>
    match r.read args with
    | some vs =>
      match ext f vs with
      | some v => k.exec ext (r.set d (some v))
      | none => none
    | none => none
  | .cons (.pap d _ _) k, r => k.exec ext (r.set d none)
  | .cons (.switch d arms dflt) _, r =>
    match r d with
    | some v => arms.exec ext v (dflt.exec ext r) r
    | none => none
  | .cons (.switchX d arms) _, r =>
    match r d with
    | some v => arms.exec ext v none r
    | none => none
  | .cons (.ret s) _, r => r s
/-- Run the arm for `v`, or give `other` when there is none. An arm does not fall into the next one or out of the
switch: one that does not return is stuck. -/
def Arms.exec (ext : Nat → List Nat → Option Nat) : Arms → Nat → Option Nat → Regs → Option Nat
  | .nil, _, other, _ => other
  | .cons key body rest, v, other, r => if v = key then body.exec ext r else rest.exec ext v other r
end

/-- Call a function: its body on fresh slots holding the arguments. -/
def Fun.run (ext : Nat → List Nat → Option Nat) (f : Fun) (args : List Nat) : Option Nat :=
  if args.length = f.nparams then f.body.exec ext (Regs.init args) else none

/-- The functions of a module that are in the fragment, by their index in the dump. -/
abbrev Prog := Nat → Option Fun

/-- Function `i` of the module on `args`, with calls nested at most `fuel` deep. A function that is not in `p` is
`ext`. -/
def Prog.run (ext : Nat → List Nat → Option Nat) (p : Prog) : Nat → Nat → List Nat → Option Nat
  | 0, _, _ => none
  | fuel + 1, i, args =>
    match p i with
    | some f => f.run (Prog.run ext p fuel) args
    | none => ext i args

end IR
end PathBProved
