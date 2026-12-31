/-!
The Lean definitions the machine-code contracts of this directory are about.

This one file is read by two toolchains: the nfcxx Lean frontend (Lean 4.37.1, `scripts/lean-pathb-run.sh`, see
`../regen.sh`) compiles it to the assembly under `../asm/`, and the proofs of this directory (the same version, with Doppio) import it, so
that the contract names the very definition that was compiled. Keep it to what both versions read the same way.
-/

namespace ProvedCode

/-- Compiled to `leanf_K_ub` (`isSmall`), the unboxed entry: no call, no stack. -/
@[noinline] def isSmall (a : Nat) : Bool := a < 1000

/-- Compiled to an unboxed entry with a frame, an overflow test, two branches and a dead `abort` call. -/
@[noinline] def clampAdd (a b : Nat) : Nat := if a + b < 1000 then a + b else 1000

end ProvedCode

def main (args : List String) : IO Unit := do
  let a := (args.head!).toNat!
  IO.println (ProvedCode.clampAdd a 5)
  IO.println (ProvedCode.isSmall a)
