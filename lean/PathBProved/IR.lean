/-!
The dump the Lean front end writes (`lean/LeanPathB/Export.lean`, read by `tools/lean/lean_lower.cpp`), for the
fragment of the proved lowering: its syntax as data, the text it is written as, and what it means.

The meaning here is a definition, not a theorem about `lean_lower.cpp`: it says what the lowering, the code
generator and the runtime are trusted to implement. It is deliberately narrow. A slot holds a value or nothing;
reading a slot that holds nothing is stuck (`none`), as is running off the end of a list of operations, a switch with
no matching arm, `(unreachable)`, arithmetic on anything but numbers, a field a value does not have, and a call with
the wrong number of arguments. So a result `some v` is only ever given to a run that reads what was written, and
every arm of which ends in a `return`.

A value is a tree: a natural number of any size, a constructor with its fields, a closure, a string, an array (its
elements), or a negative `Int`. A constructor without fields is the number of its index, as the runtime has it. Nothing is said about
where a value lives. The dump has no reference counts: the lowering adds them, and the runtime updates a string or an
array in place when the count says nothing else holds it. Here a helper of the runtime is a function of the values it
is given, an array helper among them (`Array.push a x` is the array `a` with `x` after it, and `a` is still what it
was), so that such an update cannot be seen by another holder of the value is part of what the lowering and the
runtime are trusted for.

A join point is a label: `(goto L)` goes on with the operations after `(label L)`. `Op.jp` holds the operations
before the label and those after it, and the meaning gives a `goto` the latter as a function of the slots.

Two things are not modelled and are parameters of everything below, so the statements hold for every one of them:
`ext`, what a function outside the fragment returns, and `prim`, what a helper of the runtime (`extern`) computes.
-/

namespace PathBProved

/-- A value of the dump. -/
inductive Val where
  /-- A natural number; also a `Bool` (0 or 1) and a constructor without fields (its index). -/
  | nat (n : Nat)
  /-- A constructor with fields: its index and the fields. -/
  | ctor (tag : Nat) (fields : List Val)
  /-- A closure of function `f`, which takes `arity` arguments, over the first of them; `none` is an erased one. -/
  | clo (f arity : Nat) (caps : List (Option Val))
  /-- A string. -/
  | str (s : String)
  /-- An array: its elements, in order. Like a string it is a value and nothing else: no place, no count of
  holders. Only the helpers of the runtime make one or read one (`prim`). -/
  | arr (elems : List Val)
  /-- A negative `Int`: `-(n + 1)`. An `Int` that is not negative is the number (`nat`). Only the helpers of the
  runtime make one or read one (`prim`). -/
  | negSucc (n : Nat)

instance : Inhabited Val := ⟨.nat 0⟩

/-- What the runtime helpers compute (`(extern D "name" args)`): not modelled, a parameter of everything below. -/
abbrev Prim := String → List Val → Option Val

/-- The constructor index, as `(ctag D S)` gives it (`leanrt_ctag`). -/
def Val.tag : Val → Option Nat
  | .nat n => some n
  | .ctor t _ => some t
  | .clo .. => none
  | .str _ => none
  | .arr _ => none
  | .negSucc _ => none

/-- Field `i`, as `(proj D S I)` gives it. -/
def Val.field : Val → Nat → Option Val
  | .ctor _ fs, i => fs[i]?
  | _, _ => none

/-- The number a `switch` or an arithmetic operation reads. -/
def Val.asNat : Val → Option Nat
  | .nat n => some n
  | _ => none

/-- What applying a value to arguments gives (`leanrt_apply_own`), `call` being what a function of the module
returns. A closure that still needs more arguments than it is given is a closure over those it has and those it is
given; one that is given what it needs is called; one that is given more is called on what it needs (nothing, for
a closure of a function without parameters), and what it returns is applied to the rest. A value that is no
closure is stuck. `fuel` bounds the number of calls: a use gives one more than the number of arguments, which is
enough when every call but one takes an argument; past it the meaning is stuck. -/
def Val.apply (call : Nat → List (Option Val) → Option Val) : Nat → Val → List (Option Val) → Option Val
  | fuel + 1, .clo f arity caps, args =>
    if caps.length + args.length < arity then some (.clo f arity (caps ++ args))
    else
      match call f (caps ++ args.take (arity - caps.length)) with
      | some v =>
        if caps.length + args.length = arity then some v
        else Val.apply call fuel v (args.drop (arity - caps.length))
      | none => none
  | _, _, _ => none

/-- `(extern D "leanrt_beq_via" I A B)`: `a == b` through the `DecidableEq` instance in `I`. An instance that is a
closure is applied to the two; for any other the helper decides by itself (`prim`). -/
def Val.beqVia (call : Nat → List (Option Val) → Option Val) (prim : Prim) (inst a b : Val) : Option Val :=
  match inst with
  | .clo .. => Val.apply call 2 inst [some a, some b]
  | _ => prim "leanrt_beq_via" [inst, a, b]

