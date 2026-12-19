// Contracts in magic comments: Rattle's requires/ensures, over the parameters of a C++ function.
//@ from std.Nat use ℕ, ◌≤◌
//@ from std.List use List, length
//@ fn clamp (lo hi x : ℕ) : ℕ
//@ requires { lo ≤ hi }
//@ ensures { lo ≤ result }
//@ ensures { result ≤ hi }
unsigned clamp(unsigned lo, unsigned hi, unsigned x) {
  return x < lo ? lo : x > hi ? hi : x;
}

/*@
from std.Nat use ◌<◌
fn nth (n : ℕ) (xs : List ℕ) : ℕ
requires {
  n < length xs
}
*/
unsigned nth(unsigned n, const unsigned *xs);
