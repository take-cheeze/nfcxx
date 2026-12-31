// EXIT: 3
// ALL: 3
// DIAG: refused: calls require lifetime/effect contracts
// The class the body casts its argument down to holds a union whose active member is not known (the shape of
// std::optional's payload under its empty _Optional_base_impl). No byte of such a union is required or followed, so a
// summary of that class would let the pointer get() returns read a value that nobody set: the view is not taken, and
// the call has no contract.
struct Store {
  union { char none; int value; };
  bool on;
  Store() : none(0), on(false) {}
};
template <class D> struct Get {
  int &get() { return static_cast<D *>(this)->s.value; }
};
struct Opt : Get<Opt> {
  Store s;
};
static int size_of(const Opt &o) { return o.s.on; }
int main() {
  Opt o;
  return o.get() + size_of(o);
}
