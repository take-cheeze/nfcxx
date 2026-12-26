#include "all.h"
#include <string_view>
int two() { return std::string_view(WHERE).starts_with("/nix/store/") ? 2 : 200; }
