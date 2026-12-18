// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// An error_code built over a category object of the function's own (a class with a virtual destructor, which has no contract) is refused, so no local category reaches the contracts.
#include <string>
#include <system_error>
struct LocalCat : std::error_category {
  const char *name() const noexcept override { return "local"; }
  std::string message(int) const override { return "m"; }
};
static std::error_code f(int e) {
  LocalCat c;
  return std::error_code(e, c);
}
int main() { return f(1).value(); }
