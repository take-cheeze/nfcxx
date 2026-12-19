// A loop (docs/notes/antt-contracts.md, "Loops"): `mul3` adds 3 n times, and the contract says the result is 3 * n for every n up to a
// thousand. The proof (Mul3Proof.antt) gives the invariant of the loop, `s = 3 * i` and `i <= n`, and antt/src/Hoare.antt does the rest.
//@ from Prim.Native.Nat use ℕ, ◌≤◌, ◌*◌
//@ from std.Path use ◌≡◌
//@ proof Mul3Proof.antt
//@ fn mul3 (n : ℕ) : ℕ
//@ requires { n ≤ 1000 }
//@ ensures { result ≡ 3 * n }
unsigned mul3(unsigned n) {
  unsigned s = 0;
  for (unsigned i = 0; i < n; i++) s += 3;
  return s;
}
