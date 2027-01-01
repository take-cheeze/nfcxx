/* libs: see ext.h. Checks of the library groups, all off unless named: the
   token and directive checks, and the text side of those in libs.inc. */
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>
#include <sstream>

#include "config.h"
#include "ext.h"
#include "tier1_checks.h"

namespace edgtidy {
namespace {

/* ---- text helpers ---- */

bool ident_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

/* The offset of "line:col", or npos for "0:0". */
size_t offset_at(const SourceBuffer &buf, const std::string &at) {
  const unsigned long line = strtoul(at.c_str(), nullptr, 10);
  const size_t colon = at.find(':');
  if (line == 0 || colon == std::string::npos) return std::string::npos;
  return buf.offset_of((uint32_t)line, (uint32_t)strtoul(at.c_str() + colon + 1, nullptr, 10));
}

std::vector<std::string> split(const std::string &s) {
  std::vector<std::string> out;
  size_t from = 0;
  for (size_t at = s.find(';'); at != std::string::npos; at = s.find(';', from)) {
    out.push_back(s.substr(from, at - from));
    from = at + 1;
  }
  out.push_back(s.substr(from));
  return out;
}

/* The numeric literal at `at`; false if there is none. */
bool number_at(const SourceBuffer &buf, size_t at, double *value, bool *is_float) {
  if (at == std::string::npos || at >= buf.text.size()) return false;
  const char *s = buf.text.c_str() + at;
  if (!isdigit((unsigned char)s[0]) && !(s[0] == '.' && isdigit((unsigned char)s[1]))) return false;
  std::string lit;
  for (size_t i = 0; ident_char(s[i]) || s[i] == '.' || s[i] == '\'' ||
                     ((s[i] == '+' || s[i] == '-') && i > 0 && (s[i - 1] == 'e' || s[i - 1] == 'E'));
       ++i) {
    if (s[i] != '\'') lit += s[i];
  }
  const bool hex = lit.size() > 1 && (lit[1] == 'x' || lit[1] == 'X');
  *is_float = lit.find('.') != std::string::npos || (!hex && lit.find_first_of("eE") != std::string::npos);
  *value = *is_float ? strtod(lit.c_str(), nullptr) : (double)strtoull(lit.c_str(), nullptr, 0);
  return true;
}

/* Where a declaration containing `at` starts: after the last ; { } access
   label or template header, past attributes. */
size_t decl_start(const std::string &t, size_t at) {
  size_t s = at;
  int parens = 0, angles = 0;
  while (s > 0) {
    const char c = t[s - 1];
    if (c == ')') ++parens;
    if (c == '(') {
      if (parens == 0) break;
      --parens;
    }
    if (parens == 0) {
      if (c == ';' || c == '{' || c == '}') break;
      if (c == '>' && !(s > 1 && t[s - 2] == '-')) ++angles;
      if (c == '<') --angles;
      if (c == ':' && angles == 0 && !(s > 1 && t[s - 2] == ':') && !(s < t.size() && t[s] == ':')) break;
      if (angles == 0 && s >= 8 && t.compare(s - 8, 8, "template") == 0) {
        /* past `template <...>` */
        int depth = 0;
        for (; s < at; ++s) {
          if (t[s] == '<') ++depth;
          if (t[s] == '>' && --depth == 0) { ++s; break; }
        }
        break;
      }
    }
    --s;
  }
  for (;;) {
    while (s < at && isspace((unsigned char)t[s])) ++s;
    if (t.compare(s, 2, "//") == 0) {
      const size_t nl = t.find('\n', s);
      s = nl == std::string::npos ? at : nl + 1;
    } else if (t.compare(s, 2, "/*") == 0) {
      const size_t end = t.find("*/", s + 2);
      s = end == std::string::npos ? at : end + 2;
    } else if (t.compare(s, 2, "[[") == 0) {
      const size_t end = t.find("]]", s);
      s = end == std::string::npos ? at : end + 2;
    } else if (t.compare(s, 1, "#") == 0) {
      const size_t nl = t.find('\n', s);
      s = nl == std::string::npos ? at : nl + 1;
    } else {
      return std::min(s, at);
    }
  }
}

void move_to(const SourceBuffer &buf, size_t at, Diagnostic &d) {
  const auto it = std::upper_bound(buf.line_offsets.begin(), buf.line_offsets.end(), at);
  const size_t line = (size_t)(it - buf.line_offsets.begin());
  d.line = (uint32_t)line;
  d.col = (uint32_t)(at - buf.line_offsets[line - 1] + 1);
}

bool is_header_file(const std::string &path) {
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos) return false;
  const std::string e = path.substr(dot);
  return e == ".h" || e == ".hh" || e == ".hpp" || e == ".hxx";
}

/* The value `name` is #defined to in this file, or "". */
std::string macro_value(const std::string &text, const char *name) {
  if (text.find(name) == std::string::npos) return std::string();
  std::smatch m;
  const std::regex re(std::string("(^|\\n)[ \\t]*#[ \\t]*define[ \\t]+") + name + "[ \\t]+([^\\r\\n]*)");
  return std::regex_search(text, m, re) ? m[2].str() : std::string();
}

/* ---- the text side of the semantic checks ---- */

/* Scale steps of the factories, Hours to Nanoseconds. */
int rescale(int scale, double factor) {
  static const double step[] = {60, 60, 1000, 1000, 1000};
  const int from = scale;
  while (factor > 1.0 + 1e-9 && scale > 0 && factor >= step[scale - 1] - 1e-9) {
    factor /= step[--scale];
  }
  while (factor < 1.0 - 1e-9 && scale < 5 && factor * step[scale] <= 1.0 + 1e-9) {
    factor *= step[scale++];
  }
  return (factor > 1.0 - 1e-9 && factor < 1.0 + 1e-9 && scale != from) ? scale : -1;
}

/* Is `type` what the MPI datatype `dt` describes? Unknown ones are. */
bool mpi_matches(const std::string &dt, const std::string &type) {
  static const std::unordered_map<std::string, std::string> types = {
      {"MPI_CHAR", "char"},
      {"MPI_SIGNED_CHAR", "signed char"},
      {"MPI_UNSIGNED_CHAR", "unsigned char"},
      {"MPI_WCHAR", "wchar_t"},
      {"MPI_SHORT", "short"},
      {"MPI_UNSIGNED_SHORT", "unsigned short"},
      {"MPI_INT", "int"},
      {"MPI_UNSIGNED", "unsigned int"},
      {"MPI_LONG", "long"},
      {"MPI_UNSIGNED_LONG", "unsigned long"},
      {"MPI_LONG_LONG", "long long"},
      {"MPI_LONG_LONG_INT", "long long"},
      {"MPI_UNSIGNED_LONG_LONG", "unsigned long long"},
      {"MPI_FLOAT", "float"},
      {"MPI_DOUBLE", "double"},
      {"MPI_LONG_DOUBLE", "long double"},
      {"MPI_C_BOOL", "bool"},
      {"MPI_CXX_BOOL", "bool"},
      {"MPI_INT8_T", "int8_t"},
      {"MPI_INT16_T", "int16_t"},
      {"MPI_INT32_T", "int32_t"},
      {"MPI_INT64_T", "int64_t"},
      {"MPI_UINT8_T", "uint8_t"},
      {"MPI_UINT16_T", "uint16_t"},
      {"MPI_UINT32_T", "uint32_t"},
      {"MPI_UINT64_T", "uint64_t"},
  };
  const auto it = types.find(dt);
  return it == types.end() || it->second == type;
}

bool post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  const std::string e = entity != nullptr ? entity : "";
  const std::string &c = d.check;
  if (c == "abseil-duration-factory-scale" || c == "abseil-duration-factory-float") {
    if (e.empty()) return true;
    const std::vector<std::string> p = split(e);
    double v = 0;
    bool flt = false;
    if (p[0] == "zero" || p[0] == "whole") {
      if (!number_at(buf, offset_at(buf, p[1]), &v, &flt)) return false;
      return p[0] == "zero" ? v == 0 : (flt && v == (double)(long long)v);
    }
    static const char *const names[] = {"Hours", "Minutes", "Seconds",
                                        "Milliseconds", "Microseconds", "Nanoseconds"};
    if (!number_at(buf, offset_at(buf, p[2]), &v, &flt) || v <= 0) return false;
    if (p[0] == "div" && !flt) return false;
    const int to = rescale(atoi(p[1].c_str()), p[0] == "div" ? 1.0 / v : v);
    (void)names;
    return to >= 0;
  }
  if (c == "abseil-faster-strsplit-delimiter") {
    if (at >= buf.text.size() || buf.text[at] != '"') return false;
    size_t i = at + 1;
    if (i < buf.text.size() && buf.text[i] == '"') return false;
    i += buf.text[i] == '\\' ? 2 : 1;
    return i < buf.text.size() && buf.text[i] == '"';
  }
  if (c == "abseil-string-find-startswith" || c == "abseil-string-find-str-contains") {
    const std::vector<std::string> p = split(e);
    if (p.size() != 3) return true;
    double v = 1;
    bool flt = false;
    /* A second argument must be a literal 0. */
    if (p[2] != "0:0" && (!number_at(buf, offset_at(buf, p[2]), &v, &flt) || v != 0)) return false;
    const size_t o = offset_at(buf, p[1]);
    if (p[0] == "starts") return number_at(buf, o, &v, &flt) && v == 0;
    if (o == std::string::npos) return false;
    size_t end = o;
    while (end < buf.text.size() && (ident_char(buf.text[end]) || buf.text[end] == ':' ||
                                     buf.text[end] == '<' || buf.text[end] == '>')) ++end;
    const std::string word = buf.text.substr(o, end - o);
    return word == "npos" || (word.size() > 6 && word.compare(word.size() - 6, 6, "::npos") == 0);
  }
  if (c == "fuchsia-default-arguments-calls") {
    if (e.compare(0, 5, "list;") == 0) {
      const std::vector<std::string> p = split(e);
      /* The `{` or `(` before `i`, else `i` itself. */
      auto open_before = [&](size_t i) {
        size_t q = i;
        while (q > 0 && isspace((unsigned char)buf.text[q - 1])) --q;
        return q > 0 && (buf.text[q - 1] == '{' || buf.text[q - 1] == '(') ? q - 1 : i;
      };
      bool explicit_cast = false, temporary = false, braced = false;
      for (size_t k = 2; k < p.size(); ++k) {
        explicit_cast |= p[k] == "x";
        temporary |= p[k] == "t";
        braced |= p[k] == "b";
      }
      const int lists = atoi(p[1].c_str());
      size_t i = at;
      for (int k = 0; k < lists; ++k) {
        size_t q = i;
        /* `{Arg{1}}`: past the element's written type. */
        while (k > 0 && q > 0 && isspace((unsigned char)buf.text[q - 1])) --q;
        while (k > 0 && q > 0 && (ident_char(buf.text[q - 1]) || buf.text[q - 1] == ':')) --q;
        i = open_before(q);
      }
      const bool named = explicit_cast || !temporary;
      if (lists == 0 && (named || braced)) i = open_before(i);
      if (named && (buf.text[i] == '{' || buf.text[i] == '(')) {
        size_t q = i;
        while (q > 0 && isspace((unsigned char)buf.text[q - 1])) --q;
        const size_t name_end = q;
        int angle = 0;
        while (q > 0) {
          const char ch = buf.text[q - 1];
          if (ch == '>') ++angle;
          else if (ch == '<' && angle > 0) --angle;
          else if (!ident_char(ch) && ch != ':' && angle == 0) break;
          --q;
        }
        if (q < name_end && buf.text.compare(q, name_end - q, "return") != 0) i = q;
      }
      if (i != at) move_to(buf, i, d);
      return true;
    }
    if (buf.text.compare(at, 4, "new ") == 0) {
      size_t i = at + 4;
      while (i < buf.text.size() && isspace((unsigned char)buf.text[i])) ++i;
      move_to(buf, i, d);
      return true;
    }
    if (buf.text.compare(at, 6, "return") == 0 && !ident_char(buf.text[at + 6])) {
      size_t i = at + 6;
      while (i < buf.text.size() && isspace((unsigned char)buf.text[i])) ++i;
      move_to(buf, i, d);
      return true;
    }
    /* `T(x)` in a braced list is reported at T, not at its `(`. */
    if (buf.text[at] == '(' || buf.text[at] == '{') {
      size_t i = at;
      const size_t open = i;
      int angle = 0;
      while (i > 0) {
        const char p = buf.text[i - 1];
        if (p == '>') ++angle;
        else if (p == '<' && angle > 0) --angle;
        else if (!ident_char(p) && p != ':' && angle == 0) break;
        --i;
      }
      if (i < open) {
        size_t b = i;
        while (b > 0 && isspace((unsigned char)buf.text[b - 1])) --b;
        bool element = b > 0 && buf.text[b - 1] == ',';
        if (b > 0 && buf.text[b - 1] == '{') {
          /* The first element: `= {T(x)`, not a block's first statement. */
          size_t q = b - 1;
          while (q > 0 && isspace((unsigned char)buf.text[q - 1])) --q;
          element = q > 0 && buf.text[q - 1] == '=';
        }
        if (element) move_to(buf, i, d);
      }
      return true;
    }
    /* `T v = x;` converts at x, not at v. */
    size_t i = at;
    while (i < buf.text.size() && ident_char(buf.text[i])) ++i;
    while (i < buf.text.size() && isspace((unsigned char)buf.text[i])) ++i;
    if (i + 1 < buf.text.size() && buf.text[i] == '=' && buf.text[i + 1] != '=' && i > at) {
      for (++i; i < buf.text.size() && isspace((unsigned char)buf.text[i]);) ++i;
      move_to(buf, i, d);
    }
    return true;
  }
  if (c == "altera-struct-pack-align") {
    /* An unnamed struct is reported at its keyword. */
    if (at < buf.text.size() && buf.text[at] == '{') {
      const size_t kw = buf.text.rfind("struct", at);
      if (kw != std::string::npos) move_to(buf, kw, d);
    }
    /* `typedef struct { } T;` is named after the typedef. */
    size_t open = buf.text.find('{', at);
    const size_t anon = d.message.find("(anonymous)");
    if (anon != std::string::npos && open != std::string::npos) {
      int depth = 0;
      for (; open < buf.text.size(); ++open) {
        if (buf.text[open] == '{') ++depth;
        if (buf.text[open] == '}' && --depth == 0) break;
      }
      size_t a = open + 1;
      while (a < buf.text.size() && isspace((unsigned char)buf.text[a])) ++a;
      size_t b = a;
      while (b < buf.text.size() && ident_char(buf.text[b])) ++b;
      if (b > a) d.message.replace(anon, 11, buf.text.substr(a, b - a));
    }
    return true;
  }
  if (c == "llvmlibc-callee-namespace" && e == "rangefor") {
    for (size_t i = at; i > 0;) {
      --i;
      if (buf.text[i] != ':') continue;
      if (i > 0 && buf.text[i - 1] == ':') {
        --i; /* `::` in the range */
        continue;
      }
      move_to(buf, i, d);
      return true;
    }
    return true;
  }
  if (c == "llvmlibc-callee-namespace" && e.compare(0, 8, "funcref ") == 0) {
    /* From the variable's name to the function's, after its `=` or `{`. */
    const size_t quote = d.message.find('\'', 1);
    const std::string name = d.message.substr(1, quote - 1);
    int skip = atoi(e.c_str() + 8);
    /* Only within this declaration: its `;` outside any bracket. */
    size_t end = at;
    for (int depth = 0; end < buf.text.size(); ++end) {
      const char ch = buf.text[end];
      if (ch == '(' || ch == '{' || ch == '[') ++depth;
      else if (ch == ')' || ch == '}' || ch == ']') --depth;
      else if (ch == ';' && depth <= 0) break;
    }
    for (size_t i = buf.text.find_first_of("={", at - skip); i < end;
         i = buf.text.find(name, i + 1)) {
      if (buf.text.compare(i, name.size(), name) == 0 && !ident_char(buf.text[i - 1]) &&
          (i + name.size() >= buf.text.size() || !ident_char(buf.text[i + name.size()])) && skip-- == 0) {
        /* A qualified name starts at its first part. */
        while (i > 0 && (ident_char(buf.text[i - 1]) || buf.text[i - 1] == ':')) --i;
        move_to(buf, i, d);
        return true;
      }
    }
    return false;
  }
  if (c == "llvmlibc-callee-namespace" && e == "constref") {
    /* A constant holds the function: only when its name is written here. */
    const std::string name = d.message.substr(1, d.message.find('\'', 1) - 1);
    size_t i = at;
    while (i < buf.text.size() && (buf.text[i] == '&' || buf.text[i] == '(' || isspace((unsigned char)buf.text[i]))) ++i;
    size_t q = i;
    while (q < buf.text.size() && (ident_char(buf.text[q]) || buf.text[q] == ':')) ++q;
    const std::string written = buf.text.substr(i, q - i);
    if (written.size() < name.size() || written.compare(written.size() - name.size(), name.size(), name) != 0 ||
        (written.size() > name.size() && written[written.size() - name.size() - 1] != ':')) return false;
    move_to(buf, i, d);
    return true;
  }
  if (c == "llvmlibc-callee-namespace" && e == "udl") {
    /* From the literal to its suffix, where clang has the call. */
    size_t i = at;
    const size_t quote = buf.text.find_first_of("\"'", i);
    if (i < buf.text.size() && !isdigit((unsigned char)buf.text[i]) && quote != std::string::npos) {
      const char q = buf.text[quote];
      for (i = quote + 1; i < buf.text.size() && buf.text[i] != q; ++i) {
        if (buf.text[i] == '\\') ++i;
      }
      ++i;
    } else {
      while (i < buf.text.size() && buf.text[i] != '_') ++i;
    }
    if (i < buf.text.size()) move_to(buf, i, d);
    return true;
  }
  if (c == "llvmlibc-callee-namespace" && e == "callee") {
    /* `errno` and the like: a system macro's own call, which clang leaves. */
    if (d.message.compare(1, 2, "__") == 0 && d.message.compare(1, 9, "__invoke'") != 0) {
      size_t q = at; /* `abi::__cxa_get_globals` writes it */
      while (q < buf.text.size() && (ident_char(buf.text[q]) || buf.text[q] == ':')) ++q;
      if (buf.text.substr(at, q - at).find("__") == std::string::npos) return false;
    }
    /* A namespace the file itself names as LIBC_NAMESPACE is fine. */
    /* Cached: this runs once per call in the file. */
    static std::string seen, ns;
    if (seen != buf.path) {
      seen = buf.path;
      ns = macro_value(buf.text, "LIBC_NAMESPACE");
    }
    if (!ns.empty()) {
      size_t b = at;
      while (b > 0 && (ident_char(buf.text[b - 1]) || buf.text[b - 1] == ':')) --b;
      if (buf.text.compare(b, ns.size() + 2, ns + "::") == 0) return false;
    }
    return true;
  }
  if (c == "llvmlibc-inline-function-decl" && e == "inline") {
    if (!is_header_file(buf.path) || (at < buf.text.size() && buf.text[at] == '[')) return false;
    const size_t s = decl_start(buf.text, at);
    if (buf.text.compare(s, 11, "LIBC_INLINE") == 0 && !ident_char(buf.text[s + 11])) return false;
    if (buf.text.compare(s, 16, "LIBC_INLINE_ASM ") == 0) return false;
    move_to(buf, s, d);
    return true;
  }
  if (c == "mpi-type-mismatch") {
    const std::vector<std::string> p = split(e);
    if (p.size() != 2) return true;
    size_t o = at;
    int depth = 0;
    for (int commas = atoi(p[1].c_str()); o < buf.text.size() && commas > 0; ++o) {
      const char ch = buf.text[o];
      if (ch == '(' || ch == '[' || ch == '{') ++depth;
      if (ch == ')' || ch == ']' || ch == '}') --depth;
      if (ch == ',' && depth == 0) --commas;
    }
    while (o < buf.text.size() && isspace((unsigned char)buf.text[o])) ++o;
    size_t end = o;
    while (end < buf.text.size() && ident_char(buf.text[end])) ++end;
    const std::string dt = buf.text.substr(o, end - o);
    if (dt.compare(0, 4, "MPI_") != 0 || mpi_matches(dt, p[0])) return false;
    d.message += " '" + dt + "'";
  }
  return true;
}

