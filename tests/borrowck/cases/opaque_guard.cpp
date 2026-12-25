// A dead local reached under a flag that was set in a loop, beside a local that is alive there.
int g(int);
int main() {
  int rest = 0, *p = nullptr;
  for (int i = 0; i < 3; i++) if (g(i)) rest = 1;
  { int here = 0; if (rest) here = g(5); p = &here; }
  return *p;
}
