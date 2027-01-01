// nfcast-js: regular expressions (docs/notes/nfcast-js.md). A pattern is compiled to a small program run by a
// backtracking matcher with an explicit backtrack stack, so a long match does not recurse on the C stack (only a
// lookaround nests a run). Then RegExp objects and the natives the prelude's RegExp methods are built on.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "nfcast_js_impl.hpp"

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace nfcast {
namespace js {

namespace {

enum ROp : std::uint8_t {
  R_CHAR,     // x: the code unit (or code point with /u)
  R_ANY,      // any character but a line terminator (any at all with /s)
  R_CLASS,    // x: the class
  R_JMP,      // x
  R_SAVE,     // x: the capture slot
  R_BOL, R_EOL, R_BUF_START, R_BUF_END, R_WORDB, R_NWORDB,
  R_BACKREF,  // x: the group
  R_LOOK,     // x: where the lookaround's program ends; y: 1 negative, 2 behind
  R_MATCH,
  R_LOOP_INIT,  // x: the counter
  R_LOOP,       // x: the counter; y: where the loop ends; min, max (-1: no limit), greedy; z: first group, w: group count
  R_LOOP_END,   // x: the counter; y: the loop's R_LOOP
  // SPAN: a loop over one character (the next instruction), forwards: min, max, greedy; x: 1 when giving characters back
  // cannot help (what follows never matches one of them); y: the one character that must follow, or -1
  R_SPAN
};

struct RIns {
  std::uint8_t op;
  bool back;  // matches leftwards (inside a lookbehind)
  std::int32_t x, y;
  std::int32_t min, max;
  bool greedy;
  std::int32_t z, w;
  std::uint8_t fl = 0;  // the flags in force where it was written (F_ICASE...): a (?i:...) group changes them
};
enum : std::uint8_t { F_ICASE = 1, F_MULTILINE = 2, F_DOTALL = 4 };

struct RClass {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
  bool negate = false;
  std::uint64_t ascii[2] = {0, 0};  // the class's ASCII characters, negation applied (seal_class)
  mutable std::uint32_t lo = 1, hi = 0;  // the range or gap the last look-up past ASCII fell in, and its answer
  mutable bool in = false;
};

struct Undo {
  std::uint8_t kind;  // 0 a branch (a: pc, b: position), 1 a capture, 2 a loop counter, 3 a loop's start position,
                      // 4 a greedy SPAN (a: pc, b: where it ended, c: how far it may give back), 5 a lazy one (c: its count)
  int a, b, c;
};

// The matcher's stack: a vector that keeps its storage from match to match.
struct UndoStack {
  std::vector<Undo> v;
  std::size_t n = 0;
  void push_back(const Undo& u) {
    if (n == v.size()) v.resize(n ? n * 2 : 32);
    v[n++] = u;
  }
  std::size_t size() const { return n; }
  Undo& back() { return v[n - 1]; }
  Undo& operator[](std::size_t i) { return v[i]; }
  void pop_back() { n--; }
  void resize(std::size_t k) { n = k; }
  void clear() { n = 0; }
};

}  // namespace

struct RegexProg {
  std::vector<RIns> code;
  std::vector<RClass> classes;
  int ngroups = 1;  // with group 0
  int nloops = 0;
  std::vector<std::pair<std::u16string, int>> names;
  bool icase = false, multiline = false, dotall = false, unicode = false;  // unicode: u or v
  bool sets = false;  // v
  bool global = false, sticky = false, indices = false;  // g, y, d
  UndoStack stack;  // the matcher's working storage: a match runs no JavaScript, so there is one at a time
  std::vector<int> loops, loop_pos;
  int refs = 1;  // the objects (and the state's cache) that share the program
  // FIRST_SET: when has_first, a match starts with an ASCII unit of FIRST or, if first_other, with any other unit, and
  // is never empty. anchored: a match starts at position 0 only.
  bool has_first = false, first_other = false, anchored = false;
  std::uint64_t first[2] = {0, 0};
  // NEEDLE: text every match contains (empty: none known). What a match has before its first NEEDLE is at most
  // before_max units (-1: no limit), each an ASCII unit of BEFORE or, if before_other, any other unit.
  std::u16string needle;
  bool before_other = false;
  std::uint64_t before[2] = {0, 0};
  int before_max = 0;
  // HEADS (empty: not used): the ways a match can begin, in eight sets of them: heads[k * 129 + c] has a bit for each set
  // with a way whose unit K (of the first three) can be C, 128 being any unit past ASCII; head_ends: with a way that may
  // be over before unit K.
  // Made when a text long enough to pay for it is first searched (heads_asked).
  bool heads_asked = false;
  std::vector<std::uint8_t> heads;
  std::uint8_t head_ends[3] = {0, 0, 0};
};

namespace {

bool is_word(std::uint32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
bool is_line_end(std::uint32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }

// The ranges are sorted and disjoint once the expression is compiled (normalize_classes).
bool in_ranges(const RClass& k, std::uint32_t c) {
  std::size_t lo = 0, hi = k.ranges.size();
  while (lo < hi) {
    std::size_t mid = (lo + hi) / 2;
    if (c < k.ranges[mid].first) hi = mid;
    else if (c > k.ranges[mid].second) lo = mid + 1;
    else return true;
  }
  return false;
}

void normalize_class(RClass& k) {
  std::sort(k.ranges.begin(), k.ranges.end());
  std::size_t w = 0;
  for (std::size_t r = 0; r < k.ranges.size(); r++) {
    if (w && k.ranges[r].first <= k.ranges[w - 1].second + 1 && k.ranges[w - 1].second != 0xffffffffu) {
      if (k.ranges[r].second > k.ranges[w - 1].second) k.ranges[w - 1].second = k.ranges[r].second;
    } else {
      k.ranges[w++] = k.ranges[r];
    }
  }
  k.ranges.resize(w);
}

// With the i flag a class holds every character equal to one of its own (close_case), so matching looks up C alone.
bool class_find(const RClass& k, std::uint32_t c) {
  auto it = std::upper_bound(k.ranges.begin(), k.ranges.end(), std::make_pair(c, 0xffffffffu));  // the first range past C
  std::uint32_t top = it == k.ranges.end() ? 0xffffffffu : it->first - 1;
  bool hit = it != k.ranges.begin() && c <= it[-1].second;
  k.lo = it == k.ranges.begin() ? 0 : hit ? it[-1].first : it[-1].second + 1;
  k.hi = hit ? it[-1].second : top;
  k.in = hit != k.negate;
  return k.in;
}
inline bool class_has(const RClass& k, std::uint32_t c) {
  if (c < 128) return (k.ascii[c >> 6] >> (c & 63)) & 1;
  return c >= k.lo && c <= k.hi ? k.in : class_find(k, c);
}

void seal_class(RClass& k) {
  for (std::uint32_t c = 0; c < 128; c++)
    if (in_ranges(k, c) != k.negate) k.ascii[c >> 6] |= std::uint64_t(1) << (c & 63);
}

// CASE_CLOSED: adds to the (normalized) class the characters regex_canon makes equal to one it has.
void close_case(RClass& k, bool unicode) {
  normalize_class(k);
  if (k.ranges.empty() || (k.ranges.size() == 1 && k.ranges[0].first == 0 && k.ranges[0].second >= 0x10ffff)) return;
  const auto& pairs = regex_case_pairs(unicode);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> more;
  bool ascii = !unicode && k.ranges.back().second < 128;  // without u, ASCII is equal to ASCII only
  for (std::size_t i = 0; i < pairs.size();) {
    std::uint32_t c = pairs[i].first;
    if (ascii && c >= 128) break;
    std::size_t e = i;
    bool has = in_ranges(k, c);
    for (; e < pairs.size() && pairs[e].first == c; e++) has = has || in_ranges(k, pairs[e].second);
    if (has) {
      more.push_back({c, c});
      for (std::size_t q = i; q < e; q++) more.push_back({pairs[q].second, pairs[q].second});
    }
    i = e;
  }
  k.ranges.insert(k.ranges.end(), more.begin(), more.end());
  normalize_class(k);
}

void complement(RClass& k) {
  normalize_class(k);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> r;
  std::uint32_t from = 0;
  for (auto& x : k.ranges) {
    if (x.first > from) r.push_back({from, x.first - 1});
    from = x.second + 1;
  }
  if (from <= 0x10ffff) r.push_back({from, 0x10ffff});
  k.ranges.swap(r);
}

// What a class with the v flag stands for: characters, and strings of none or several of them.
struct VSet {
  RClass chars;
  std::set<std::u32string> strings;
  bool may = false;  // MayContainStrings: such a class cannot be negated
};

struct RCompiler {
  RegexProg& P;
  std::u16string_view s;
  std::size_t i = 0;
  bool u;
  bool back = false;
  std::uint8_t fl = 0;  // the flags in force (RIns::fl)
  std::string err;
  int total_groups = 0;
  bool bad_name = false;
  // Where the cursor is among alternatives, as (disjunction, alternative) from the outside in: groups of one name may
  // stand in different alternatives of a disjunction only (DUPLICATE_NAMES).
  std::vector<std::pair<int, int>> path;
  std::vector<std::pair<std::u16string, std::vector<std::pair<int, int>>>> named;
  int disjunctions = 0;
  int depth = 0;

  RCompiler(RegexProg& p, std::u16string_view pat) : P(p), s(pat), u(p.unicode) {}

  void fail(const std::string& m) {
    if (err.empty()) err = m;
    i = s.size();
  }
  bool more() { return i < s.size(); }
  char16_t at(std::size_t k) { return k < s.size() ? s[k] : 0; }
  int emit(ROp op, int x = 0, int y = 0) {
    P.code.push_back(RIns{static_cast<std::uint8_t>(op), back, x, y, 0, 0, true, 0, 0});
    P.code.back().fl = fl;
    if (op == R_CHAR && (fl & F_ICASE)) P.code.back().y = static_cast<std::int32_t>(regex_canon(x, u));
    return static_cast<int>(P.code.size()) - 1;
  }
  int here() { return static_cast<int>(P.code.size()); }

  // The capturing groups and their names, before compiling: a backreference may come before its group.
  void prescan() {
    bool in_class = false;
    for (std::size_t k = 0; k < s.size(); k++) {
      char16_t c = s[k];
      if (c == '\\') {
        k++;
      } else if (in_class) {
        if (c == ']') in_class = false;
      } else if (c == '[') {
        in_class = true;
      } else if (c == '(') {
        if (at(k + 1) != '?') {
          total_groups++;
        } else if (at(k + 2) == '<' && at(k + 3) != '=' && at(k + 3) != '!') {
          total_groups++;
          std::size_t e;
          std::u16string name;
          if (group_name(k + 3, name, e)) P.names.push_back({name, total_groups});
          else bad_name = true;  // reported when the group is reached; \\k is a reference from here on
        }
      }
    }
  }

  void emit_class(RClass& k) {
    if (fl & F_ICASE) close_case(k, u);
    else normalize_class(k);
    seal_class(k);
    P.classes.push_back(std::move(k));
    emit(R_CLASS, static_cast<int>(P.classes.size()) - 1);
  }

  // A set of the v flag: its strings from the longest to the shortest, the characters among them, as alternatives.
  void emit_set(VSet& v) {
    bool empty = v.strings.erase(std::u32string()) > 0;
    std::vector<std::u32string> order(v.strings.begin(), v.strings.end());
    std::stable_sort(order.begin(), order.end(), [](const std::u32string& a, const std::u32string& b) { return a.size() > b.size(); });
    std::vector<int> ends;
    for (auto& str : order) {
      int split = emit(R_JMP, 0, 1);
      for (std::size_t k = 0; k < str.size(); k++) emit(R_CHAR, static_cast<int>(str[back ? str.size() - 1 - k : k]));
      ends.push_back(emit(R_JMP));
      P.code[split].x = here();
    }
    int split = empty ? emit(R_JMP, 0, 1) : -1;
    emit_class(v.chars);
    if (empty) P.code[split].x = here();
    for (int e : ends) P.code[e].x = here();
  }

  // A group's name at K (after the <), up to its >: escapes decoded, each character one an identifier may have there.
  bool group_name(std::size_t k, std::u16string& name, std::size_t& end) {
    auto cp = [&](std::uint32_t& c) {
      c = at(k++);
      if (c == '\\') {
        if (at(k) != 'u') return false;
        k++;
        auto hex4 = [&](std::uint32_t& v) {
          v = 0;
          for (int q = 0; q < 4; q++) {
            int h = hexv(at(k + q));
            if (h < 0) return false;
            v = v * 16 + h;
          }
          k += 4;
          return true;
        };
        if (at(k) == '{') {
          c = 0;
          std::size_t from = ++k;
          for (; at(k) != '}'; k++) {
            int h = hexv(at(k));
            if (h < 0 || c > 0x10ffff) return false;
            c = c * 16 + h;
          }
          if (k++ == from) return false;
          return c <= 0x10ffff;
        }
        if (!hex4(c)) return false;
        std::uint32_t lo;
        if (c >= 0xd800 && c < 0xdc00 && at(k) == '\\' && at(k + 1) == 'u') {
          k += 2;
          if (!hex4(lo) || lo < 0xdc00 || lo >= 0xe000) return false;
          c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
        }
        return true;
      }
      if (c >= 0xd800 && c < 0xdc00 && at(k) >= 0xdc00 && at(k) < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (at(k++) - 0xdc00);
      return true;
    };
    name.clear();
    while (k < s.size() && s[k] != '>') {
      std::uint32_t c;
      if (!cp(c) || !unicode_id(c, name.empty())) return false;
      if (c >= 0x10000) {
        name.push_back(static_cast<char16_t>(0xd800 + ((c - 0x10000) >> 10)));
        c = 0xdc00 + ((c - 0x10000) & 0x3ff);
      }
      name.push_back(static_cast<char16_t>(c));
    }
    end = k + 1;
    return k < s.size() && !name.empty();
  }

  std::uint32_t read_cp() {
    std::uint32_t c = s[i++];
    if (u && c >= 0xd800 && c < 0xdc00 && i < s.size() && s[i] >= 0xdc00 && s[i] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[i++] - 0xdc00);
    return c;
  }
  static int hexv(char16_t c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
  bool hex(int digits, std::uint32_t& out) {
    std::uint32_t v = 0;
    for (int k = 0; k < digits; k++) {
      int h = hexv(at(i + k));
      if (h < 0) return false;
      v = v * 16 + h;
    }
    i += digits;
    out = v;
    return true;
  }

  // After \p or \P: {Name} or {Name=Value}, whose code points (or the others, for \P) join the class.
  bool property(VSet& v, bool negate) {
    RClass& k = v.chars;
    if (at(i) != '{') {
      fail("Invalid property name");
      return false;
    }
    std::size_t end = i + 1;
    std::string name;
    while (end < s.size() && s[end] != '}') {
      if (s[end] >= 0x80) {
      fail("Invalid property name");
      return false;
    }
      name.push_back(static_cast<char>(s[end++]));
    }
    if (end >= s.size()) {
      fail("Invalid property name");
      return false;
    }
    i = end + 1;
    if (!unicode_tables()) {
      fail("Unicode property escapes need the Unicode tables (NFCAST_JS_NARAKU)");
      return false;
    }
    std::vector<std::u32string> strings;
    if (P.sets && !negate && unicode_string_property(name, strings)) {
      for (auto& str : strings) v_string(v, str);
      v.may = true;
      return true;
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> set;
    if (!unicode_property(name, set)) {
      fail("Invalid property name");
      return false;
    }
    if (negate && P.sets && (fl & F_ICASE)) {  // with v the property is folded before it is complemented
      RClass t;
      t.ranges = set;
      close_case(t, u);
      set.swap(t.ranges);
    }
    if (!negate) {
      for (auto& r : set) k.ranges.push_back(r);
    } else {
      std::uint32_t from = 0;
      for (auto& r : set) {
        if (r.first > from) k.ranges.push_back({from, r.first - 1});
        from = r.second + 1;
      }
      if (from <= 0x10ffff) k.ranges.push_back({from, 0x10ffff});
    }
    return true;
  }

  void add_class(RClass& k, char16_t kind) {
    static const std::pair<std::uint32_t, std::uint32_t> digit[] = {{'0', '9'}};
    static const std::pair<std::uint32_t, std::uint32_t> word[] = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}};
    static const std::pair<std::uint32_t, std::uint32_t> folded_word[] = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}, {0x17f, 0x17f}, {0x212a, 0x212a}};
    static const std::pair<std::uint32_t, std::uint32_t> space[] = {{9, 13},         {32, 32},         {0xa0, 0xa0},     {0x1680, 0x1680}, {0x2000, 0x200a}, {0x2028, 0x2029},
                                                                  {0x202f, 0x202f}, {0x205f, 0x205f}, {0x3000, 0x3000}, {0xfeff, 0xfeff}};
    const std::pair<std::uint32_t, std::uint32_t>* set = digit;
    std::size_t n = 1;
    char16_t low = kind | 0x20;
    if (low == 'w' && u && (fl & F_ICASE)) set = folded_word, n = 6;  // WORD_CHARS
    else if (low == 'w') set = word, n = 4;
    else if (low == 's') set = space, n = 10;
    if (kind == low) {
      for (std::size_t q = 0; q < n; q++) k.ranges.push_back(set[q]);
    } else {  // the complement
      std::uint32_t from = 0;
      for (std::size_t q = 0; q < n; q++) {
        if (set[q].first > from) k.ranges.push_back({from, set[q].first - 1});
        from = set[q].second + 1;
      }
      k.ranges.push_back({from, 0x10ffff});
    }
  }

  // An escape that stands for one character (after the backslash); false when it is a class escape or a backreference.
  bool char_escape(std::uint32_t& out, bool in_class) {
    char16_t c = at(i);
    switch (c) {
      case 't': out = '\t'; i++; return true;
      case 'n': out = '\n'; i++; return true;
      case 'v': out = '\v'; i++; return true;
      case 'f': out = '\f'; i++; return true;
      case 'r': out = '\r'; i++; return true;
      case '0':
        if (!(at(i + 1) >= '0' && at(i + 1) <= '9')) {
          out = 0;
          i++;
          return true;
        }
        break;
      case 'c': {
        char16_t l = at(i + 1);
        if ((l >= 'a' && l <= 'z') || (l >= 'A' && l <= 'Z') || (in_class && !u && ((l >= '0' && l <= '9') || l == '_'))) {
          out = l % 32;
          i += 2;
          return true;
        }
        if (u) fail("Invalid unicode escape");
        out = '\\';  // Annex B: \c is a backslash, the c is read next
        return true;
      }
      case 'x': {
        i++;
        if (hex(2, out)) return true;
        if (u) fail("Invalid escape");
        out = 'x';
        return true;
      }
      case 'u': {
        i++;
        if (u && at(i) == '{') {
          std::size_t e = s.find(u'}', i);
          std::uint32_t v = 0;
          if (e == std::u16string::npos || e == i + 1) {
            fail("Invalid Unicode escape");
            return true;
          }
          for (std::size_t k = i + 1; k < e; k++) {
            int h = hexv(s[k]);
            if (h < 0 || v > 0x10ffff) {
              fail("Invalid Unicode escape");
              return true;
            }
            v = v * 16 + h;
          }
          if (v > 0x10ffff) fail("Invalid Unicode escape");
          i = e + 1;
          out = v;
          return true;
        }
        if (hex(4, out)) {
          std::uint32_t lo;
          std::size_t save = i;
          if (u && out >= 0xd800 && out < 0xdc00 && at(i) == '\\' && at(i + 1) == 'u' && (i += 2, hex(4, lo)) && lo >= 0xdc00 && lo < 0xe000) out = 0x10000 + ((out - 0xd800) << 10) + (lo - 0xdc00);
          else i = save;
          return true;
        }
        if (u) fail("Invalid Unicode escape");
        out = 'u';
        return true;
      }
      default: break;
    }
    if (c >= '0' && c <= '9') {
      if (in_class || !u) {
        // Annex B: a legacy octal escape (outside a class only when it is not a backreference: the caller decides).
        if (u) {
          fail("Invalid class escape");
          return true;
        }
        if (c >= '8') {
          out = c;
          i++;
          return true;
        }
        std::uint32_t v = 0;
        int n = 0;
        while (n < 3 && at(i) >= '0' && at(i) <= '7' && v * 8 + (at(i) - '0') <= 255) v = v * 8 + (s[i++] - '0'), n++;
        out = v;
        return true;
      }
      return false;
    }
    if (c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S' || c == 'b' || c == 'B' || c == 'k' || c == 'p' || c == 'P') {
      if (c == 'b' && in_class) {
        out = '\b';
        i++;
        return true;
      }
      if ((c == 'k' && !u && P.names.empty() && !bad_name) || ((c == 'B') && in_class && !u)) {
        out = c;
        i++;
        return true;
      }
      if ((c == 'p' || c == 'P') && !u) {
        out = c;
        i++;
        return true;
      }
      return false;
    }
    if (!more()) {
      fail("\\ at end of pattern");
      return true;
    }
    if (c == '-' && in_class) {
      out = c;
      i++;
      return true;
    }
    if (u && !(c == '^' || c == '$' || c == '\\' || c == '.' || c == '*' || c == '+' || c == '?' || c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '|' || c == '/')) {
      fail("Invalid escape");
      return true;
    }
    out = read_cp();
    return true;
  }

  void char_class() {
    if (P.sets) {
      VSet v;
      if (v_class(v)) emit_set(v);
      return;
    }
    RClass k;
    if (at(i) == '^') k.negate = true, i++;
    for (;;) {
      if (!more()) return fail("Unterminated character class");
      if (s[i] == ']') {
        i++;
        break;
      }
      std::uint32_t lo = 0, hi = 0;
      bool lo_set = false;
      if (!atom_in_class(k, lo, lo_set)) return;
      if (at(i) == '-' && at(i + 1) != ']' && more()) {
        std::size_t save = i;
        i++;
        bool hi_set = false;
        RClass tmp;
        if (!atom_in_class(tmp, hi, hi_set)) return;
        if (lo_set || hi_set) {  // a class escape on either side: Annex B reads the dash literally
          if (u) return fail("Invalid character class");
          if (!lo_set) k.ranges.push_back({lo, lo});
          k.ranges.push_back({'-', '-'});
          if (!hi_set) k.ranges.push_back({hi, hi});
          for (auto& r : tmp.ranges) k.ranges.push_back(r);
          continue;
        }
        (void)save;
        if (hi < lo) return fail("Range out of order in character class");
        k.ranges.push_back({lo, hi});
      } else if (!lo_set) {
        k.ranges.push_back({lo, lo});
      }
    }
    emit_class(k);
  }

  // ---- classes with the v flag ----

  // One character of such a class (or of \\q{...}): the characters with a meaning there have to be escaped.
  bool v_char(std::uint32_t& out) {
    char16_t c = at(i);
    if (!more()) return fail("Unterminated character class"), false;
    if (c == '\\') {
      i++;
      char16_t e = at(i);
      if (e == 'b') out = '\b', i++;
      else if (e < 128 && e && strchr("&-!#%,:;<=>@`~", e)) out = e, i++;
      else if (!char_escape(out, false)) fail("Invalid escape");
      return err.empty();
    }
    if (c < 128 && c && strchr("()[]{}/-|", c)) return fail("Invalid character in character class"), false;
    if (c < 128 && c && c == at(i + 1) && strchr("&!#$%*+,.:;<=>?@^`~", c)) return fail("Invalid set operation in character class"), false;
    out = read_cp();
    return true;
  }

  void v_close(VSet& v) {
    if (fl & F_ICASE) close_case(v.chars, u);
    else normalize_class(v.chars);
  }

  // A string of a set; one of a single character is that character.
  void v_string(VSet& v, std::u32string str) {
    if (str.size() == 1) {
      v.chars.ranges.push_back({str[0], str[0]});
      return;
    }
    v.may = true;
    if (fl & F_ICASE)
      for (char32_t& c : str) c = regex_canon(c, true);
    v.strings.insert(std::move(str));
  }

  // One operand; SINGLE: a character (C), which may start a range.
  bool v_operand(VSet& v, bool& single, std::uint32_t& c) {
    single = false;
    if (at(i) == '[') {
      i++;
      return v_class(v);
    }
    if (at(i) == '\\') {
      char16_t e = at(i + 1);
      if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
        i += 2;
        add_class(v.chars, e);
        return true;
      }
      if (e == 'p' || e == 'P') {
        i += 2;
        return property(v, e == 'P');
      }
      if (e == 'q') {
        i += 2;
        if (at(i) != '{') return fail("Invalid escape"), false;
        i++;
        std::u32string str;
        for (;;) {
          if (at(i) == '|' || at(i) == '}') {
            v_string(v, str);
            str.clear();
            if (s[i++] == '}') return true;
            continue;
          }
          std::uint32_t x;
          if (!v_char(x)) return false;
          str.push_back(x);
        }
      }
    }
    if (!v_char(c)) return false;
    single = true;
    return true;
  }

  // The class after its [: a union of characters, ranges and operands, or operands joined by one of && and --.
  bool v_class(VSet& v) {
    if (++depth > 200) return fail("Regular expression too deeply nested"), false;
    bool negate = at(i) == '^';
    if (negate) i++;
    char16_t op = 0;
    bool unions = false, joined = false;  // a range, or a second member with no operator before it: no operator may follow
    for (bool first = true; at(i) != ']' || !more(); first = false) {
      if (!more()) return fail("Unterminated character class"), false;
      if (!first && (at(i) == '&' || at(i) == '-') && at(i + 1) == at(i)) {
        if ((op && op != at(i)) || at(i + 2) == '&') return fail("Invalid set operation in character class"), false;
        op = at(i);
        i += 2;
      } else if (op) {
        return fail("Invalid set operation in character class"), false;
      }
      VSet x;
      bool single;
      std::uint32_t lo = 0, hi = 0;
      if (!v_operand(x, single, lo)) return false;
      if (single && !op && at(i) == '-' && at(i + 1) != '-') {
        i++;
        VSet y;
        if (!v_operand(y, single, hi)) return false;
        if (!single) return fail("Invalid character class"), false;
        if (hi < lo) return fail("Range out of order in character class"), false;
        x.chars.ranges.push_back({lo, hi});
        single = false;
        unions = true;
      } else if (single) {
        x.chars.ranges.push_back({lo, lo});
      }
      if (!op) {
        if (!first || unions) joined = true;
        v.chars.ranges.insert(v.chars.ranges.end(), x.chars.ranges.begin(), x.chars.ranges.end());
        v.strings.insert(x.strings.begin(), x.strings.end());
        v.may = v.may || x.may;
        continue;
      }
      if (joined) return fail("Invalid set operation in character class"), false;
      v_close(v);
      v_close(x);
      if (op == '-') {
        // v without x: the complement of (the complement of v, or x)
        complement(v.chars);
        v.chars.ranges.insert(v.chars.ranges.end(), x.chars.ranges.begin(), x.chars.ranges.end());
        complement(v.chars);
        for (auto& str : x.strings) v.strings.erase(str);
      } else {
        complement(v.chars);
        complement(x.chars);
        v.chars.ranges.insert(v.chars.ranges.end(), x.chars.ranges.begin(), x.chars.ranges.end());
        complement(v.chars);
        for (auto it = v.strings.begin(); it != v.strings.end();) it = x.strings.count(*it) ? std::next(it) : v.strings.erase(it);
        v.may = v.may && x.may;
      }
    }
    i++;
    depth--;
    if (negate) {
      if (v.may) return fail("Negated character class may contain strings"), false;
      v_close(v);
      complement(v.chars);
    }
    return true;
  }

  // One member of a class: a character (OUT), or a class escape added to K (SET).
  bool atom_in_class(RClass& k, std::uint32_t& out, bool& set) {
    if (s[i] != '\\') {
      out = read_cp();
      return true;
    }
    i++;
    char16_t c = at(i);
    if (c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S') {
      add_class(k, c);
      i++;
      set = true;
      return true;
    }
    if (u && (c == 'p' || c == 'P')) {
      i++;
      VSet v;
      if (!property(v, c == 'P')) return false;
      k.ranges.insert(k.ranges.end(), v.chars.ranges.begin(), v.chars.ranges.end());
      set = true;
      return true;
    }
    if (!char_escape(out, true)) {
      if (u && (c == 'B' || c == 'k')) return fail("Invalid escape"), false;
      out = read_cp();
    }
    return err.empty();
  }

  bool quantifier_ahead() {
    char16_t c = at(i);
    if (c == '*' || c == '+' || c == '?') return true;
    if (c != '{') return false;
    std::size_t k = i + 1;
    if (!(at(k) >= '0' && at(k) <= '9')) return false;
    while (at(k) >= '0' && at(k) <= '9') k++;
    if (at(k) == ',') {
      k++;
      while (at(k) >= '0' && at(k) <= '9') k++;
    }
    return at(k) == '}';
  }

  // Wraps the code from START (one term) in the quantifier at the cursor, if there is one.
  void quantify(int start, int group0, int ngroups) {
    if (!quantifier_ahead()) return;
    int min = 0, max = -1;
    char16_t c = s[i++];
    if (c == '+') min = 1;
    else if (c == '?') max = 1;
    else if (c == '{') {
      auto number = [&] {
        double v = 0;
        while (at(i) >= '0' && at(i) <= '9') v = v * 10 + (s[i++] - '0'), v = v > 2e9 ? 2e9 : v;
        return static_cast<int>(v);
      };
      min = number();
      max = min;
      if (at(i) == ',') {
        i++;
        max = at(i) == '}' ? -1 : number();
      }
      i++;
      if (max >= 0 && max < min) return fail("numbers out of order in {} quantifier");
    }
    bool greedy = true;
    if (at(i) == '?') greedy = false, i++;
    if (!back && !ngroups && here() == start + 1 && (P.code[start].op == R_CHAR || P.code[start].op == R_CLASS || P.code[start].op == R_ANY)) {
      P.code.insert(P.code.begin() + start, RIns{R_SPAN, false, 0, -1, min, max, greedy, 0, 0});
      return;
    }
    // LOOP_INIT r; LOOP r -> end; body; LOOP_END r -> LOOP; end:
    int r = P.nloops++;
    RIns init{R_LOOP_INIT, back, r, 0, 0, 0, true, 0, 0};
    RIns loop{R_LOOP, back, r, 0, min, max, greedy, group0, ngroups};
    P.code.insert(P.code.begin() + start, {init, loop});
    for (int k = start + 2; k < here(); k++) {  // the body moved by two: its jumps move with it
      RIns& in = P.code[k];
      if (in.op == R_JMP) in.x += 2;
      else if (in.op == R_LOOK) in.x += 2;
      else if (in.op == R_LOOP || in.op == R_LOOP_END) in.y += 2;
    }
    emit(R_LOOP_END, r, start + 1);
    P.code[start + 1].y = here();
  }

  // A term and its quantifier.
  void term() {
    int start = here(), group0 = P.ngroups;
    char16_t c = s[i];
    bool quantifiable = true;
    if (c == '^') {
      i++;
      emit(R_BOL);
      quantifiable = false;
    } else if (c == '$') {
      i++;
      emit(R_EOL);
      quantifiable = false;
    } else if (c == '\\' && u && (at(i + 1) == 'A' || at(i + 1) == 'z' || at(i + 1) == 'Z')) {  // the buffer's boundaries
      emit(at(i + 1) == 'A' ? R_BUF_START : R_BUF_END, at(i + 1) == 'Z');
      i += 2;
      quantifiable = false;
    } else if (c == '(') {
      i++;
      if (++depth > 200) return fail("Regular expression too deeply nested");
      if (at(i) == '?' && (at(i + 1) == '=' || at(i + 1) == '!' || (at(i + 1) == '<' && (at(i + 2) == '=' || at(i + 2) == '!')))) {
        bool behind = at(i + 1) == '<';
        bool neg = at(i + (behind ? 2 : 1)) == '!';
        i += behind ? 3 : 2;
        int look = emit(R_LOOK, 0, (neg ? 1 : 0) | (behind ? 2 : 0));
        bool save = back;
        back = behind;
        P.code[look].back = false;
        disjunction();
        emit(R_MATCH);
        back = save;
        P.code[look].x = here();
        quantifiable = !u && !behind;  // Annex B lets a lookahead be quantified
      } else if (at(i) == '?' && at(i + 1) == ':') {
        i += 2;
        disjunction();
      } else if (at(i) == '?' && (at(i + 1) == 'i' || at(i + 1) == 'm' || at(i + 1) == 's' || at(i + 1) == '-')) {
        // (?ims-ims:...): the flags added and removed for the group; none twice, and not none at all
        std::uint8_t add = 0, remove = 0;
        bool minus = false;
        for (i++; at(i) != ':'; i++) {
          char16_t f = at(i);
          std::uint8_t bit = f == 'i' ? F_ICASE : f == 'm' ? F_MULTILINE : f == 's' ? F_DOTALL : 0;
          if (f == '-' && !minus) minus = true;
          else if (!bit || ((add | remove) & bit)) return fail("Invalid regular expression modifiers");
          else (minus ? remove : add) |= bit;
        }
        if (minus && !add && !remove) return fail("Invalid regular expression modifiers");
        i++;
        std::uint8_t outer = fl;
        fl = static_cast<std::uint8_t>((fl | add) & ~remove);
        disjunction();
        fl = outer;
      } else {
        if (at(i) == '?') {
          if (at(i + 1) != '<') return fail("Invalid group");
          std::size_t e;
          std::u16string name;
          if (!group_name(i + 2, name, e)) return fail("Invalid capture group name");
          for (auto& nm : named) {
            if (nm.first != name) continue;
            bool apart = false;  // the first place the two paths differ is in one disjunction
            for (std::size_t q = 0; q < path.size() && q < nm.second.size(); q++)
              if (path[q] != nm.second[q]) {
                apart = path[q].first == nm.second[q].first;
                break;
              }
            if (!apart) return fail("Duplicate capture group name");
          }
          named.push_back({name, path});
          i = e;
        }
        int g = P.ngroups++;
        emit(R_SAVE, back ? g * 2 + 1 : g * 2);
        disjunction();
        emit(R_SAVE, back ? g * 2 : g * 2 + 1);
      }
      depth--;
      if (at(i) != ')') return fail("Unterminated group");
      i++;
    } else if (c == '.') {
      i++;
      emit(R_ANY);
    } else if (c == '[') {
      i++;
      char_class();
    } else if (c == '\\') {
      i++;
      char16_t e = at(i);
      std::uint32_t ch;
      if (e == 'b' || e == 'B') {
        i++;
        emit(e == 'b' ? R_WORDB : R_NWORDB);
        quantifiable = false;
      } else if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
        i++;
        RClass k;
        add_class(k, e);
        emit_class(k);
      } else if (e == 'k' && (u || !P.names.empty() || bad_name)) {
        if (at(i + 1) != '<') return fail("Invalid named reference");
        std::size_t end;
        std::u16string name;
        if (!group_name(i + 2, name, end)) return fail("Invalid named reference");
        bool any = false;
        for (auto& nm : P.names)  // of several groups with the name at most one took part: the others match nothing
          if (nm.first == name) any = true, emit(R_BACKREF, nm.second);
        if (!any) return fail("Invalid named capture referenced");
        i = end;
      } else if ((e == 'p' || e == 'P') && u) {
        i++;
        VSet v;
        if (!property(v, e == 'P')) return;
        emit_set(v);
      } else if (e >= '1' && e <= '9') {
        std::size_t save = i;
        double n = 0;
        while (at(i) >= '0' && at(i) <= '9') n = n * 10 + (s[i++] - '0'), n = n > 1e9 ? 1e9 : n;
        if (n <= total_groups) {
          emit(R_BACKREF, static_cast<int>(n));
        } else {
          if (u) return fail("Invalid escape");
          i = save;  // Annex B: not a group, so a legacy octal escape or the digit itself
          char_escape(ch, true);
          emit(R_CHAR, static_cast<int>(ch));
        }
      } else if (char_escape(ch, false)) {
        emit(R_CHAR, static_cast<int>(ch));
      } else {
        return fail("Invalid escape");
      }
    } else if (c == '*' || c == '+' || c == '?') {
      return fail("Nothing to repeat");
    } else if (c == '{') {
      if (u || quantifier_ahead()) return fail(u ? "Lone quantifier brackets" : "Nothing to repeat");
      i++;
      emit(R_CHAR, '{');
    } else if ((c == '}' || c == ']') && u) {
      return fail("Lone quantifier brackets");
    } else {
      emit(R_CHAR, static_cast<int>(read_cp()));
    }
    if (!err.empty()) return;
    if (!quantifiable) {
      if (quantifier_ahead()) fail("Nothing to repeat");
      return;
    }
    quantify(start, group0, P.ngroups - group0);
  }

  void alternative() {
    // In a lookbehind the terms match right to left: each term's code is put before the ones already made.
    int start = here();
    while (more() && s[i] != '|' && s[i] != ')') {
      int t = here();
      term();
      if (!err.empty()) return;
      if (back && t > start) {
        std::vector<RIns> piece(P.code.begin() + t, P.code.end());
        int n = static_cast<int>(piece.size()), shift = t - start;
        P.code.erase(P.code.begin() + t, P.code.end());
        // the piece moves down by SHIFT, what was there moves up by N
        for (RIns& in : piece) {
          if (in.op == R_JMP || in.op == R_LOOK) in.x -= shift;
          else if (in.op == R_LOOP || in.op == R_LOOP_END) in.y -= shift;
        }
        for (int k = start; k < t; k++) {
          RIns& in = P.code[k];
          if (in.op == R_JMP || in.op == R_LOOK) in.x += n;
          else if (in.op == R_LOOP || in.op == R_LOOP_END) in.y += n;
        }
        P.code.insert(P.code.begin() + start, piece.begin(), piece.end());
      }
    }
  }

  void disjunction(int id = -1, int alt = 0) {
    int start = here();
    if (id < 0) id = disjunctions++;
    path.push_back({id, alt});
    alternative();
    path.pop_back();
    if (!err.empty() || at(i) != '|' || !more()) return;
    i++;
    // a|b: a split before the left side (R_JMP with y = 1: go on, with X as the other way), a jump over the right side.
    RIns split{R_JMP, back, 0, 1, 0, 0, true, 0, 0};
    split.fl = fl;
    P.code.insert(P.code.begin() + start, split);
    for (int k = start + 1; k < here(); k++) {
      RIns& in = P.code[k];
      if (in.op == R_JMP || in.op == R_LOOK) in.x += 1;
      else if (in.op == R_LOOP || in.op == R_LOOP_END) in.y += 1;
    }
    int jmp = emit(R_JMP, 0, 0);
    P.code[start].x = here();
    disjunction(id, alt + 1);
    P.code[jmp].x = here();
  }
};

struct Matcher {
  const RegexProg& P;
  std::u16string_view s;
  std::vector<int>& caps;
  std::vector<int>&loops, &loop_pos;
  UndoStack& stack;
  long steps = 0;

  Matcher(RegexProg& p, std::u16string_view str, std::vector<int>& c) : P(p), s(str), caps(c), loops(p.loops), loop_pos(p.loop_pos), stack(p.stack) { reset(); }
  void reset() {
    loops.assign(P.nloops, 0);
    loop_pos.assign(P.nloops, -1);
    stack.clear();
  }

  bool unit(const RIns& in, std::uint32_t c) const {
    if (in.op == R_CLASS) return class_has(P.classes[in.x], c);
    if (in.op == R_ANY) return (in.fl & F_DOTALL) || !is_line_end(c);
    return c == static_cast<std::uint32_t>(in.x) || ((in.fl & F_ICASE) && regex_canon(c, P.unicode) == static_cast<std::uint32_t>(in.y));
  }
  // Moves POS over up to LIMIT characters that IN matches; how many there were.
  int span(const RIns& in, int& pos, int n, int limit) const {
    int from = pos, count = 0;
    if (P.unicode) {
      while (count < limit && pos < n) {
        int next = pos;
        if (!unit(in, fwd(next))) break;
        pos = next, count++;
      }
      return count;
    }
    const char16_t* t = s.data();
    int end = limit < n - pos ? pos + limit : n, p = pos;
    if (in.op == R_CLASS) {
      const RClass& k = P.classes[in.x];
      while (p < end && class_has(k, t[p])) p++;
    } else {
      while (p < end && unit(in, t[p])) p++;
    }
    pos = p;
    return p - from;
  }

  std::uint32_t fwd(int& pos) const {
    std::uint32_t c = s[pos++];
    if (P.unicode && c >= 0xd800 && c < 0xdc00 && pos < static_cast<int>(s.size()) && s[pos] >= 0xdc00 && s[pos] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[pos++] - 0xdc00);
    return c;
  }
  std::uint32_t bwd(int& pos) const {
    std::uint32_t c = s[--pos];
    if (P.unicode && c >= 0xdc00 && c < 0xe000 && pos > 0 && s[pos - 1] >= 0xd800 && s[pos - 1] < 0xdc00) c = 0x10000 + ((s[--pos] - 0xd800) << 10) + (c - 0xdc00);
    return c;
  }
  // WORD_CHARS: \w, and so \b, take in the long s and the Kelvin sign with both u and i
  bool word_at(int pos, bool folded) const { return pos >= 0 && pos < static_cast<int>(s.size()) && (is_word(s[pos]) || (folded && (s[pos] == 0x17f || s[pos] == 0x212a))); }
  void set_cap(int k, int v) {
    stack.push_back(Undo{1, k, caps[k], 0});
    caps[k] = v;
  }

  // Runs from PC at POS until R_MATCH (END: the position) or no way is left. The undo entries of a success stay on the
  // stack (the caller decides what becomes of them).
  bool run(int pc, int pos, int& end) {
    std::size_t base = stack.size();
    int n = static_cast<int>(s.size());
    for (;;) {
      if (++steps > 20000000) return false;  // a pattern that backtracks without end gives up
      const RIns& in = P.code[pc];
      bool ok = true;
      switch (in.op) {
        case R_CHAR: {
          if (in.back ? pos <= 0 : pos >= n) {
            ok = false;
            break;
          }
          std::uint32_t c = in.back ? bwd(pos) : fwd(pos);
          ok = c == static_cast<std::uint32_t>(in.x) || ((in.fl & F_ICASE) && regex_canon(c, P.unicode) == static_cast<std::uint32_t>(in.y));
          pc++;
          break;
        }
        case R_ANY: {
          if (in.back ? pos <= 0 : pos >= n) {
            ok = false;
            break;
          }
          std::uint32_t c = in.back ? bwd(pos) : fwd(pos);
          ok = (in.fl & F_DOTALL) || !is_line_end(c);
          pc++;
          break;
        }
        case R_CLASS: {
          if (in.back ? pos <= 0 : pos >= n) {
            ok = false;
            break;
          }
          std::uint32_t c = in.back ? bwd(pos) : fwd(pos);
          ok = class_has(P.classes[in.x], c);
          pc++;
          break;
        }
        case R_JMP:
          if (in.y == 1) {  // a split: the next instruction first, X when that fails
            stack.push_back(Undo{0, in.x, pos, 0});
            pc++;
          } else {
            pc = in.x;
          }
          break;
        case R_SAVE:
          set_cap(in.x, pos);
          pc++;
          break;
        case R_BOL:
          ok = pos == 0 || ((in.fl & F_MULTILINE) && is_line_end(s[pos - 1]));
          pc++;
          break;
        case R_EOL:
          ok = pos == n || ((in.fl & F_MULTILINE) && is_line_end(s[pos]));
          pc++;
          break;
        case R_BUF_START:
          ok = pos == 0;
          pc++;
          break;
        case R_BUF_END:  // x: a last line terminator may follow
          ok = pos == n || (in.x && ((pos == n - 1 && is_line_end(s[pos])) || (pos == n - 2 && s[pos] == '\r' && s[pos + 1] == '\n')));
          pc++;
          break;
        case R_WORDB:
        case R_NWORDB:
          ok = (word_at(pos - 1, P.unicode && (in.fl & F_ICASE)) != word_at(pos, P.unicode && (in.fl & F_ICASE))) == (in.op == R_WORDB);
          pc++;
          break;
        case R_BACKREF: {
          int b = caps[in.x * 2], e = caps[in.x * 2 + 1];
          pc++;
          if (b < 0 || e < 0) break;  // a group that did not take part matches the empty string
          int len = e - b;
          if (in.back ? pos - len < 0 : pos + len > n) {
            ok = false;
            break;
          }
          int at = in.back ? pos - len : pos;
          if (!(in.fl & F_ICASE)) {
            ok = s.compare(b, len, s, at, len) == 0;
          } else {
            for (int k = 0, q = at, z = at + len; k < len && ok;) {
              int from = b + k;
              std::uint32_t x = fwd(from), y = q < z ? fwd(q) : 0;
              k = from - b;
              ok = x == y || regex_canon(x, P.unicode) == regex_canon(y, P.unicode);
            }
          }
          pos = in.back ? pos - len : pos + len;
          break;
        }
        case R_LOOK: {
          std::size_t mark = stack.size();
          int ignored;
          bool matched = run(pc + 1, pos, ignored);
          if (in.y & 1) {
            if (matched) undo_to(mark);
            ok = !matched;
          } else {
            ok = matched;
            // The lookaround matched: it is not re-entered, but its captures are undone if what follows fails.
            if (matched) {
              std::size_t w = mark;
              for (std::size_t k = mark; k < stack.size(); k++)
                if (stack[k].kind >= 1 && stack[k].kind <= 3) stack[w++] = stack[k];
              stack.resize(w);
            }
          }
          pc = in.x;
          break;
        }
        case R_MATCH:
          end = pos;
          return true;
        case R_LOOP_INIT:
          stack.push_back(Undo{2, in.x, loops[in.x], 0});
          stack.push_back(Undo{3, in.x, loop_pos[in.x], 0});
          loops[in.x] = 0;
          loop_pos[in.x] = -1;
          pc++;
          break;
        case R_LOOP: {
          int count = loops[in.x];
          bool can_stop = count >= in.min, can_go = in.max < 0 || count < in.max;
          // An iteration past the minimum that matched nothing is no match (RepeatMatcher): what it captured goes too.
          if ((count > in.min && loop_pos[in.x] == pos) || (!can_go && !can_stop)) {
            ok = false;
            break;
          }
          bool enter = can_go && (!can_stop || in.greedy);
          if (can_go && can_stop) stack.push_back(Undo{0, enter ? in.y : -(pc + 1), pos, 0});  // a negative pc: enter the body on backtrack
          if (enter) {
            enter_body(in, pos);
            pc++;
          } else {
            pc = in.y;
          }
          break;
        }
        case R_LOOP_END:
          stack.push_back(Undo{2, in.x, loops[in.x], 0});
          loops[in.x]++;
          pc = in.y;
          break;
        case R_SPAN: {
          const RIns& one = P.code[pc + 1];
          int count = span(one, pos, n, in.min);
          if (count < in.min) {
            ok = false;
            break;
          }
          if (!in.greedy) {
            stack.push_back(Undo{5, pc, pos, count});
          } else {
            int least = pos;
            int more = span(one, pos, n, in.max < 0 ? n : in.max - in.min);
            steps += more >> 4;
            if (more && !in.x) stack.push_back(Undo{4, pc, pos, least});
          }
          pc += 2;
          break;
        }
      }
      if (ok) continue;
      // Backtrack: undo back to the newest branch of this run.
      for (;;) {
        if (stack.size() <= base) return false;
        Undo u = stack.back();
        stack.pop_back();
        if (u.kind == 1) caps[u.a] = u.b;
        else if (u.kind == 2) loops[u.a] = u.b;
        else if (u.kind == 3) loop_pos[u.a] = u.b;
        else if (u.kind == 4) {  // one character less, or as many as it takes to have the one that must follow
          const RIns& in = P.code[u.a];
          pos = u.b;
          do {
            pos--;
            if (P.unicode && pos > u.c && s[pos] >= 0xdc00 && s[pos] < 0xe000 && s[pos - 1] >= 0xd800 && s[pos - 1] < 0xdc00) pos--;
          } while (pos > u.c && in.y >= 0 && s[pos] != in.y);
          if (pos > u.c) stack.push_back(Undo{4, u.a, pos, u.c});
          pc = u.a + 2;
          break;
        } else if (u.kind == 5) {  // one character more
          const RIns& in = P.code[u.a];
          pos = u.b;
          if ((in.max >= 0 && u.c >= in.max) || !span(P.code[u.a + 1], pos, n, 1)) continue;
          stack.push_back(Undo{5, u.a, pos, u.c + 1});
          pc = u.a + 2;
          break;
        } else {
          pos = u.b;
          if (u.a < 0) {
            pc = -u.a;
            enter_body(P.code[pc - 1], pos);
          } else {
            pc = u.a;
          }
          break;
        }
      }
    }
  }

  // The start of an iteration of a loop: its position is noted, and the groups inside start unset.
  void enter_body(const RIns& loop, int pos) {
    stack.push_back(Undo{3, loop.x, loop_pos[loop.x], 0});
    loop_pos[loop.x] = pos;
    for (int g = loop.z; g < loop.z + loop.w; g++) {
      if (caps[g * 2] >= 0) set_cap(g * 2, -1);
      if (caps[g * 2 + 1] >= 0) set_cap(g * 2 + 1, -1);
    }
  }

  void undo_to(std::size_t mark) {
    while (stack.size() > mark) {
      Undo u = stack.back();
      stack.pop_back();
      if (u.kind == 1) caps[u.a] = u.b;
      else if (u.kind == 2) loops[u.a] = u.b;
      else if (u.kind == 3) loop_pos[u.a] = u.b;
    }
  }
};

}  // namespace

