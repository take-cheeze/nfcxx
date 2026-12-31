// A declared external argument is one that the callee does not keep (printf's format): memory a place owns is accepted, its
// owner's loan live at the call.
// EXIT: 0
// DIAG: ok:
// ALL: 3
#include <cstdio>
#include <string>
int main() {
  std::string s("ok\n");
  std::printf(s.c_str());
  return 0;
}