/* ---- directives ---- */

struct Directive {
  uint32_t line, col; /* of the '#' */
  std::string name;   /* include, pragma, ... */
  std::string rest;   /* spliced, without comments */
};

std::vector<Directive> directives(const SourceBuffer &buf) {
  std::vector<Directive> out;
  const std::string &t = buf.text;
  bool comment = false;
  uint32_t line = 1;
  for (size_t i = 0; i < t.size();) {
    size_t p = i;
    if (comment) {
      const size_t end = t.find("*/", i);
      const size_t nl = t.find('\n', i);
      if (end != std::string::npos && (nl == std::string::npos || end < nl)) {
        comment = false;
        i = end + 2;
        continue;
      }
    } else {
      while (p < t.size() && (t[p] == ' ' || t[p] == '\t')) ++p;
    }
    if (!comment && p < t.size() && t[p] == '#') {
      Directive d;
      d.line = line;
      const size_t ls = buf.line_offsets[line - 1];
      d.col = (uint32_t)(p - ls + 1);
      std::string body;
      size_t q = p + 1;
      for (; q < t.size() && t[q] != '\n'; ++q) {
        if (t[q] == '\\' && q + 1 < t.size() && (t[q + 1] == '\n' || t[q + 1] == '\r')) {
          q += t[q + 1] == '\r' ? 2 : 1;
          ++line;
          body += ' ';
        } else if (t.compare(q, 2, "//") == 0) {
          while (q < t.size() && t[q] != '\n') ++q;
          break;
        } else if (t.compare(q, 2, "/*") == 0) {
          const size_t end = t.find("*/", q + 2);
          if (end == std::string::npos || t.find('\n', q) < end) {
            comment = true;
            while (q < t.size() && t[q] != '\n') ++q;
            break;
          }
          q = end + 1;
          body += ' ';
        } else {
          body += t[q];
        }
      }
      size_t a = body.find_first_not_of(" \t");
      size_t b = a;
      while (b != std::string::npos && b < body.size() && ident_char(body[b])) ++b;
      if (a != std::string::npos) {
        d.name = body.substr(a, b - a);
        d.rest = body.substr(b);
        out.push_back(d);
      }
      i = q + 1;
      ++line;
      continue;
    }
    /* An ordinary line: only comment openings matter. */
    for (; p < t.size() && t[p] != '\n'; ++p) {
      if (comment) {
        if (t.compare(p, 2, "*/") == 0) { comment = false; ++p; }
      } else if (t[p] == '"' || t[p] == '\'') {
        const char quote = t[p];
        for (++p; p < t.size() && t[p] != quote && t[p] != '\n'; ++p) {
          if (t[p] == '\\') ++p;
        }
        if (p >= t.size() || t[p] == '\n') break;
      } else if (t.compare(p, 2, "//") == 0) {
        while (p < t.size() && t[p] != '\n') ++p;
        break;
      } else if (t.compare(p, 2, "/*") == 0) {
        comment = true;
        ++p;
      }
    }
    i = p + 1;
    ++line;
  }
  return out;
}