// FIRST_SET: walks every way into the program up to the first unit it consumes; any way that may consume nothing, or
// that this does not follow (a lookaround, a back reference, '.'), leaves the program without a filter.
static void first_set(RegexProg& p) {
  p.anchored = p.code.size() > 1 && p.code[1].op == R_BOL && !(p.code[1].fl & F_MULTILINE);
  std::vector<char> seen(p.code.size(), 0);
  std::vector<int> todo{0};
  std::uint64_t bits[2] = {0, 0};
  bool other = false;
  while (!todo.empty()) {
    int pc = todo.back();
    todo.pop_back();
    if (seen[pc]) continue;
    seen[pc] = 1;
    const RIns& in = p.code[pc];
    if (in.back) return;
    switch (in.op) {
      case R_CHAR:
        if ((in.fl & F_ICASE) || in.x >= 128) other = true;
        for (std::uint32_t c = 0; c < 128; c++)
          if (c == static_cast<std::uint32_t>(in.x) || ((in.fl & F_ICASE) && regex_canon(c, p.unicode) == static_cast<std::uint32_t>(in.y))) bits[c >> 6] |= std::uint64_t(1) << (c & 63);
        break;
      case R_CLASS:
        other = true;
        for (std::uint32_t c = 0; c < 128; c++)
          if (class_has(p.classes[in.x], c)) bits[c >> 6] |= std::uint64_t(1) << (c & 63);
        break;
      case R_JMP:
        if (in.y == 1) todo.push_back(pc + 1);
        todo.push_back(in.x);
        break;
      case R_SAVE:
      case R_BOL:
      case R_EOL:
      case R_BUF_START:
      case R_BUF_END:
      case R_WORDB:
      case R_NWORDB:
      case R_LOOP_INIT: todo.push_back(pc + 1); break;
      case R_LOOP:
        if (in.max != 0) todo.push_back(pc + 1);
        if (in.min == 0) todo.push_back(in.y);
        break;
      case R_SPAN:
        if (in.max != 0) todo.push_back(pc + 1);
        if (in.min == 0) todo.push_back(pc + 2);
        break;
      case R_LOOP_END: todo.push_back(p.code[in.y].y); break;  // an empty iteration: what follows the loop may start the match
      default: return;
    }
  }
  p.has_first = true;
  p.first_other = other;
  p.first[0] = bits[0];
  p.first[1] = bits[1];
}

