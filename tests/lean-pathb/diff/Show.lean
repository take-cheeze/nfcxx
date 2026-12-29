/-!
Values turned into text, in every way a program does it: `IO.println`/`IO.print`/`IO.eprintln` of a value that is
not a String, `toString` and `s!"{x}"`. `run.sh` runs this file with Lean itself and through the nfcxx route
and compares what they print. The types are those whose values are the same machine word as a small `Nat` (Bool,
Unit, Char, an enumeration, `none`, a non-negative Int), and the containers that hold them.

`repr` is here too: the route lowers Lean's own `Std.Format` and its pretty printer, so the text, its escapes and the
places where a line is broken at width 120 (or at the width given to `Format.pretty`) are compared as well. `repr` of
a `Float` is not: the route refuses `UInt64.toFloat` at export.
-/

inductive Color where
  | red | green | blue
  deriving Repr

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

/-! Types for `repr`: structures inside structures, an inductive type with arguments, a recursive one. -/

structure Pt where
  x : Nat
  y : Int
  deriving Repr

structure Seg where
  a : Pt
  b : Pt
  name : String
  ok : Bool
  deriving Repr

structure Box where
  label : String
  pts : List Pt
  inner : Option Pt
  tag : Char
  deriving Repr

inductive Shape where
  | circle (r : Nat)
  | rect (w h : Nat)
  | named (name : String) (s : Shape)
  | none
  deriving Repr

inductive Tree where
  | leaf : Tree
  | node : Tree → Nat → Tree → Tree
  deriving Repr

@[noinline] def upTo (n : Nat) : List Nat := (List.range n).map (fun k => k * 1000 + 7)

@[noinline] def pts (n k : Nat) : List Pt := (List.range k).map (fun j => Pt.mk (n + j * 100003) ((j : Int) - 3))

@[noinline] def words (n : Nat) : List String := (List.range n).map (fun k => "word" ++ toString (k * k))

@[noinline] def tree : Nat → Tree
  | 0 => .leaf
  | n + 1 => .node (tree n) n (if n % 2 == 0 then .leaf else tree (n / 2))

/-- `repr` of scalars, strings with escapes, options, pairs and lists (the long ones are broken at width 120). -/
@[noinline] def reprBasics (n : Nat) (i : Int) : IO Unit := do
  IO.println (repr n)
  IO.println (repr (n ^ 30))
  IO.println (repr i)
  IO.println (repr (-i))
  IO.println (repr (-(n : Int) ^ 25))
  IO.println (repr (isSmall n))
  IO.println (repr (notSmall n))
  IO.println (repr ())
  IO.println (repr 'x')
  IO.println (repr '\n')
  IO.println (repr '\'')
  IO.println (repr 'é')
  IO.println (repr (Char.ofNat (n % 32)))
  IO.println (repr "plain")
  IO.println (repr "q\"uo\\te\n\ttab")
  IO.println (repr "日本 é \x01 \r end")
  IO.println (repr (half? n))
  IO.println (repr (halfNext? n))
  IO.println (repr (some (some i)))
  IO.println (repr [some (-i), none])
  IO.println (repr (n, isSmall n))
  IO.println (repr (n, "s", i))
  IO.println (repr (n, -(n : Int)))
  IO.println (repr [n, n + 1, n + 2])
  IO.println (repr ([] : List Nat))
  IO.println (repr [[n, n + 1], [], [n * 2]])
  IO.println (repr (upTo 40))
  IO.println (repr (words 30))
  IO.println (repr #[n, n + 1])
  IO.println (reprStr n ++ reprStr [i, -i])
  IO.println (s!"{repr n} and {repr (some "s")}")
  IO.println (reprPrec (-(n : Int)) 70)
  IO.println (reprArg (some n))

/-- `repr` of derived instances: an enumeration, nested structures, constructors with arguments, and widths. -/
@[noinline] def reprDerived (n : Nat) (i : Int) : IO Unit := do
  IO.println (repr (pick n))
  IO.println (repr [pick n, pick (n + 1)])
  IO.println (repr (Pt.mk n i))
  IO.println (repr (some (Pt.mk n i)))
  IO.println (repr (Seg.mk (Pt.mk n i) (Pt.mk (n + 1) (-i)) "se\"g" true))
  IO.println (repr [Seg.mk (Pt.mk n i) (Pt.mk (n + 1) (-i)) "a" true, Seg.mk (Pt.mk 0 0) (Pt.mk 1 1) "b" false])
  IO.println (repr (Box.mk "b\n" (pts n 2) (some (Pt.mk 1 (-1))) 'c'))
  IO.println (repr (Box.mk "long" (pts n 12) none '\t'))
  IO.println (repr [Box.mk "one" (pts n 5) none 'a', Box.mk "two" (pts n 6) (some (Pt.mk n 0)) 'b'])
  IO.println (repr (Shape.named "outer" (Shape.named "in" (Shape.rect n (n + 1)))))
  IO.println (repr [Shape.circle n, Shape.none, Shape.rect 1 2])
  IO.println (repr (some (Shape.circle n), (n, [some n, none]), "x"))
  IO.println (repr (tree (n % 7)))
  IO.println (repr ((pts n 3).map (fun p => (p.x, p.y))))
  IO.println ((repr (pts n 4)).pretty 40)
  IO.println (Std.Format.pretty (repr (words 12)) 30)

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
  -- repr
  reprBasics n i
  reprDerived n i
  IO.println (repr (n + 1, [pick n], "in main"))
