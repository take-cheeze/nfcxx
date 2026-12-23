// nfcast-js: the Unicode data: the properties behind \p{...}, case mapping and folding, normalization. The tables are
// naraku's generated ones (3rd/naraku, Unicode 18), compiled in only with NFCAST_JS_NARAKU (and 3rd/naraku on the include
// path): a build without it has no property escapes and no String.prototype.normalize, and maps the case of ASCII,
// Latin, Greek and Cyrillic only.
#include <algorithm>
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
// Properties of strings: part P is data[starts[P] .. starts[P + 1]), each string as its length and its code points.
struct ink_string_props_t {
  uint32_t starts[7];
  uint32_t counts[6];
  const uint32_t* data;
};
#include "src/encoding/generated/string_props_unicode.h"
#include "src/encoding/generated/normalization_unicode.h"

// What naraku's case tables (written for src/encoding/charset/unicode.c) are written in.
struct unicode_fold_item {
  uint32_t from_code, to_type_flags, to_codes[3];
};
struct unicode_case_map_item {
  uint32_t from_code, type_flags, to_code;
};
struct unicode_unfold2_entry {
  uint32_t code1, code2, index;
};
struct unicode_unfold3_entry {
  uint32_t code1, code2, code3, index;
};
struct ink_unicode_case_info {
  uint16_t item;
  uint8_t classes, simple;
};
struct unicode_simple_case_map {
  uint32_t code;
  uint8_t kind;
  uint32_t to;
};
struct unicode_conditional_case_map {
  uint32_t code;
  uint8_t language, condition, lower_len, title_len, upper_len;
  uint32_t lower[3], title[3], upper[3];
};
enum { INK_UNICODE_CASE_INFO_CASE_MAP_ITEM = 0x8000, INK_UNICODE_CASE_SIMPLE_TO_LOWER = 0x80 };
enum {
  INK_CASE_CONTEXT_CASED = 1, INK_CASE_CONTEXT_CASE_IGNORABLE = 2, INK_CASE_CONTEXT_SOFT_DOTTED = 4, INK_CASE_CONTEXT_CCC_ZERO = 8,
  INK_CASE_CONTEXT_CCC_ABOVE = 16, INK_CASE_INFO_UNFOLD2_HEAD = 32, INK_CASE_INFO_UNFOLD3_HEAD = 64, INK_CASE_INFO_CONDITIONAL = 128
};
enum {
  INK_CASE_CONDITION_NONE, INK_CASE_CONDITION_FINAL_SIGMA, INK_CASE_CONDITION_AFTER_SOFT_DOTTED, INK_CASE_CONDITION_MORE_ABOVE,
  INK_CASE_CONDITION_BEFORE_DOT, INK_CASE_CONDITION_NOT_BEFORE_DOT, INK_CASE_CONDITION_AFTER_I
};
enum { CASE_LANGUAGE_LITHUANIAN, CASE_LANGUAGE_NONE, CASE_LANGUAGE_TURKIC };
#define UNICODE_SPECIAL_LENGTH_SHIFT 21
#define F (1 << 0)
#define FF (1 << 1)
#define L (1 << 2)
#define T (1 << 3)
#define U (1 << 4)
#define SFF (1 << 5)
#define SS (1 << 6)
#define ST (1 << 7)
#define SU (1 << 8)
#define SUT (1 << 9)
#define SI(index) ((index) << 10)
#include "src/encoding/charset/generated/case_map_unicode.h"
enum { M_FOLD = F, M_LOWER = L, M_UPPER = U, M_SPECIAL_UPPER = SU, M_SPECIAL_UPPER_TITLE = SUT };
#undef F
#undef FF
#undef L
#undef T
#undef U
#undef SFF
#undef SS
#undef ST
#undef SU
#undef SUT
#undef SI

const ink_unicode_case_info& case_info(uint32_t c) {
  if (c >= 0x110000) c = 0;
  return INK_UNICODE_CASE_INFOS[INK_UNICODE_CASE_INFO_STAGE2[INK_UNICODE_CASE_INFO_STAGE1[c >> 9] + ((c >> 3) & 63)] + (c & 7)];
}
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

