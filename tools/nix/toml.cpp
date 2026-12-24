// builtins.fromTOML: TOML 1.0 without dates, as in Nix.
#include <charconv>
#include <cmath>

#include "eval.hpp"

namespace {
struct T {
  const Str &s;
  size_t p = 0;
  std::set<const Json *> closed;   // inline tables and arrays: nothing may be added later
  std::set<const Json *> defined;  // tables with their own [header]
  [[noreturn]] void fail(const Str &m) {
    size_t l = 1;
    for (size_t i = 0; i < p && i < s.size(); i++) l += s[i] == '\n';
    throw Error("line " + std::to_string(l) + ": " + m);
  }
  char c(size_t o = 0) const { return p + o < s.size() ? s[p + o] : '\0'; }
  void sp() { while (c() == ' ' || c() == '\t') p++; }
  void comment() {
    if (c() == '#')
      while (p < s.size() && c() != '\n') p++;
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
  Str str() {
    char q = c();
    bool multi = c(1) == q && c(2) == q;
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
          while (c(3) == q) r += q, p++;   // up to two quotes may stand before the end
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
          case 'e': r += '\033'; break;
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
            if (multi && (e == ' ' || e == '\t' || e == '\n' || e == '\r')) {
              while (p < s.size() && strchr(" \t\r\n", c()) && c()) p++;
              break;
            }
            fail("invalid escape");
        }
      } else r += c(), p++;
    }
  }
  static bool bare(char x) { return isalnum((unsigned char)x) || x == '_' || x == '-'; }
  Strs key() {
    Strs r;
    for (;;) {
      sp();
      if (c() == '"' || c() == '\'') r.push_back(str());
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
  Json *step(Json *t, const Str &k) {   // into a table, or the last table of an array of tables
    Json *n = &t->o[k];
    if (n->kind == Json::Null) n->kind = Json::Object;
    if (n->kind == Json::Array && !n->a.empty() && !closed.count(n)) n = &n->a.back();
    if (n->kind != Json::Object || closed.count(n)) fail("'" + k + "' is not a table that can be extended");
    return n;
  }
  void assign(Json *t) {
    Strs k = key();
    if (c() != '=') fail("expected '='");
    p++;
    sp();
    for (size_t i = 0; i + 1 < k.size(); i++) t = step(t, k[i]);
    if (t->o.count(k.back())) fail("duplicate key '" + k.back() + "'");
    Json v = val();
    Json &d = t->o[k.back()];
    d = std::move(v);
    if (d.kind == Json::Object || d.kind == Json::Array) closed.insert(&d);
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
        lines();
        assign(&j);
        lines();
        if (c() == ',') p++, lines();
        else if (c() != '}') fail("expected ',' or '}'");
      }
      p++;
      return j;
    }
    size_t b = p;
    while (p < s.size() && (isalnum((unsigned char)c()) || strchr("+-._:", c()))) p++;
    Str t = s.substr(b, p - b);
    if (t == "true") return Json(true);
    if (t == "false") return Json(false);
    if (t.empty()) fail("expected a value");
    if (t.size() >= 5 && isdigit((unsigned char)t[0]) && ((t.size() >= 10 && t[4] == '-' && t[7] == '-') || t[2] == ':'))
      fail("dates and times are not supported");
    Str n = replaceAll(t, "_", "");
    bool neg = n[0] == '-';
    Str u = n[0] == '+' || neg ? n.substr(1) : n;
    if (u == "inf") return Json(neg ? -INFINITY : INFINITY);
    if (u == "nan") return Json((double)NAN);
    int base = startsWith(u, "0x") ? 16 : startsWith(u, "0o") ? 8 : startsWith(u, "0b") ? 2 : 10;
    int64_t i;
    Str dig = base == 10 ? u : u.substr(2);
    Str full = (neg ? "-" : "") + dig;
    auto r = std::from_chars(full.data(), full.data() + full.size(), i, base);
    if (r.ec == std::errc() && r.ptr == full.data() + full.size() && !dig.empty()) return Json(i);
    if (r.ec == std::errc::result_out_of_range) fail("integer '" + t + "' is out of range");
    double d;
    full = (neg ? "-" : "") + u;
    auto f = std::from_chars(full.data(), full.data() + full.size(), d);
    if (base == 10 && f.ec == std::errc() && f.ptr == full.data() + full.size()) return Json(d);
    fail("invalid value '" + t + "'");
  }
  Json parse() {
    Json root = Json::object();
    Json *cur = &root;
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
        for (size_t i = 0; i + 1 < k.size(); i++) cur = step(cur, k[i]);
        if (arr) {
          Json &a = cur->o[k.back()];
          if (a.kind == Json::Null) a.kind = Json::Array;
          if (a.kind != Json::Array || closed.count(&a)) fail("'" + k.back() + "' is not an array of tables");
          // the array may move its tables: forget what was known of their addresses
          a.a.push_back(Json::object());
          for (auto &x : a.a) defined.erase(&x);
          cur = &a.a.back();
        } else {
          auto it = cur->o.find(k.back());
          if (it != cur->o.end() && it->second.kind == Json::Array) fail("'" + k.back() + "' is already an array");
          cur = step(cur, k.back());
          if (!defined.insert(cur).second) fail("table '" + k.back() + "' is defined twice");
        }
      } else {
        assign(cur);
        eol();
      }
    }
  }
};
}  // namespace
void tomlToValue(const Str &text, Value &v) { jsonToValue(T{text, 0, {}, {}}.parse(), v); }
