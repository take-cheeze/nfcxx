import PathBProved.IR

/-!
The source of the proved lowering: Lean's compiled code (LCNF, after `Lean.Compiler.LCNF.compile`) for the
fragment, as data, and what it means.

It is LCNF and not Lean terms because that is what the exporter lowers: a function body is a tree of `let`s that ends
in a `return`, a `cases` or a jump to a join point. `LeanPathB/Proved.lean` reads a `Lean.Compiler.LCNF.Decl` into this form (and refuses
whatever does not fit).

Values are those of the dump (`PathBProved.Val`): a number, a constructor with its fields, a closure, a string. A `Bool` is 0
or 1, and so is a `Decidable`; a constructor without fields is its index. A variable is a number; a function's
parameters are 0, 1, ...
-/

namespace PathBProved
namespace Src

/-- The value of a `let`. -/
inductive LetVal where
  /-- A `Nat` literal, or a constructor without fields (`Nat.zero`, `Bool.true`, `Option.none`): its index. -/
  | lit (n : Nat)
  /-- Another variable: `instOfNatNat x`, `Decidable.decide _ x`, a bare variable. -/
  | alias (x : Nat)
  /-- `instHAdd _ instAddNat a b` and the like, `Nat.add a b` and the like, `Nat.decLt a b`,
  `instBEqOfDecidableEq _ instDecidableEqNat a b`, `instDecidableEqBool a b`. -/
  | bin (op : BinOp) (a b : Nat)
  /-- `Nat.succ a`. -/
  | succ (a : Nat)
  /-- A function of the module on all its arguments; `none` is an erased one. -/
  | call (f : Nat) (args : List (Option Nat))
  /-- An instance kept as a value (`instDecidableEqNat` with no arguments): a closure of function `f`. -/
  | closure (f arity : Nat)
  /-- A function of the module on the first of its arguments. -/
  | pap (f arity : Nat) (caps : List (Option Nat))
  /-- A constructor on all its fields. -/
  | ctor (tag : Nat) (args : List Nat)
  /-- Field `i` of `x`. -/
  | proj (i x : Nat)
  /-- A string literal. -/
  | str (s : String)
  /-- A helper of the runtime on values: `a ++ b` on strings and lists, `a = b` on strings, `a ≤ b` on numbers and
  the like. What it computes is the parameter `prim`. -/
  | extern (name : String) (args : List Nat)
  /-- A variable that is applied: the closure `f` on `args`; `none` is an erased argument. -/
  | apply (f : Nat) (args : List (Option Nat))
  /-- `instBEqOfDecidableEq _ inst a b` with `inst` a value: `a == b` through the instance. -/
  | beqVia (inst a b : Nat)
  /-- `Unit.unit`. -/
  | unit
  /-- `instDecidableNot a`: 1 when `a` is 0, else 0. -/
  | isZero (a : Nat)
  /-- `bne`: 1 minus the comparison `v` (0 or 1). `v` is not itself a `neg`. -/
  | neg (v : LetVal)
  /-- A function of the module on more arguments than it takes: the closure of it over the first `arity`, applied
  to the rest. -/
  | over (f arity : Nat) (caps rest : List (Option Nat))
  deriving Repr, Inhabited

/-- A function body. The arms of a `cases` on an inductive type are a chain of `alt`s that ends in `altEnd` or
`altDefault`; they have a meaning only under their `cases`. -/
inductive Code where
  | let_ (x : Nat) (v : LetVal) (k : Code)
  /-- `cases x` with the arms `Bool.false` and `Bool.true`. -/
  | casesBool (x : Nat) (f t : Code)
  /-- `cases x` with the arms `Nat.zero` and `Nat.succ p`. -/
  | casesNat (x : Nat) (z : Code) (p : Nat) (s : Code)
  /-- `cases x` on an inductive type. `tagged` when a constructor of the type has fields: the index is then read from
  the value; if none has, the value is the index. -/
  | cases (x : Nat) (tagged : Bool) (alts : Code)
  /-- The arm of the constructor with index `tag`, binding its fields to `ps`; `rest` are the later arms. -/
  | alt (tag : Nat) (ps : List Nat) (body : Code) (rest : Code)
  /-- No more arms, and no default. -/
  | altEnd
  /-- The default arm. -/
  | altDefault (k : Code)
  | ret (x : Nat)
  /-- A join point `j` with the parameters `ps` and the body `body`, in scope in `k`. -/
  | jp (j : Nat) (ps : List Nat) (body : Code) (k : Code)
  /-- A jump to the join point `j` with the arguments `args`. -/
  | jmp (j : Nat) (args : List Nat)
  deriving Repr, Inhabited