// The characters an instruction matches, as sorted ranges.
static RClass set_of(const RegexProg& p, const RIns& in) {
  RClass k;
  if (in.op == R_CLASS) {
    k = p.classes[in.x];
    if (k.negate) complement(k);
    k.negate = false;
  } else if (in.op == R_CHAR) {
    k.ranges.push_back({static_cast<std::uint32_t>(in.x), static_cast<std::uint32_t>(in.x)});
    if (in.fl & F_ICASE) close_case(k, p.unicode);
  } else {
    if (!(in.fl & F_DOTALL)) k.ranges = {{'\n', '\n'}, {'\r', '\r'}, {0x2028, 0x2029}};
    complement(k);
  }
  return k;
}

// NEEDLE: the longest text that is on every way through the program (the dominant paths of "Hyperscan: A Fast Multi-pattern
// Regex Matcher for Modern CPUs", NSDI 2019). But for the ends of loops all jumps go forwards, so one walk in the order of the
// code finds the instructions no way goes around: those that no jump from before them passes. What the instructions before
// one of them consume is what a match has before its first run of it.
static void find_needle(RegexProg& p) {
  const int n = static_cast<int>(p.code.size());
  std::vector<int> len(n, -1);  // the most units consumed on a way here; -1: no way comes here
  std::uint64_t before[2] = {0, 0};
  bool other = false, endless = false;
  const int wide = p.unicode ? 2 : 1;  // units of a character
  int far = 0;                         // where the farthest jump so far goes
  std::size_t taken = 0;               // the instructions before this one are part of a text already looked at
  auto to = [&](int target, int l) {
    len[target] = std::max(len[target], std::min(l, 1 << 20));
    far = std::max(far, target);
  };
  auto eats = [&](const RIns& in) {
    if (in.op == R_CHAR) {
      if ((in.fl & F_ICASE) || in.x >= 128) other = true;
      if (in.x < 128) before[in.x >> 6] |= std::uint64_t(1) << (in.x & 63);
      for (std::uint32_t c = 0; (in.fl & F_ICASE) && c < 128; c++)
        if (regex_canon(c, p.unicode) == static_cast<std::uint32_t>(in.y)) before[c >> 6] |= std::uint64_t(1) << (c & 63);
      return;
    }
    other = true;
    for (std::uint32_t c = 0; c < 128; c++)
      if (in.op == R_CLASS ? class_has(p.classes[in.x], c) : in.op != R_ANY || (in.fl & F_DOTALL) || !is_line_end(c)) before[c >> 6] |= std::uint64_t(1) << (c & 63);
  };
  // the character IN stands for, in one case only and not half of a pair that /u reads as one
  auto plain = [&](const RIns& in) { return in.op == R_CHAR && !in.back && !(in.fl & F_ICASE) && !(p.unicode && in.x >= 0xd800 && in.x < 0xe000); };
  to(0, 0);
  for (int pc = 0; pc < n; pc++) {
    if (len[pc] < 0) continue;
    const RIns& in = p.code[pc];
    if (in.back) return;
    if (plain(in) && far <= pc && static_cast<std::size_t>(pc) >= taken) {
      std::u16string text;
      int q = pc;
      while (text.size() < 32) {
        const RIns& c = p.code[q];
        if (plain(c)) {
          if (c.x >= 0x10000) {
            text += static_cast<char16_t>(0xd800 + ((c.x - 0x10000) >> 10));
            text += static_cast<char16_t>(0xdc00 + ((c.x - 0x10000) & 0x3ff));
          } else {
            text += static_cast<char16_t>(c.x);
          }
          q++;
        } else if (c.op == R_SAVE || c.op == R_BOL || c.op == R_EOL || c.op == R_BUF_START || c.op == R_BUF_END || c.op == R_WORDB || c.op == R_NWORDB) {
          q++;
        } else if (c.op == R_LOOK || (c.op == R_JMP && c.y != 1 && c.x > q)) {
          q = c.x;
        } else {
          break;
        }
      }
      taken = q;
      if (text.size() > p.needle.size()) {
        p.needle = text;
        p.before[0] = before[0], p.before[1] = before[1];
        p.before_other = other;
        p.before_max = endless ? -1 : len[pc];
      }
    }
    int l = len[pc];
    switch (in.op) {
      case R_MATCH: return;
      case R_CHAR:
        eats(in);
        to(pc + 1, l + (in.x >= 0x10000 ? 2 : 1));
        break;
      case R_CLASS:
      case R_ANY:
        eats(in);
        to(pc + 1, l + wide);
        break;
      case R_BACKREF:
        eats(in);
        endless = true;
        to(pc + 1, l);
        break;
      case R_SPAN:
        if (in.max != 0) eats(p.code[pc + 1]);
        if (in.max < 0 || in.max > 1 << 16) endless = true;
        to(pc + 2, l + (in.max > 0 ? std::min(in.max, 1 << 16) * wide : 0));
        break;
      case R_JMP:
        if (in.x <= pc) {  // (none is made)
          p.needle.clear();
          return;
        }
        if (in.y == 1) to(pc + 1, l);
        to(in.x, l);
        break;
      case R_LOOK: to(in.x, l); break;
      case R_LOOP:
        if (in.max != 0) to(pc + 1, l);
        if (in.min == 0 || in.max == 0) to(in.y, l);
        break;
      case R_LOOP_END:
        endless = true;
        to(p.code[in.y].y, l);
        break;
      default: to(pc + 1, l); break;
    }
  }
}

