// nfcpoly's JSON document and parser (nfcpoly.hpp, "JSON"), apart from the script values it is converted to: nfcpoly.cpp and
// the compiled Ruby programs' JSON (tests/mrbbc/runtime/mrbrt_json.cpp) include it, each with a copy of its own.
#ifndef NFCPOLY_JSON_HPP
#define NFCPOLY_JSON_HPP
#include "nfcpoly.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nfcpoly {
namespace detail {

// A node is 16 bytes. A container's `end` is the index just past its subtree (so a sibling is one jump away) and `n` its
// element count (pairs for an object: key node, value subtree, key node, ...). A string is `off`/`len` in `bytes`.
struct JNode {
  std::uint8_t t;
  std::uint32_t end;
  union {
    long long i;
    double d;
    struct {
      std::uint32_t off, len;
    } s;
    std::uint64_t n;
  } u;
};

struct JsonDoc {
  long refs = 1;
  std::vector<JNode> nodes;
  std::string bytes;
  static Json make(JsonDoc* d, std::uint32_t n) { return Json(d, n); }
};

namespace {

constexpr int kJsonMaxDepth = 1000;

struct JsonParser {
  enum Mode { Plain, Five, Lines };  // RFC 8259; JSON5; JSON Lines (no line break inside a value)
  std::string_view in;
  std::size_t p = 0;
  JsonDoc* doc;
  std::unordered_map<std::string, std::uint32_t> keys;  // object keys, stored once in doc->bytes
  std::string tmp;
  Mode mode = Plain;
  // when given: the integers past 64 bits, which are doubles in the document, by their node, as their text
  std::vector<std::pair<std::uint32_t, std::string>>* wide = nullptr;

