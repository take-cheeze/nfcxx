// The gate loads scripts/pathb-string.effects: a strlen of an initialized buffer is checked, not refused.
#include <cstring>
int main() {
  char buf[4] = {'a', 'b', 'c', 0};
  return std::strlen(buf) == 3 ? 0 : 1;
}
