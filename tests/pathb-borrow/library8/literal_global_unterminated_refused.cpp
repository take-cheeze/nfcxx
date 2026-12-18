// EXIT: 3
// DIAG: refused: a character array argument must be a string literal
// A global character array with no terminator is read to a NUL by the key's constructor: only string literals are accepted (global-buffer-overflow otherwise).
#include <map>
#include <string>
char g[3]={'a','b','c'};
int main(){ std::map<std::string,int> m; m.emplace(g, 1); return m.begin()->second; }
