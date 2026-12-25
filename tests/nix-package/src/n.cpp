#include "n.h"
#include <string>
void fail(int n) { throw std::runtime_error(std::string(__FILE__) + " " + std::to_string(n)); }