// The strings of the property of strings NAME names (\p{RGI_Emoji} with the v flag).
bool unicode_string_property(const std::string& name, std::vector<std::u32string>& out) {
#ifdef NFCAST_JS_NARAKU
  static const char* const js[] = {"Basic_Emoji", "Emoji_Keycap_Sequence", "RGI_Emoji_Modifier_Sequence", "RGI_Emoji_Flag_Sequence", "RGI_Emoji_Tag_Sequence", "RGI_Emoji_ZWJ_Sequence", "RGI_Emoji"};
  for (int p = 0; p < 7; p++) {
    if (name != js[p]) continue;
    std::uint32_t at = STRING_PROPS_UNICODE.starts[p == 6 ? 0 : p], end = STRING_PROPS_UNICODE.starts[p == 6 ? 6 : p + 1];
    while (at < end) {
      std::uint32_t n = STRING_PROPS_UNICODE.data[at++];
      out.emplace_back(STRING_PROPS_UNICODE.data + at, STRING_PROPS_UNICODE.data + at + n);
      at += n;
    }
    return true;
  }
#else
  (void)name;
  (void)out;
#endif
  return false;
}

// Whether C may start (or go on with) an identifier. Without the tables every character past ASCII may.
bool unicode_id(std::uint32_t c, bool start) {
  if (c < 128) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || (!start && c >= '0' && c <= '9');
#ifdef NFCAST_JS_NARAKU
  if (!start && (c == 0x200c || c == 0x200d)) return true;
  const nk_ranges_t& r = UNICODE_CHAR_PROP_RANGES[start ? NK_CHAR_PROP_ID_START : NK_CHAR_PROP_ID_CONTINUE];
  std::size_t lo = 0, hi = r.len;
  while (lo < hi) {
    std::size_t mid = (lo + hi) / 2;
    if (c < r.ranges[mid].first) hi = mid;
    else if (c > r.ranges[mid].last) lo = mid + 1;
    else return true;
  }
  return false;
#else
  return true;
#endif
}

#ifndef NFCAST_JS_NARAKU
// The case of the scripts a game's text is likely to need: Latin-1, Latin Extended-A, Greek, Cyrillic, fullwidth forms.
static std::uint32_t simple_upper(std::uint32_t c) {
  if (c < 128) return c >= 'a' && c <= 'z' ? c - 32 : c;
  if (c == 0xb5) return 0x39c;
  if (c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 32;
  if (c == 0xff) return 0x178;
  if (c >= 0x100 && c <= 0x17f) {
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return c & 1 ? c : c - 1;
    if (c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17f || c == 0x130 || c == 0x178) return c;
    return c & 1 ? c - 1 : c;
  }
  if (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) return c - 32;
  if (c == 0x3c2) return 0x3a3;
  if (c >= 0x430 && c <= 0x44f) return c - 32;
  if (c >= 0x450 && c <= 0x45f) return c - 80;
  if (c >= 0xff41 && c <= 0xff5a) return c - 32;
  return c;
}
static std::uint32_t simple_lower(std::uint32_t c) {
  if (c < 128) return c >= 'A' && c <= 'Z' ? c + 32 : c;
  if (c == 0x178) return 0xff;
  if (c < 0xc0 || c == 0xd7 || c == 0x39c) return c == 0x39c ? 0x3bc : c;
  for (std::uint32_t l : {c + 32, c + 1, c + 80})
    if (simple_upper(l) == c) return l;
  return c;
}
#endif

// toUppercase / toLowercase of one code point (SpecialCasing's unconditional mappings with it): up to 3, into OUT.
static int case_map1(std::uint32_t c, bool upper, std::uint32_t* out) {
  out[0] = c;
  if (c < 128) {
    if (upper ? c >= 'a' && c <= 'z' : c >= 'A' && c <= 'Z') out[0] = c ^ 32;
    return 1;
  }
#ifdef NFCAST_JS_NARAKU
  if (c == 0x130) {
    if (upper) return 1;
    out[0] = 'i', out[1] = 0x307;
    return 2;
  }
  if (c == 0x131) {
    if (upper) out[0] = 'I';
    return 1;
  }
  const ink_unicode_case_info& info = case_info(c);
  if (!info.item) return 1;
  bool is_map = info.item & INK_UNICODE_CASE_INFO_CASE_MAP_ITEM;
  std::size_t at = (info.item & 0x7fff) - 1;
  std::uint32_t flags = is_map ? UNICODE_CASE_MAP_ITEMS[at].type_flags : UNICODE_FOLD_ITEMS[at].to_type_flags;
  if (upper) {  // the specials are stored in the order of their flags, each headed by its length
    std::size_t index = flags >> 10;
    for (std::uint32_t bit = 1 << 5; bit <= M_SPECIAL_UPPER_TITLE; bit <<= 1) {
      if (!(flags & bit)) continue;
      int len = static_cast<int>(UNICODE_SPECIALS[index] >> UNICODE_SPECIAL_LENGTH_SHIFT);
      if (bit == M_SPECIAL_UPPER || bit == M_SPECIAL_UPPER_TITLE) {
        for (int k = 0; k < len; k++) out[k] = UNICODE_SPECIALS[index + k] & ((1u << UNICODE_SPECIAL_LENGTH_SHIFT) - 1);
        return len;
      }
      index += len;
    }
  }
  if (!(flags & (upper ? M_UPPER : M_LOWER))) return 1;
  out[0] = is_map ? UNICODE_CASE_MAP_ITEMS[at].to_code : UNICODE_FOLD_ITEMS[at].to_codes[0];
  return 1;
#else
  if (upper && c == 0xdf) {
    out[0] = out[1] = 'S';
    return 2;
  }
  out[0] = upper ? simple_upper(c) : simple_lower(c);
  return 1;
#endif
}

// Canonicalize of regular expressions with the i flag: simple case folding with u or v, else the upper case when it is
// one code unit and does not leave the range past ASCII.
std::uint32_t regex_canon(std::uint32_t c, bool unicode) {
  if (c < 128) return unicode ? (c >= 'A' && c <= 'Z' ? c + 32 : c) : (c >= 'a' && c <= 'z' ? c - 32 : c);
#ifdef NFCAST_JS_NARAKU
  if (unicode) {
    const ink_unicode_case_info& info = case_info(c);
    if (!info.item || (info.item & INK_UNICODE_CASE_INFO_CASE_MAP_ITEM)) return c;
    const unicode_fold_item& f = UNICODE_FOLD_ITEMS[info.item - 1];
    return f.to_type_flags & M_FOLD ? f.to_codes[0] : c;
  }
#else
  if (unicode) return simple_lower(simple_upper(c));
#endif
  if (c > 0xffff) return c;
  std::uint32_t up[3];
  if (case_map1(c, true, up) != 1 || up[0] < 128 || up[0] > 0xffff) return c;
  return up[0];
}

// The classes of characters regex_canon makes equal: (the canonical one, another), sorted by the first.
const std::vector<std::pair<std::uint32_t, std::uint32_t>>& regex_case_pairs(bool unicode) {
  auto make = [](bool u) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> r;
    for (std::uint32_t c = 0; c < (u ? 0x1f000u : 0x10000u); c++) {
      std::uint32_t k = regex_canon(c, u);
      if (k != c) r.push_back({k, c});
    }
    std::sort(r.begin(), r.end());
    return r;
  };
  static const std::vector<std::pair<std::uint32_t, std::uint32_t>> plain = make(false);
  if (!unicode) return plain;
  static const std::vector<std::pair<std::uint32_t, std::uint32_t>> folded = make(true);
  return folded;
}

