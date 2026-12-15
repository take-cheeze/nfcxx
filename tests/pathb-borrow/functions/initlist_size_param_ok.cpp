// EXIT: 0
// size() of a list received by value.
#include <initializer_list>
int count(std::initializer_list<int> xs) { return (int)xs.size(); }
int main() { return count({1, 2, 3}) == 3 ? 0 : 1; }
