// The other side of pads.il.
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
static int notes[8], count;
extern "C" {
long late(int);
int old(int), shared(int);
void note(int x) { notes[count++ & 7] = x; }
void thrower(int n) {
  if (n & 1) throw n;
  if (n) throw (long)n;
}
struct Ended {};
void give_up() { printf("notes %d %d %d %d %d\n", notes[0], notes[1], notes[2], notes[3], notes[4]), exit(0); }
}
int main() {
  printf("%ld %ld %ld\n", late(0), late(7), late(8));
  printf("%d\n", old(0));
  try { old(9); } catch (int x) { printf("caught %d\n", x); }
  printf("%d\n", shared(0));
  try { shared(4); } catch (...) {}
}
