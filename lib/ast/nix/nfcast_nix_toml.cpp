// builtins.fromTOML: TOML 1.0, as strict as Nix's parser. Dates need the experimental feature parse-toml-timestamps, as there.
#include <charconv>
#include <cmath>

#include "nfcast_nix.hpp"

namespace nfcast::nix {

namespace {
struct T {
  const Str &s;
  size_t p = 0;
  // how a table came to be, in its Json's unused number: by a longer [header], by its own, by dotted keys, or inline; what is inline (arrays
  // too) cannot be added to
  enum { Implicit, Header, Dotted, Inline };
  [[noreturn]] void fail(const Str &m) {
    size_t l = 1;
    for (size_t i = 0; i < p && i < s.size(); i++) l += s[i] == '\n';
    throw Error("line " + std::to_string(l) + ": " + m);
  }
  char c(size_t o = 0) const { return p + o < s.size() ? s[p + o] : '\0'; }
  void sp() { while (c() == ' ' || c() == '\t') p++; }
  bool lineEnd() const { return p >= s.size() || c() == '\n' || (c() == '\r' && c(1) == '\n'); }
  void take(Str &r) {   // one character of a string or comment: valid UTF-8 and no control character but a tab
    unsigned char x = (unsigned char)c();
    size_t n = x < 0x80 ? 1 : x >= 0xc2 && x < 0xe0 ? 2 : x >= 0xe0 && x < 0xf0 ? 3 : x >= 0xf0 && x < 0xf5 ? 4 : 0;
    unsigned char y = (unsigned char)c(1);
    bool ok = n && !(x < 0x20 && x != '\t') && x != 0x7f;
    for (size_t i = 1; i < n; i++) ok = ok && ((unsigned char)c(i) & 0xc0) == 0x80;
    if (!ok || (x == 0xe0 && y < 0xa0) || (x == 0xed && y >= 0xa0) || (x == 0xf0 && y < 0x90) || (x == 0xf4 && y >= 0x90)) fail("invalid character");
    r.append(s, p, n);
    p += n;
  }
  void comment() {
    Str skip;
    if (c() == '#')
      while (!lineEnd()) take(skip);
  }
  void lines() {   // white space, comments and line ends
    for (;;) {
      sp(), comment();
      if (c() == '\n') p++;
      else if (c() == '\r' && c(1) == '\n') p += 2;
      else return;
    }
  }
  void eol() {
    sp(), comment();
    if (p >= s.size()) return;
    if (c() == '\r' && c(1) == '\n') p += 2;
    else if (c() == '\n') p++;
    else fail("expected the end of the line");
  }
  void utf8(Str &r, unsigned v) {
    if (v > 0x10ffff || (v >= 0xd800 && v < 0xe000)) fail("invalid Unicode escape");
    if (v < 0x80) r += (char)v;
    else if (v < 0x800) (r += (char)(0xc0 | v >> 6)) += (char)(0x80 | (v & 63));
    else if (v < 0x10000) ((r += (char)(0xe0 | v >> 12)) += (char)(0x80 | (v >> 6 & 63))) += (char)(0x80 | (v & 63));
    else (((r += (char)(0xf0 | v >> 18)) += (char)(0x80 | (v >> 12 & 63))) += (char)(0x80 | (v >> 6 & 63))) += (char)(0x80 | (v & 63));
  }
  Str str(bool isKey = false) {
    char q = c();
    bool multi = !isKey && c(1) == q && c(2) == q;
    p += multi ? 3 : 1;
    if (multi) {
      if (c() == '\r' && c(1) == '\n') p += 2;
      else if (c() == '\n') p++;
    }
    Str r;
    for (;;) {
      if (p >= s.size()) fail("unterminated string");
      if (c() == q) {
        if (!multi) {
          p++;
          return r;
        }
        if (c(1) == q && c(2) == q) {
          for (int i = 0; i < 2 && c(3) == q; i++) r += q, p++;   // up to two quotes may stand before the end
          p += 3;
          return r;
        }
      }
      if (!multi && c() == '\n') fail("line end in a string");
      if (c() == '\\' && q == '"') {
        p++;
        char e = c();
        p++;
        switch (e) {
          case 'b': r += '\b'; break;
          case 't': r += '\t'; break;
          case 'n': r += '\n'; break;
          case 'f': r += '\f'; break;
          case 'r': r += '\r'; break;
          case '"': r += '"'; break;
          case '\\': r += '\\'; break;
          case 'u':
          case 'U': {
            size_t n = e == 'u' ? 4 : 8;
            unsigned v = 0;
            auto x = std::from_chars(s.data() + p, s.data() + std::min(p + n, s.size()), v, 16);
            if (x.ptr != s.data() + p + n) fail("invalid Unicode escape");
            p += n;
            utf8(r, v);
            break;
          }
          default:
            p--;
            if (multi) sp();
            if (!multi || !lineEnd() || p >= s.size()) fail("invalid escape");
            while (c() == ' ' || c() == '\t' || (p < s.size() && lineEnd())) p++;
        }
      } else if (multi && lineEnd()) {
        if (c() == '\r') r += '\r', p++;
        r += '\n', p++;
      } else take(r);
    }
  }
  static bool bare(char x) { return isalnum((unsigned char)x) || x == '_' || x == '-'; }
  Strs key() {
    Strs r;
    for (;;) {
      sp();
      if (c() == '"' || c() == '\'') r.push_back(str(true));
      else {
        size_t b = p;
        while (bare(c())) p++;
        if (p == b) fail("expected a key");
        r.push_back(s.substr(b, p - b));
      }
      sp();
      if (c() != '.') return r;
      p++;
    }
  }
  Json *step(Json *t, const Str &k, bool dotted) {   // into a table, or the last table of an array of tables
    bool made = !t->o.count(k);
    Json *n = &t->o[k];
    if (made) *n = Json::object(), n->i = dotted ? Dotted : Implicit;
    if (!dotted && n->kind == Json::Array && n->i != Inline) n = &n->a.back();
    if (n->kind != Json::Object || n->i == Inline || (dotted && n->i != Dotted)) fail("'" + k + "' is not a table that can be extended");
    return n;
  }
  void assign(Json *t) {
    Strs k = key();
    if (c() != '=') fail("expected '='");
    p++;
    sp();
    for (size_t i = 0; i + 1 < k.size(); i++) t = step(t, k[i], true);
    if (t->o.count(k.back())) fail("duplicate key '" + k.back() + "'");
    Json v = val();
    if (v.kind == Json::Object || v.kind == Json::Array) v.i = Inline;
    t->o[k.back()] = std::move(v);
  }
  // --- numbers and dates ---
  static bool digit(char x) { return x >= '0' && x <= '9'; }
  int two() {   // digits
    if (!digit(c()) || !digit(c(1))) fail("invalid date or time");
    p += 2;
    return (s[p - 2] - '0') * 10 + s[p - 1] - '0';
  }
  void sep(char x) {
    if (c() != x) fail(Str("expected '") + x + "' in a date or time");
    p++;
  }
  Str time() {
    size_t b = p;
    int h = two();
    sep(':');
    int m = two();
    sep(':');
    if (h > 23 || m > 59 || two() > 60) fail("invalid time");
    Str r = s.substr(b, 8), f;
    if (c() != '.') return r;
    p++;
    if (!digit(c())) fail("invalid time");
    for (; digit(c()); p++) f += c();
    f.resize(9, '0');
    while (f.size() && !f.compare(f.size() - 3, 3, "000")) f.resize(f.size() - 3);   // milliseconds, microseconds or nanoseconds
    return f.empty() ? r : r + "." + f;
  }
  // a date with or without a time and an offset, or a time
  Str timestamp() {
    if (c(2) == ':') return time();
    size_t b = p;
    int y = two() * 100;
    y += two();
    sep('-');
    int m = two();
    sep('-');
    int d = two();
    static const int days[]{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12 || d < 1 || d > days[m - 1] + (m == 2 && y % 4 == 0 && (y % 100 || y % 400 == 0))) fail("invalid date");
    Str r = s.substr(b, 10);
    if (c() != 'T' && c() != 't' && !(c() == ' ' && digit(c(1)))) return r;
    p++;
    r += "T" + time();
    if (c() == 'Z' || c() == 'z') return p++, r + "Z";
    if (c() != '+' && c() != '-') return r;
    char sign = c();
    p++;
    int oh = two();
    sep(':');
    int om = two();
    if (oh > 24 || om > 60) fail("invalid offset of a time");
    if (om == 60) oh++, om = 0;
    if (!oh && !om) return r + "Z";
    char o[16];
    snprintf(o, sizeof o, "%c%02d:%02d", sign, oh, om);
    return r + o;
  }
  bool word(const char *w) {
    if (s.compare(p, strlen(w), w)) return false;
    p += strlen(w);
    return true;
  }
  Str digits(int base) {   // with "_" between them
    Str r;
    auto is = [&](char x) { return base == 16 ? isxdigit((unsigned char)x) != 0 : x >= '0' && x < '0' + base; };
    if (!is(c())) fail("expected a digit");
    while (is(c()) || c() == '_') {
      if (c() != '_') r += c();
      else if (!is(c(1))) fail("'_' must be between digits");
      p++;
    }
    return r;
  }
  Json number() {
    if (word("inf") || word("+inf")) return Json(INFINITY);
    if (word("-inf")) return Json(-INFINITY);
    if (word("nan") || word("+nan")) return Json((double)NAN);
    if (word("-nan")) return Json(-(double)NAN);
    int base = c() != '0' ? 10 : c(1) == 'x' ? 16 : c(1) == 'o' ? 8 : c(1) == 'b' ? 2 : 10;
    size_t b = p;
    Str t;
    if (base != 10) p += 2;
    else if (c() == '+' || c() == '-') t = c() == '-' ? "-" : "", p++;
    if (base == 10 && !digit(c())) fail("expected a value");
    if (base == 10 && c() == '0' && (digit(c(1)) || c(1) == '_')) fail("a number cannot start with '0'");
    t += digits(base);
    bool real = false;
    if (base == 10 && c() == '.') p++, t += "." + digits(10), real = true;
    if (base == 10 && (c() == 'e' || c() == 'E')) {
      t += 'e', p++, real = true;
      if (c() == '+' || c() == '-') t += c(), p++;
      t += digits(10);
    }
    if (real) {
      double d = strtod(t.c_str(), nullptr);
      if (std::isinf(d)) fail("number '" + t + "' is out of range");
      return Json(d);
    }
    int64_t i;
    if (std::from_chars(t.data(), t.data() + t.size(), i, base).ec != std::errc()) fail("integer '" + s.substr(b, p - b) + "' is out of range");
    return Json(i);
  }
  Json val() {
    char x = c();
    if (x == '"' || x == '\'') return Json(str());
    if (x == '[') {
      Json j = Json::array();
      p++;
      for (;;) {
        lines();
        if (c() == ']') break;
        j.a.push_back(val());
        lines();
        if (c() == ',') p++;
        else if (c() != ']') fail("expected ',' or ']'");
      }
      p++;
      return j;
    }
    if (x == '{') {
      Json j = Json::object();
      p++;
      sp();
      while (c() != '}') {
        assign(&j);
        sp();
        if (c() == '}') break;
        if (c() != ',') fail("expected ',' or '}'");
        p++, sp();
        if (c() == '}') fail("expected a key");
      }
      p++;
      return j;
    }
    if (word("true")) return Json(true);
    if (word("false")) return Json(false);
    if (digit(x) && digit(c(1)) && (c(2) == ':' || (digit(c(2)) && digit(c(3)) && c(4) == '-'))) {
      Json j = Json::object();
      j["_type"] = "timestamp", j["value"] = timestamp();
      if (!interp->host.on("parse-toml-timestamps")) throw Error("Dates and times are not supported");
      return j;
    }
    return number();
  }
  Json parse() {
    Json root = Json::object();
    Json *cur = &root;
    if (startsWith(s, "\xef\xbb\xbf")) p = 3;
    for (;;) {
      lines();
      if (p >= s.size()) return root;
      if (c() == '[') {
        bool arr = c(1) == '[';
        p += arr ? 2 : 1;
        Strs k = key();
        if (c() != ']' || (arr && c(1) != ']')) fail("expected ']'");
        p += arr ? 2 : 1;
        eol();
        cur = &root;
        for (size_t i = 0; i + 1 < k.size(); i++) cur = step(cur, k[i], false);
        bool made = !cur->o.count(k.back());
        Json &n = cur->o[k.back()];
        if (arr) {
          if (made) n = Json::array();
          if (n.kind != Json::Array || n.i == Inline) fail("'" + k.back() + "' is not an array of tables");
          n.a.push_back(Json::object());
          cur = &n.a.back();
        } else {
          if (made) n = Json::object();
          if (n.kind != Json::Object || n.i != Implicit) fail("'" + k.back() + "' is defined twice");
          cur = &n;
        }
        cur->i = Header;
      } else {
        assign(cur);
        eol();
      }
    }
  }
};
}  // namespace
void tomlToValue(const Str &text, Value &v) { jsonToValue(T{text}.parse(), v); }

}  // namespace nfcast::nix
