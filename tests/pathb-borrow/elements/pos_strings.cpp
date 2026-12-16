// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The shape of Fn::drop_frame_null_checks (tools/pathb-ptx-emit/emit_fn.cpp): a reference to ops[0] kept while ops[1] and ops[2]
// are read, in a vector of strings. Without element indices the reference to ops[0] conflicted with the later ops[1]. (The
// original also calls ops.size() there, a read of the whole vector, which still conflicts with a live element reference.)
#include <string>
#include <vector>
static bool has_prefix(const std::string &s, const char *p) { return s.compare(0, 3, p) == 0; }
int main() {
  std::vector<std::string> ops;
  ops.push_back("mov.u64");
  ops.push_back("%rd1");
  ops.push_back("%rd2");
  const std::string &d = ops[0];
  int n = 0;
  if ((d == "mov.u64" || d == "mov.b64") && has_prefix(ops[1], "%rd")) n += (int)ops[2].size() + (int)d.size();
  return n > 0 ? 0 : 1;
}