static std::uint32_t cp_of(const std::u16string& s, std::size_t& i) {
  std::uint32_t c = s[i++];
  if (c >= 0xd800 && c < 0xdc00 && i < s.size() && s[i] >= 0xdc00 && s[i] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[i++] - 0xdc00);
  return c;
}
static void put_cp(std::u16string& out, std::uint32_t c) {
  if (c >= 0x10000) {
    out.push_back(static_cast<char16_t>(0xd800 + ((c - 0x10000) >> 10)));
    c = 0xdc00 + ((c - 0x10000) & 0x3ff);
  }
  out.push_back(static_cast<char16_t>(c));
}

#ifdef NFCAST_JS_NARAKU
// SpecialCasing's Final_Sigma for the sigma that ends before AFTER and starts at AT: a cased letter before it and none
// after it, case-ignorable characters aside.
static bool final_sigma(const std::u16string& s, std::size_t at, std::size_t after) {
  bool before = false;
  for (std::size_t i = at; i > 0;) {
    i--;
    if (i > 0 && s[i] >= 0xdc00 && s[i] < 0xe000 && s[i - 1] >= 0xd800 && s[i - 1] < 0xdc00) i--;
    std::size_t j = i;
    std::uint8_t k = case_info(cp_of(s, j)).classes;
    if (k & INK_CASE_CONTEXT_CASE_IGNORABLE) continue;
    before = k & INK_CASE_CONTEXT_CASED;
    break;
  }
  if (!before) return false;
  while (after < s.size()) {
    std::uint8_t k = case_info(cp_of(s, after)).classes;
    if (k & INK_CASE_CONTEXT_CASE_IGNORABLE) continue;
    return !(k & INK_CASE_CONTEXT_CASED);
  }
  return true;
}
#endif

std::u16string string_to_case(const std::u16string& s, bool upper) {
  std::u16string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] < 128) {
      char16_t c = s[i++];
      out.push_back((upper ? c >= 'a' && c <= 'z' : c >= 'A' && c <= 'Z') ? c ^ 32 : c);
      continue;
    }
    std::size_t at = i;
    std::uint32_t c = cp_of(s, i), to[3];
