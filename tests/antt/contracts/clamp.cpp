// Two functions with contracts and the proofs that the IR of each keeps its contract (docs/notes/antt-contracts.md): the lowering
// carries the contracts into the IR, and scripts/antt-verify.rb checks the proofs named here against it.
//@ proof ClampProof.antt
//@ proof TwiceProof.antt
//@ from Prim.Native.Nat use ℕ, ◌≤◌
//@ fn clamp (lo hi x : ℕ) : ℕ
//@ requires { lo ≤ hi }
//@ ensures { lo ≤ result }
unsigned clamp(unsigned lo, unsigned hi, unsigned x) {
  return x < lo ? lo : x > hi ? hi : x;
}

// An ordinary comment between: the contract is still the next function's.
//@ from std.Path use ◌≡◌
//@ from Prim.Native.Nat use ◌*◌, ◌%◌, ◌^◌
//@ fn twice (n : ℕ) : ℕ
//@ ensures { result ≡ (2 * n) % 2 ^ 32 }

unsigned twice(unsigned n) { return n * 2; }
