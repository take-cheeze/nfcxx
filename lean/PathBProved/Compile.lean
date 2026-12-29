import PathBProved.Src

/-!
The lowering of the fragment, as a plain function: `Src.Code` to the operations of the dump.

It allocates slots the way `Export.lean` does: a `let` takes the next free slot, an alias takes none, `Nat.succ a`
takes one for the constant 1 and then one for the result, and the `Nat.succ p` arm of a `cases` takes the slot of `p`
before its body and the slot of the constant 1 after it. The one difference is that a variable is looked up in the
bindings that are in scope, where the exporter keeps one table for the whole function: the two agree when every
binder of the function is a different variable, which LCNF guarantees and `LeanPathB/Proved.lean` checks.
-/

namespace PathBProved

open IR (Op Ops Arms)

/-- The slot of each variable in scope, innermost binding first. -/
abbrev Slots := List (Nat × Nat)

def Slots.find : Slots → Nat → Option Nat
  | [], _ => none
  | (y, s) :: m, x => if x = y then some s else Slots.find m x

def Slots.findAll (m : Slots) : List Nat → Option (List Nat)
  | [] => some []
  | a :: l => match m.find a, Slots.findAll m l with
    | some s, some ss => some (s :: ss)
    | _, _ => none

/-- A `let x := v` with `next` the first free slot: the operations, the bindings after it and the first free slot
after it. `none` when a variable is not bound. -/
def compileVal (m : Slots) (next x : Nat) : Src.Val → Option (List Op × Slots × Nat)
  | .lit n => some ([.const next n], (x, next) :: m, next + 1)
  | .boolLit b => some ([.const next b.toNat], (x, next) :: m, next + 1)
  | .alias y =>
    match m.find y with
    | some s => some ([], (x, s) :: m, next)
    | none => none
  | .bin op a b =>
    match m.find a, m.find b with
    | some sa, some sb => some ([.bin op next sa sb], (x, next) :: m, next + 1)
    | _, _ => none
  | .succ a =>
    match m.find a with
    | some sa => some ([.const next 1, .bin .add (next + 1) sa next], (x, next + 1) :: m, next + 2)
    | none => none
  | .call f args =>
    match m.findAll args with
    | some ss => some ([.call next f ss], (x, next) :: m, next + 1)
    | none => none
  | .closure f arity => some ([.pap next f arity], (x, next) :: m, next + 1)

/-- A body: its operations and the first free slot after it. -/
def compileCode : Src.Code → Slots → Nat → Option (Ops × Nat)
  | .let_ x v k, m, next =>
    match compileVal m next x v with
    | some (ops, m1, n1) =>
      match compileCode k m1 n1 with
      | some (kops, n2) => some (Ops.prepend ops kops, n2)
      | none => none
    | none => none
  | .casesBool x f t, m, next =>
    match m.find x with
    | some d =>
      match compileCode f m next with
      | some (fo, n1) =>
        match compileCode t m n1 with
        | some (to, n2) => some (.cons (.switchX d (.cons 0 fo (.cons 1 to .nil))) .nil, n2)
        | none => none
      | none => none
    | none => none
  | .casesNat x z p s, m, next =>
    match m.find x with
    | some d =>
      match compileCode z m next with
      | some (zo, n1) =>
        match compileCode s ((p, n1) :: m) (n1 + 1) with
        | some (so, n2) =>
          some (.cons (.switch d (.cons 0 zo .nil) (.cons (.const n2 1) (.cons (.bin .sub n1 d n2) so))) .nil, n2 + 1)
        | none => none
      | none => none
    | none => none
  | .ret x, m, next =>
    match m.find x with
    | some s => some (.cons (.ret s) .nil, next)
    | none => none

/-- Parameter `i` is variable `i` in slot `i`. -/
def paramSlots : Nat → Slots
  | 0 => []
  | n + 1 => (n, n) :: paramSlots n

/-- A function. It is marked `(unboxed)`, as the exporter marks every function it lowers with these operations only. -/
def compileFun (f : Src.Fun) : Option IR.Fun :=
  match compileCode f.body (paramSlots f.nparams) f.nparams with
  | some (ops, n) => some { name := f.name, nparams := f.nparams, nlocals := n, unboxed := true, body := ops }
  | none => none

/-- The functions of a module, by index. -/
def Src.Prog.ofList : List (Nat × Src.Fun) → Src.Prog
  | [], _ => none
  | (j, f) :: l, i => if i = j then some f else Src.Prog.ofList l i

/-- The lowered module. -/
def compileProg (l : List (Nat × Src.Fun)) : IR.Prog := fun i =>
  match Src.Prog.ofList l i with
  | some f => compileFun f
  | none => none

end PathBProved
