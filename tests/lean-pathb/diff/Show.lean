/-!
Values turned into text, in every way a program does it: `IO.println`/`IO.print`/`IO.eprintln` of a value that is
not a String, `toString` and `s!"{x}"`. `run.sh` runs this file with Lean itself and through the nfcxx route
and compares what they print. The types are those whose values are the same machine word as a small `Nat` (Bool,
Unit, Char, an enumeration, `none`, a non-negative Int), and the containers that hold them.

`repr` is here too: the route lowers Lean's own `Std.Format` and its pretty printer, so the text, its escapes and the
places where a line is broken at width 120 (or at the width given to `Format.pretty`) are compared as well. So is the
text of a `Float` (`toString` and `repr`: Lean writes six digits after the point, `NaN`, `inf`), over the powers of two
down to the smallest subnormal and up to the overflow, signed zeros, ties in the last digit and scrambled values.

A function that is generic in its monad is run in `Id` (the caller builds `Id.instMonad` as a value for it), and
`floats`, `floatPowers` and `floatScrambled` are IO actions that call themselves: each line must be written once.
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

/-! `Float`: every value is made with operations that are exact in IEEE arithmetic, so the two sides hold the same
bits and only the text is compared. -/

structure Reading where
  name : String
  value : Float
  spread : Option Float
  deriving Repr

@[noinline] def scale2 (x : Float) : Nat → Bool → Float
  | 0, _ => x
  | k + 1, up => scale2 (if up then x * Float.ofNat 2 else x / Float.ofNat 2) k up

@[noinline] def showFloat (x : Float) : IO Unit := do
  IO.println (toString x)
  IO.println (repr x)
  IO.println (repr (some x))
  IO.println (repr [x, -x])
  IO.println s!"{x} {reprPrec x 1024} {reprArg (-x)} {repr (Reading.mk "r" x (some (-x)))}"

/-- `m * 2^k` and `m / 2^k` for every `k` below the count: past the overflow on one side, through the subnormals to
zero on the other. An IO action that calls itself. -/
@[noinline] def floatPowers (m : Nat) : Nat → IO Unit
  | 0 => pure ()
  | k + 1 => do
    showFloat (scale2 (Float.ofNat m) k true)
    showFloat (scale2 (Float.ofNat m) k false)
    floatPowers m k

/-- Scrambled 53-bit numbers at scrambled exponents, decimal fractions, and ties in the sixth digit (`j / 128` and
odd `j / 2000000` are halfway between two texts as often as not). -/
@[noinline] def floatScrambled (s : Nat) : Nat → IO Unit
  | 0 => pure ()
  | k + 1 => do
    let s := (s * 1103515245 + 12345) % 2147483648
    let t := (s * 1103515245 + 12345) % 2147483648
    let m := (s * 4194304 + t) % 9007199254740992
    showFloat (scale2 (Float.ofNat m) (t % 1100) (s / 4096 % 2 == 0))
    showFloat (Float.ofNat (m % 100000000) / Float.ofNat 1000000)
    showFloat (Float.ofNat (m % 1000) / Float.ofNat 128)
    showFloat (Float.ofNat (2 * (m % 100000) + 1) / Float.ofNat 2000000)
    floatScrambled t k

@[noinline] def floats (n : Nat) : IO Unit := do
  let z := Float.ofNat 0
  let one := Float.ofNat 1
  showFloat z
  showFloat (-z)
  showFloat (one / z)
  showFloat (-one / z)
  showFloat (z / z)
  showFloat (-(z / z))
  showFloat (Float.ofNat n / Float.ofNat 7)
  showFloat (2.5 : Float)
  showFloat (-1234.5e3 : Float)
  floatPowers 1 1100
  floatPowers 3 40
  floatPowers 12345678901 1100
  floatScrambled n 60
  IO.println (repr [Reading.mk "a" (Float.ofNat n / Float.ofNat 3) none, Reading.mk "b" (-one) (some z)])

/-! A function that is generic in its monad, run in `Id`: it reads the `Monad` dictionary it is handed (`bind`, `pure`,
`<$>`, `<*>`, `<*`, `*>`), and one caller takes `pure` out of the dictionary itself. `@[nospecialize]` keeps the
compiler from making a copy for `Id`, which would need no dictionary. -/

@[noinline, nospecialize] def genStep {m : Type → Type} [Monad m] (f : Nat → m Nat) (k : Nat) : m Nat := do
  let a ← f k
  let b ← (· * 3) <$> f (a + 1)
  let c ← (fun x y => x * 5 + y) <$> f b <*> f (b + 2)
  let d ← f c <* f 1
  let e ← f 2 *> f d
  pure (a + b + c + d + e)

@[noinline, nospecialize] def genLoop {m : Type → Type} [Monad m] (f : Nat → m Nat) : Nat → Nat → m Nat
  | 0, acc => pure acc
  | n + 1, acc => do
    let v ← genStep f n
    genLoop f n ((acc * 31 + v) % 1000003)

@[noinline] def inId (n : Nat) : Nat := Id.run (genLoop (fun x => (x * 2 + n : Nat)) 6 n)

@[noinline] def inIdPure (n : Nat) : Nat := Id.run (genLoop (fun x => pure (x * 7 + n % 5)) 5 1)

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
  -- a generic monadic function in `Id`
  IO.println (inId n)
  IO.println (inIdPure n)
  -- Float
  floats n
