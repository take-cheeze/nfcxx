/-!
Values turned into text, in every way a program does it: `IO.println`/`IO.print`/`IO.eprintln` of a value that is
not a String, `toString` and `s!"{x}"`. `run.sh` runs this file with Lean itself and through the nfcxx route
and compares what they print. The types are those whose values are the same machine word as a small `Nat` (Bool,
Unit, Char, an enumeration, `none`, a non-negative Int), and the containers that hold them. `repr` is not here: the
route refuses `Std.Format` (loudly, at export), so there is nothing to compare.
-/

inductive Color where
  | red | green | blue

instance : ToString Color where
  toString
    | .red => "red"
    | .green => "green"
    | .blue => "blue"

@[noinline] def isSmall (a : Nat) : Bool := a < 1000

@[noinline] def pick (n : Nat) : Color := if n % 3 == 0 then .red else if n % 3 == 1 then .green else .blue

@[noinline] def half? (n : Nat) : Option Nat := if n % 2 == 0 then some (n / 2) else none

@[noinline] def notSmall (n : Nat) : Bool := isSmall (n + 1000)

@[noinline] def halfNext? (n : Nat) : Option Nat := half? (n + 1)

/-- Printing through an instance the function is handed. -/
@[noinline] def shout {α : Type} [ToString α] (x : α) : IO Unit := IO.println x

/-! The strings are built in functions of their own, and again in `main` itself: there `++` and `+` sit inside the
lambdas of a long `do` block, which the instance reaches as a captured value. -/

@[noinline] def shown (n : Nat) (i : Int) : String :=
  toString (isSmall n) ++ "|" ++ toString () ++ "|" ++ toString 'y' ++ "|" ++ toString (pick (n + 1)) ++ "|" ++ toString i

@[noinline] def shownOption (n : Nat) : String :=
  toString (half? n) ++ " " ++ toString (half? (n + 1))

@[noinline] def interpolated (n : Nat) (i : Int) : String :=
  s!"{isSmall n} {()} {'z'} {n} {i} {pick (n + 2)} {half? n} {half? (n + 1)}"

@[noinline] def interpolatedContainers (n : Nat) : String :=
  s!"{[isSmall n, isSmall (n + 1000)]} {(n, isSmall n)}"

def main (args : List String) : IO Unit := do
  let n := (args.head!).toNat!
  let i : Int := (n : Int) - 5
  -- IO.println of a value
  IO.println (isSmall n)
  IO.println (notSmall n)
  IO.println ()
  IO.println 'x'
  IO.println n
  IO.println i
  IO.println (-i)
  IO.println (pick n)
  IO.println (half? n)
  IO.println (halfNext? n)
  IO.println "a string"
  -- IO.print and IO.eprintln
  IO.print (isSmall n)
  IO.print '\n'
  IO.print n
  IO.print "\n"
  IO.eprintln (isSmall n)
  IO.eprintln n
  IO.eprintln "to stderr"
  -- toString and interpolation
  IO.println (shown n i)
  IO.println (shownOption n)
  IO.println (interpolated n i)
  IO.println (interpolatedContainers n)
  -- through an instance parameter
  shout (isSmall n)
  shout n
  shout "s"
  shout (pick n)
  -- `++` and `+` in the `do` block itself (in its lifted lambdas), early and late in it
  IO.println (toString (isSmall n) ++ "|" ++ toString () ++ "|" ++ toString 'y' ++ "|" ++ toString (pick (n + 1)) ++ "|" ++ toString i)
  IO.println (toString (half? n) ++ " " ++ toString (half? (n + 1)))
  IO.println (n + 7)
  IO.println (i + 3)
  let l := [n, n + 1].map (fun k => toString (k * 2) ++ "!")
  IO.println (l ++ ["end"])
  IO.println ("n" ++ toString (n + 1) ++ "/" ++ toString (i * 2 - 1))
  shout (toString (pick (n + 2)) ++ "?")
  IO.print (toString n ++ "\n")
  IO.eprintln ("err " ++ toString (n + i.toNat))
  IO.println (isSmall (n + 990))
  IO.println (toString 'q' ++ toString (half? (n + 3)) ++ toString (n % 7 + 1))
