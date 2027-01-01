// Reading a variable that may have no value: the checker rejects it, and nothing is translated.
int uninit(bool c) {
  int x;
  if (c) x = 1;
  return x;
}
int uninit_loop(int n) {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    int t;
    if (i == 0) t = 1;
    s += t;
  }
  return s;
}
