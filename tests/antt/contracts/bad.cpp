// An ill-typed clause: `lo` is a natural number, not a proposition.
//@ from std.Nat use ℕ, ◌≤◌
//@ fn bad (lo hi : ℕ)
//@ requires {
//@   lo ≤ hi
//@ }
//@ requires { lo }
void bad(unsigned lo, unsigned hi);
