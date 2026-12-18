// EXIT: 0
// operator<<(const void *) formats the pointer's value into the stream: no byte of the object is read, and nothing is kept.
#include <sstream>
static int f(std::ostream &o) {
  int x = 1;
  const void *p = &x;
  o << p << static_cast<const void *>(&o) << static_cast<const void *>(nullptr);
  return x;
}
int main() {
  std::ostringstream os;
  return f(os);
}