/* The header named by an include directive, and whether it is in <>. */
bool include_name(const Directive &d, std::string *name, bool *angled) {
  if (d.name != "include" && d.name != "include_next") return false;
  const size_t a = d.rest.find_first_not_of(" \t");
  if (a == std::string::npos || (d.rest[a] != '<' && d.rest[a] != '"')) return false;
  *angled = d.rest[a] == '<';
  const size_t b = d.rest.find(*angled ? '>' : '"', a + 1);
  if (b == std::string::npos) return false;
  *name = d.rest.substr(a + 1, b - a - 1);
  return true;
}

/* Headers of the C library and the kernel, which llvm-libc provides itself. */
bool is_libc_header(const std::string &n) {
  static const std::unordered_set<std::string> names = {
      "assert.h", "complex.h", "ctype.h",  "errno.h",    "fcntl.h",   "fenv.h",     "locale.h",
      "math.h",   "setjmp.h",  "signal.h", "stdio.h",    "stdlib.h",  "string.h",   "strings.h",
      "threads.h", "time.h",   "uchar.h",  "wchar.h",    "wctype.h",  "unistd.h",   "pthread.h",
      "dirent.h", "dlfcn.h",   "elf.h",    "features.h", "getopt.h",  "sched.h",    "semaphore.h",
      "spawn.h",  "syscall.h", "termios.h", "malloc.h",  "memory.h",  "endian.h",   "poll.h",
      "search.h", "syslog.h",  "utime.h",  "wordexp.h",  "regex.h",   "glob.h",     "fnmatch.h",
      "netdb.h",  "grp.h",     "pwd.h",    "libgen.h",   "monetary.h", "nl_types.h", "iconv.h"};
  if (names.count(n)) return true;
  /* The C++ library: <vector>, <cstdio>. */
  if (n.find_first_of("./") == std::string::npos) return true;
  for (const char *dir : {"linux/", "asm/", "sys/", "bits/", "arpa/", "net/", "netinet/", "asm-generic/"}) {
    if (n.compare(0, strlen(dir), dir) == 0) return true;
  }
  return false;
}

