// A reference to an element, used after push_back moved the elements.
// ERROR: _Z4selfi: inactive-loan
// ERROR: _Z5otheri: loan-conflict
#include <string>
#include <vector>
int self(int n) { std::vector<int> v(3); int &r = v[0]; v.push_back(r); return r + n; }
int other(int n) { std::vector<std::string> v(3); const std::string &r = v[0]; v.push_back("x"); return r.size() + n; }
int main() { return 0; }
