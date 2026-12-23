#include <string>
#include <vector>
template <class T> struct Box { T v; T twice() const { return v + v; } };
inline int next_id() { static int id; return ++id; }
int sum_to(int n);
int unit2_next_id();
int unit2_box();
std::string describe(const std::string &s);
void fail_in_unit2(int n);
std::vector<int> make_vector(int n);
