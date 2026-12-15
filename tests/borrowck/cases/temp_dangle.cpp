// A reference to a temporary kept past its full expression still dangles.
static const long &pick(const long &a) { return a; }
long f(long j) {
  const long &r = pick(j + 1);
  return r;
}
int main() { return (int)f(1); }
