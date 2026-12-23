// nfcast-js: the Unicode data behind \p{...} in regular expressions. The code point ranges are naraku's generated
// tables (3rd/naraku, Unicode 18), compiled in only with NFCAST_JS_NARAKU (and 3rd/naraku on the include path): a build
// without it has no property escapes.
#include <cstring>

#include "nfcast_js_impl.hpp"

#ifdef NFCAST_JS_NARAKU
#include <cstddef>
#include <cstdint>

// The two types the generated table is written in (naraku/encoding.h, which is C and needs the rest of naraku).
typedef struct {
  uint32_t first;
  uint32_t last;
} nk_range_t;
typedef struct {
  size_t len;
  const nk_range_t* ranges;
  size_t cap;
} nk_ranges_t;

#include "include/naraku/prop_names.h"
#include "src/encoding/charset/generated/char_prop_range_unicode.h"

namespace {
const struct {
  const char* name;
  int prop;
} kNames[] = {
#include "nfcast_js_unicode_names.inc"
};
}  // namespace
#endif

namespace nfcast {
namespace js {

bool unicode_tables() {
#ifdef NFCAST_JS_NARAKU
  return true;
#else
  return false;
#endif
}

// The code points of the property NAME names ("Lu", "Script=Latin", "scx=Grek", "Alphabetic"...), sorted and disjoint.
bool unicode_property(const std::string& name, std::vector<std::pair<std::uint32_t, std::uint32_t>>& out) {
#ifdef NFCAST_JS_NARAKU
  std::size_t lo = 0, hi = sizeof kNames / sizeof kNames[0];
  while (lo < hi) {
    std::size_t mid = (lo + hi) / 2;
    int c = strcmp(kNames[mid].name, name.c_str());
    if (c == 0) {
      const nk_ranges_t& r = UNICODE_CHAR_PROP_RANGES[kNames[mid].prop];
      for (std::size_t i = 0; i < r.len; i++) out.push_back({r.ranges[i].first, r.ranges[i].last});
      return true;
    }
    if (c < 0) lo = mid + 1;
    else hi = mid;
  }
#else
  (void)name;
  (void)out;
#endif
  return false;
}

}  // namespace js
}  // namespace nfcast
