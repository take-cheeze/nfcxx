// EXIT: 0
// A std::function called into a local std::string (the result buffer is the call's first argument, a plain pointer, not the
// function object: only the `result` contracts describe it, a `read` contract would use the buffer before it is set). Several
// declarators of one declaration, each with its own call, and the strings then used (tools/lean/lean_lower.cpp's emit_rc_val).
#include <functional>
#include <sstream>
#include <string>
long locals(std::ostringstream &o, const std::string &t, const std::function<std::string()> &reg) {
  std::string low = reg(), odd = reg(), tp = reg();
  o << "(let " << low << " " << t << ")\n";
  o << "(let " << odd << " " << tp << ")\n";
  return static_cast<long>(low.size() + odd.size() + tp.size());
}
std::string one(const std::function<std::string(int)> &f, int x) {
  std::string s = f(x);
  s += "!";
  return s;
}
int main() { return 0; }
