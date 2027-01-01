import PathBProved.Src

/-!
The lowering of the fragment, as a plain function: `Src.Code` to the operations of the dump.

It allocates slots the way `Export.lean` does: a `let` takes the next free slot, an alias takes none, `Nat.succ a`
takes one for the constant 1 and then one for the result, the `Nat.succ p` arm of a `cases` takes the slot of `p`
before its body and the slot of the constant 1 after it, an arm of a `cases` on an inductive type takes the slots of
its fields before its body, and the slot of the constructor index comes after all the arms; a join point takes the
slots of its parameters, then come the code it is in scope of, its label and its body. The one difference is
that a variable is looked up in the bindings that are in scope, where the exporter keeps one table for the whole
function: the two agree when every binder of the function is a different variable, which LCNF guarantees and
`LeanPathB/Proved.lean` checks.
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

def Slots.findArgs (m : Slots) : List (Option Nat) → Option (List (Option Nat))
  | [] => some []
  | none :: l => match Slots.findArgs m l with
    | some ss => some (none :: ss)
    | none => none
  | some a :: l => match m.find a, Slots.findArgs m l with
    | some s, some ss => some (some s :: ss)
    | _, _ => none

/-- A `let x := v` with `next` the first free slot: the operations, the bindings after it and the first free slot
after it. `none` when a variable is not bound. -/
def compileVal (m : Slots) (next x : Nat) : Src.LetVal → Option (List Op × Slots × Nat)
  | .lit n => some ([.const next n], (x, next) :: m, next + 1)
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
    match m.findArgs args with
    | some ss => some ([.call next f ss], (x, next) :: m, next + 1)
    | none => none
  | .closure f arity => some ([.pap next f arity], (x, next) :: m, next + 1)
  | .pap f arity caps =>
    match m.findArgs caps with
    | some ss => some ([.papc next f arity ss], (x, next) :: m, next + 1)
    | none => none
  | .ctor tag args =>
    match m.findAll args with
    | some ss => some ([.ctor next tag ss], (x, next) :: m, next + 1)
    | none => none
  | .proj i y =>
    match m.find y with
    | some s => some ([.proj next s i], (x, next) :: m, next + 1)
    | none => none
  | .str str => some ([.str next str], (x, next) :: m, next + 1)
  | .extern name args =>
    match m.findAll args with
    | some ss => some ([.extern next name ss], (x, next) :: m, next + 1)
    | none => none
  | .apply f args =>
    match m.find f, m.findArgs args with
    | some sf, some ss => some ([.apply next sf ss], (x, next) :: m, next + 1)
    | _, _ => none
  | .beqVia i a b =>
    match m.find i, m.find a, m.find b with
    | some si, some sa, some sb => some ([.beqVia next si sa sb], (x, next) :: m, next + 1)
    | _, _, _ => none
  | .unit => some ([.unit next], (x, next) :: m, next + 1)
  | .isZero a =>
    match m.find a with
    | some sa => some ([.const next 0, .bin .eq (next + 1) sa next], (x, next + 1) :: m, next + 2)
    | none => none
  | .neg v =>
    if v.isNeg then none
    else
      match compileVal m next x v with
      | some (ops, (y, s) :: _, n1) =>
        -- The comparison is one operation into the next free slot; then the constant 1 and the difference.
        if y = x ∧ s = next ∧ n1 = next + 1 then
          some (ops ++ [.const (next + 1) 1, .bin .sub (next + 2) (next + 1) next], (x, next + 2) :: m, next + 3)
        else none
      | _ => none
  | .over f arity caps rest =>
    match m.findArgs caps, m.findArgs rest with
    | some cs, some rs => some ([.papc (next + 1) f arity cs, .apply next (next + 1) rs], (x, next) :: m, next + 2)
    | _, _ => none

/-- The fields `j`, `j + 1`, ... of the value in slot `d`, into fresh slots bound to `ps`. -/
def bindFields (d : Nat) : List Nat → Nat → Slots → Nat → List Op × Slots × Nat
  | [], _, m, next => ([], m, next)
  | p :: ps, j, m, next =>
    match bindFields d ps (j + 1) ((p, next) :: m) (next + 1) with
    | (ops, m', n') => (.proj next d j :: ops, m', n')

/-- The parameters of a join point into fresh slots: the bindings and the slots. -/
def bindParams : List Nat → Slots → Nat → Slots × List Nat
  | [], m, _ => (m, [])
  | p :: ps, m, next =>
    match bindParams ps ((p, next) :: m) (next + 1) with
    | (m', sl) => (m', next :: sl)

/-- The join points in scope, innermost first: the slots of the parameters of each. -/
abbrev JSlots := List (Nat × List Nat)

def JSlots.find : JSlots → Nat → Option (List Nat)
  | [], _ => none
  | (j, ps) :: l, x => if x = j then some ps else JSlots.find l x

def notIn : Nat → List Nat → Bool
  | _, [] => true
  | x, a :: l => x != a && notIn x l

