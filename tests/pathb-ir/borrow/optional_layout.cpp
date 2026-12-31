// The shape of libstdc++'s std::optional, without its headers: the payload is a union (the value, or an empty byte)
// beside an `engaged` flag in a base with user-provided constructors, so EDG makes a copy of that base "without its tail
// padding" (__b_N) for the class that derives from it. The record describes the base's own object: the union is padding
// to the checker (the active member is not known), the flag is a field. A base whose tail padding the derived class's own
// member reuses (Reuse) is a field of its data size, (field "<base0>" 0 (struct "Reuse_base") 9).
struct Empty_byte {};
template <typename T> struct Payload_base {
  union Storage {
    Empty_byte empty;
    T value;
    Storage() : empty() {}
    ~Storage() {}
  };
  Storage payload;
  bool engaged;
  Payload_base() : engaged(false) {}
  ~Payload_base() {}
};
template <typename T> struct Payload : Payload_base<T> {};
template <typename T> struct Opt_base { Payload<T> payload; };
template <typename T> struct Opt : Opt_base<T> {};
struct Holder {
  int a;
  Opt<int> o;
  Opt<long> p;
};
struct Reuse_base {
  long x;
  char c;
  Reuse_base() : x(0), c(0) {}
  ~Reuse_base() {}
};
struct Reuse : Reuse_base {
  char d;
};
int use(Holder *h, Reuse *r) { return h->a + (int)r->d; }
int main() {
  Holder h;
  Reuse r;
  return use(&h, &r);
}