/* ---- loops (altera-unroll-loops) ---- */

struct Unroll {
  bool full = false, partial = false;
};

Unroll unroll_of(const std::vector<Directive> &dirs, const std::string &text,
                 const SourceBuffer &buf, uint32_t line) {
  Unroll u;
  uint32_t above = line - 1;
  while (above > 0) {
    std::string_view l = buf.line_text(above);
    const size_t a = l.find_first_not_of(" \t");
    if (a == std::string_view::npos || l.compare(a, 2, "//") == 0) { --above; continue; }
    if (l[a] != '#') break;
    for (const Directive &d : dirs) {
      if (d.line != above || d.name != "pragma") continue;
      std::smatch m;
      if (std::regex_match(d.rest, m, std::regex("\\s*(?:GCC\\s+)?unroll\\s*\\(?\\s*(\\w*)\\s*\\)?\\s*"))) {
        if (m[1].str().empty()) u.full = true;
        else if (m[1].str() != "1" && m[1].str() != "0") u.partial = true;
      } else if (std::regex_search(d.rest, std::regex("clang\\s+loop.*unroll\\s*\\(\\s*full"))) {
        u.full = true;
      } else if (std::regex_search(d.rest, std::regex("clang\\s+loop.*unroll(_count\\s*\\(|\\s*\\(\\s*enable)"))) {
        u.partial = true;
      }
    }
    --above;
  }
  (void)text;
  return u;
}