/-- Whether copying the slots `ss` into the slots `ps` one after the other is copying them all at once: no slot
that is written is read later or written twice, and none is copied to itself (the exporter writes no copy then). -/
def okCopies : List Nat → List Nat → Bool
  | [], [] => true
  | p :: ps, s :: ss => p != s && notIn p ps && notIn p ss && okCopies ps ss
  | _, _ => false

/-- What `compileCode` gives: the operations of a body, or the arms and the default of a `cases`. -/
inductive Out where
  | code (ops : Ops)
  | alts (arms : Arms) (dflt : Option Ops)

/-- A body (`scrut` is `none`), or the arms of a `cases` on the value in slot `d` (`scrut` is `some d`): what it
lowers to and the first free slot after it. -/
def compileCode : Src.Code → Option Nat → JSlots → Slots → Nat → Option (Out × Nat)
  | .let_ x v k, none, jm, m, next =>
    match compileVal m next x v with
    | some (ops, m1, n1) =>
      match compileCode k none jm m1 n1 with
      | some (.code kops, n2) => some (.code (Ops.prepend ops kops), n2)
      | _ => none
    | none => none
  | .let_ _ _ _, some _, _, _, _ => none
  | .casesBool x f t, none, jm, m, next =>
    match m.find x with
    | some d =>
      match compileCode f none jm m next with
      | some (.code fo, n1) =>
        match compileCode t none jm m n1 with
        | some (.code to, n2) => some (.code (.cons (.switchX d (.cons 0 fo (.cons 1 to .nil))) .nil), n2)
        | _ => none
      | _ => none
    | none => none
  | .casesBool _ _ _, some _, _, _, _ => none
  | .casesNat x z p s, none, jm, m, next =>
    match m.find x with
    | some d =>
      match compileCode z none jm m next with
      | some (.code zo, n1) =>
        match compileCode s none jm ((p, n1) :: m) (n1 + 1) with
        | some (.code so, n2) =>
          some (.code (.cons (.switch d (.cons 0 zo .nil) (.cons (.const n2 1) (.cons (.bin .sub n1 d n2) so))) .nil),
            n2 + 1)
        | _ => none
      | _ => none
    | none => none
  | .casesNat _ _ _ _, some _, _, _, _ => none
  | .cases x tagged alts, none, jm, m, next =>
    match m.find x with
    | some d =>
      match compileCode alts (some d) jm m next with
      | some (.alts arms none, n) =>
        if tagged then some (.code (.cons (.ctag n d) (.cons (.switchCX n arms) .nil)), n + 1)
        else some (.code (.cons (.switchCX d arms) .nil), n)
      | some (.alts arms (some dops), n) =>
        if tagged then some (.code (.cons (.ctag n d) (.cons (.switchC n arms dops) .nil)), n + 1)
        else some (.code (.cons (.switchC d arms dops) .nil), n)
      | _ => none
    | none => none
  | .cases _ _ _, some _, _, _, _ => none
  | .alt tag ps body rest, some d, jm, m, next =>
    match bindFields d ps 0 m next with
    | (pops, m1, n1) =>
      match compileCode body none jm m1 n1 with
      | some (.code bops, n2) =>
        match compileCode rest (some d) jm m n2 with
        | some (.alts arms dflt, n3) => some (.alts (.cons tag (Ops.prepend pops bops) arms) dflt, n3)
        | _ => none
      | _ => none
  | .alt _ _ _ _, none, _, _, _ => none
  | .altEnd, some _, _, _, next => some (.alts .nil none, next)
  | .altEnd, none, _, _, _ => none
  | .altDefault k, some _, jm, m, next =>
    match compileCode k none jm m next with
    | some (.code ops, n) => some (.alts .nil (some ops), n)
    | _ => none
  | .altDefault _, none, _, _, _ => none
  | .ret x, none, _, m, next =>
    match m.find x with
    | some s => some (.code (.cons (.ret s) .nil), next)
    | none => none
  | .ret _, some _, _, _, _ => none
  | .jp j ps body k, none, jm, m, next =>
    match bindParams ps m next with
    | (m1, sl) =>
      match compileCode k none ((j, sl) :: jm) m (next + ps.length) with
      | some (.code kops, n1) =>
        match compileCode body none jm m1 n1 with
        | some (.code bops, n2) => some (.code (.cons (.jp j kops bops) .nil), n2)
        | _ => none
      | _ => none
  | .jp _ _ _ _, some _, _, _, _ => none
  | .jmp j args, none, jm, m, next =>
    match jm.find j, m.findAll args with
    | some ps, some ss => if okCopies ps ss then some (.code (.cons (.jmp j (ps.zip ss)) .nil), next) else none
    | _, _ => none
  | .jmp _ _, some _, _, _, _ => none

/-- Parameter `i` is variable `i` in slot `i`. -/
def paramSlots : Nat → Slots
  | 0 => []
  | n + 1 => (n, n) :: paramSlots n

def compileFun (f : Src.Fun) : Option IR.Fun :=
  match compileCode f.body none [] (paramSlots f.nparams) f.nparams with
  | some (.code ops, n) =>
    some { name := f.name, nparams := f.nparams, nlocals := n, unboxed := f.unboxed, body := ops }
  | _ => none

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
