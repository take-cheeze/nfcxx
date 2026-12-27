extern int seen;
template <class T> struct Tag {
  virtual ~Tag() {}
  __attribute__((noinline)) virtual int get() { static int v = T::value(); return v; }
};