/* The iterations of `for (i = A; i < B; ++i)`, or -1 if not literal. */
long for_count(const std::vector<Tok> &k, size_t open) {
  size_t close = find_matching(k, open);
  if (close == std::string::npos) return -1;
  size_t s1 = open + 1;
  while (s1 < close && k[s1].kind != EDG_TOK_SEMI) ++s1;
  size_t s2 = s1 + 1;
  while (s2 < close && k[s2].kind != EDG_TOK_SEMI) ++s2;
  if (s2 >= close || s1 < open + 3 || k[s1 - 2].kind != EDG_TOK_ASSIGN ||
      k[s1 - 1].kind != EDG_TOK_NUMBER || s2 != s1 + 4 || k[s1 + 3].kind != EDG_TOK_NUMBER) return -1;
  const long a = strtol(k[s1 - 1].text.c_str(), nullptr, 0);
  const long b = strtol(k[s1 + 3].text.c_str(), nullptr, 0);
  const std::string &op = k[s1 + 2].text;
  const long n = op == "<" || op == "!=" ? b - a : op == "<=" ? b - a + 1 : op == ">" ? a - b
                 : op == ">=" ? a - b + 1 : -1;
  return n < 0 ? -1 : n;
}

void check_loops(const TokenPass &pass, const std::vector<Directive> &dirs) {
  const std::vector<Tok> &k = pass.toks;
  std::unordered_set<size_t> do_tails; /* the `while` closing a do */
  struct Loop { size_t at, end; };
  std::vector<Loop> loops;
  const auto macros = macro_shapes(pass.buf.text);
  for (size_t i = 0; i < k.size(); ++i) {
    const std::string &w = k[i].text;
    const auto m = macros.find(w);
    if (m != macros.end() && m->second.loop) { /* a use of a macro that loops */
      loops.push_back({i, i});
      continue;
    }
    if (w != "for" && w != "while" && w != "do") continue;
    if (w == "while" && do_tails.count(i)) continue;
    const size_t end = find_statement_end(k, i);
    if (end == std::string::npos) continue;
    if (w == "do") {
      /* the tail is the last `while` of the statement */
      for (size_t j = end; j > i; --j) {
        if (k[j].text == "while") { do_tails.insert(j); break; }
      }
    }
    loops.push_back({i, end});
  }
  for (size_t n = 0; n < loops.size(); ++n) {
    const Loop &l = loops[n];
    if (n + 1 < loops.size() && loops[n + 1].at < l.end) continue; /* not innermost */
    const Tok &t = k[l.at];
    const Unroll u = unroll_of(dirs, pass.buf.text, pass.buf, t.line);
    if (u.partial) continue;
    if (!u.full) {
      pass.report(t, "altera-unroll-loops",
                  "kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive");
      continue;
    }
    const long count = t.text == "for" && l.at + 1 < k.size() ? for_count(k, l.at + 1) : -1;
    if (count < 0) {
      pass.report(t, "altera-unroll-loops",
                  "full unrolling requested, but loop bounds are not known; to partially unroll this loop, use the '#pragma unroll <num>' directive");
    } else if (count > option_int("altera-unroll-loops", "MaxLoopIterations", 100)) {
      pass.report(t, "altera-unroll-loops",
                  "loop likely has a large number of iterations and thus cannot be fully unrolled; to partially unroll this loop, use the '#pragma unroll <num>' directive");
    }
  }
}

/* The name of the qualified declarator that starts a top-level declaration at
   `i` (`int A::f(...)`, `int T<U>::v = 0`), or npos. */
size_t out_of_line_name(const std::vector<Tok> &k, size_t i) {
  static const std::unordered_set<std::string> not_declarators = {
      "using", "typedef", "friend", "class", "struct", "union", "enum", "namespace", "static_assert", "asm"};
  if (not_declarators.count(k[i].text)) return std::string::npos;
  if (k[i].text == "template") { /* past the header; `template struct X<int>;` is not one */
    if (i + 1 >= k.size() || k[i + 1].text != "<") return std::string::npos;
    while (i + 1 < k.size() && k[i].text == "template" && k[i + 1].text == "<") {
      int depth = 0;
      for (++i; i < k.size(); ++i) {
        if (k[i].text == "<") ++depth;
        else if (k[i].text == ">") --depth;
        else if (k[i].text == ">>") depth -= 2;
        if (depth <= 0) break;
      }
      ++i;
    }
    if (i >= k.size() || not_declarators.count(k[i].text)) return std::string::npos;
  }
  int angles = 0;
  for (size_t j = i; j < k.size(); ++j) {
    const std::string &w = k[j].text;
    if (w == "__attribute__" || w == "decltype" || w == "alignas" || w == "__declspec" || w == "noexcept") {
      if (j + 1 < k.size() && k[j + 1].kind == EDG_TOK_LPAREN) {
        const size_t m = find_matching(k, j + 1);
        if (m == std::string::npos) break;
        j = m;
      }
      continue;
    }
    if (w == "operator") return j > i && k[j - 1].text == "::" ? j : std::string::npos;
    if (w == "<") ++angles;
    else if (w == ">") --angles;
    else if (w == ">>") angles -= 2;
    if (angles > 0 && w != ";" && w != "{") continue;
    if (w == ";" || w == "{" || w == "=" || w == "(" || w == "[") {
      if (j < i + 2) break;
      size_t n = j - 1;
      const size_t q = k[n - 1].text == "~" ? n - 1 : n;
      return q > i && k[q - 1].text == "::" && k[n].kind == EDG_TOK_IDENTIFIER ? q : std::string::npos;
    }
  }
  return std::string::npos;
}