// HEADS: follows each way into the program up to its third unit, so that of foo|bar|baz only what begins like one of them is
// tried (FIRST_SET knows the first unit alone). A way that comes to a loop or a back reference may go on with anything.
static void find_heads(RegexProg& p) {
  p.heads_asked = true;
  if (!p.has_first || p.needle.size() > 2 || p.anchored) return;  // (a longer NEEDLE is rare enough by itself)
  struct Way {
    int pc, depth, at[3];  // the instructions that consume its units
  };
  std::vector<Way> todo{Way{0, 0, {0, 0, 0}}};
  std::vector<std::uint8_t> heads(3 * 129, 0);
  std::uint8_t ends[3] = {0, 0, 0};
  int ways = 0;
  bool known = false;  // whether a second unit says anything
  for (int steps = 0; !todo.empty(); steps++) {
    if (steps > 1000) return;
    Way w = todo.back();
    todo.pop_back();
    const RIns& in = p.code[w.pc];
    bool over = w.depth == 3;
    if (!over) switch (in.op) {
      case R_CHAR:
      case R_CLASS:
      case R_ANY:
        w.at[w.depth++] = w.pc++;
        // with /u a character may be two units
        if (p.unicode && (in.op != R_CHAR || in.x >= 128 || (in.fl & F_ICASE))) over = true;
        else todo.push_back(w);
        break;
      case R_JMP:
        if (in.y == 1) {
          Way other = w;
          other.pc = in.x;
          todo.push_back(other);
          w.pc++;
        } else {
          w.pc = in.x;
        }
        todo.push_back(w);
        break;
      case R_LOOK:
        w.pc = in.x;
        todo.push_back(w);
        break;
      case R_SAVE:
      case R_BOL:
      case R_EOL:
      case R_BUF_START:
      case R_BUF_END:
      case R_WORDB:
      case R_NWORDB:
        w.pc++;
        todo.push_back(w);
        break;
      default: over = true; break;
    }
    if (!over) continue;
    if (w.depth == 0) return;
    if (w.depth > 1) known = true;
    const std::uint8_t bit = static_cast<std::uint8_t>(1 << (ways++ & 7));
    for (int k = 0; k < 3; k++) {
      std::uint8_t* row = &heads[k * 129];
      if (k >= w.depth) ends[k] |= bit;
      for (std::uint32_t c = 0; c <= 128; c++) {
        bool can = k >= w.depth;
        if (!can) {
          const RIns& one = p.code[w.at[k]];
          if (one.op == R_CHAR) can = c < 128 ? c == static_cast<std::uint32_t>(one.x) || ((one.fl & F_ICASE) && regex_canon(c, p.unicode) == static_cast<std::uint32_t>(one.y)) : one.x >= 128 || (one.fl & F_ICASE);
          else can = c == 128 || (one.op == R_CLASS ? class_has(p.classes[one.x], c) : (one.fl & F_DOTALL) || !is_line_end(c));
        }
        if (can) row[c] |= bit;
      }
    }
  }
  if (!known) return;
  p.heads = std::move(heads);
  std::copy(ends, ends + 3, p.head_ends);
}

