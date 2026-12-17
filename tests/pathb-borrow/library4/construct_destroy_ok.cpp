// EXIT: 0
// std::destroy_at, std::destroy, allocator_traits::construct and std::_Construct-style building into raw storage that the allocator
// returned (external memory): the objects are built from nothing, from a scalar, or from a value of their own type, and destroyed in
// place. A std::string built from another std::string holds no local address.
#include <memory>
#include <string>
static int build(int n) {
  std::allocator<std::string> a;
  std::string *p = std::allocator_traits<std::allocator<std::string>>::allocate(a, 2);
  std::allocator_traits<std::allocator<std::string>>::construct(a, p);
  std::string src(n, 'x');
  std::allocator_traits<std::allocator<std::string>>::construct(a, p + 1, src);
  int r = (int)(p[0].size() + p[1].size());
  std::destroy_at(p + 1);
  std::destroy(p, p + 1);
  std::allocator_traits<std::allocator<std::string>>::deallocate(a, p, 2);
  return r;
}
int main() { return build(3) > 100 ? 1 : 0; }
