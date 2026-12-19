// EXIT: 0
// std::unique_ptr with a custom deleter: a function-pointer deleter (unique_ptr<void, void(*)(void*)>) built from a
// malloc result, moved with operator=(&&) and the move constructor, tested with operator bool, released and reset; and
// a stateless functor deleter over a FILE*.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>
static void release(void *p) { std::free(p); }
struct Close {
  void operator()(std::FILE *f) const {
    if (f) std::fclose(f);
  }
};
static int fn_deleter() {
  std::unique_ptr<void, void (*)(void *)> a(std::malloc(8), release);
  std::unique_ptr<void, void (*)(void *)> b(nullptr, release);
  b = std::move(a);
  std::unique_ptr<void, void (*)(void *)> c(std::move(b));
  int live = c ? 1 : 0;
  void *raw = c.release();
  std::free(raw);
  c.reset(std::malloc(4));
  c.reset();
  return live;
}
static int functor_deleter(const char *path) {
  std::unique_ptr<std::FILE, Close> fp(std::fopen(path, "r"));
  if (!fp) return -1;
  int ch = std::fgetc(fp.get());
  std::unique_ptr<std::FILE, Close> other;
  other = std::move(fp);
  other.reset();
  return ch;
}
int main() { return fn_deleter() + functor_deleter("/nonexistent") > 100 ? 1 : 0; }