#ifdef NFCAST_JS_NARAKU
    if (c == 0x3a3 && !upper && final_sigma(s, at, i)) {
      out.push_back(0x3c2);
      continue;
    }
#else
    (void)at;
#endif
    int n = case_map1(c, upper, to);
    for (int k = 0; k < n; k++) put_cp(out, to[k]);
  }
  return out;
}

#ifdef NFCAST_JS_NARAKU
// Hangul syllables are decomposed and composed by arithmetic (the Unicode Standard, 3.12).
enum : std::uint32_t { H_S = 0xac00, H_L = 0x1100, H_V = 0x1161, H_T = 0x11a7, H_LN = 19, H_VN = 21, H_TN = 28, H_SN = H_LN * H_VN * H_TN };

static void decompose(std::uint32_t c, bool compat, std::u32string& out) {
  if (c - H_S < H_SN) {
    std::uint32_t x = c - H_S;
    out.push_back(H_L + x / (H_VN * H_TN));
    out.push_back(H_V + x % (H_VN * H_TN) / H_TN);
    if (x % H_TN) out.push_back(H_T + x % H_TN);
    return;
  }
  std::uint16_t r = normalization_record(c);
  unsigned skip = 0, n = 0;
  if (r) {  // a record: the two lengths, then both decompositions in UTF-16
    n = NORMALIZATION_DATA[r] & 7;
    unsigned k = (NORMALIZATION_DATA[r] >> 3) & 31;
    if (compat && k) skip = n, n = k;
  }
  if (!n) {
    out.push_back(c);
    return;
  }
  const std::uint16_t* p = &NORMALIZATION_DATA[r + 2];
  for (unsigned k = 0; k < skip + n; k++) {
    std::uint32_t u = *p++;
    if (u >= 0xd800 && u < 0xdc00) u = 0x10000 + ((u - 0xd800) << 10) + (*p++ - 0xdc00);
    if (k >= skip) out.push_back(u);
  }
}

static std::uint32_t compose(std::uint32_t a, std::uint32_t b) {
  if (a - H_L < H_LN && b - H_V < H_VN) return H_S + ((a - H_L) * H_VN + (b - H_V)) * H_TN;
  if (a - H_S < H_SN && (a - H_S) % H_TN == 0 && b - (H_T + 1) < H_TN - 1) return a + (b - H_T);
  std::uint16_t r = normalization_record(a);
  if (!r) return 0;
  std::size_t lo = NORMALIZATION_DATA[r + 1], hi = lo + (NORMALIZATION_DATA[r] >> 8);
  for (; lo < hi; lo++)
    if (NORMALIZATION_COMPOSITIONS[2 * lo] == b) return NORMALIZATION_COMPOSITIONS[2 * lo + 1];
  return 0;
}
#endif

// String.prototype.normalize; false in a build without the tables.
bool unicode_normalize(const std::u16string& s, bool compat, bool composed, std::u16string& out) {
#ifdef NFCAST_JS_NARAKU
  std::u32string d;
  for (std::size_t i = 0; i < s.size();) decompose(cp_of(s, i), compat, d);
  auto ccc = [](std::uint32_t c) { return normalization_info(c) & NORMALIZATION_CCC_MASK; };
  for (std::size_t i = 0; i < d.size();) {  // each run of combining marks in the order of their classes
    if (!ccc(d[i])) {
      i++;
      continue;
    }
    std::size_t e = i;
    while (e < d.size() && ccc(d[e])) e++;
    std::stable_sort(d.begin() + static_cast<std::ptrdiff_t>(i), d.begin() + static_cast<std::ptrdiff_t>(e), [&](std::uint32_t a, std::uint32_t b) { return ccc(a) < ccc(b); });
    i = e;
  }
  if (composed) {
    std::size_t w = 0, starter = std::u32string::npos;
    int last = -1;  // the class of what was last kept after the starter
    for (std::size_t i = 0; i < d.size(); i++) {
      int k = ccc(d[i]);
      if (starter != std::u32string::npos && last < k) {
        std::uint32_t c = compose(d[starter], d[i]);
        if (c) {
          d[starter] = c;
          continue;
        }
      }
      if (k == 0) starter = w, last = -1;
      else last = k;
      d[w++] = d[i];
    }
    d.resize(w);
  }
  out.clear();
  for (std::uint32_t c : d) put_cp(out, c);
  return true;
#else
  (void)s;
  (void)compat;
  (void)composed;
  (void)out;
  return false;
#endif
}

}  // namespace js
}  // namespace nfcast
