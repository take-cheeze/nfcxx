// ... and a pointer into such an array used after its scope ended is still reported.
// EXIT: 1
// DIAG: use-after-scope: parts
// ALL: 1
int main() {
  const int *p;
  int sum = 0;
  {
    const int parts[3] = {1, 2, 3};
    for (int x : parts) sum += x;
    p = &parts[1];
  }
  return sum + *p;
}
