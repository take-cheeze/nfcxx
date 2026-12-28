#include <vector>
#include <string>
#include <iostream>
// state a child inherits from the prefix: a dynamic initializer, internal linkage, a template, __COUNTER__
struct PrefixObject { std::string s; PrefixObject() : s("prefix") {} };
static PrefixObject prefix_object;
namespace { int prefix_counter = __COUNTER__; }
template <class T> T twice(T t) { return t + t; }
inline int prefix_twice() { return twice(prefix_counter) + twice(1); }
