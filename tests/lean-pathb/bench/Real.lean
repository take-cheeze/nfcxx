import LeanPathB
open LeanPathB

inductive Tree where
  | leaf : Tree
  | node : Tree → Nat → Tree → Tree

def Tree.insert : Tree → Nat → Tree
  | .leaf, v => .node .leaf v .leaf
  | .node l x r, v => if v < x then .node (l.insert v) x r else if x < v then .node l x (r.insert v) else .node l x r

def Tree.sum : Tree → Nat
  | .leaf => 0
  | .node l x r => l.sum + x + r.sum

def Tree.depth : Tree → Nat
  | .leaf => 0
  | .node l _ r => 1 + (if l.depth > r.depth then l.depth else r.depth)

def mkTree : Nat → Nat → Tree → Tree
  | 0, _, t => t
  | n+1, k, t => mkTree n ((k * 7919 + 13) % 100003) (t.insert ((k * 7919 + 13) % 100003))

def mkList : Nat → Nat → List Nat
  | 0, _ => []
  | n+1, acc => (acc % 1000) :: mkList n (acc + 7)

def pipeline (xs : List Nat) : Nat :=
  let ys := xs.map (fun x => x * 3)
  let zs := ys.filter (fun x => x % 2 == 0)
  zs.foldl (fun a b => a + b) 0

structure Stats where
  count : Nat
  total : Nat
  maxv : Nat

def step (a : Stats) (x : Nat) : Stats :=
  { a with count := a.count + 1, total := a.total + x, maxv := if x > a.maxv then x else a.maxv }

def runTree : Nat := (mkTree 200000 1 .leaf).sum + (mkTree 200000 1 .leaf).depth
def runList : Nat := pipeline (mkList 400000 1)
def runAcc : Nat :=
  let a := (mkList 400000 3).foldl step (⟨0, 0, 0⟩ : Stats)
  a.count + a.total + a.maxv

#eval LeanPathB.Export.exportLeanPathB #[`runTree] "tree.lcnf"
#eval LeanPathB.Export.exportLeanPathB #[`runList] "list.lcnf"
#eval LeanPathB.Export.exportLeanPathB #[`runAcc] "acc.lcnf"

def main (args : List String) : IO Unit :=
  match args with
  | ["tree"] => IO.println (toString runTree)
  | ["list"] => IO.println (toString runList)
  | ["acc"] => IO.println (toString runAcc)
  | _ => IO.println "usage"
