// Contracts that the lowering carries into the IR (docs/notes/antt-contracts.md, "One lowering"): one function with a body, one
// that is only declared, so its contract has nothing to bind to.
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

//@ fn declared (n : ℕ)
//@ requires { n ≤ n }
void declared(unsigned n);
