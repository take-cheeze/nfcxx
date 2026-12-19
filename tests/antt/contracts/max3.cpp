// Two branches in a row, a function of the same kind as clamp but not of its shape (docs/notes/antt-contracts.md): the result is at
// least each of the three arguments. The proof goes through the verification conditions of antt/src/Hoare.antt.
//@ from Prim.Native.Nat use ℕ, ◌≤◌
//@ from std.Path use ◌≡◌
//@ proof Max3Proof.antt
//@ fn max3 (a b c : ℕ) : ℕ
//@ ensures { a ≤ result }
//@ ensures { b ≤ result }
//@ ensures { c ≤ result }
unsigned max3(unsigned a, unsigned b, unsigned c) {
  unsigned m = a;
  if (b > m) m = b;
  if (c > m) m = c;
  return m;
}
