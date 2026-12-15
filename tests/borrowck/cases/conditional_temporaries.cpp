// Temporaries made on one branch of ?: and in the right operand of &&, destroyed under EDG's guard flags.
#include <string>
std::string label(const std::string &name, unsigned long k) {
  return name.empty() ? "anonymous " + std::to_string(k) : "function " + name;
}
int main() { return label("", 3) == "anonymous 3" && label("f", 1) == "function f" ? 0 : 1; }
