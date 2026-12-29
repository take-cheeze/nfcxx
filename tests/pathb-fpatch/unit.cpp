// The unit tests/pathb-fpatch/run.sh edits, one function at a time.
#include <cstdio>
#include <string>
#include <vector>

struct Trace {
  const char *name;
  ~Trace() { std::printf("~%s\n", name); }
};

static int counter = 100;
int table[3] = {1, 2, 3};

static inline int rarely(int x) { return x * 31 + 7; }
template <class T> T twice(T x) { return x + x; }

static int plain(int x) { return x + 1; }

int stateful(int x) {
  static int calls = 0;
  calls++;
  counter += x;
  return calls * 1000 + counter;
}

int lambdas(int x) {
  auto add = [x](int y) { return x + y; };
  return add(2);
}

int quiet(int x) { return x ^ 5; }

int through(int x) {
  Trace t{"through"};
  return quiet(x) + 1;
}

int catches(int x) {
  Trace t{"catches"};
  try {
    if (x > 2) throw x;
    return x;
  } catch (int e) {
    return -e;
  }
}

struct Base {
  virtual int get() const { return 1; }
  virtual ~Base() {}
};
struct Derived : Base {
  int get() const override { return 2; }
};

std::string text() {
  std::string s = "base";
  return s;
}

double real() { return 1.5; }

int run() {
  int (*p)(int) = plain;
  Derived d;
  const Base &b = d;
  for (int i = 0; i < 2; i++) std::printf("stateful %d\n", stateful(i + 1));
  std::printf("plain %d %d %d\n", plain(1), p(2), static_cast<int>(p == plain));
  std::printf("lambdas %d\n", lambdas(3));
  try {
    std::printf("through %d\n", through(1));
  } catch (int e) {
    std::printf("caught %d\n", e);
  }
  int c1 = catches(1);
  int c3 = catches(3);
  std::printf("catches %d %d\n", c1, c3);
  std::printf("virtual %d\n", b.get());
  std::printf("text %s real %g table %d\n", text().c_str(), real(), table[0] + table[1] + table[2]);
  return 0;
}