structure Fun where
  name : String
  nparams : Nat
  /-- The `(unboxed)` mark the exporter gives the function: a hint to the lowering, with no meaning here. -/
  unboxed : Bool
  body : Code
  deriving Repr, Inhabited

/-- The variables in scope. -/
abbrev Env := Nat → Option Val

def Env.set (e : Env) (x : Nat) (v : Option Val) : Env := fun i => if i = x then v else e i

def Env.read (e : Env) : List Nat → Option (List Val)
  | [] => some []
  | a :: l => match e a, Env.read e l with
    | some v, some vs => some (v :: vs)
    | _, _ => none

def Env.readArgs (e : Env) : List (Option Nat) → Option (List (Option Val))
  | [] => some []
  | none :: l => match Env.readArgs e l with
    | some vs => some (none :: vs)
    | none => none
  | some a :: l => match e a, Env.readArgs e l with
    | some v, some vs => some (some v :: vs)
    | _, _ => none

def Env.init (args : List (Option Val)) : Env := fun i => (args[i]?).join

/-- Bind `ps` to the fields `j`, `j + 1`, ... of `v`. -/
def Env.bindFields (e : Env) (v : Val) : List Nat → Nat → Option Env
  | [], _ => some e
  | p :: ps, j =>
    match v.field j with
    | some fv => Env.bindFields (e.set p (some fv)) v ps (j + 1)
    | none => none

def LetVal.isNeg : LetVal → Bool
  | .neg _ => true
  | _ => false

