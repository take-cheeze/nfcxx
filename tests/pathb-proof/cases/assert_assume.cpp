int assert_ok(int x) {
  proof_assume(x >= 10);
  proof_assert(x >= 0);
  return x;
}

int assert_bad(int x) {
  proof_assume(x >= 0);
  proof_assert(x > 0);
  return x;
}
