// A temporary bound to a constructor's forwarding parameter lives to the end of the return's full expression: the
// lowering stores its address in a pointer temporary and calls the constructor in a later statement.
#include <utility>
std::pair<long, long> span(long i) {
  long gt = i - 1;
  long j = gt;
  return {j + 1, gt};
}
int main() { return span(3).first == 3 && span(3).second == 2 ? 0 : 1; }