/-- The two-operand operations of the dump: `(add D A B)` and the like. -/
inductive BinOp where
  | add | sub | mul | div | mod | eq | lt
  deriving Repr, DecidableEq, Inhabited

/-- What an operation computes on natural numbers: Lean's own `Nat` operations (truncated subtraction, `x / 0 = 0`,
`x % 0 = x`), with a comparison as 0 or 1. -/
def BinOp.evalNat : BinOp → Nat → Nat → Nat
  | .add, a, b => a + b
  | .sub, a, b => a - b
  | .mul, a, b => a * b
  | .div, a, b => a / b
  | .mod, a, b => a % b
  | .eq, a, b => if a = b then 1 else 0
  | .lt, a, b => if a < b then 1 else 0

/-- An operation on values: on two numbers only. -/
def BinOp.eval (op : BinOp) : Val → Val → Option Val
  | .nat a, .nat b => some (.nat (op.evalNat a b))
  | _, _ => none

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
  /-- `(call D F ARGS...)`: function `F` of the module on the slots `ARGS`; `none` is `-1`, an erased argument. -/
  | call (d f : Nat) (args : List (Option Nat))
  /-- `(pap D F ARITY)`: a closure of function `F` with nothing captured. -/
  | pap (d f arity : Nat)
  /-- `(pap D F ARITY CAPS...)`: a closure of function `F` over the slots `CAPS`. -/
  | papc (d f arity : Nat) (caps : List (Option Nat))
  /-- `(ctor D TAG ARGS...)` -/
  | ctor (d tag : Nat) (args : List Nat)
  /-- `(proj D S I)` -/
  | proj (d s i : Nat)
  /-- `(ctag D S)` -/
  | ctag (d s : Nat)
  /-- `(str D "BYTES")`: a string literal. -/
  | str (d : Nat) (s : String)
  /-- `(extern D "NAME" ARGS...)`: a helper of the runtime on the slots `ARGS`. -/
  | extern (d : Nat) (name : String) (args : List Nat)
  /-- `(apply D FN ARGS...)`: the value in slot `FN`, a closure, on the slots `ARGS`; `none` is `-1`. -/
  | apply (d fn : Nat) (args : List (Option Nat))
  /-- `(extern D "leanrt_beq_via" I A B)` -/
  | beqVia (d i a b : Nat)
  /-- `(const D 0 unit)`: the value of `Unit`. -/
  | unit (d : Nat)
  /-- `(switch D (body (case K OPS...)... (default OPS...)))` -/
  | switch (d : Nat) (arms : Arms) (dflt : Ops)
  /-- `(switch D (body (case K OPS...)... (default (unreachable))))` -/
  | switchX (d : Nat) (arms : Arms)
  /-- `switch` as it is written for an inductive type: `(case (const long K) OPS...)`, a line for each bracket. -/
  | switchC (d : Nat) (arms : Arms) (dflt : Ops)
  /-- `switchX`, written so. -/
  | switchCX (d : Nat) (arms : Arms)
  /-- `(return S)` -/
  | ret (s : Nat)
  /-- A join point: the operations `k`, then `(label L)` and the operations `body` that a `goto L` in `k` goes
  on with. -/
  | jp (lab : Nat) (k body : Ops)
  /-- `(copy P S)` for each pair, in order, then `(goto L)`. -/
  | jmp (lab : Nat) (copies : List (Nat × Nat))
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