/* ---- token checks ---- */

enum class Brace { Space, Record, Code };

void check_scopes(const TokenPass &pass) {
  const std::vector<Tok> &k = pass.toks;
  const bool no_ns = pass.filter.is_enabled("abseil-no-namespace");
  const bool impl = pass.filter.is_enabled("llvmlibc-implementation-in-namespace");
  const bool once = pass.filter.is_enabled("darwin-dispatch-once-nonstatic");
  const bool anon = pass.filter.is_enabled("fuchsia-header-anon-namespaces") && is_header_file(pass.buf.path);
  if (!no_ns && !impl && !once && !anon) return;
  const std::string libc = macro_value(pass.buf.text, "LIBC_NAMESPACE");
  std::vector<Brace> stack;
  std::vector<size_t> parens;
  Brace pending = Brace::Code;
  bool have_pending = false;
  int named = 0; /* enclosing namespaces (extern "C" blocks aside) */
  std::vector<bool> is_ns;
  auto in_code = [&] { return !stack.empty() && stack.back() == Brace::Code; };
  for (size_t i = 0; i < k.size(); ++i) {
    const Tok &t = k[i];
    if (impl && stack.empty()) {
      /* Declarations the front end's lists do not carry. */
      const bool start = i == 0 || k[i - 1].kind == EDG_TOK_SEMI || k[i - 1].kind == EDG_TOK_RBRACE;
      size_t at = std::string::npos;
      if (start && parens.empty()) {
        at = t.text == "static_assert" || t.text == "_Static_assert" || t.text == "asm" ? i
                                                                                     : out_of_line_name(k, i);
      }
      if (at != std::string::npos) {
        pass.report(k[at], "llvmlibc-implementation-in-namespace",
                    "declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace");
      }
    }
    if (impl && stack.empty() && t.text == "using" && i + 2 < k.size() && k[i + 1].text == "namespace") {
      /* At the last name of `a::b`. */
      size_t name = i + 2;
      while (name + 1 < k.size() && k[name + 1].kind != EDG_TOK_SEMI) ++name;
      pass.report(k[name], "llvmlibc-implementation-in-namespace",
                  "declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace");
    }
    if (t.text == "namespace" && !(i > 0 && k[i - 1].text == "using")) {
      size_t j = i + 1;
      while (j < k.size() && k[j].text == "[") {
        const size_t m = find_matching(k, j);
        if (m == std::string::npos) break;
        j = m + 1;
      }
      if (j >= k.size()) continue;
      size_t open = j;
      while (open < k.size() && k[open].kind != EDG_TOK_LBRACE && k[open].kind != EDG_TOK_SEMI &&
             k[open].kind != EDG_TOK_ASSIGN) ++open;
      if (open >= k.size() || k[open].kind != EDG_TOK_LBRACE) continue;
      pending = Brace::Space;
      have_pending = true;
      const bool unnamed = k[j].kind == EDG_TOK_LBRACE;
      if (unnamed && anon) {
        const Tok &s = i > 0 && k[i - 1].text == "inline" ? k[i - 1] : t;
        pass.report(s, "fuchsia-header-anon-namespaces", "do not use unnamed namespaces in header files");
      }
      if (named == 0) {
        const Tok &name = k[j];
        if (no_ns && !unnamed && name.text == "absl") {
          pass.report(name, "abseil-no-namespace",
                      "namespace 'absl' is reserved for implementation of the Abseil library and should not be opened in user code");
        }
        if (impl && !unnamed && name.text != "LIBC_NAMESPACE_DECL") {
          pass.report(name, "llvmlibc-implementation-in-namespace",
                      name.text == "LIBC_NAMESPACE" && !libc.empty()
                          ? "the 'LIBC_NAMESPACE_DECL' macro should start with '[[gnu::visibility(\"hidden\")]] __llvm_libc'"
                          : "the outermost namespace should be the 'LIBC_NAMESPACE_DECL' macro");
        }
        if (impl && unnamed) {
          pass.report(name, "llvmlibc-implementation-in-namespace",
                      "declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace");
        }
      }
      i = open - 1;
      continue;
    }
    if (t.text == "extern" && i + 2 < k.size() && k[i + 1].kind == EDG_TOK_STRING &&
        k[i + 2].kind == EDG_TOK_LBRACE) {
      stack.push_back(Brace::Space);
      is_ns.push_back(false);
      i += 2;
      continue;
    }
    if ((t.text == "class" || t.text == "struct" || t.text == "union" || t.text == "enum") && !have_pending) {
      size_t j = i + 1;
      while (j < k.size() && k[j].kind != EDG_TOK_LBRACE && k[j].kind != EDG_TOK_SEMI &&
             k[j].kind != EDG_TOK_LPAREN && k[j].kind != EDG_TOK_RPAREN &&
             k[j].kind != EDG_TOK_ASSIGN && k[j].kind != EDG_TOK_COMMA) ++j;
      if (j < k.size() && k[j].kind == EDG_TOK_LBRACE) {
        pending = Brace::Record;
        have_pending = true;
      }
    }
    if (t.kind == EDG_TOK_LBRACE) {
      const Brace b = have_pending ? pending : Brace::Code;
      stack.push_back(b);
      is_ns.push_back(have_pending && pending == Brace::Space);
      if (is_ns.back()) ++named;
      have_pending = false;
      continue;
    }
    if (t.kind == EDG_TOK_RBRACE) {
      if (!stack.empty()) {
        if (is_ns.back()) --named;
        stack.pop_back();
        is_ns.pop_back();
      }
      continue;
    }
    if (t.kind == EDG_TOK_LPAREN) parens.push_back(i);
    if (t.kind == EDG_TOK_RPAREN && !parens.empty()) parens.pop_back();
    if (once && t.text == "dispatch_once_t" && i + 1 < k.size() && k[i + 1].kind == EDG_TOK_IDENTIFIER) {
      /* the declaration's specifiers */
      size_t s = i;
      while (s > 0 && (k[s - 1].text == "static" || k[s - 1].text == "extern" || k[s - 1].text == "const" ||
                       k[s - 1].text == "volatile" || k[s - 1].text == "__block" ||
                       k[s - 1].text == "thread_local" || k[s - 1].text == "constexpr")) --s;
      bool stays = false;
      for (size_t j = s; j < i; ++j) {
        stays |= k[j].text == "static" || k[j].text == "extern" || k[j].text == "const";
      }
      const std::string &after = i + 2 < k.size() ? k[i + 2].text : std::string();
      const bool param = !parens.empty() && s > 0 && (k[s - 1].text == "(" || k[s - 1].text == ",");
      if (param && (after == ")" || after == "," || after == "=")) {
        pass.report(k[s], "darwin-dispatch-once-nonstatic",
                    "dispatch_once_t variables must have static or global storage duration; function parameters should be pointer references");
      } else if (!param && !stays && in_code() && parens.empty() &&
                 (after == ";" || after == "=" || after == "," || after == "{")) {
        pass.report(k[s], "darwin-dispatch-once-nonstatic",
                    "dispatch_once_t variables must have static or global storage duration");
      }
    }
  }
}

