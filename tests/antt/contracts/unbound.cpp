// A contract with no function below it: the lowering reports it, and scripts/antt-verify.rb refuses it (nothing is verified).
//@ from Prim.Native.Nat use ℕ, ◌≤◌
//@ fn declared (n : ℕ)
//@ requires { n ≤ n }
void declared(unsigned n);
