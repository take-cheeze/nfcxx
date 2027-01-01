// A pointer to a class that is only declared here (a pimpl's Impl, sqlite3) has no record: the argument is external memory,
// and a function that passes it on or keeps it in a member has a summary.
// EXIT: 0
// DIAG: (args (external (struct "Impl")))
// ALL: 0
struct Impl;
struct Handle {
  Impl *impl;
  int uses;
};
Impl *the_impl = 0;
bool live(const Impl *p) { return p != 0; }
bool checked(Impl *p) { return live(p); }
void bind(Handle &h, Impl *p) {
  h.impl = p;
  h.uses = checked(p) ? 1 : 0;
}
int main() {
  Handle h;
  bind(h, the_impl);
  return h.uses + (h.impl != 0);
}