/* Token index where the declaration holding `i` starts. */
size_t decl_token(const std::vector<Tok> &k, size_t i) {
  while (i > 0) {
    const Tok &p = k[i - 1];
    if (p.kind == EDG_TOK_SEMI || p.kind == EDG_TOK_LBRACE || p.kind == EDG_TOK_RBRACE) break;
    if (p.kind == EDG_TOK_COLON) break;
    if (p.text == ">") break; /* a template header */
    static const std::unordered_set<std::string> words = {
        "static", "inline", "virtual", "constexpr", "consteval", "explicit", "friend", "extern",
        "typename", "]", "[", "nodiscard", "maybe_unused"};
    if (!words.count(p.text) && p.kind != EDG_TOK_STRING) break;
    --i;
  }
  return i;
}

void check_tokens(const TokenPass &pass) {
  const std::vector<Tok> &k = pass.toks;
  const CheckFilter &f = pass.filter;
  const bool trailing = pass.is_cpp && f.is_enabled("fuchsia-trailing-return");
  const bool internal = f.is_enabled("abseil-no-internal-dependencies");
  const bool ctad = f.is_enabled("abseil-cleanup-ctad");
  const bool retry = f.is_enabled("android-comparison-in-temp-failure-retry");
  /* The macros that retry, and the ones this file defines in terms of them. */
  std::map<std::string, std::string> retriers;
  if (retry) {
    for (const std::string &m : option_list("android-comparison-in-temp-failure-retry", "RetryMacros",
                                            "TEMP_FAILURE_RETRY")) {
      retriers[m] = m;
    }
    static const std::regex define("^[ \t]*#[ \t]*define[ \t]+(\\w+)\\([^)]*\\)[ \t]*(\\w+)[ \t]*\\(");
    std::istringstream lines(pass.buf.text);
    std::smatch m;
    for (std::string line; std::getline(lines, line);) {
      if (!std::regex_search(line, m, define)) continue;
      const auto to = retriers.find(m[2]);
      if (to != retriers.end()) retriers.emplace(m[1], to->second);
    }
  }
  for (size_t i = 0; i < k.size(); ++i) {
    const std::string &w = k[i].text;
    if (trailing && w == "auto") {
      size_t j = i + 1;
      while (j < k.size() && (k[j].kind == EDG_TOK_IDENTIFIER || k[j].text == "::")) {
        if (k[j].text == "operator") {
          ++j;
          while (j < k.size() && k[j].kind != EDG_TOK_LPAREN) ++j;
          break;
        }
        ++j;
      }
      if (j == i + 1 || j >= k.size() || k[j].kind != EDG_TOK_LPAREN) continue;
      size_t close = find_matching(k, j);
      if (close == std::string::npos) continue;
      size_t q = close + 1;
      while (q < k.size() && (k[q].text == "const" || k[q].text == "volatile" || k[q].text == "noexcept" ||
                              k[q].text == "&" || k[q].text == "&&" || k[q].text == "override" ||
                              k[q].text == "final" || k[q].kind == EDG_TOK_LPAREN)) {
        if (k[q].kind == EDG_TOK_LPAREN) {
          q = find_matching(k, q);
          if (q == std::string::npos) break;
        }
        ++q;
      }
      if (q == std::string::npos || q + 1 >= k.size() || k[q].text != "->" || k[q + 1].text == "decltype") {
        continue;
      }
      pass.report(k[decl_token(k, i)], "fuchsia-trailing-return",
                  "a trailing return type is disallowed for this function declaration");
    } else if (internal && w == "absl" && i + 3 < k.size() && k[i + 1].text == "::" &&
               k[i + 2].text.find("internal") != std::string::npos && k[i + 3].text == "::") {
      const Tok &s = i > 0 && k[i - 1].text == "::" && (i < 2 || k[i - 2].kind != EDG_TOK_IDENTIFIER)
                         ? k[i - 1] : k[i];
      pass.report(s, "abseil-no-internal-dependencies",
                  "do not reference any 'internal' namespaces; those implementation details are reserved to Abseil");
    } else if (ctad && w == "auto" && i + 6 < k.size() && k[i + 1].kind == EDG_TOK_IDENTIFIER &&
               k[i + 2].text == "=") {
      size_t j = i + 3;
      if (k[j].text == "::") ++j;
      if (j + 3 < k.size() && k[j].text == "absl" && k[j + 1].text == "::" && k[j + 2].text == "MakeCleanup" &&
          k[j + 3].kind == EDG_TOK_LPAREN) {
        pass.report(k[i], "abseil-cleanup-ctad",
                    "prefer absl::Cleanup's class template argument deduction pattern in C++17 and higher");
      }
    } else if (retry && retriers.count(w) && i + 1 < k.size() && k[i + 1].kind == EDG_TOK_LPAREN) {
      size_t a = i + 1, b = find_matching(k, a);
      if (b == std::string::npos) continue;
      /* through redundant parentheses */
      while (a + 1 < b && k[a + 1].kind == EDG_TOK_LPAREN && find_matching(k, a + 1) == b - 1) {
        ++a;
        --b;
      }
      int depth = 0;
      for (size_t j = a + 1; j < b; ++j) {
        if (k[j].kind == EDG_TOK_LPAREN || k[j].kind == EDG_TOK_LBRACKET) ++depth;
        if (k[j].kind == EDG_TOK_RPAREN || k[j].kind == EDG_TOK_RBRACKET) --depth;
        const int t = k[j].kind;
        if (depth == 0 && (t == EDG_TOK_EQ_EQ || t == EDG_TOK_EXCLAIM_EQ || t == EDG_TOK_LE ||
                           t == EDG_TOK_GE || t == EDG_TOK_LT || t == EDG_TOK_GT)) {
          pass.report(k[j], "android-comparison-in-temp-failure-retry",
                      "top-level comparison in " + retriers.at(w));
          break;
        }
      }
    }
  }
}