// Whether a match can begin at AT, a unit of S, as far as HEADS tells.
static inline bool head_at(const RegexProg& p, std::u16string_view s, std::size_t at) {
  const std::uint8_t* h = p.heads.data();
  auto unit = [&](std::size_t i) { return s[i] < 128 ? s[i] : 128; };
  std::uint8_t ways = h[unit(at)];
  ways &= at + 1 < s.size() ? h[129 + unit(at + 1)] : p.head_ends[1];
  return ways && (ways & (at + 2 < s.size() ? h[258 + unit(at + 2)] : p.head_ends[2]));
}

#if defined(__SSE2__)
// An unaligned load of eight units. It is a memcpy, not _mm_loadu_si128: on the gcc back end the intrinsic compiled to
// an aligned movdqa, which faults on a misaligned address (the JavaScript host test segfaulted so). The memcpy is an
// unaligned load on both back ends.
static inline __m128i load_units(const char16_t* p) {
  __m128i v;
  std::memcpy(&v, p, sizeof v);
  return v;
}
#endif

// The first NEEDLE in S at or after AT, or npos. Eight positions at a time by its first and last unit where the processor can.
static std::size_t needle_at(std::u16string_view s, std::u16string_view needle, std::size_t at) {
  const std::size_t m = needle.size(), n = s.size();
  if (n < m || at > n - m) return std::u16string_view::npos;
  const char16_t* t = s.data();
  const std::size_t last = n - m;  // the last position it can be at
  const char16_t a = needle[0], b = needle[m - 1];
#if defined(__SSE2__)
  const __m128i va = _mm_set1_epi16(static_cast<short>(a)), vb = _mm_set1_epi16(static_cast<short>(b));
  for (; last - at >= 7; at += 8) {
    const __m128i x = _mm_cmpeq_epi16(load_units(t + at), va);
    const __m128i y = _mm_cmpeq_epi16(load_units(t + at + m - 1), vb);
    int hits = _mm_movemask_epi8(_mm_and_si128(x, y));
    if (hits)
      for (std::size_t k = 0; k < 8; k++)
        if (((hits >> (2 * k)) & 1) && s.compare(at + k, m, needle) == 0) return at + k;
    if (last - at < 8) return std::u16string_view::npos;
  }
#elif defined(__aarch64__) && defined(__ARM_NEON)
  const uint16x8_t va = vdupq_n_u16(a), vb = vdupq_n_u16(b);
  for (; last - at >= 7; at += 8) {
    const uint16x8_t x = vceqq_u16(vld1q_u16(reinterpret_cast<const std::uint16_t*>(t + at)), va);
    const uint16x8_t y = vceqq_u16(vld1q_u16(reinterpret_cast<const std::uint16_t*>(t + at + m - 1)), vb);
    if (vmaxvq_u16(vandq_u16(x, y)))
      for (std::size_t k = 0; k < 8; k++)
        if (t[at + k] == a && s.compare(at + k, m, needle) == 0) return at + k;
    if (last - at < 8) return std::u16string_view::npos;
  }
#endif
  for (; at <= last; at++)
    if (t[at] == a && t[at + m - 1] == b && s.compare(at, m, needle) == 0) return at;
  return std::u16string_view::npos;
}

