// The classes of tests/lto/run.sh's virtual calls: single, multiple and virtual inheritance, a covariant result, a struct by
// value, a template. dv2.cpp makes the objects.
struct Fn { virtual long at(long) const = 0; virtual ~Fn() {} };
struct A { virtual int f(int x) { return x + a; } virtual ~A() {} int a = 1; };
struct B { virtual int g() { return 2; } virtual B *self() { return this; } virtual int only(int x) { return x * 10 + b; } int b = 4; };
struct Big { double x, y, z; };
struct D : A, B { int g() override { return 3 + a; } D *self() override { return this; } virtual Big big(Big q) { q.x += a; return q; } };
struct V : virtual A { int f(int x) override { return x * 100 + a; } virtual int v(int x, ...) { return x + 5; } };
template <class T> struct Tm { virtual T t(T x) const { return x + 1; } };
struct Boom { virtual int go(int x) { if (x > 3) throw x; return x; } };
Fn *make_fn(long);
A *make_a(int);
B *make_b(int);
D *make_d();
V *make_v();
Tm<short> *make_t();
Boom *make_boom();
