// Lines of a raw string that look like modules and imports (protobuf's descriptor_unittest.cc), after an R"( that opens none.
#include <cstring>
const char *plain = "R\"(";  // R"(
const char *shut = R"(one line)"; const char *open = R"proto(
import "foo.proto";
import <foo>;
export module x;
module x:part;
)" not the end
import std;
)proto"; const char *again = R"(
import "bar.proto";
)";
int main() { return std::strlen(plain) == 3 && std::strstr(open, "import std;\n") && std::strstr(again, "bar") && shut[0] == 'o' ? 0 : 1; }