void tokens(const TokenPass &pass) {
  const CheckFilter &f = pass.filter;
  const std::vector<Directive> dirs = directives(pass.buf);
  const bool kernel = f.is_enabled("altera-kernel-name-restriction");
  const bool libc = f.is_enabled("llvmlibc-restrict-system-libc-headers");
  const bool omp = edg_tidy_openmp && f.is_enabled("openmp-use-default-none");
  const std::string dir = pass.buf.path.substr(0, pass.buf.path.find_last_of('/') + 1);
  for (const Directive &d : dirs) {
    std::string name;
    bool angled = false;
    if (include_name(d, &name, &angled)) {
      std::string base = name.substr(name.find_last_of('/') + 1);
      std::transform(base.begin(), base.end(), base.begin(), [](char c) { return (char)tolower((unsigned char)c); });
      if (kernel && (base == "kernel.cl" || base == "verilog.cl" || base == "vhdl.cl")) {
        pass.report(d.line, d.col, "altera-kernel-name-restriction",
                    "including '" + name.substr(name.find_last_of('/') + 1) +
                        "' may cause additional compilation errors due to the name of the kernel source file; consider renaming the included kernel source file");
      }
      /* A quoted name that is not beside the file comes from the system. */
      if (libc && is_libc_header(name) && (angled || !std::ifstream(dir + name))) {
        pass.report(d.line, d.col, "llvmlibc-restrict-system-libc-headers",
                    "system include " + name + " not allowed");
      }
    }
    if (omp && d.name == "pragma") {
      std::smatch m;
      if (!std::regex_match(d.rest, m, std::regex("\\s*omp\\s+(.*)"))) continue;
      const std::string rest = m[1].str();
      static const std::unordered_set<std::string> words = {
          "parallel", "for", "sections", "single", "task", "taskloop", "teams", "target",
          "distribute", "simd", "master", "masked", "loop"};
      std::string directive;
      bool takes = false;
      size_t p = 0;
      while (p < rest.size()) {
        size_t q = p;
        while (q < rest.size() && ident_char(rest[q])) ++q;
        const std::string word = rest.substr(p, q - p);
        if (!words.count(word) || (q < rest.size() && rest[q] == '(')) break;
        directive += (directive.empty() ? "" : " ") + word;
        takes |= word == "parallel" || word == "task" || word == "taskloop" || word == "teams";
        p = q;
        while (p < rest.size() && isspace((unsigned char)rest[p])) ++p;
      }
      if (!takes) continue;
      std::smatch def;
      if (!std::regex_search(rest, def, std::regex("\\bdefault\\s*\\(\\s*(\\w+)\\s*\\)"))) {
        pass.report(d.line, d.col, "openmp-use-default-none",
                    "OpenMP directive '" + directive +
                        "' does not specify 'default' clause, consider specifying 'default(none)' clause");
      } else if (def[1].str() != "none") {
        pass.report(d.line, d.col, "openmp-use-default-none",
                    "OpenMP directive '" + directive + "' specifies 'default(" + def[1].str() +
                        ")' clause, consider using 'default(none)' clause instead");
      }
    }
  }
  if (f.is_enabled("altera-unroll-loops")) check_loops(pass, dirs);
  check_scopes(pass);
  check_tokens(pass);
}

/* B needs both passes and is listed in both tiers. */
#define LIB_NAMES(T, S, B)                                                                         \
  T("abseil-cleanup-ctad")                                                                      \
  S("abseil-duration-addition") S("abseil-duration-comparison")                                 \
  S("abseil-duration-conversion-cast") S("abseil-duration-division")                            \
  S("abseil-duration-factory-float") S("abseil-duration-factory-scale")                         \
  S("abseil-duration-subtraction") S("abseil-duration-unnecessary-conversion")                  \
  S("abseil-faster-strsplit-delimiter") T("abseil-no-internal-dependencies")                    \
  T("abseil-no-namespace") S("abseil-redundant-strcat-calls") S("abseil-str-cat-append")        \
  S("abseil-string-find-startswith") S("abseil-string-find-str-contains")                       \
  S("abseil-time-comparison") S("abseil-time-subtraction")                                      \
  S("abseil-upgrade-duration-conversions") S("altera-id-dependent-backward-branch")             \
  T("altera-kernel-name-restriction") S("altera-struct-pack-align") T("altera-unroll-loops")    \
  T("android-comparison-in-temp-failure-retry") S("boost-use-to-string")                        \
  S("darwin-avoid-spinlock") T("darwin-dispatch-once-nonstatic")                                \
  S("fuchsia-default-arguments-calls") T("fuchsia-header-anon-namespaces")                      \
  T("fuchsia-trailing-return") S("linuxkernel-must-check-errs")                                 \
  S("llvmlibc-callee-namespace") B("llvmlibc-implementation-in-namespace")                      \
  S("llvmlibc-inline-function-decl") T("llvmlibc-restrict-system-libc-headers")                 \
  S("mpi-buffer-deref") S("mpi-type-mismatch") T("openmp-use-default-none")

#define LIB_TOKEN_INFO(n) {n, 1, false, nullptr},
#define LIB_SEM_INFO(n) {n, 2, false, nullptr},
#define LIB_BOTH_INFO(n) LIB_TOKEN_INFO(n) LIB_SEM_INFO(n)
#define LIB_NAME(n) n,

static RegisterExtension reg({{LIB_NAMES(LIB_TOKEN_INFO, LIB_SEM_INFO, LIB_BOTH_INFO)},
                              {LIB_NAMES(LIB_NAME, LIB_NAME, LIB_NAME)},
                              {},
                              tokens,
                              post});

}  // namespace
}  // namespace edgtidy