/-- The value bound by a `let`: `none` when it cannot be computed, `some none` when it binds nothing (an alias of a
variable that holds nothing). -/
def LetVal.eval (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (e : Env) : LetVal → Option (Option Val)
  | .lit n => some (some (.nat n))
  | .alias x => some (e x)
  | .bin op a b =>
    match e a, e b with
    | some x, some y =>
      match op.eval x y with
      | some v => some (some v)
      | none => none
    | _, _ => none
  | .succ a =>
    match e a with
    | some (.nat x) => some (some (.nat (x + 1)))
    | _ => none
  | .call f args =>
    match e.readArgs args with
    | some vs =>
      match ext f vs with
      | some v => some (some v)
      | none => none
    | none => none
  | .closure f arity => some (some (.clo f arity []))
  | .pap f arity caps =>
    match e.readArgs caps with
    | some vs => some (some (.clo f arity vs))
    | none => none
  | .ctor tag args =>
    match e.read args with
    | some vs => some (some (.ctor tag vs))
    | none => none
  | .proj i x =>
    match e x with
    | some v =>
      match v.field i with
      | some fv => some (some fv)
      | none => none
    | none => none
  | .str txt => some (some (.str txt))
  | .extern name args =>
    match e.read args with
    | some vs =>
      match prim name vs with
      | some v => some (some v)
      | none => none
    | none => none
  | .apply f args =>
    match e f, e.readArgs args with
    | some fv, some vs =>
      match Val.apply ext (vs.length + 1) fv vs with
      | some v => some (some v)
      | none => none
    | _, _ => none
  | .beqVia i a b =>
    match e i, e a, e b with
    | some iv, some x, some y =>
      match Val.beqVia ext prim iv x y with
      | some v => some (some v)
      | none => none
    | _, _, _ => none
  | .unit => some (some (.nat 0))
  | .isZero a =>
    match e a with
    | some x =>
      match BinOp.eq.eval x (.nat 0) with
      | some v => some (some v)
      | none => none
    | none => none
  | .neg v =>
    match LetVal.eval ext prim e v with
    | some (some iv) =>
      match BinOp.sub.eval (.nat 1) iv with
      | some w => some (some w)
      | none => none
    | _ => none
  | .over f arity caps rest =>
    match e.readArgs caps, e.readArgs rest with
    | some cvs, some rvs =>
      match Val.apply ext (rvs.length + 1) (.clo f arity cvs) rvs with
      | some v => some (some v)
      | none => none
    | _, _ => none

/-- Bind `ps` to `vs`, one after the other. -/
def Env.bindAll (e : Env) : List Nat → List Val → Env
  | p :: ps, v :: vs => Env.bindAll (e.set p (some v)) ps vs
  | _, _ => e

/-- The join points in scope: what each computes from its arguments. -/
abbrev Jps := Nat → Option (List Val → Option Val)

def Jps.set (js : Jps) (j : Nat) (f : List Val → Option Val) : Jps := fun i => if i = j then some f else js i

/-- What a body evaluates to. `scrut` is `none` for a body, and for the arms of a `cases` the index and the value
that is taken apart. -/
def Code.eval (ext : Nat → List (Option Val) → Option Val) (prim : Prim) :
    Code → Option (Nat × Val) → Jps → Env → Option Val
  | .let_ x v k, none, J, e =>
    match v.eval ext prim e with
    | some r => k.eval ext prim none J (e.set x r)
    | none => none
  | .let_ _ _ _, some _, _, _ => none
  | .casesBool x f t, none, J, e =>
    match e x with
    | some (.nat 0) => f.eval ext prim none J e
    | some (.nat 1) => t.eval ext prim none J e
    | _ => none
  | .casesBool _ _ _, some _, _, _ => none
  | .casesNat x z p s, none, J, e =>
    match e x with
    | some (.nat 0) => z.eval ext prim none J e
    | some (.nat (n + 1)) => s.eval ext prim none J (e.set p (some (.nat n)))
    | _ => none
  | .casesNat _ _ _ _, some _, _, _ => none
  | .cases x tagged alts, none, J, e =>
    match e x with
    | some v =>
      match (if tagged then v.tag else v.asNat) with
      | some t => alts.eval ext prim (some (t, v)) J e
      | none => none
    | none => none
  | .cases _ _ _, some _, _, _ => none
  | .alt tag ps body rest, some (t, v), J, e =>
    if t = tag then
      match e.bindFields v ps 0 with
      | some e' => body.eval ext prim none J e'
      | none => none
    else rest.eval ext prim (some (t, v)) J e
  | .alt _ _ _ _, none, _, _ => none
  | .altEnd, _, _, _ => none
  | .altDefault k, some _, J, e => k.eval ext prim none J e
  | .altDefault _, none, _, _ => none
  | .ret x, none, _, e => e x
  | .ret _, some _, _, _ => none
  | .jp j ps body k, none, J, e => k.eval ext prim none (J.set j (fun vs => body.eval ext prim none J (e.bindAll ps vs))) e
  | .jp _ _ _ _, some _, _, _ => none
  | .jmp j args, none, J, e =>
    match e.read args, J j with
    | some vs, some f => f vs
    | _, _ => none
  | .jmp _ _, some _, _, _ => none

def Fun.run (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (f : Fun) (args : List (Option Val)) : Option Val :=
  if args.length = f.nparams then f.body.eval ext prim none (fun _ => none) (Env.init args) else none

abbrev Prog := Nat → Option Fun

/-- Function `i` on `args`, with calls nested at most `fuel` deep; a function that is not in `p` is `ext`. -/
def Prog.run (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (p : Prog) :
    Nat → Nat → List (Option Val) → Option Val
  | 0, _, _ => none
  | fuel + 1, i, args =>
    match p i with
    | some f => f.run (Prog.run ext prim p fuel) prim args
    | none => ext i args

theorem Prog.run_succ (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (p : Prog) (fuel i : Nat)
    (args : List (Option Val)) :
    Prog.run ext prim p (fuel + 1) i args =
      match p i with
      | some f => f.run (Prog.run ext prim p fuel) prim args
      | none => ext i args := rfl

end Src
end PathBProved
