// Text, files and JSON for the Nix interpreter and for its hosts (docs/notes/nfcast-nix.md).
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstring>

#include "nfcast_nix.hpp"

namespace nfcast::nix {
void sysErr(const Str &what) { throw Error(what + ": " + strerror(errno)); }
Strs splitStr(std::string_view s, char sep) {
  Strs r;
  for (size_t p = 0;;) {
    size_t e = s.find(sep, p);
    r.emplace_back(s.substr(p, e == s.npos ? s.npos : e - p));
    if (e == s.npos) return r;
    p = e + 1;
  }
}
Str joinStr(const Str &sep, const Strs &v) {
  Str r;
  for (size_t i = 0; i < v.size(); i++) r += (i ? sep : "") + v[i];
  return r;
}
Str trim(std::string_view s) {
  size_t a = s.find_first_not_of(" \t\n\r");
  if (a == s.npos) return "";
  return Str(s.substr(a, s.find_last_not_of(" \t\n\r") - a + 1));
}
bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool endsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }
Str replaceAll(Str s, const Str &from, const Str &to) {
  if (from.empty()) return s;
  for (size_t p = 0; (p = s.find(from, p)) != Str::npos; p += to.size()) s.replace(p, from.size(), to);
  return s;
}
static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
Str readFile(const Str &path) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) sysErr("opening file '" + path + "'");
  struct stat st;
  Str r;
  if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
    close(fd);
    throw Error("reading file '" + path + "': Is a directory");
  }
  r.reserve((size_t)st.st_size + 1);
  char buf[65536];
  ssize_t n;
  while ((n = read(fd, buf, sizeof buf)) > 0) r.append(buf, (size_t)n);
  close(fd);
  if (n < 0) sysErr("reading file '" + path + "'");
  return r;
}
bool exists(const Str &path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0;
}
bool isDir(const Str &path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
Str readLink(const Str &path) {
  char b[PATH_MAX];
  ssize_t n = readlink(path.c_str(), b, sizeof b);
  if (n < 0) sysErr("reading symbolic link '" + path + "'");
  return Str(b, (size_t)n);
}
Str canonPath(std::string_view path) {
  std::vector<std::string_view> parts;
  size_t p = 0;
  while (p < path.size()) {
    size_t e = path.find('/', p);
    if (e == path.npos) e = path.size();
    auto c = path.substr(p, e - p);
    if (c == "..") {
      if (!parts.empty()) parts.pop_back();
    } else if (!c.empty() && c != ".") parts.push_back(c);
    p = e + 1;
  }
  Str r;
  for (auto &c : parts) (r += '/') += c;
  return r.empty() ? "/" : r;
}
Str baseName(std::string_view p) {
  if (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
  size_t s = p.rfind('/');
  return Str(s == p.npos ? p : p.substr(s + 1));
}
Str dirName(std::string_view p) {
  size_t s = p.rfind('/');
  return s == p.npos ? "." : s == 0 ? "/" : Str(p.substr(0, s));
}
Strs listDir(const Str &path) {
  DIR *d = opendir(path.c_str());
  if (!d) sysErr("opening directory '" + path + "'");
  Strs r;
  while (dirent *e = readdir(d)) {
    Str n = e->d_name;
    if (n != "." && n != "..") r.push_back(n);
  }
  closedir(d);
  std::sort(r.begin(), r.end());
  return r;
}
static bool isUtf8(std::string_view s) {
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
    if (!n || i + n > s.size()) return false;
    for (size_t k = 1; k < n; k++)
      if (((unsigned char)s[i + k] & 0xc0) != 0x80) return false;
    unsigned char d = n > 1 ? (unsigned char)s[i + 1] : 0;
    if ((c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0) || (c == 0xf0 && d < 0x90) || (c == 0xf4 && d >= 0x90)) return false;
    i += n;
  }
  return true;
}
void jsonQuote(Str &out, std::string_view s) {
  if (!isUtf8(s)) throw Error("JSON serialization error: invalid UTF-8 in '" + Str(s.substr(0, 100)) + "'");
  out += '"';
  char b[8];
  for (unsigned char c : s) switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 32) snprintf(b, sizeof b, "\\u%04x", c), out += b;
        else out += (char)c;
    }
  out += '"';
}
Str jsonFloat(double d) {
  if (!std::isfinite(d)) return "null";
  char b[64];
  auto r = std::to_chars(b, b + sizeof b, d);
  Str s(b, r.ptr);
  // nlohmann::json's layout: plain digits for values from 1e-4 up to 1e15, and always a '.' or an exponent
  double a = std::fabs(d);
  if (a != 0 && (a >= 1e15 || a < 1e-4)) {
    r = std::to_chars(b, b + sizeof b, d, std::chars_format::scientific);
    s.assign(b, r.ptr);
  } else {
    r = std::to_chars(b, b + sizeof b, d, std::chars_format::fixed);
    s.assign(b, r.ptr);
    if (s.find('.') == Str::npos) s += ".0";
  }
  return s;
}
const Str &Json::str(const Str &k) const {
  auto *j = get(k);
  if (!j || j->kind != String) throw Error("JSON object lacks the string member '" + k + "'");
  return j->s;
}
Str Json::strOr(const Str &k, const Str &def) const {
  auto *j = get(k);
  return j && j->kind == String ? j->s : def;
}
Str Json::dump(int ind, int lv) const {
  Str r;
  Str nl = ind < 0 ? "" : "\n" + Str((size_t)(ind * (lv + 1)), ' ');
  Str end = ind < 0 ? "" : "\n" + Str((size_t)(ind * lv), ' ');
  switch (kind) {
    case Null: return "null";
    case Bool: return b ? "true" : "false";
    case Int: return std::to_string(i);
    case Float: return jsonFloat(d);
    case String: jsonQuote(r, s); return r;
    case Array:
      if (a.empty()) return "[]";
      for (auto &e : a) r += (r.empty() ? "[" : ",") + nl + e.dump(ind, lv + 1);
      return r + end + "]";
    case Object:
      if (o.empty()) return "{}";
      for (auto &[k, e] : o) {
        r += (r.empty() ? "{" : ",") + nl;
        jsonQuote(r, k);
        r += (ind < 0 ? ":" : ": ") + e.dump(ind, lv + 1);
      }
      return r + end + "}";
  }
  return r;
}
namespace {
struct JP {
  std::string_view s;
  size_t p = 0;
  int depth = 0;
  [[noreturn]] void fail(const char *m) { throw Error("error parsing JSON at byte " + std::to_string(p) + ": " + m); }
  void ws() { while (p < s.size() && strchr(" \t\r\n", s[p]) && s[p]) p++; }
  static void utf8(Str &r, unsigned c) {
    if (c < 0x80) r += (char)c;
    else if (c < 0x800) (r += (char)(0xc0 | c >> 6)) += (char)(0x80 | (c & 63));
    else if (c < 0x10000) ((r += (char)(0xe0 | c >> 12)) += (char)(0x80 | (c >> 6 & 63))) += (char)(0x80 | (c & 63));
    else (((r += (char)(0xf0 | c >> 18)) += (char)(0x80 | (c >> 12 & 63))) += (char)(0x80 | (c >> 6 & 63))) += (char)(0x80 | (c & 63));
  }
  unsigned hex4() {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
      int h = p < s.size() ? hexVal(s[p++]) : -1;
      if (h < 0) fail("bad \\u escape");
      v = v * 16 + (unsigned)h;
    }
    return v;
  }
  Str str() {
    Str r;
    for (p++;;) {
      if (p >= s.size()) fail("unterminated string");
      unsigned char c = (unsigned char)s[p++];
      if (c == '"') return r;
      if (c < 32) fail("control character in a string");
      if (c != '\\') { r += (char)c; continue; }
      if (p >= s.size()) fail("unterminated string");
      switch (s[p++]) {
        case 'n': r += '\n'; break;
        case 't': r += '\t'; break;
        case 'r': r += '\r'; break;
        case 'b': r += '\b'; break;
        case 'f': r += '\f'; break;
        case '/': r += '/'; break;
        case '\\': r += '\\'; break;
        case '"': r += '"'; break;
        case 'u': {
          unsigned v = hex4();
          if (v >= 0xd800 && v < 0xdc00) {
            if (s.substr(p, 2) != "\\u") fail("lone surrogate");
            p += 2;
            unsigned w = hex4();
            if (w < 0xdc00 || w > 0xdfff) fail("lone surrogate");
            v = 0x10000 + ((v - 0xd800) << 10) + (w - 0xdc00);
          } else if (v >= 0xdc00 && v < 0xe000) fail("lone surrogate");
          utf8(r, v);
          break;
        }
        default: fail("bad escape");
      }
    }
  }
  Json val() {
    if (++depth > 5000) fail("nested too deeply");
    ws();
    if (p >= s.size()) fail("unexpected end");
    Json j;
    char c = s[p];
    if (c == '{') {
      j.kind = Json::Object;
      p++, ws();
      if (p < s.size() && s[p] == '}') p++;
      else
        for (;;) {
          ws();
          if (p >= s.size() || s[p] != '"') fail("expected a member name");
          Str k = str();
          ws();
          if (p >= s.size() || s[p++] != ':') fail("expected ':'");
          j.o[k] = val();
          ws();
          if (p < s.size() && s[p] == ',') { p++; continue; }
          if (p < s.size() && s[p] == '}') { p++; break; }
          fail("expected ',' or '}'");
        }
    } else if (c == '[') {
      j.kind = Json::Array;
      p++, ws();
      if (p < s.size() && s[p] == ']') p++;
      else
        for (;;) {
          j.a.push_back(val());
          ws();
          if (p < s.size() && s[p] == ',') { p++; continue; }
          if (p < s.size() && s[p] == ']') { p++; break; }
          fail("expected ',' or ']'");
        }
    } else if (c == '"') j = Json(str());
    else if (s.substr(p, 4) == "true") p += 4, j = Json(true);
    else if (s.substr(p, 5) == "false") p += 5, j = Json(false);
    else if (s.substr(p, 4) == "null") p += 4;
    else {
      size_t b = p;
      if (s[p] == '-') p++;
      if (p >= s.size() || !isdigit((unsigned char)s[p])) fail("unexpected character");
      bool fl = false;
      while (p < s.size() && (isdigit((unsigned char)s[p]) || strchr(".eE+-", s[p])) && s[p]) fl |= !isdigit((unsigned char)s[p]), p++;
      auto t = s.substr(b, p - b);
      if (!fl) {
        auto r = std::from_chars(t.data(), t.data() + t.size(), j.i);
        if (r.ec == std::errc()) j.kind = Json::Int;
        else if (t[0] != '-' && [&] { uint64_t u; return std::from_chars(t.data(), t.data() + t.size(), u).ec == std::errc(); }())
          throw Error("unsigned json number " + Str(t) + " outside of Nix integer range");
        else fl = true;
      }
      if (fl) {
        j.kind = Json::Float;
        auto r = std::from_chars(t.data(), t.data() + t.size(), j.d);
        if (r.ptr != t.data() + t.size()) fail("bad number");
      }
    }
    depth--;
    return j;
  }
};
}  // namespace
Json Json::parse(std::string_view s) {
  JP p{s};
  Json j = p.val();
  p.ws();
  if (p.p != s.size()) p.fail("trailing characters");
  return j;
}

}  // namespace nfcast::nix
