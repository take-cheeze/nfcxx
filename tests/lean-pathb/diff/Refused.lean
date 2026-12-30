/-!
Programs the nfcxx route refuses at export. `run.sh` checks that each entry is refused with the reason named there,
and that Lean itself runs it: a refusal must not turn into a program that builds and then stops, or answers wrong.

`twice` is generic in its monad and reads the `Monad` dictionary it is handed. In `Except` and `Option` the route
lowers binds directly and keeps no dictionary value, and no function of the dump builds one (there is one for `Id`
and for `StateT`/`StateM`), so the call has nothing to pass. (`@[nospecialize]` keeps the compiler from making a copy
of `twice` for each monad, which the route lowers like any other function.)
-/

@[noinline, nospecialize] def twice {m : Type → Type} [Monad m] (f : Nat → m Nat) (x : Nat) : m Nat := do
  let y ← f x
  let z ← f y
  pure (y + z)

@[noinline] def inExcept (n : Nat) : Except String Nat :=
  twice (fun x => if x > 100 then throw "big" else pure (x * 2 + 1)) n

@[noinline] def inOption (n : Nat) : Option Nat :=
  twice (fun x => if x > 100 then none else some (x * 2 + 1)) n

def mainExcept (args : List String) : IO Unit := do
  match inExcept (args.head!).toNat! with
  | .ok v => IO.println v
  | .error e => IO.println e

def mainOption (args : List String) : IO Unit := do
  match inOption (args.head!).toNat! with
  | some v => IO.println v
  | none => IO.println "none"

def main (args : List String) : IO Unit := do
  mainExcept args
  mainOption args