// SPAN: whether what comes after a greedy one leaves it any use in giving characters back.
static void span_follow(RegexProg& p) {
  for (std::size_t at = 0; at < p.code.size(); at++) {
    RIns& in = p.code[at];
    if (in.op != R_SPAN) continue;
    std::size_t q = at + 2;
    while (p.code[q].op == R_SAVE || (p.code[q].op == R_JMP && p.code[q].y != 1)) q = p.code[q].op == R_JMP ? p.code[q].x : q + 1;
    const RIns& next = p.code[q];
    const RIns& then = next.op == R_SPAN && next.min > 0 ? p.code[q + 1] : next;
    if (next.op == R_MATCH || (next.op == R_EOL && !(next.fl & F_MULTILINE))) {
      in.x = 1;
    } else if (!then.back && (then.op == R_CHAR || then.op == R_CLASS || then.op == R_ANY)) {
      RClass a = set_of(p, p.code[at + 1]), b = set_of(p, then);
      bool meet = false;
      for (std::size_t i = 0, j = 0; i < a.ranges.size() && j < b.ranges.size() && !meet;) {
        if (a.ranges[i].second < b.ranges[j].first) i++;
        else if (b.ranges[j].second < a.ranges[i].first) j++;
        else meet = true;
      }
      if (!meet) in.x = 1;
      if (then.op == R_CHAR && !(then.fl & F_ICASE) && then.x < 0xd800) in.y = then.x;
    }
  }
}

RegexProg* regex_compile(std::u16string_view pattern, std::u16string_view flags, std::string& err) {
  std::unique_ptr<RegexProg> p(new RegexProg);
  bool seen[128] = {false};
  for (char16_t f : flags) {
    if (f >= 128 || !strchr("dgimsuyv", f) || seen[f]) {
      err = "Invalid flags supplied to RegExp constructor '" + utf16_to_utf8(flags) + "'";
      return nullptr;
    }
    seen[f] = true;
  }
  if (seen[int('v')] && seen[int('u')]) {
    err = "Invalid flags supplied to RegExp constructor '" + utf16_to_utf8(flags) + "'";
    return nullptr;
  }
  p->icase = seen[int('i')];
  p->multiline = seen[int('m')];
  p->dotall = seen[int('s')];
  p->global = seen[int('g')];
  p->sticky = seen[int('y')];
  p->indices = seen[int('d')];
  p->sets = seen[int('v')];
  p->unicode = seen[int('u')] || p->sets;
  RCompiler C(*p, pattern);
  C.fl = static_cast<std::uint8_t>((p->icase ? F_ICASE : 0) | (p->multiline ? F_MULTILINE : 0) | (p->dotall ? F_DOTALL : 0));
  C.prescan();
  if (C.total_groups > 10000) {
    err = "Too many capture groups";
    return nullptr;
  }
  C.emit(R_SAVE, 0);
  C.disjunction();
  if (C.err.empty() && C.i < pattern.size()) C.fail(pattern[C.i] == ')' ? "Unmatched ')'" : "Unexpected character");
  C.emit(R_SAVE, 1);
  C.emit(R_MATCH);
  if (!C.err.empty()) {
    err = "Invalid regular expression: /" + utf16_to_utf8(pattern) + "/: " + C.err;
    return nullptr;
  }
  first_set(*p);
  span_follow(*p);
  find_needle(*p);
  return p.release();
}

void regex_free(RegexProg* p) {
  if (p && --p->refs == 0) delete p;
}

// REGEX_CACHE: a literal in a loop, or new RegExp(the same text), is compiled once.
RegexProg* StateImpl::regex_cached(std::u16string_view pattern, std::u16string_view flags, std::string& err) {
  std::u16string key(flags);
  key += u'/';
  key += pattern;
  auto it = regex_cache.find(key);
  if (it != regex_cache.end()) {
    it->second->refs++;
    return it->second;
  }
  RegexProg* p = regex_compile(pattern, flags, err);
  if (!p) return nullptr;
  if (regex_cache.size() >= 256) regex_cache_clear();
  p->refs++;
  regex_cache.emplace(std::move(key), p);
  return p;
}

void StateImpl::regex_cache_clear() {
  for (auto& e : regex_cache) regex_free(e.second);
  regex_cache.clear();
}
int regex_groups(const RegexProg* p) { return p->ngroups; }
const std::vector<std::pair<std::u16string, int>>& regex_names(const RegexProg* p) { return p->names; }

// The first match at or after FROM (at FROM only when STICKY). Positions that FIRST_SET, HEADS or NEEDLE rules out are not tried.
bool regex_search(RegexProg* p, std::u16string_view s, std::size_t from, bool sticky, std::vector<int>& caps) {
  std::size_t n = s.size();
  caps.assign(p->ngroups * 2, -1);
  Matcher M(*p, s, caps);
  if (!p->heads_asked && !sticky && from < n && n - from >= 256) find_heads(*p);
  const bool by_needle = !p->needle.empty() && !sticky && !p->anchored;
  std::size_t needle = 0;  // the first one at or after AT
  bool found = false;
  for (std::size_t at = from; at <= n; at++) {
    if (p->anchored && at > 0) return false;
    if (by_needle && (!found || at > needle)) {
      needle = needle_at(s, p->needle, at);
      if (needle == std::u16string_view::npos) return false;
      found = true;
      // A match that starts before this one has only BEFORE's units up to it: the start is not further back than they go.
      const char16_t* t = s.data();
      std::size_t back = needle, least = at;
      if (p->before_max >= 0 && needle - at > static_cast<std::size_t>(p->before_max)) least = needle - p->before_max;
      while (back > least && (t[back - 1] < 128 ? (p->before[t[back - 1] >> 6] >> (t[back - 1] & 63)) & 1 : p->before_other)) back--;
      if (p->unicode && back > at && back < n && s[back] >= 0xdc00 && s[back] < 0xe000 && s[back - 1] >= 0xd800 && s[back - 1] < 0xdc00) back--;
      at = back;
    }
    bool worth = true;
    if (p->has_first) {
      const char16_t* t = s.data();
      auto may = [&](char16_t c) { return c < 128 ? (p->first[c >> 6] >> (c & 63)) & 1 : p->first_other; };
      if (!sticky && !p->unicode)
        while (at < n && !(may(t[at]) && (p->heads.empty() || head_at(*p, s, at)))) at++;
      if (at == n) return false;
      if (by_needle && at > needle) {  // past it: the next one decides where to go on
        at--;
        continue;
      }
      worth = may(t[at]) && (p->heads.empty() || head_at(*p, s, at));
    }
    if (worth) {
      int end;
      if (M.run(0, static_cast<int>(at), end)) return true;
      // a failed run undid what it changed, unless it gave up on its step limit
      if (M.steps > 20000000) {
        caps.assign(p->ngroups * 2, -1);
        M.reset();
      }
      M.steps = 0;
    }
    if (sticky) return false;
    if (p->unicode && at + 1 < n && s[at] >= 0xd800 && s[at] < 0xdc00 && s[at + 1] >= 0xdc00 && s[at + 1] < 0xe000) at++;
  }
  return false;
}

// ---- RegExp objects ----

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

FN(regexp_is) {
  // The prelude's isRegExp(x): an object the RegExp constructor made.
  return NRes::ret(Value::boolean(a[0].t == T_OBJ && as_obj(a[0])->cls == C_REGEXP));
}

static RegexObj* regex_this(StateImpl& I, Value v, const char* what) {
  if (v.t == T_OBJ && as_obj(v)->cls == C_REGEXP) return static_cast<RegexObj*>(as_obj(v));
  I.throw_type("%s called on incompatible receiver %s", what, I.inspect(v, 1).c_str());
  return nullptr;
}

// Makes R the regular expression PATTERN / FLAGS (a SyntaxError when it is not one).
static bool regex_init(StateImpl& I, RegexObj* r, Str* pattern, Str* flags) {
  std::string err;
  RegexProg* prog = I.regex_cached(pattern->s, flags->s, err);
  if (!prog) return I.throw_error("SyntaxError", "%s", err.c_str());
  regex_free(r->prog);
  r->prog = prog;
  r->source = pattern;
  r->flags = flags;
  return I.put(ov(r), I.a_lastIndex, Value::number(0));
}

RegexObj* StateImpl::new_regex(Object* proto) {
  RegexObj* r = new RegexObj;
  r->cls = C_REGEXP;
  r->realm = static_cast<std::uint16_t>(realm);
  r->proto = proto;
  link(r, G_OBJ);
  add_prop(r, a_lastIndex, Value::number(0), P_WRITABLE);
  return r;
}

// KNOWN: the literal's program, kept (with a reference of its own) by the code it is written in.
bool StateImpl::regex_literal(Str* pattern, Str* flags, RegexProg*& known, Value& out) {
  RegexObj* r = new_regex(regexp_proto);
  out = ov(r);
  if (!known) {
    std::string err;
    known = regex_cached(pattern->s, flags->s, err);
    if (!known) return throw_error("SyntaxError", "%s", err.c_str());
  }
  known->refs++;
  r->prog = known;
  r->source = pattern;
  r->flags = flags;
  return true;
}

