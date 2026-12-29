// Functions of a shared library nfcxx builds that throw, where the caller's handlers are the system compiler's (the host side
// of a .cu in a library of its own, called by a Python extension). nfcxx's runtime finds no handler of its own and hands the
// exception to libc++abi. throw_main.cpp calls them.
#include <stdexcept>

struct Counted {   // a local of the throwing frames: destroyed once on the way out
  static int live;
  Counted() { ++live; }
  ~Counted() { --live; }
};
int Counted::live = 0;

struct Derived : std::runtime_error {   // defined in both files
  int code;
  explicit Derived(int c) : std::runtime_error("derived"), code(c) {}
};

struct Object {   // not a std::exception; counts its copies
  static int live;
  int v;
  explicit Object(int x) : v(x) { ++live; }
  Object(const Object &o) : v(o.v) { ++live; }
  ~Object() { --live; }
};
int Object::live = 0;
static Object pointee(11);

int thrower_live() { return Counted::live * 100 + Object::live; }

void thrower(int kind) {
  Counted c;
  switch (kind) {
    case 0: throw std::runtime_error("runtime_error from nfcxx");
    case 1: throw std::out_of_range("out_of_range from nfcxx");
    case 2: throw 42;
    case 3: throw "a string";
    case 4: throw Derived(7);
    case 5: throw Object(5);
    case 6: throw &pointee;
    case 7: throw static_cast<const Object *>(&pointee);
    case 8: throw 2.5;
  }
}

// a handler of the library's own takes the exception: nothing leaves
int caught_inside(int kind) {
  try {
    thrower(kind);
  } catch (const std::exception &) {
    return 1;
  } catch (...) {
    return 2;
  }
  return 0;
}

// a handler of the library's own throws it again
void rethrower(int kind) {
  Counted c;
  try {
    thrower(kind);
  } catch (...) {
    Counted d;
    throw;
  }
}

// frames of both compilers in turn: the callback is the caller's and calls thrower
int through(void (*callback)(int), int kind) {
  Counted c;
  callback(kind);
  return Counted::live;   // 1: this frame's, when the callback took the exception
}