  [[noreturn]] void fail(const std::string& what, std::size_t at) {
    std::size_t line = 1, col = 1;
    for (std::size_t k = 0; k < at && k < in.size(); ++k) {
      if (in[k] == '\n') {
        ++line;
        col = 1;
      } else {
        ++col;
      }
    }
    throw JsonError("JSON: " + what + " at line " + std::to_string(line) + ", column " + std::to_string(col));
  }
  [[noreturn]] void unexpected() {
    if (p >= in.size()) fail("unexpected end of input", p);
    unsigned char c = static_cast<unsigned char>(in[p]);
    std::string shown = c >= 0x20 && c < 0x7f ? std::string("'") + static_cast<char>(c) + "'" : "byte " + std::to_string(c);
    fail("unexpected " + shown, p);
  }
  void ws() {
    for (;;) {
      while (p < in.size() && (in[p] == ' ' || in[p] == '\t' || in[p] == '\r' || (in[p] == '\n' && mode != Lines))) ++p;
      if (mode != Five || p >= in.size()) return;
      std::size_t n = five_space(p);
      if (n) {
        p += n;
        continue;
      }
      if (in[p] == '/' && p + 1 < in.size() && in[p + 1] == '/') {  // a comment to the end of the line
        while (p < in.size() && in[p] != '\n' && five_line_end(p) == 0) ++p;
        continue;
      }
      if (in[p] == '/' && p + 1 < in.size() && in[p + 1] == '*') {
        std::size_t e = in.find("*/", p + 2);
        if (e == std::string_view::npos) fail("unterminated comment", p);
        p = e + 2;
        continue;
      }
      return;
    }
  }
  // JSON5's other white space at q: \v, \f, and Unicode's (U+00A0, U+FEFF, U+1680, U+2000..U+200A, U+2028, U+2029,
  // U+202F, U+205F, U+3000). The length in bytes, or 0.
  std::size_t five_space(std::size_t q) const {
    auto at = [&](std::size_t k) { return k < in.size() ? static_cast<unsigned char>(in[k]) : 0u; };
    unsigned a = at(q), b = at(q + 1), c = at(q + 2);
    if (a == '\v' || a == '\f') return 1;
    if (a == 0xc2 && b == 0xa0) return 2;
    if (a == 0xef && b == 0xbb && c == 0xbf) return 3;
    if (a == 0xe1 && b == 0x9a && c == 0x80) return 3;
    if (a == 0xe2 && b == 0x80 && ((c >= 0x80 && c <= 0x8a) || c == 0xa8 || c == 0xa9 || c == 0xaf)) return 3;
    if (a == 0xe2 && b == 0x81 && c == 0x9f) return 3;
    if (a == 0xe3 && b == 0x80 && c == 0x80) return 3;
    return 0;
  }
  // A line terminator at q other than \n: \r, U+2028, U+2029. The length, or 0.
  std::size_t five_line_end(std::size_t q) const {
    if (in[q] == '\r') return 1;
    if (q + 2 < in.size() && static_cast<unsigned char>(in[q]) == 0xe2 && static_cast<unsigned char>(in[q + 1]) == 0x80 &&
        (static_cast<unsigned char>(in[q + 2]) == 0xa8 || static_cast<unsigned char>(in[q + 2]) == 0xa9))
      return 3;
    return 0;
  }
  std::uint32_t push(std::uint8_t t) {
    if (doc->nodes.size() >= 0xffffffffu) fail("document too large", p);
    JNode n;
    n.t = t;
    n.end = static_cast<std::uint32_t>(doc->nodes.size() + 1);
    n.u.n = 0;
    doc->nodes.push_back(n);
    return static_cast<std::uint32_t>(doc->nodes.size() - 1);
  }
  static void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xc0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xe0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
      out += static_cast<char>(0xf0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out += static_cast<char>(0x80 | (cp & 0x3f));
    }
  }
  int hex4(std::size_t at) {
    if (at + 4 > in.size()) fail("unexpected end of input in a \\u escape", in.size());
    int v = 0;
    for (std::size_t k = at; k < at + 4; ++k) {
      char c = in[k];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) fail("bad \\u escape", k);
      v = v * 16 + d;
    }
    return v;
  }
  // The length of the UTF-8 sequence at q (1..4), or 0 when it is not valid UTF-8.
  static int utf8_len(std::string_view s, std::size_t q) {
    unsigned char c = static_cast<unsigned char>(s[q]);
    int n;
    unsigned cp;
    if (c < 0x80) return 1;
    if (c >= 0xc2 && c <= 0xdf) n = 2, cp = c & 0x1f;
    else if (c >= 0xe0 && c <= 0xef) n = 3, cp = c & 0x0f;
    else if (c >= 0xf0 && c <= 0xf4) n = 4, cp = c & 0x07;
    else return 0;
    if (q + n > s.size()) return 0;
    for (int k = 1; k < n; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[q + k]);
      if ((cc & 0xc0) != 0x80) return 0;
      cp = (cp << 6) | (cc & 0x3f);
    }
    if ((n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff))) return 0;
    return n;
  }
  // The string at p (on the '"', or in JSON5 also a '\''), decoded into tmp.
  void string_body() {
    char q = in[p];
    std::size_t start = p++;
    tmp.clear();
    for (;;) {
      std::size_t run = p;  // copy plain runs in one go
      while (p < in.size() && in[p] != q && in[p] != '\\' && static_cast<unsigned char>(in[p]) >= 0x20 &&
             static_cast<unsigned char>(in[p]) < 0x80)
        ++p;
      tmp.append(in.data() + run, p - run);
      if (p >= in.size()) fail("unterminated string", start);
      unsigned char c = static_cast<unsigned char>(in[p]);
      if (c == static_cast<unsigned char>(q)) {
        ++p;
        return;
      }
      if (c < 0x20 && mode == Five && c != '\n' && c != '\r') {  // JSON5: only line terminators must be escaped
        tmp += static_cast<char>(c);
        ++p;
        continue;
      }
      if (c < 0x20) fail("control character in a string", p);
      if (c >= 0x80) {
        int n = utf8_len(in, p);
        if (!n) fail("invalid UTF-8 in a string", p);
        tmp.append(in.data() + p, static_cast<std::size_t>(n));
        p += static_cast<std::size_t>(n);
        continue;
      }
      // a backslash
      if (p + 1 >= in.size()) fail("unterminated string", start);
      char e = in[p + 1];
      p += 2;
      switch (e) {
        case '"': tmp += '"'; break;
        case '\\': tmp += '\\'; break;
        case '/': tmp += '/'; break;
        case 'b': tmp += '\b'; break;
        case 'f': tmp += '\f'; break;
        case 'n': tmp += '\n'; break;
        case 'r': tmp += '\r'; break;
        case 't': tmp += '\t'; break;
        case '\'':
          if (mode != Five) fail("bad escape '\\''", p - 2);
          tmp += '\'';
          break;
        case 'u': {
          unsigned cp = static_cast<unsigned>(hex4(p));
          p += 4;
          if (cp >= 0xd800 && cp <= 0xdbff && p + 6 <= in.size() && in[p] == '\\' && in[p + 1] == 'u') {
            unsigned lo = static_cast<unsigned>(hex4(p + 2));
            if (lo >= 0xdc00 && lo <= 0xdfff) {
              cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
              p += 6;
            }
          }
          if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;  // a lone surrogate
          put_utf8(tmp, cp);
          break;
        }
        default:
          if (mode != Five) fail(std::string("bad escape '\\") + e + "'", p - 2);
          five_escape(e);
      }
    }
  }
  // JSON5's escapes beyond JSON's, after the backslash and E (p is past E): \v, \0, \xHH, a line continuation, and any
  // other character standing for itself (but not a digit 1-9).
  void five_escape(char e) {
    std::size_t at = p - 2;
    unsigned char u = static_cast<unsigned char>(e);
    if (e == 'v') {
      tmp += '\v';
    } else if (e == '0') {
      if (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad escape '\\0' before a digit", at);
      tmp += '\0';
    } else if (e == 'x') {
      int v = 0;
      for (int k = 0; k < 2; ++k, ++p) {
        char c = p < in.size() ? in[p] : 0;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) fail("bad \\x escape", at);
        v = v * 16 + d;
      }
      put_utf8(tmp, static_cast<unsigned>(v));
    } else if (e == '\n') {
    } else if (e == '\r') {
      if (p < in.size() && in[p] == '\n') ++p;
    } else if (e >= '1' && e <= '9') {
      fail(std::string("bad escape '\\") + e + "'", at);
    } else if (u >= 0x80) {  // a character of several bytes: U+2028 and U+2029 continue the line, others stand for themselves
      --p;
      int n = utf8_len(in, p);
      if (!n) fail("invalid UTF-8 in a string", p);
      if (five_line_end(p) != 3) tmp.append(in.data() + p, static_cast<std::size_t>(n));
      p += static_cast<std::size_t>(n);
    } else {
      tmp += e;
    }
  }
  // A JSON5 member name without quotes: an ECMAScript IdentifierName (letters, digits, $, _, \uXXXX escapes and any
  // character beyond ASCII), decoded into tmp.
  void identifier() {
    std::size_t start = p;
    tmp.clear();
    while (p < in.size()) {
      unsigned char c = static_cast<unsigned char>(in[p]);
      if (std::isalpha(c) || c == '$' || c == '_' || (p > start && std::isdigit(c))) {
        tmp += static_cast<char>(c);
        ++p;
      } else if (c == '\\' && p + 1 < in.size() && in[p + 1] == 'u') {
        put_utf8(tmp, static_cast<unsigned>(hex4(p + 2)));
        p += 6;
      } else if (c >= 0x80 && !five_space(p)) {
        int n = utf8_len(in, p);
        if (!n) fail("invalid UTF-8 in a name", p);
        tmp.append(in.data() + p, static_cast<std::size_t>(n));
        p += static_cast<std::size_t>(n);
      } else {
        break;
      }
    }
    if (p == start) unexpected();
  }
  void string_node(bool key) {
    string_body();
    tmp_node(key);
  }
  void tmp_node(bool key) {  // a string node holding tmp
    std::uint32_t n = push(Json::Str);
    std::uint32_t off;
    if (key) {
      auto it = keys.find(tmp);
      if (it != keys.end()) {
        off = it->second;
      } else {
        off = static_cast<std::uint32_t>(doc->bytes.size());
        doc->bytes += tmp;
        keys.emplace(tmp, off);
      }
    } else {
      off = static_cast<std::uint32_t>(doc->bytes.size());
      doc->bytes += tmp;
    }
    if (doc->bytes.size() > 0xffffffffu) fail("document too large", p);
    doc->nodes[n].u.s.off = off;
    doc->nodes[n].u.s.len = static_cast<std::uint32_t>(tmp.size());
  }
  void number() {
    if (mode == Five) return number5();
    std::size_t start = p;
    bool real = false;
    if (in[p] == '-') ++p;
    if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
    if (in[p] == '0') {
      ++p;
    } else {
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    if (p < in.size() && in[p] == '.') {
      real = true;
      ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    if (p < in.size() && (in[p] == 'e' || in[p] == 'E')) {
      real = true;
      ++p;
      if (p < in.size() && (in[p] == '+' || in[p] == '-')) ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    std::string text(in.data() + start, p - start);
    if (!real) {
      errno = 0;
      char* e = nullptr;
      long long v = std::strtoll(text.c_str(), &e, 10);
      if (errno == 0) {
        std::uint32_t n = push(Json::Int);
        doc->nodes[n].u.i = v;
        return;
      }
    }
    std::uint32_t n = push(Json::Num);
    doc->nodes[n].u.d = std::strtod(text.c_str(), nullptr);
    if (!real && wide != nullptr) wide->emplace_back(n, text);
  }
  // A JSON5 number: a sign (+ too), Infinity, NaN, hexadecimal 0x..., a decimal point with no digits before or after it.
  void number5() {
    std::size_t start = p;
    bool neg = false;
    if (in[p] == '+' || in[p] == '-') neg = in[p++] == '-';
    auto word = [&](const char* w) {
      std::size_t n = std::strlen(w);
      if (in.substr(p, n) != w) return false;
      p += n;
      return true;
    };
    if (word("Infinity")) {
      doc->nodes[push(Json::Num)].u.d = neg ? -HUGE_VAL : HUGE_VAL;
      return;
    }
    if (word("NaN")) {
      doc->nodes[push(Json::Num)].u.d = std::nan("");
      return;
    }
    if (p + 1 < in.size() && in[p] == '0' && (in[p + 1] == 'x' || in[p + 1] == 'X')) {
      p += 2;
      std::size_t d0 = p;
      while (p < in.size() && std::isxdigit(static_cast<unsigned char>(in[p]))) ++p;
      if (p == d0) fail("bad number", start);
      std::string digits(in.data() + d0, p - d0);
      errno = 0;
      unsigned long long u = std::strtoull(digits.c_str(), nullptr, 16);
      bool fits = errno == 0 && (neg ? u <= 0x8000000000000000ull : u <= 0x7fffffffffffffffull);
      if (fits) {
        doc->nodes[push(Json::Int)].u.i = neg ? static_cast<long long>(0 - u) : static_cast<long long>(u);
      } else {
        double d = std::strtod(("0x" + digits).c_str(), nullptr);
        doc->nodes[push(Json::Num)].u.d = neg ? -d : d;
      }
      return;
    }
    std::size_t d0 = p;
    bool real = false;
    while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    std::size_t whole = p - d0;
    if (whole > 1 && in[d0] == '0') fail("bad number (a leading zero)", start);
    std::size_t frac = 0;
    if (p < in.size() && in[p] == '.') {
      real = true;
      ++p;
      std::size_t f0 = p;
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
      frac = p - f0;
    }
    if (whole + frac == 0) fail("bad number", start);
    if (p < in.size() && (in[p] == 'e' || in[p] == 'E')) {
      real = true;
      ++p;
      if (p < in.size() && (in[p] == '+' || in[p] == '-')) ++p;
      if (p >= in.size() || !std::isdigit(static_cast<unsigned char>(in[p]))) fail("bad number", start);
      while (p < in.size() && std::isdigit(static_cast<unsigned char>(in[p]))) ++p;
    }
    std::string text = (neg ? "-" : "") + std::string(in.data() + d0, p - d0);
    if (!real) {
      errno = 0;
      long long v = std::strtoll(text.c_str(), nullptr, 10);
      if (errno == 0) {
        doc->nodes[push(Json::Int)].u.i = v;
        return;
      }
    }
    doc->nodes[push(Json::Num)].u.d = std::strtod(text.c_str(), nullptr);
  }
  void literal(const char* word, std::uint8_t t) {
    std::size_t len = std::strlen(word);
    if (in.substr(p, len) != word) unexpected();
    p += len;
    push(t);
  }
  void value(int depth) {
    ws();
    if (p >= in.size()) unexpected();
    char c = in[p];
    if (c == '{' || c == '[') {
      if (depth >= kJsonMaxDepth) fail("nested too deeply", p);
      bool obj = c == '{';
      std::uint32_t self = push(obj ? Json::Obj : Json::Arr);
      ++p;
      std::uint64_t count = 0;
      ws();
      if (p < in.size() && in[p] == (obj ? '}' : ']')) {
        ++p;
      } else {
        for (;;) {
          if (obj) {
            ws();
            if (p < in.size() && (in[p] == '"' || (mode == Five && in[p] == '\''))) {
              string_node(true);
            } else if (mode == Five) {
              identifier();
              tmp_node(true);
            } else {
              unexpected();
            }
            ws();
            if (p >= in.size() || in[p] != ':') unexpected();
            ++p;
          }
          value(depth + 1);
          ++count;
          ws();
          if (p < in.size() && in[p] == ',') {
            ++p;
            if (mode == Five) {  // a trailing comma
              ws();
              if (p < in.size() && in[p] == (obj ? '}' : ']')) {
                ++p;
                break;
              }
            }
            continue;
          }
          if (p < in.size() && in[p] == (obj ? '}' : ']')) {
            ++p;
            break;
          }
          unexpected();
        }
      }
      doc->nodes[self].u.n = count;
      doc->nodes[self].end = static_cast<std::uint32_t>(doc->nodes.size());
    } else if (c == '"' || (mode == Five && c == '\'')) {
      string_node(false);
    } else if (c == '-' || (c >= '0' && c <= '9') || (mode == Five && (c == '+' || c == '.' || c == 'I' || c == 'N'))) {
      number();
    } else if (c == 't') {
      literal("true", Json::True);
    } else if (c == 'f') {
      literal("false", Json::False);
    } else if (c == 'n') {
      literal("null", Json::Null);
    } else {
      unexpected();
    }
  }
};

void json_quote(std::string& out, std::string_view s) {
  static const char hex[] = "0123456789abcdef";
  out += '"';
  std::size_t run = 0;
  for (std::size_t k = 0; k < s.size(); ++k) {
    unsigned char c = static_cast<unsigned char>(s[k]);
    if (c >= 0x20 && c != '"' && c != '\\') continue;
    out.append(s.data() + run, k - run);
    run = k + 1;
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        out += "\\u00";
        out += hex[c >> 4];
        out += hex[c & 15];
    }
  }
  out.append(s.data() + run, s.size() - run);
  out += '"';
}

}  // namespace
}  // namespace detail
}  // namespace nfcpoly
#endif
