// A loop with two accumulators and a local that the invariant does not mention (`t`, a cell that may be set or not): the result is 5 * n
// for every n up to a thousand. The invariant is the magic comment; the proof (Sum5Proof.antt) is the rest.
//@ from Prim.Native.Nat use ℕ, ◌≤◌, ◌*◌
//@ from std.Path use ◌≡◌
//@ proof Sum5Proof.antt
//@ fn sum5 (n : ℕ) : ℕ
//@ requires { n ≤ 1000 }
//@ ensures { result ≡ 5 * n }
unsigned sum5(unsigned n) {
  unsigned a = 0;
  unsigned b = 0;
  unsigned t = 7;
  //@ invariant { (i ≤ n) × (a ≡ 2 * i) × (b ≡ 3 * i) }
  for (unsigned i = 0; i < n; i++) {
    a += 2;
    b += 3;
    t = i;
  }
  return a + b;
}