FN(regexp_ctor) {
  StateImpl& I = *S.I;
  Value pattern = a[0], flags = a[1];
  bool is_regexp = false;
  if (pattern.t == T_OBJ) {
    Value m;
    TRY(I.get(pattern, I.sym_match, m));
    is_regexp = m.is_undefined() ? as_obj(pattern)->cls == C_REGEXP : I.truthy(m);
  }
  if (!a.is_construct() && is_regexp && flags.is_undefined()) {
    Value c;
    TRY(I.get(pattern, I.a_constructor, c));
    if (c.t == T_OBJ && c.p == as_obj(I.get_data(I.global, I.intern_ascii("RegExp")))) return NRes::ret(pattern);
  }
  Value p = pattern, f = flags;
  if (pattern.t == T_OBJ && as_obj(pattern)->cls == C_REGEXP) {
    RegexObj* src = static_cast<RegexObj*>(as_obj(pattern));
    p = sv(src->source);
    if (flags.is_undefined()) f = sv(src->flags);
  } else if (is_regexp) {
    TRY(I.get(pattern, I.intern_ascii("source"), p));
    if (flags.is_undefined()) TRY(I.get(pattern, I.intern_ascii("flags"), f));
  }
  Object* proto = proto_for(I, a, I.regexp_proto);
  if (!proto) return NRes::err();
  Str *ps = I.a_empty, *fs = I.a_empty;
  if (!p.is_undefined()) TRY(I.to_str(p, ps));
  if (!f.is_undefined()) TRY(I.to_str(f, fs));
  RegexObj* r = I.new_regex(proto);
  r->subclass = a.is_construct() && a.new_target.p != as_obj(I.get_data(I.regexp_proto, I.a_constructor));
  int pin = S.pin(ov(r));
  bool ok = regex_init(I, r, ps, fs);
  S.unpin(pin);
  TRY(ok);
  return NRes::ret(ov(r));
}

static void remember(StateImpl& I, Str* str, const std::vector<int>& caps) {
  I.rx_last = str;
  I.rx_input = nullptr;
  I.rx_last_caps.assign(caps.begin(), caps.end());
}

// RegExp.$1 to $9 (data 1 to 9), lastMatch 0, input 10, lastParen 11, leftContext 12, rightContext 13; 14: input's setter.
FN(regexp_legacy) {
  StateImpl& I = *S.I;
  int what = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  if (a.this_val.t != T_OBJ || a.this_val.p != as_obj(I.get_data(I.global, I.intern_ascii("RegExp")))) return S.error("TypeError", "RegExp's legacy static properties are read from RegExp itself");
  if (what == 14) {
    Str* v;
    TRY(I.to_str(a[0], v));
    I.rx_input = v;
    return NRes::ret();
  }
  if (what == 10) return NRes::ret(sv(I.rx_input ? I.rx_input : I.rx_last ? I.rx_last : I.a_empty));
  if (!I.rx_last) return NRes::ret(sv(I.a_empty));
  const std::vector<int>& c = I.rx_last_caps;
  int n = static_cast<int>(c.size() / 2), from = 0, to = 0;
  if (what == 11) what = n > 1 ? n - 1 : 99;
  if (what == 12) to = c[0];
  else if (what == 13) from = c[1], to = static_cast<int>(I.rx_last->s.size());
  else if (what < n && c[what * 2] >= 0 && c[what * 2 + 1] >= 0) from = c[what * 2], to = c[what * 2 + 1];
  return NRes::ret(sv(I.new_str(I.rx_last->s.substr(from, to - from))));
}

// RegExpBuiltinExec up to the match: lastIndex is read, and written as the flags say. FOUND: CAPS holds the match.
static bool exec_find(StateImpl& I, Value rx, RegexObj* r, Str* str, std::vector<int>& caps, bool& found) {
  Prop& own = r->props[0];  // lastIndex: made first, and it cannot be deleted
  double last;
  if (own.v.t == T_NUM && own.v.n >= 0 && own.v.n <= 4294967295.0) {
    last = std::floor(own.v.n);
  } else {
    if (!I.to_integer(own.v, last)) return false;
    if (last < 0) last = 0;
  }
  bool global = r->prog->global, sticky = r->prog->sticky;
  if (!global && !sticky) last = 0;
  std::u16string_view s = str->s;
  if (r->prog->unicode && last > 0 && last < static_cast<double>(s.size())) {  // inside a pair: the match starts at the pair
    std::size_t at = static_cast<std::size_t>(last);
    if (s[at] >= 0xdc00 && s[at] < 0xe000 && s[at - 1] >= 0xd800 && s[at - 1] < 0xdc00) last--;
  }
  found = last <= static_cast<double>(s.size()) && regex_search(r->prog, s, static_cast<std::size_t>(last), sticky, caps);
  if (found) remember(I, str, caps);
  if (global || sticky) {
    Prop& li = r->props[0];
    if (!(li.flags & P_WRITABLE)) {
      I.strict_put = true;
      return I.put(rx, I.a_lastIndex, Value::number(found ? caps[1] : 0));
    }
    li.v = Value::number(found ? caps[1] : 0);
  }
  return true;
}

// The match array of CAPS.
static Value exec_result(StateImpl& I, RegexObj* r, Str* str, const std::vector<int>& caps) {
  std::u16string_view s = str->s;
  bool indices = r->prog->indices;
  int n = regex_groups(r->prog);
  Array* res = I.new_array(n);
  res->props.reserve(3);
  Array* ind = indices ? I.new_array(n) : nullptr;
  for (int g = 0; g < n; g++) {
    int b = caps[g * 2], e = caps[g * 2 + 1];
    if (b < 0 || e < 0) {
      res->elems[g] = Value();
      if (ind) ind->elems[g] = Value();
      continue;
    }
    res->elems[g] = sv(I.new_str(s.substr(b, e - b)));
    if (ind) {
      Array* pair = I.new_array(2);
      pair->elems[0] = Value::number(b);
      pair->elems[1] = Value::number(e);
      ind->elems[g] = ov(pair);
    }
  }
  I.add_prop(res, I.a_index, Value::number(caps[0]), P_DATA);
  I.add_prop(res, I.a_input, sv(str), P_DATA);
  Value groups, igroups;
  auto& names = regex_names(r->prog);
  if (!names.empty()) {
    Object* g = I.new_object(nullptr);
    Object* ig = I.new_object(nullptr);
    for (auto& nm : names) {
      Str* key = I.intern(nm.first);
      if (caps[nm.second * 2] < 0 && I.find_own(g, key)) continue;  // of groups with one name, the one that took part
      I.set_data(g, key, res->elems[nm.second], P_DATA);
      if (ind) I.set_data(ig, key, ind->elems[nm.second], P_DATA);
    }
    groups = ov(g);
    igroups = ov(ig);
  }
  I.add_prop(res, I.a_groups, groups, P_DATA);
  if (ind) {
    I.add_prop(ind, I.a_groups, igroups, P_DATA);
    I.add_prop(res, I.intern_ascii("indices"), ov(ind), P_DATA);
  }
  return ov(res);
}

// RegExpBuiltinExec: null, or the match array.
FN(regexp_exec) {
  StateImpl& I = *S.I;
  RegexObj* r = regex_this(I, a.this_val, "RegExp.prototype.exec");
  TRY(r);
  Str* str;
  TRY(I.to_str(a[0], str));
  std::vector<int> caps;
  bool found;
  TRY(exec_find(I, a.this_val, r, str, caps, found));
  return NRes::ret(found ? exec_result(I, r, str, caps) : Value::null());
}

// The flag getters (data: the flag's letter) and `source` (data 0).
FN(regexp_flag) {
  StateImpl& I = *S.I;
  char16_t flag = static_cast<char16_t>(reinterpret_cast<std::intptr_t>(data));
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->cls == C_REGEXP) {
    RegexObj* r = static_cast<RegexObj*>(as_obj(a.this_val));
    if (flag) return NRes::ret(Value::boolean(r->flags->s.find(flag) != std::u16string::npos));
    // The source as it could be written between slashes.
    std::u16string out;
    bool in_class = false;
    std::u16string_view s = r->source->s;
    for (std::size_t i = 0; i < s.size(); i++) {
      char16_t c = s[i];
      if (c == '\\' && i + 1 < s.size()) {
        char16_t e = s[++i];
        out.push_back(c);
        if (e == '\n') out.push_back('n');
        else if (e == '\r') out.push_back('r');
        else if (e == 0x2028) out += u"u2028";
        else if (e == 0x2029) out += u"u2029";
        else out.push_back(e);
        continue;
      }
      if (c == '[') in_class = true;
      else if (c == ']') in_class = false;
      if (c == '/' && !in_class) out += u"\\/";
      else if (c == '\n') out += u"\\n";
      else if (c == '\r') out += u"\\r";
      else if (c == 0x2028) out += u"\\u2028";
      else if (c == 0x2029) out += u"\\u2029";
      else out.push_back(c);
    }
    return NRes::ret(sv(I.new_str(out.empty() ? std::u16string(u"(?:)") : out)));
  }
  if (a.this_val.t == T_OBJ && as_obj(a.this_val) == I.regexp_proto) return NRes::ret(flag ? Value() : sv(I.intern_ascii("(?:)")));
  I.throw_type("RegExp.prototype getter called on incompatible receiver %s", I.inspect(a.this_val, 1).c_str());
  return NRes::err();
}

// Annex B: RegExp.prototype.compile.
FN(regexp_compile) {
  StateImpl& I = *S.I;
  RegexObj* r = regex_this(I, a.this_val, "RegExp.prototype.compile");
  TRY(r);
  if (r->subclass || r->realm != I.realm) return S.error("TypeError", "RegExp.prototype.compile called on an instance of a subclass");
  Str *ps = I.a_empty, *fs = I.a_empty;
  if (a[0].t == T_OBJ && as_obj(a[0])->cls == C_REGEXP) {
    if (!a[1].is_undefined()) return S.error("TypeError", "Invalid flags supplied to RegExp.prototype.compile");
    ps = static_cast<RegexObj*>(as_obj(a[0]))->source;
    fs = static_cast<RegexObj*>(as_obj(a[0]))->flags;
  } else {
    if (!a[0].is_undefined()) TRY(I.to_str(a[0], ps));
    if (!a[1].is_undefined()) TRY(I.to_str(a[1], fs));
  }
  I.strict_put = true;
  TRY(regex_init(I, r, ps, fs));
  return NRes::ret(a.this_val);
}

// PRISTINE: a RegExp object with no property of its own but lastIndex, whose prototype still has the exec, flags and
// flag getters it started with, behaves as the built-in algorithms say without their property reads being observable.
// rxSeal() records those functions (the prelude calls it once RegExp.prototype is complete).
static const char* const kRxWatched[] = {"exec", "flags", "hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode", "unicodeSets", "sticky"};

FN(regexp_seal) {
  StateImpl& I = *S.I;
  Array* keep = I.new_array(0);
  S.pin(ov(keep));  // the recorded functions stay alive, so that no later object can take their address
  I.rx_orig.clear();
  for (const char* name : kRxWatched) {
    Str* key = I.intern_ascii(name);
    Prop* p = I.find_own(I.regexp_proto, key);
    if (!p) return S.error("TypeError", "RegExp.prototype is incomplete");
    Value fn = p->flags & P_ACCESSOR ? static_cast<Accessor*>(p->v.p)->get : p->v;
    keep->elems.push_back(fn);
    keep->elems.push_back(sv(key));
    I.rx_orig.push_back({key, fn.p, static_cast<std::uint32_t>(p - I.regexp_proto->props.data())});
  }
  return NRes::ret(Value());
}

