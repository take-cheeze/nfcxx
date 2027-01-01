// throw.cpp's caller, built by the system's compiler: each exception the library throws is caught here, by its type.
#include <cstdio>
#include <cstring>
#include <stdexcept>

struct Derived : std::runtime_error {
  int code;
  explicit Derived(int c) : std::runtime_error("derived"), code(c) {}
};
struct Object {
  static int live;
  int v;
  explicit Object(int x) : v(x) { ++live; }
  Object(const Object &o) : v(o.v) { ++live; }
  ~Object() { --live; }
};

void thrower(int kind);
int thrower_live();
int caught_inside(int kind);
void rethrower(int kind);
int through(void (*callback)(int), int kind);

static int failures = 0;
static void check(bool ok, const char *what) {
  std::printf("%s an exception from a shared library: %s\n", ok ? "ok  " : "FAIL", what);
  failures += !ok;
}

static void catching_callback(int kind) {
  try {
    thrower(kind);
  } catch (const std::exception &) {
  }
}

struct Local {   // a local of a frame here that the exception leaves
  int *n;
  explicit Local(int *p) : n(p) {}
  ~Local() { ++*n; }
};
static void passing(int kind, int *destroyed) {
  Local l(destroyed);
  thrower(kind);
}
static int passed = 0;
static void passing_callback(int kind) { passing(kind, &passed); }

int main() {
  bool ok = false;
  try { thrower(0); } catch (const std::runtime_error &e) { ok = !std::strcmp(e.what(), "runtime_error from nfcxx"); }
  check(ok, "std::runtime_error, what()");

  ok = false;
  try { thrower(1); } catch (const std::exception &e) { ok = !std::strcmp(e.what(), "out_of_range from nfcxx"); }
  check(ok, "std::out_of_range as std::exception");

  ok = false;
  try { thrower(1); } catch (const std::runtime_error &) { } catch (const std::logic_error &) { ok = true; }
  check(ok, "std::out_of_range is no std::runtime_error");

  ok = false;
  try { thrower(2); } catch (int i) { ok = i == 42; }
  check(ok, "int");

  ok = false;
  try { thrower(3); } catch (const char *s) { ok = !std::strcmp(s, "a string"); }
  check(ok, "const char*");

  ok = false;
  try { thrower(8); } catch (int) { } catch (double d) { ok = d == 2.5; }
  check(ok, "double");

  ok = false;
  try { thrower(4); } catch (const Derived &d) { ok = d.code == 7 && !std::strcmp(d.what(), "derived"); }
  check(ok, "a class of the program, by its type");

  ok = false;
  try { thrower(4); } catch (const std::runtime_error &e) { ok = !std::strcmp(e.what(), "derived"); }
  check(ok, "a class of the program, by its base");

  ok = false;
  try { thrower(5); } catch (const Object &o) { ok = o.v == 5 && thrower_live() == 2; }
  check(ok && thrower_live() == 1, "a class with a destructor, destroyed once");

  ok = false;
  try { thrower(6); } catch (const Object *o) { ok = o->v == 11; }
  check(ok, "a pointer to a class, as a pointer to const");

  ok = false;
  try { thrower(7); } catch (Object *) { } catch (const Object *o) { ok = o->v == 11; }
  check(ok, "a pointer to a const class");

  ok = false;
  try {
    try { thrower(0); } catch (...) { throw; }
  } catch (const std::runtime_error &e) { ok = !std::strcmp(e.what(), "runtime_error from nfcxx"); }
  check(ok, "catch (...) and throw;");

  ok = false;
  try { rethrower(4); } catch (const Derived &d) { ok = d.code == 7; }
  check(ok && thrower_live() == 1, "thrown again by a handler of the library");

  int destroyed = 0;
  ok = false;
  try { passing(0, &destroyed); } catch (const std::exception &) { ok = destroyed == 1; }
  check(ok, "a frame of the caller between, its local destroyed");

  check(caught_inside(0) == 1 && caught_inside(2) == 2, "the library's own handlers still take theirs");

  check(through(catching_callback, 0) == 1 && thrower_live() == 1, "caught by a callback the library called");

  ok = false;
  try { through(passing_callback, 0); } catch (const std::exception &) { ok = passed == 1 && thrower_live() == 1; }
  check(ok && caught_inside(0) == 1, "past a callback and the frame of the library that called it");

  int caught = 0;
  for (int i = 0; i < 2000; i++) {
    try { thrower(i % 9); } catch (const std::exception &) { caught++; } catch (...) { caught += 1000; }
    if (i % 3 == 0) caught += 1000000 * (caught_inside(i % 9) == 0);
  }
  check(caught == 668 + 1332 * 1000 && thrower_live() == 1, "2000 in a row");
  return failures != 0;
}
