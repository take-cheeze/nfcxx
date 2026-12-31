// The long double member is required when the struct is borrowed whole: it is unset here.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
struct Acc { long double sum; int n; };
long double mean(const Acc &a) { return a.sum / a.n; }
int main() {
  Acc a;
  a.n = 2;
  return (int)mean(a);
}