/-- The bytes of a string literal as the dump writes them (`escapeStr` of `Export.lean`): printable ASCII as it is,
`"` and `\` after a `\`, every other byte as `\` and three octal digits. -/
def escapeStr (s : String) : String :=
  "".intercalate (s.toUTF8.toList.map fun b =>
    let c := b.toNat
    if c == '"'.toNat then "\\\""
    else if c == '\\'.toNat then "\\\\"
    else if 0x20 <= c && c < 0x7f then (Char.ofNat c).toString
    else
      let d := Nat.toDigits 8 c
      let pad := List.replicate (3 - d.length) '0'
      s!"\\{(pad ++ d).asString}")

/-- Argument slots, an erased one as `-1`. -/
def joinArgs (l : List (Option Nat)) : String :=
  " ".intercalate (l.map fun | some s => toString s | none => "-1")

mutual
def Ops.lines : Ops → List String
  | .nil => []
  | .cons (.const d n) k => s!"(const {d} {n})" :: k.lines
  | .cons (.bin op d a b) k => s!"({op.name} {d} {a} {b})" :: k.lines
  | .cons (.call d f args) k => s!"(call {d} {f} {joinArgs args})" :: k.lines
  | .cons (.pap d f arity) k => s!"(pap {d} {f} {arity})" :: k.lines
  | .cons (.papc d f arity caps) k => s!"(pap {d} {f} {arity} {joinArgs caps})" :: k.lines
  | .cons (.ctor d tag args) k => s!"(ctor {d} {tag} {joinNats args})" :: k.lines
  | .cons (.proj d s i) k => s!"(proj {d} {s} {i})" :: k.lines
  | .cons (.ctag d s) k => s!"(ctag {d} {s})" :: k.lines
  | .cons (.str d str) k => s!"(str {d} \"{escapeStr str}\")" :: k.lines
  | .cons (.extern d name args) k => s!"(extern {d} \"{name}\" {joinNats args})" :: k.lines
  | .cons (.apply d fn args) k => s!"(apply {d} {fn} {joinArgs args})" :: k.lines
  | .cons (.beqVia d i a b) k => s!"(extern {d} \"leanrt_beq_via\" {i} {a} {b})" :: k.lines
  | .cons (.unit d) k => s!"(const {d} 0 unit)" :: k.lines
  | .cons (.switch d arms dflt) k =>
    arms.lines s!"(switch {d} (body" ++ (") (default" :: dflt.lines) ++ (")))" :: k.lines)
  | .cons (.switchX d arms) k => arms.lines s!"(switch {d} (body" ++ (") (default (unreachable))))" :: k.lines)
  | .cons (.switchC d arms dflt) k =>
    s!"(switch {d} (body" :: (arms.linesC ++ ("(default" :: dflt.lines) ++ (")" :: "))" :: k.lines))
  | .cons (.switchCX d arms) k =>
    s!"(switch {d} (body" :: (arms.linesC ++ ("(default (unreachable))" :: "))" :: k.lines))
  | .cons (.ret s) k => s!"(return {s})" :: k.lines
  | .cons (.jp lab k body) rest => k.lines ++ (s!"(label {lab})" :: body.lines) ++ rest.lines
  | .cons (.jmp lab copies) rest =>
    copies.map (fun c => s!"(copy {c.1} {c.2})") ++ (s!"(goto {lab})" :: rest.lines)
/-- The arms, the first one after `head` on its line and each later one after the `)` that closes the one before. -/
def Arms.lines : Arms → String → List String
  | .nil, _ => []
  | .cons key body rest, head => s!"{head} (case {key}" :: (body.lines ++ rest.lines ")")
/-- The arms as they are written for an inductive type. -/
def Arms.linesC : Arms → List String
  | .nil => []
  | .cons key body rest => s!"(case (const long {key})" :: (body.lines ++ (")" :: rest.linesC))
end

/-- The `(fun ...)` form. -/
def Fun.text (f : Fun) : String :=
  let ps := joinNats (List.range f.nparams)
  let ub := if f.unboxed then " (unboxed)" else ""
  s!"(fun {f.name} (params {ps}) (locals {f.nlocals}){ub}\n{"\n".intercalate f.body.lines}"  ++ ")"

/-! ## Meaning -/

/-- The slots of a running function. -/
abbrev Regs := Nat → Option Val

def Regs.set (r : Regs) (d : Nat) (v : Option Val) : Regs := fun i => if i = d then v else r i

/-- The values of the slots `l`, if every one holds a value. -/
def Regs.read (r : Regs) : List Nat → Option (List Val)
  | [] => some []
  | a :: l => match r a, Regs.read r l with
    | some v, some vs => some (v :: vs)
    | _, _ => none

/-- The arguments in the slots `l`: every slot named must hold a value, an erased argument is `none`. -/
def Regs.readArgs (r : Regs) : List (Option Nat) → Option (List (Option Val))
  | [] => some []
  | none :: l => match Regs.readArgs r l with
    | some vs => some (none :: vs)
    | none => none
  | some a :: l => match r a, Regs.readArgs r l with
    | some v, some vs => some (some v :: vs)
    | _, _ => none

/-- The slots of a function entered with `args`: parameter `i` in slot `i` (nothing for an erased one), nothing
anywhere else. -/
def Regs.init (args : List (Option Val)) : Regs := fun i => (args[i]?).join

/-- The slots after `(copy P S)` for each pair, in order. -/
def Regs.copies : List (Nat × Nat) → Regs → Regs
  | [], r => r
  | c :: l, r => Regs.copies l (r.set c.1 (r c.2))

/-- What a `goto` goes on with, by label: the rest of the function from the label, as a function of the slots. -/
abbrev Labels := Nat → Option (Regs → Option Val)

def Labels.set (l : Labels) (lab : Nat) (g : Regs → Option Val) : Labels := fun i => if i = lab then some g else l i

mutual
/-- Run a list of operations to its `return`. -/
def Ops.exec (ext : Nat → List (Option Val) → Option Val) (prim : Prim) : Ops → Labels → Regs → Option Val
  | .nil, _, _ => none
  | .cons (.const d n) k, L, r => k.exec ext prim L (r.set d (some (.nat n)))
  | .cons (.bin op d a b) k, L, r =>
    match r a, r b with
    | some x, some y =>
      match op.eval x y with
      | some v => k.exec ext prim L (r.set d (some v))
      | none => none
    | _, _ => none
  | .cons (.call d f args) k, L, r =>
    match r.readArgs args with
    | some vs =>
      match ext f vs with
      | some v => k.exec ext prim L (r.set d (some v))
      | none => none
    | none => none
  | .cons (.pap d f arity) k, L, r => k.exec ext prim L (r.set d (some (.clo f arity [])))
  | .cons (.papc d f arity caps) k, L, r =>
    match r.readArgs caps with
    | some vs => k.exec ext prim L (r.set d (some (.clo f arity vs)))
    | none => none
  | .cons (.ctor d tag args) k, L, r =>
    match r.read args with
    | some vs => k.exec ext prim L (r.set d (some (.ctor tag vs)))
    | none => none
  | .cons (.proj d s i) k, L, r =>
    match r s with
    | some v =>
      match v.field i with
      | some fv => k.exec ext prim L (r.set d (some fv))
      | none => none
    | none => none
  | .cons (.str d str) k, L, r => k.exec ext prim L (r.set d (some (.str str)))
  | .cons (.extern d name args) k, L, r =>
    match r.read args with
    | some vs =>
      match prim name vs with
      | some v => k.exec ext prim L (r.set d (some v))
      | none => none
    | none => none
  | .cons (.ctag d s) k, L, r =>
    match r s with
    | some v =>
      match v.tag with
      | some t => k.exec ext prim L (r.set d (some (.nat t)))
      | none => none
    | none => none
  | .cons (.apply d fn args) k, L, r =>
    match r fn, r.readArgs args with
    | some fv, some vs =>
      match Val.apply ext (vs.length + 1) fv vs with
      | some v => k.exec ext prim L (r.set d (some v))
      | none => none
    | _, _ => none
  | .cons (.beqVia d i a b) k, L, r =>
    match r i, r a, r b with
    | some iv, some x, some y =>
      match Val.beqVia ext prim iv x y with
      | some v => k.exec ext prim L (r.set d (some v))
      | none => none
    | _, _, _ => none
  | .cons (.unit d) k, L, r => k.exec ext prim L (r.set d (some (.nat 0)))
  | .cons (.switch d arms dflt) _, L, r =>
    match r d with
    | some (.nat v) => arms.exec ext prim L v (dflt.exec ext prim L r) r
    | _ => none
  | .cons (.switchX d arms) _, L, r =>
    match r d with
    | some (.nat v) => arms.exec ext prim L v none r
    | _ => none
  | .cons (.switchC d arms dflt) _, L, r =>
    match r d with
    | some (.nat v) => arms.exec ext prim L v (dflt.exec ext prim L r) r
    | _ => none
  | .cons (.switchCX d arms) _, L, r =>
    match r d with
    | some (.nat v) => arms.exec ext prim L v none r
    | _ => none
  | .cons (.ret s) _, _, r => r s
  | .cons (.jp lab k body) _, L, r => k.exec ext prim (L.set lab (fun r' => body.exec ext prim L r')) r
  | .cons (.jmp lab copies) _, L, r =>
    match r.read (copies.map (·.2)), L lab with
    | some _, some g => g (Regs.copies copies r)
    | _, _ => none
/-- Run the arm for `v`, or give `other` when there is none. An arm does not fall into the next one or out of the
switch: one that does not return is stuck. -/
def Arms.exec (ext : Nat → List (Option Val) → Option Val) (prim : Prim) :
    Arms → Labels → Nat → Option Val → Regs → Option Val
  | .nil, _, _, other, _ => other
  | .cons key body rest, L, v, other, r => if v = key then body.exec ext prim L r else rest.exec ext prim L v other r
end

/-- Call a function: its body on fresh slots holding the arguments. -/
def Fun.run (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (f : Fun) (args : List (Option Val)) : Option Val :=
  if args.length = f.nparams then f.body.exec ext prim (fun _ => none) (Regs.init args) else none

/-- The functions of a module that are in the fragment, by their index in the dump. -/
abbrev Prog := Nat → Option Fun

/-- Function `i` of the module on `args`, with calls nested at most `fuel` deep. A function that is not in `p` is
`ext`. -/
def Prog.run (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (p : Prog) :
    Nat → Nat → List (Option Val) → Option Val
  | 0, _, _ => none
  | fuel + 1, i, args =>
    match p i with
    | some f => f.run (Prog.run ext prim p fuel) prim args
    | none => ext i args

end IR
end PathBProved