// V as a PRISTINE RegExp whose lastIndex can be written, else null.
static RegexObj* pristine(StateImpl& I, Value v) {
  if (v.t != T_OBJ || as_obj(v)->cls != C_REGEXP || as_obj(v)->is_proxy) return nullptr;
  RegexObj* r = static_cast<RegexObj*>(as_obj(v));
  if (r->proto != I.regexp_proto || r->props.size() != 1 || !(r->props[0].flags & P_WRITABLE) || I.rx_orig.empty()) return nullptr;
  PropList& have = I.regexp_proto->props;
  for (auto& w : I.rx_orig) {
    if (w.at >= have.size() || have[w.at].key != w.key) return nullptr;
    const Prop& p = have[w.at];
    Value fn = p.flags & P_ACCESSOR ? static_cast<Accessor*>(p.v.p)->get : p.v;
    if (fn.t != T_OBJ || fn.p != w.fn) return nullptr;
  }
  return r;
}

// Where the search after an empty match at AT begins: one character on.
static std::size_t past(const RegexProg* p, std::u16string_view s, std::size_t at) {
  return p->unicode && at + 1 < s.size() && s[at] >= 0xd800 && s[at] < 0xdc00 && s[at + 1] >= 0xdc00 && s[at + 1] < 0xe000 ? at + 2 : at + 1;
}

// Calls EACH with the captures of every match a global R has in S, or of the one exec() would find.
template <class F>
static bool each_match(StateImpl& I, Value rx, RegexObj* r, Str* str, F each) {
  std::vector<int> caps;
  bool found;
  if (!r->prog->global) {
    if (!exec_find(I, rx, r, str, caps, found)) return false;
    if (found) each(caps);
    return true;
  }
  std::u16string_view s = str->s;
  for (std::size_t at = 0; at <= s.size() && regex_search(r->prog, s, at, r->prog->sticky, caps);) {
    remember(I, str, caps);
    each(caps);
    at = static_cast<std::size_t>(caps[1]);
    if (caps[0] == caps[1]) at = past(r->prog, s, at);
  }
  r->props[0].v = Value::number(0);
  return true;
}

// GetSubstitution for the match CAPS, appended to OUT.
static void substitute(const RegexProg* p, std::u16string_view s, const std::vector<int>& caps, std::u16string_view with, std::u16string& out) {
  int m = p->ngroups - 1;
  auto group = [&](int g) {
    if (caps[g * 2] >= 0 && caps[g * 2 + 1] >= 0) out.append(s, caps[g * 2], caps[g * 2 + 1] - caps[g * 2]);
  };
  for (std::size_t i = 0; i < with.size() && out.size() <= kMaxStr; i++) {  // past that the caller reports it
    char16_t c = with[i], d = i + 1 < with.size() ? with[i + 1] : 0;
    if (c != '$' || !d) {
      out.push_back(c);
    } else if (d == '$') {
      out.push_back('$'), i++;
    } else if (d == '&') {
      group(0), i++;
    } else if (d == '`') {
      out.append(s, 0, caps[0]), i++;
    } else if (d == '\'') {
      out.append(s, caps[1], std::u16string::npos), i++;
    } else if (d >= '0' && d <= '9') {
      int n = d - '0', used = 1;
      if (i + 2 < with.size() && with[i + 2] >= '0' && with[i + 2] <= '9' && n * 10 + (with[i + 2] - '0') >= 1 && n * 10 + (with[i + 2] - '0') <= m) n = n * 10 + (with[i + 2] - '0'), used = 2;
      if (n >= 1 && n <= m) group(n), i += used;
      else out.push_back('$');
    } else if (d == '<' && !p->names.empty()) {
      std::size_t close = with.find(u'>', i + 2);
      if (close == std::u16string::npos) {
        out.push_back('$');
        continue;
      }
      std::u16string_view name = with.substr(i + 2, close - i - 2);
      for (auto& nm : p->names)
        if (nm.first == name) group(nm.second);
      i = close;
    } else {
      out.push_back('$');
    }
  }
}

// rxRun(op, rx, S, x) for a PRISTINE rx, undefined for any other (the prelude then goes the specification's long way):
// 0 what @@match gives; 1 @@replace with the string x; 2 for @@replace with a function: [w, then w values per match: its
// position, the match, the groups]; 3 what @@search gives.
FN(regexp_run) {
  StateImpl& I = *S.I;
  RegexObj* r = pristine(I, a[1]);
  if (!r) return NRes::ret(Value());
  int op = static_cast<int>(a[0].n);
  Str* str = as_str(a[2]);
  std::u16string_view s = str->s;
  auto text = [&](const std::vector<int>& caps, int g) { return caps[g * 2] < 0 || caps[g * 2 + 1] < 0 ? Value() : sv(I.new_str(s.substr(caps[g * 2], caps[g * 2 + 1] - caps[g * 2]))); };
  if (op == 0) {
    std::vector<int> caps;
    if (!r->prog->global) {
      bool found;
      TRY(exec_find(I, a[1], r, str, caps, found));
      return NRes::ret(found ? exec_result(I, r, str, caps) : Value::null());
    }
    Array* out = I.new_array(0);
    TRY(each_match(I, a[1], r, str, [&](const std::vector<int>& c) { out->elems.push_back(text(c, 0)); }));
    return NRes::ret(out->elems.empty() ? Value::null() : ov(out));
  }
  if (op == 1) {
    std::u16string_view with = as_str(a[3])->s;
    bool plain = with.find(u'$') == std::u16string::npos, any = false, big = false;
    std::u16string out;
    std::size_t next = 0;
    TRY(each_match(I, a[1], r, str, [&](const std::vector<int>& c) {
      if (big) return;
      if (!any) out.reserve(s.size());
      any = true;
      out.append(s, next, c[0] - next);
      if (plain) out += with;
      else substitute(r->prog, s, c, with, out);
      next = static_cast<std::size_t>(c[1]);
      big = out.size() > kMaxStr;
    }));
    if (!any) return NRes::ret(a[2]);
    out.append(s, next, std::u16string::npos);
    if (out.size() > kMaxStr) return S.error("RangeError", "Invalid string length");
    return NRes::ret(sv(I.new_str(std::move(out))));
  }
  if (op == 2) {
    if (!r->prog->names.empty()) return NRes::ret(Value());
    Array* out = I.new_array(0);
    int n = r->prog->ngroups;
    out->elems.push_back(Value::number(n + 1));
    TRY(each_match(I, a[1], r, str, [&](const std::vector<int>& c) {
      out->elems.push_back(Value::number(c[0]));
      for (int g = 0; g < n; g++) out->elems.push_back(text(c, g));
    }));
    return NRes::ret(ov(out));
  }
  std::vector<int> caps;
  return NRes::ret(Value::number(regex_search(r->prog, s, 0, r->prog->sticky, caps) ? caps[0] : -1));
}

// rxSplit(rx, S, limit) for a PRISTINE rx whose species is RegExp: what @@split gives; undefined for any other.
FN(regexp_split) {
  StateImpl& I = *S.I;
  RegexObj* r = pristine(I, a[0]);
  if (!r) return NRes::ret(Value());
  Str* str = as_str(a[1]);
  std::u16string_view s = str->s;
  double lim = a[2].n;
  Array* out = I.new_array(0);
  std::vector<int> caps;
  auto add = [&](Value v) {
    out->elems.push_back(v);
    return static_cast<double>(out->elems.size()) < lim;
  };
  if (s.empty()) {
    if (!regex_search(r->prog, s, 0, true, caps)) add(a[1]);
    return NRes::ret(ov(out));
  }
  std::size_t p = 0, q = 0;
  while (q < s.size() && regex_search(r->prog, s, q, false, caps) && static_cast<std::size_t>(caps[0]) < s.size()) {
    std::size_t at = static_cast<std::size_t>(caps[0]), e = static_cast<std::size_t>(caps[1]);
    if (e == p) {
      q = past(r->prog, s, at);
      continue;
    }
    if (!add(sv(I.new_str(s.substr(p, at - p))))) return NRes::ret(ov(out));
    for (int g = 1; g < r->prog->ngroups; g++)
      if (!add(caps[g * 2] < 0 || caps[g * 2 + 1] < 0 ? Value() : sv(I.new_str(s.substr(caps[g * 2], caps[g * 2 + 1] - caps[g * 2]))))) return NRes::ret(ov(out));
    p = q = e;
  }
  add(sv(I.new_str(s.substr(p))));
  return NRes::ret(ov(out));
}

FN(regexp_test) {
  StateImpl& I = *S.I;
  if (a.this_val.t != T_OBJ) return S.error("TypeError", "RegExp.prototype.test called on an incompatible receiver");
  Str* str;
  TRY(I.to_str(a[0], str));
  if (RegexObj* r = pristine(I, a.this_val)) {
    std::vector<int> caps;
    bool found;
    TRY(exec_find(I, a.this_val, r, str, caps, found));
    return NRes::ret(Value::boolean(found));
  }
  Value args[2] = {a.this_val, sv(str)}, v;
  TRY(I.call(I.get_data(I.generics, I.intern_ascii("rxExec")), Value(), args, 2, v));
  return NRes::ret(Value::boolean(v.t != T_NULL));
}

void init_lib_regex(StateImpl& I) {
  I.sym_match = static_cast<Symbol*>(I.get_data(as_obj(I.get_data(I.global, I.intern_ascii("Symbol"))), I.intern_ascii("match")).p);
  I.regexp_proto = I.new_object();
  Function* ctor = def_ctor(I, "RegExp", regexp_ctor, 2, I.regexp_proto);
  static const struct {
    const char* name;
    int what;
  } legacy[] = {{"$1", 1}, {"$2", 2}, {"$3", 3}, {"$4", 4}, {"$5", 5}, {"$6", 6}, {"$7", 7}, {"$8", 8}, {"$9", 9}, {"input", 10}, {"$_", 10},
                {"lastMatch", 0}, {"$&", 0}, {"lastParen", 11}, {"$+", 11}, {"leftContext", 12}, {"$`", 12}, {"rightContext", 13}, {"$'", 13}};
  for (auto& l : legacy) {
    auto fn = [&](const char* kind, int what, int length) { return ov(I.new_native(kind, regexp_legacy, length, reinterpret_cast<void*>(static_cast<std::intptr_t>(what)))); };
    Accessor* acc = new Accessor;
    I.link(acc, G_ACC);
    acc->get = fn("get", l.what, 0);
    if (l.what == 10) acc->set = fn("set", 14, 1);
    I.add_prop(ctor, I.intern_ascii(l.name), mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }
  Value exec = ov(I.new_native("exec", regexp_exec, 1));
  I.set_data(I.regexp_proto, "exec", exec, P_WRITABLE | P_CONFIG);
  I.set_data(I.generics, "regExec", exec);
  I.set_data(I.regexp_proto, "compile", ov(I.new_native("compile", regexp_compile, 2)), P_WRITABLE | P_CONFIG);
  struct {
    const char* name;
    char flag;
  } getters[] = {{"source", 0},  {"global", 'g'},  {"ignoreCase", 'i'}, {"multiline", 'm'}, {"dotAll", 's'},
                 {"unicode", 'u'}, {"sticky", 'y'}, {"hasIndices", 'd'}, {"unicodeSets", 'v'}};
  for (auto& g : getters) {
    Accessor* acc = new Accessor;
    I.link(acc, G_ACC);
    acc->get = ov(I.new_native((std::string("get ") + g.name).c_str(), regexp_flag, 0, reinterpret_cast<void*>(static_cast<std::intptr_t>(g.flag))));
    I.set_data(I.regexp_proto, I.intern_ascii(g.name), mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }
  Accessor* acc = new Accessor;
  I.link(acc, G_ACC);
  acc->get = ov(I.new_native("get [Symbol.species]", [](State&, const CallArgs& a, void*) { return NRes::ret(a.this_val); }, 0));
  I.add_prop(ctor, I.sym_species, mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  I.set_data(I.generics, "isRegExpObject", ov(I.new_native("isRegExpObject", regexp_is, 1)));
  I.set_data(I.generics, "rxSeal", ov(I.new_native("rxSeal", regexp_seal, 0)));
  I.set_data(I.generics, "rxRun", ov(I.new_native("rxRun", regexp_run, 4)));
  I.set_data(I.generics, "rxSplit", ov(I.new_native("rxSplit", regexp_split, 3)));
  I.set_data(I.regexp_proto, "test", ov(I.new_native("test", regexp_test, 1)), P_WRITABLE | P_CONFIG);
}

}  // namespace js
}  // namespace nfcast
