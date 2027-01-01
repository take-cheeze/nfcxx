#include "tier2_checks.h"

#include "macros.h"
#include "ext.h"
#include "edg_tidy_bridge.h"

#include <regex>
#include "textscan.h"
#include <set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/stat.h>

namespace edgtidy {

namespace {

struct HostToolchainInfo {
  std::vector<std::string> cxx_sys_includes;
  std::vector<std::string> c_sys_includes;
  std::string gnu_version; /* e.g. "150200" */
  bool initialized = false;
};

/* What a command started with popen printed. */
static std::string read_and_close(FILE *fp) {
  if (!fp) return {};
  std::string out;
  char buf[512];
  while (fgets(buf, sizeof(buf), fp)) {
    out += buf;
  }
  pclose(fp);
  return out;
}

static std::vector<std::string> parse_sys_includes(const std::string &output) {
  std::vector<std::string> dirs;
  std::istringstream iss(output);
  std::string line;
  bool in_list = false;
  while (std::getline(iss, line)) {
    if (line.find("#include <...> search starts here:") != std::string::npos) {
      in_list = true;
      continue;
    }
    if (line.find("End of search list.") != std::string::npos) {
      break;
    }
    if (in_list) {
      size_t a = 0;
      while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) ++a;
      size_t b = line.size();
      while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t' || line[b - 1] == '\r')) --b;
      if (b > a) {
        dirs.push_back(line.substr(a, b - a));
      }
    }
  }
  return dirs;
}

static std::string gnu_version_of(const std::string &ver) {
  int maj = 0, min = 0, pat = 0;
  if (sscanf(ver.c_str(), "%d.%d.%d", &maj, &min, &pat) >= 2 && maj > 0) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d%02d%02d", maj, min, pat);
    return std::string(buf);
  }
  return {};
}

static const HostToolchainInfo &get_host_toolchain() {
  static HostToolchainInfo info;
  if (!info.initialized) {
    /* The three run at once. */
    FILE *cxx = popen("g++ -v -x c++ -E /dev/null 2>&1", "r");
    FILE *cc = popen("gcc -v -x c -E /dev/null 2>&1", "r");
    FILE *version = popen("g++ -dumpfullversion -dumpversion 2>/dev/null", "r");
    info.cxx_sys_includes = parse_sys_includes(read_and_close(cxx));
    info.c_sys_includes = parse_sys_includes(read_and_close(cc));
    info.gnu_version = gnu_version_of(read_and_close(version));
    info.initialized = true;
  }
  return info;
}

/* Map GCC/Clang -std=... flag to EDG equivalent. Returns empty if not -std=. */
static std::string map_std_flag(const std::string &flag, bool &is_cpp_override) {
  if (flag.rfind("-std=", 0) != 0) return {};
  std::string s = flag.substr(5);
  if (s == "c++26" || s == "gnu++26" || s == "c++2c" || s == "gnu++2c") {
    is_cpp_override = true;
    return "--c++26";
  }
  if (s == "c++23" || s == "gnu++23" || s == "c++2b" || s == "gnu++2b") {
    is_cpp_override = true;
    return "--c++23";
  }
  if (s == "c++20" || s == "gnu++20" || s == "c++2a" || s == "gnu++2a") {
    is_cpp_override = true;
    return "--c++20";
  }
  if (s == "c++17" || s == "gnu++17") {
    is_cpp_override = true;
    return "--c++17";
  }
  if (s == "c++14" || s == "gnu++14") {
    is_cpp_override = true;
    return "--c++14";
  }
  if (s == "c++11" || s == "gnu++11") {
    is_cpp_override = true;
    return "--c++11";
  }
  if (s == "c23" || s == "gnu23" || s == "c2x" || s == "gnu2x") {
    is_cpp_override = false;
    return "--c23";
  }
  if (s == "c17" || s == "gnu17" || s == "c18" || s == "gnu18" ||
      s == "c11" || s == "gnu11") {
    is_cpp_override = false;
    return "--c11";
  }
  if (s == "c99" || s == "gnu99") {
    is_cpp_override = false;
    return "--c99";
  }
  return {};
}

/* Compute a FixIt for `modernize-use-override` by scanning forward from the
   declaration position `(line, col)` past its parameter list `(...)` and
   optional cv/ref/noexcept qualifiers to just before `{`, `;`, `=`, or `:`. */
static bool compute_override_fixit(const SourceBuffer &buf,
                                   uint32_t line,
                                   uint32_t col,
                                   FixIt &out_fix) {
  size_t pos = buf.offset_of(line, col);
  const std::string &t = buf.text;
  const size_t n = t.size();

  /* Find opening `(` of parameter list */
  size_t lp = pos;
  while (lp < n && t[lp] != '(' && t[lp] != ';' && t[lp] != '{') ++lp;
  if (lp >= n || t[lp] != '(') return false;

  /* Match `)` */
  int depth = 0;
  size_t rp = lp;
  for (; rp < n; ++rp) {
    if (t[rp] == '(') ++depth;
    else if (t[rp] == ')') {
      --depth;
      if (depth == 0) break;
    }
  }
  if (rp >= n) return false;

  /* Scan forward past qualifiers (const, volatile, &, &&, noexcept(...)) until
     we hit `{`, `;`, `=`, `:`, or `->` (trailing return type). */
  size_t cur = rp + 1;
  size_t insert_pos = cur;
  while (cur < n) {
    while (cur < n && (t[cur] == ' ' || t[cur] == '\t' || t[cur] == '\r' || t[cur] == '\n')) {
      ++cur;
    }
    if (cur >= n) break;
    char c = t[cur];
    if (c == '{' || c == ';' || c == '=' || c == ':') {
      break;
    }
    if (c == '&') {
      ++cur;
      if (cur < n && t[cur] == '&') ++cur;
      insert_pos = cur;
      continue;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      size_t id_start = cur;
      while (cur < n && (std::isalnum(static_cast<unsigned char>(t[cur])) || t[cur] == '_')) {
        ++cur;
      }
      std::string_view word(t.data() + id_start, cur - id_start);
      if (word == "const" || word == "volatile" || word == "noexcept" || word == "throw") {
        if (word == "noexcept" || word == "throw") {
          size_t p = cur;
          while (p < n && (t[p] == ' ' || t[p] == '\t')) ++p;
          if (p < n && t[p] == '(') {
            int d = 0;
            for (; p < n; ++p) {
              if (t[p] == '(') ++d;
              else if (t[p] == ')') { if (--d == 0) { cur = p + 1; break; } }
            }
          }
        }
        insert_pos = cur;
        continue;
      }
      /* Any other identifier (e.g. macro or trailing return) - stop before it */
      break;
    }
    break;
  }

  out_fix.offset = insert_pos;
  out_fix.length = 0;
  out_fix.replacement = " override";
  return true;
}

void place_at_initializer(const SourceBuffer &buf, size_t from, const std::string &field,
                          Diagnostic &d) {
  auto is_word = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
  for (size_t at = buf.text.find(field, from); at != std::string::npos;
       at = buf.text.find(field, at + 1)) {
    size_t after = at + field.size();
    while (after < buf.text.size() && isspace((unsigned char)buf.text[after])) ++after;
    if ((at == 0 || !is_word(buf.text[at - 1])) && after < buf.text.size() &&
        (buf.text[after] == '(' || buf.text[after] == '{')) {
      uint32_t line = 1;
      size_t start = 0;
      for (size_t i = 0; i < at; ++i) {
        if (buf.text[i] == '\n') { ++line; start = i + 1; }
      }
      d.line = line;
      d.col = static_cast<uint32_t>(at - start + 1);
      return;
    }
  }
}

/* `at` is a `return`. True if it returns `Name(...)` and a function above is
   declared to return `Name`; the diagnostic moves to the name. */
bool place_at_repeated_return_type(const SourceBuffer &buf, size_t at, Diagnostic &d, const char *cls) {
  auto is_name = [](char c) { return isalnum((unsigned char)c) || c == '_' || c == ':'; };
  if (buf.text.compare(at, 6, "return") != 0) return false;
  size_t s = at + 6;
  while (s < buf.text.size() && isspace((unsigned char)buf.text[s])) ++s;
  size_t e = s;
  while (e < buf.text.size() && is_name(buf.text[e])) ++e;
  /* Template arguments belong to the type's name. */
  auto past_arguments = [&](size_t q) {
    if (q >= buf.text.size() || buf.text[q] != '<') return q;
    for (int depth = 0; q < buf.text.size() && buf.text[q] != ';'; ++q) {
      if (buf.text[q] == '<') ++depth;
      else if (buf.text[q] == '>' && --depth == 0) return q + 1;
    }
    return q;
  };
  const std::string name = buf.text.substr(s, e - s);
  const size_t arguments = e;
  e = past_arguments(e);
  if (name.empty() || e >= buf.text.size() || buf.text[e] != '(') return false;
  /* `return T(...)` of a function returning `optional<T>` converts: it repeats
     nothing. `name` is the wrapper itself or an alias of it. */
  const std::string outer = cls ? cls : "";
  if ((outer == "optional" || outer == "variant" || outer == "expected") &&
      name.compare(name.size() < outer.size() ? 0 : name.size() - outer.size(), outer.size(), outer) != 0) {
    const size_t alias = buf.text.find("using " + name + " =");
    if (alias == std::string::npos || buf.text.find(outer, alias) > buf.text.find(';', alias)) return false;
  }
  if (outer == "<sized>" && arguments < e) return false; /* not through an alias */
  /* A braced list of numbers would be a vector of those numbers. */
  if ((name == "std::vector" || name == "vector") && arguments < e) {
    static const char *const numeric[] = {"int", "unsigned", "long", "size_t", "uint32_t", "uint64_t",
                                          "int32_t", "int64_t", "float", "double"};
    std::string element = buf.text.substr(arguments + 1, e - arguments - 2);
    if (element.compare(0, 5, "std::") == 0) element.erase(0, 5);
    const size_t close = buf.text.find(')', e);
    const bool literals = close != std::string::npos && close > e + 1 &&
                          buf.text.substr(e + 1, close - e - 1).find_first_not_of("0123456789, -") == std::string::npos;
    if (literals && std::find_if(std::begin(numeric), std::end(numeric),
                                 [&](const char *t) { return element == t; }) != std::end(numeric)) {
      return false;
    }
  }
  for (size_t p = buf.text.rfind(name, at - 1); p != std::string::npos && p > 0;
       p = buf.text.rfind(name, p - 1)) {
    size_t q = past_arguments(p + name.size());
    if (is_name(buf.text[p - 1]) || q >= buf.text.size() || !isspace((unsigned char)buf.text[q])) {
      continue;
    }
    while (q < buf.text.size() && isspace((unsigned char)buf.text[q])) ++q;
    const size_t id = q;
    while (q < buf.text.size() && is_name(buf.text[q])) ++q;
    if (q > id && q < buf.text.size() && buf.text[q] == '(') {
      if (d.line > 0) d.col += static_cast<uint32_t>(s - at);
      return true;
    }
  }
  return false;
}

/* `text` with comments, literals and preprocessor lines blanked. */
std::string code_only(const std::string &text) {
  std::string out = text;
  auto blank = [&](size_t from, size_t to) {
    for (size_t i = from; i < to && i < out.size(); ++i) {
      if (out[i] != '\n') out[i] = ' ';
    }
  };
  bool line_start = true;
  for (size_t i = 0; i < text.size();) {
    const char c = text[i];
    size_t end = i + 1;
    if (c == '/' && text.compare(i, 2, "//") == 0) {
      end = text.find('\n', i);
    } else if (c == '/' && text.compare(i, 2, "/*") == 0) {
      end = text.find("*/", i + 2);
      if (end != std::string::npos) end += 2;
    } else if (c == '"' || (c == '\'' && (i == 0 || !isalnum((unsigned char)text[i - 1])))) {
      while (end < text.size() && text[end] != c && text[end] != '\n') end += text[end] == '\\' ? 2 : 1;
      ++end;
    } else if (c == '#' && line_start) {
      end = text.find('\n', i);
      while (end != std::string::npos && text[end - 1] == '\\') end = text.find('\n', end + 1);
    } else {
      if (c == '\n') line_start = true;
      else if (!isspace((unsigned char)c)) line_start = false;
      ++i;
      continue;
    }
    if (end == std::string::npos || end > text.size()) end = text.size();
    blank(i, end);
    i = end;
  }
  return out;
}

/* Where the declaration (or, with `in_list`, the parameter) holding `at` begins. */
size_t skip_space(const std::string &code, size_t p, size_t end) {
  while (p < end && isspace((unsigned char)code[p])) ++p;
  return p;
}

/* Where `T a, b` begins, from a comma in it: after the `;`, `{` or closing
   block before it, or a for statement's `(`.  npos for a parameter list. */
size_t start_of_list(const std::string &code, size_t comma) {
  int depth = 0;
  size_t p = comma;
  for (; p > 0; --p) {
    const char c = code[p - 1];
    if (c == ')' || c == ']') {
      ++depth;
    } else if (c == '}') {
      /* A brace initializer's is followed by the list's next comma. */
      const size_t next = skip_space(code, p, code.size());
      if (depth == 0 && !(next < code.size() && (code[next] == ',' || code[next] == ')'))) break;
      ++depth;
    } else if (c == '(' || c == '[') {
      if (depth == 0) {
        size_t w = p - 1;
        while (w > 0 && isspace((unsigned char)code[w - 1])) --w;
        if (c == '(' && w >= 3 && code.compare(w - 3, 3, "for") == 0) break;
        return std::string::npos;
      }
      --depth;
    } else if (c == '{') {
      if (depth == 0) break;
      --depth;
    } else if (depth == 0 && c == ';') {
      break;
    }
  }
  return skip_space(code, p, comma);
}

/* `struct X { ... } name`: where the class's head begins, or npos. */
size_t start_of_defining_declaration(const std::string &code, size_t at) {
  size_t p = at;
  while (p > 0 && (isspace((unsigned char)code[p - 1]) || code[p - 1] == '*' || code[p - 1] == '&')) --p;
  if (p == 0 || code[p - 1] != '}') return std::string::npos;
  int depth = 0;
  for (; p > 0; --p) {
    if (code[p - 1] == '}') ++depth;
    if (code[p - 1] == '{' && --depth == 0) break;
  }
  if (p == 0) return std::string::npos;
  const size_t brace = p - 1;
  for (p = brace; p > 0 && code[p - 1] != ';' && code[p - 1] != '{' && code[p - 1] != '}'; --p) {}
  p = skip_space(code, p, brace);
  static const std::regex key("\\b(struct|class|union|enum)\\b");
  return std::regex_search(code.begin() + p, code.begin() + brace, key) ? p : std::string::npos;
}

size_t start_of_declaration(const std::string &code, size_t at, bool in_list) {
  if (in_list) {
    const size_t defining = start_of_defining_declaration(code, at);
    if (defining != std::string::npos) return defining;
  }
  int depth = 0;
  size_t p = at;
  for (; p > 0; --p) {
    const char c = code[p - 1];
    if (c == ')' || c == ']' || (in_list && c == '>' && !(p > 1 && code[p - 2] == '-'))) {
      ++depth;
    } else if (c == '(' || c == '[' || (in_list && c == '<')) {
      if (depth == 0) break;
      --depth;
    } else if (depth == 0 && in_list && c == ',') {
      const size_t list = start_of_list(code, p - 1);
      if (list != std::string::npos) return list;
      break;
    } else if (depth == 0 && (c == ';' || c == '{' || c == '}')) {
      break;
    } else if (depth == 0 && c == ':' && !(p > 1 && code[p - 2] == ':') && code[p] != ':') {
      break;
    }
  }
  while (p < at && isspace((unsigned char)code[p])) ++p;
  /* Attributes written first are not part of the declaration's range. */
  while (p + 1 < at) {
    size_t q = p;
    if (code.compare(p, 2, "[[") == 0) {
      q = code.find("]]", p + 2);
      if (q == std::string::npos) break;
      q += 2;
    } else if (code.compare(p, 13, "__attribute__") == 0) {
      int depth = 0;
      for (q = p + 13; q < at; ++q) {
        if (code[q] == '(') ++depth;
        else if (code[q] == ')' && --depth == 0) break;
      }
      ++q;
    } else {
      break;
    }
    if (q >= at) break;
    while (q < at && isspace((unsigned char)code[q])) ++q;
    p = q;
  }
  return p;
}

void move_to(const std::string &text, size_t offset, Diagnostic &d) {
  uint32_t line = 1;
  size_t start = 0;
  for (size_t i = 0; i < offset; ++i) {
    if (text[i] == '\n') { ++line; start = i + 1; }
  }
  d.line = line;
  d.col = static_cast<uint32_t>(offset - start + 1);
}

/* EDG does not record how a name was qualified: take `std::` from the source. */
void qualify_as_written(const std::string &head, Diagnostic &d) {
  for (size_t q = d.message.find('\''); q != std::string::npos; q = d.message.find('\'', q + 1)) {
    size_t e = q + 1;
    if (d.message.compare(e, 6, "const ") == 0) e += 6;
    size_t n = e;
    while (n < d.message.size() && (isalnum((unsigned char)d.message[n]) || d.message[n] == '_')) ++n;
    if (n - e < 3 || d.message.compare(n - 2, 2, "_t") != 0) continue;
    if (head.find("std::" + d.message.substr(e, n - e)) != std::string::npos) {
      d.message.insert(e, "std::");
    }
  }
}

/* Takes the bridge's list of a type's using-declared names off the message,
   and says whether the declaration's type is written as one of them. */
bool written_through_using(const std::string &head, Diagnostic &d) {
  const size_t mark = d.message.find('\x01');
  if (mark == std::string::npos) return false;
  const std::string names = d.message.substr(mark + 1);
  d.message.erase(mark);
  for (size_t b = 0, e; (e = names.find(',', b)) != std::string::npos; b = e + 1) {
    const std::string name = names.substr(b, e - b);
    int angles = 0;
    for (size_t i = 0; i + name.size() <= head.size(); ++i) {
      if (head[i] == '<') ++angles;
      if (head[i] == '>') --angles;
      if (angles != 0 || head.compare(i, name.size(), name) != 0) continue;
      const char before = i > 0 ? head[i - 1] : ' ';
      const char after = i + name.size() < head.size() ? head[i + name.size()] : ' ';
      if (!isalnum((unsigned char)before) && before != '_' && !isalnum((unsigned char)after) && after != '_' &&
          after != '<' && after != ':') {
        return true;
      }
    }
  }
  return false;
}

/* A type written `struct X`, or declared with X's body, is spelled so. */
void elaborate_as_written(const std::string &head, Diagnostic &d) {
  const size_t q = d.message.find(" of type '");
  if (q == std::string::npos) return;
  size_t b = q + 10;
  if (d.message.compare(b, 6, "const ") == 0) b += 6;
  size_t n = b;
  while (n < d.message.size() && (isalnum((unsigned char)d.message[n]) || d.message[n] == '_')) ++n;
  const std::string name = d.message.substr(b, n - b);
  if (name.empty() || name == "struct" || name == "class" || name == "union" || name == "enum") return;
  std::smatch m;
  if (std::regex_search(head, m, std::regex("\\b(struct|class|union|enum)\\s+" + name + "\\b"))) {
    d.message.insert(b, m.str(1) + " ");
  }
}

/* What precedes `name` on its line of the definition of the macro used at
   `at`: the type it declares there. */
std::string head_in_macro(const std::string &code, size_t at, const std::string &name) {
  size_t e = at;
  while (e < code.size() && (isalnum((unsigned char)code[e]) || code[e] == '_')) ++e;
  const std::regex define("#[ \\t]*define[ \\t]+" + code.substr(at, e - at) + "\\(");
  std::smatch m;
  if (!std::regex_search(code, m, define)) return "";
  const std::regex declared("\\b" + name + "\\s*[=;({\\[]");
  for (size_t b = static_cast<size_t>(m.position()); b < code.size();) {
    size_t end = code.find('\n', b);
    if (end == std::string::npos) end = code.size();
    const std::string line = code.substr(b, end - b);
    std::smatch found;
    if (std::regex_search(line, found, declared)) return line.substr(0, static_cast<size_t>(found.position()));
    if (line.find_last_not_of(" \t\r") == std::string::npos || line[line.find_last_not_of(" \t\r")] != '\\') break;
    b = end + 1;
  }
  return "";
}

/* A class without a name is placed at its `struct`, not at what follows. */
void point_at_keywords(const SourceBuffer &buf, const std::string &code, Diagnostic &d) {
  const size_t u = d.message.find(" (unnamed at ");
  if (u == std::string::npos) return;
  const size_t end = d.message.find(')', u);
  if (end == std::string::npos) return;
  const size_t col_at = d.message.rfind(':', end);
  const size_t line_at = d.message.rfind(':', col_at - 1);
  if (col_at == std::string::npos || line_at == std::string::npos || line_at < u) return;
  size_t p = buf.offset_of(std::stoul(d.message.substr(line_at + 1, col_at - line_at - 1)),
                           std::stoul(d.message.substr(col_at + 1, end - col_at - 1)));
  while (p > 0 && isspace((unsigned char)code[p - 1])) --p;
  size_t b = p;
  while (b > 0 && isalpha((unsigned char)code[b - 1])) --b;
  const std::string word = code.substr(b, p - b);
  if (word != "struct" && word != "union" && word != "class") return;
  Diagnostic at;
  move_to(buf.text, b, at);
  d.message.replace(line_at + 1, end - line_at - 1, std::to_string(at.line) + ":" + std::to_string(at.col));
}

/* Filters and places the diagnostics of the file in `buf`, by its text. */
/* `\bname\b` in `text`. */
bool used_after(const std::string &text, const char *name) {
  if (all_word_chars(name)) return has_word(text, name);
  return std::regex_search(text, std::regex(std::string("\\b") + name + "\\b"));
}

void place_diags(const SourceBuffer &buf, const std::vector<const EdgSemanticDiag *> &sem_diags,
                 const CheckFilter &filter, std::vector<Diagnostic> &out_diags) {
  const std::string code = code_only(buf.text);
  for (const EdgSemanticDiag *one : sem_diags) {
    const EdgSemanticDiag &sd = *one;
    /* A withdrawal stands whichever name of the check is enabled. */
    if (!sd.check || (!filter.is_enabled(std::string(sd.check, strcspn(sd.check, "!="))) &&
                      !(sd.message && strcmp(sd.message, kWithdraw) == 0))) continue;
    Diagnostic d;
    d.file = buf.path;
    d.line = sd.line;
    d.col = sd.col;
    d.check = sd.check;
    /* `check!alias`: the alias's options leave this one out; `check=alias`: only they report it. */
    const size_t mark = d.check.find_first_of("!=");
    if (mark != std::string::npos) {
      static std::set<std::string> aliases; /* Diagnostic keeps a pointer to the name */
      const char *name = aliases.insert(d.check.substr(mark + 1)).first->c_str();
      (d.check[mark] == '!' ? d.not_alias : d.only_alias) = name;
      d.check.resize(mark);
    }
    d.message = sd.message ? sd.message : "";
    if ((d.message == kHint || d.check == "cppcoreguidelines-init-variables" ||
         d.check == "readability-static-accessed-through-instance" ||
         d.check == "modernize-use-trailing-return-type" ||
         d.check == "readability-make-member-function-const" ||
         d.check == "cppcoreguidelines-prefer-member-initializer" ||
         d.check == "readability-implicit-bool-conversion" ||
         d.check == "readability-convert-member-functions-to-static" ||
         d.check == "cppcoreguidelines-pro-type-static-cast-downcast" ||
         d.check == "performance-unnecessary-value-param" ||
         d.check == "bugprone-string-integer-assignment" ||
         d.check == "modernize-use-structured-binding" ||
         d.check == "modernize-use-integer-sign-comparison" ||
         d.message.compare(0, 45, "constructor does not initialize these fields:") == 0 ||
         d.message.compare(0, 26, "uninitialized record type:") == 0) && sd.entity_name) {
      d.hint = sd.entity_name;
    }
    if (d.check == "modernize-use-trailing-return-type") {
      if (d.message.find("this lambda") == std::string::npos) {
        if (!option_bool(d.check, "TransformFunctions", true)) continue;
      } else {
        const std::string lambdas = option_string(d.check, "TransformLambdas", "all");
        if (lambdas == "none") {
          d.hint.clear();
          d.message = kWithdraw;
          out_diags.push_back(d);
          continue;
        }
      }
    }
    size_t at = buf.offset_of(sd.line, sd.col);
    /* A parameter a macro writes is not at its name. */
    if (d.check == "misc-unused-parameters" && sd.entity_name &&
        buf.text.compare(at, strlen(sd.entity_name), sd.entity_name) != 0 &&
        option_bool(d.check, "IgnoreMacroParameters", false)) {
      continue;
    }
    if (d.check == "cppcoreguidelines-pro-type-static-cast-downcast" &&
        buf.text.compare(at, 11, "static_cast") != 0) {
      continue;
    }
    /* Likewise the token check's `modernize-use-auto`, at the variable's name. */
    if (d.check == "modernize-use-auto") {
      d.message = kWithdraw;
      out_diags.push_back(d);
      continue;
    }
    /* Not a finding: the token check's one on an enum switch is withdrawn.  The
       caller has the token findings, so only say which. */
    if (d.check == "bugprone-switch-missing-default-case") {
      d.message = kWithdraw;
      out_diags.push_back(d);
      continue;
    }
    /* A `goto` written here has the token check's finding, withdrawn if it is
       exempt.  clang takes one from a macro for a backward jump. */
    if (d.check == "cppcoreguidelines-avoid-goto" && sd.entity_name) {
      if (buf.text.compare(at, 4, "goto") != 0 && option_bool(d.check, "IgnoreMacros", false)) continue;
      if (buf.text.compare(at, 4, "goto") == 0) {
        if (strcmp(sd.entity_name, "exempt") != 0) continue;
        d.message = kWithdraw;
      }
      out_diags.push_back(d);
      continue;
    }
    if (d.check == "bugprone-parent-virtual-call") {
      const size_t paren = buf.text.find('(', at);
      if (paren == std::string::npos || buf.text.substr(at, paren - at).find("::") == std::string::npos) {
        continue;
      }
      /* The message quotes the callee as written; the finding is at its
         qualifier, past any `this->`. */
      std::string written = buf.text.substr(at, paren - at);
      while (!written.empty() && isspace((unsigned char)written.back())) written.pop_back();
      const size_t q = d.message.find('\'');
      const size_t e = q == std::string::npos ? q : d.message.find('\'', q + 1);
      if (e != std::string::npos) d.message.replace(q + 1, e - q - 1, written);
      const size_t arrow = written.find("->"), dot = written.find('.');
      size_t skip = arrow != std::string::npos ? arrow + 2 : dot != std::string::npos ? dot + 1 : 0;
      while (skip < written.size() && written[skip] == ' ') ++skip;
      d.col += static_cast<uint32_t>(skip);
    }
    if (d.check == "bugprone-stringview-nullptr") {
      size_t p = at;
      while (p > 0 && buf.text[p - 1] == ' ') --p;
      const size_t line = buf.text.rfind('\n', at);
      const std::string before = buf.text.substr(line == std::string::npos ? 0 : line + 1,
                                                 p - (line == std::string::npos ? 0 : line + 1));
      const size_t cast = before.rfind("static_cast<");
      if (d.message.compare(0, 12, "constructing") == 0 && cast != std::string::npos &&
          before.size() >= 2 && before.compare(before.size() - 2, 2, ">(") == 0) {
        d.message = "casting to basic_string_view from null is undefined; replace with the empty string";
      } else if (p > 1 && buf.text[p - 1] == '{') {
        /* A braced argument or returned value starts at its brace. */
        size_t q = p - 1;
        while (q > 0 && buf.text[q - 1] == ' ') --q;
        if ((q > 0 && (buf.text[q - 1] == '(' || buf.text[q - 1] == ',')) ||
            (q >= 6 && buf.text.compare(q - 6, 6, "return") == 0)) {
          d.col -= static_cast<uint32_t>(at - (p - 1));
        }
      }
    }
    /* An out-of-line constructor is reported where `T::T` starts. */
    if (d.message.compare(0, 45, "constructor does not initialize these fields:") == 0) {
      size_t p = at;
      while (p >= 2 && buf.text.compare(p - 2, 2, "::") == 0) {
        p -= 2;
        while (p > 0 && (isalnum((unsigned char)buf.text[p - 1]) || buf.text[p - 1] == '_')) --p;
      }
      /* `struct A::B` is the class's own head: its finding stays at `B`. */
      size_t w = p;
      while (w > 0 && isspace((unsigned char)buf.text[w - 1])) --w;
      const bool head = (w >= 6 && buf.text.compare(w - 6, 6, "struct") == 0) ||
                        (w >= 5 && buf.text.compare(w - 5, 5, "class") == 0);
      if (!head) {
        d.col -= static_cast<uint32_t>(at - p);
        at = p;
      }
    }
    /* Reported at the variable's name: move to where its declaration starts. */
    if (sd.entity_name && d.check == "cppcoreguidelines-pro-type-member-init" &&
        strcmp(sd.entity_name, "record") == 0) {
      size_t s = buf.text.find_last_of(";{}\n", at);
      s = s == std::string::npos ? 0 : s + 1;
      while (s < at && isspace((unsigned char)buf.text[s])) ++s;
      d.col -= static_cast<uint32_t>(at - s);
    }
    if (d.check == "readability-implicit-bool-conversion" && sd.entity_name && sd.entity_name[0] == '(' &&
        buf.text[at] != '(') {
      size_t p = at;
      while (p > 0 && isspace((unsigned char)buf.text[p - 1])) --p;
      if (p > 0 && buf.text[p - 1] == '(') {
        d.col -= static_cast<uint32_t>(at - (p - 1));
        at = p - 1;
      }
    }
    /* A parenthesized conditional decays at its parenthesis. */
    if (d.check == "cppcoreguidelines-pro-bounds-array-to-pointer-decay" && buf.text[at] != '"') {
      size_t p = at;
      while (p > 0 && isspace((unsigned char)code[p - 1])) --p;
      size_t b = p > 0 ? p - 1 : 0;
      while (b > 0 && isspace((unsigned char)code[b - 1])) --b;
      if (p > 0 && code[p - 1] == '(' &&
          (b == 0 || !(isalnum((unsigned char)code[b - 1]) || strchr("_)>]", code[b - 1])))) {
        int depth = 0;
        for (size_t i = at; i < code.size() && depth >= 0 && code[i] != ';'; ++i) {
          depth += code[i] == '(' ? 1 : code[i] == ')' ? -1 : 0;
          if (depth == 0 && code[i] == '?') {
            d.col -= static_cast<uint32_t>(at - (p - 1));
            at = p - 1;
            break;
          }
        }
      }
    }
    /* clang-tidy leaves conversions that a macro wrote. */
    if (d.check == "readability-implicit-bool-conversion") {
      size_t end = at;
      while (end < buf.text.size() && (isalnum((unsigned char)buf.text[end]) || buf.text[end] == '_')) ++end;
      const std::string word = buf.text.substr(at, end - at);
      if (word == "assert" ||
          (!word.empty() && defines_macro(buf.text, word))) {
        continue;
      }
    }
    if (d.check == "modernize-use-trailing-return-type" && buf.text[at] == '[') {
      const size_t body = code.find('{', at);
      if (body == std::string::npos || code.substr(at, body - at).find("->") != std::string::npos) continue;
    } else if (d.check == "modernize-use-trailing-return-type") {
      size_t s = buf.text.find_last_of(";{}", at);
      s = s == std::string::npos ? 0 : s + 1;
      const std::string head = buf.text.substr(s, at - s);
      if (has_word(head, "auto")) continue;
    }
    bool keep = true;
    for (const Extension &e : extensions()) {
      if (keep && e.post != nullptr) keep = e.post(buf, at, sd.entity_name, d);
    }
    if (!keep) continue;
    /* clang reports these at the start of the declaration. */
    /* A counter declared by `for (...;...;...)` only needs two characters. */
    if (d.check == "readability-identifier-length" && d.message.compare(0, 14, "variable name ") == 0 &&
        sd.entity_name && !find_option(d.check, "IgnoredLoopCounterNames")) {
      const size_t s0 = start_of_declaration(code, at, false);
      size_t p = s0;
      while (p > 0 && isspace((unsigned char)code[p - 1])) --p;
      bool counter = false;
      if (p > 0 && code[p - 1] == '(') {
        --p;
        while (p > 0 && isspace((unsigned char)code[p - 1])) --p;
        const size_t stop = code.find(';', at), colon = code.find(" : ", at);
        /* The ` : ` of a range-based for, not of a conditional expression. */
        counter = p >= 3 && code.compare(p - 3, 3, "for") == 0 && (stop < colon || code.find('?', at) < colon);
      }
      if (counter) {
        const std::string name = sd.entity_name;
        if (name.size() >= 2 || std::string("ijk_").find(name) != std::string::npos) continue;
        d.message = "loop variable name '" + name + "' is too short, expected at least 2 characters";
      }
    }
    if (d.check == "google-explicit-constructor" &&
        d.message.compare(0, 19, "conversion operator") == 0 &&
        buf.text.compare(at, 8, "operator") == 0) {
      size_t paren = buf.text.find('(', at);
      if (paren != std::string::npos) {
        while (paren > at && isspace((unsigned char)buf.text[paren - 1])) --paren;
        d.message.replace(0, 19, "'" + buf.text.substr(at, paren - at) + "'");
      }
    }
    if (d.check == "misc-multiple-inheritance") {
      const size_t st = buf.text.rfind("struct", at);
      const size_t cl = buf.text.rfind("class", at);
      size_t key = st == std::string::npos ? cl : cl == std::string::npos ? st : std::max(st, cl);
      if (key != std::string::npos) d.col -= static_cast<uint32_t>(at - key);
    }
    /* Named again below the using declaration, so used. */
    if (d.check == "misc-unused-using-decls" && sd.entity_name &&
        used_after(code.substr(std::min(code.size(), code.find(';', at))), sd.entity_name)) {
      continue;
    }
    /* What a system macro such as WIFEXITED expands to is not reported. */
    static const std::regex macro_call("^[A-Z][A-Z_0-9]{2,}\\s*\\(");
    if ((d.check == "hicpp-signed-bitwise" || d.check == "bugprone-signed-bitwise") &&
        std::regex_search(code.substr(at, 40), macro_call)) {
      continue;
    }
    /* clang reports these on the declaration in the class, not on an
       out-of-line definition. */
    if ((d.check == "modernize-use-nodiscard" || d.check == "google-explicit-constructor" ||
         d.check == "modernize-use-override") && at >= 2 && code.compare(at - 2, 2, "::") == 0) {
      continue;
    }
    /* A written `virtual` gives way to the specifier. */
    if (d.check == "modernize-use-override") {
      const size_t s = start_of_declaration(code, at, false);
      static const std::regex word("\\bvirtual\\b");
      if (d.message.compare(0, 10, "redundant ") == 0) {
        const bool over = d.message[10] == 'o', final_ = d.message[11] == 'f';
        const std::string o = "'" + option_string(d.check, "OverrideSpelling", "override") + "'";
        const std::string f = "'" + option_string(d.check, "FinalSpelling", "final") + "'";
        const bool virt = at > s && std::regex_search(code.substr(s, at - s), word);
        if (over && final_ && !option_bool(d.check, "AllowOverrideAndFinal", false)) {
          d.message = o + " is redundant since the function is already declared " + f;
        } else if (virt && over && !option_bool(d.check, "AllowVirtualAndOverride", false)) {
          d.message = "'virtual' is redundant since the function is already declared " + o;
        } else if (virt && final_) {
          d.message = "'virtual' is redundant since the function is already declared " + f;
        } else {
          continue;
        }
      }
      const size_t said = d.message.find("annotate this function with ");
      if (said != std::string::npos && at > s && std::regex_search(code.substr(s, at - s), word)) {
        d.message = "prefer using " + d.message.substr(said + 28) + " instead of 'virtual'";
      }
    }
    if (d.check == "misc-const-correctness") {
      /* One a macro declares is placed at the macro's name, which is where
         clang-tidy reports it: what precedes it may be another invocation. */
      const bool from_macro = sd.entity_name && code.compare(at, strlen(sd.entity_name), sd.entity_name) != 0;
      const size_t s = from_macro ? at : start_of_declaration(code, at, true);
      if (d.message.compare(0, 8, "pointee ") == 0) {
        /* Not for `T p[]`, nor for `auto p`, which spells no pointer. */
        const size_t after = code.find_first_not_of(" \t\r\n", at + strlen(sd.entity_name));
        const std::string head =
          from_macro ? head_in_macro(buf.text, at, sd.entity_name) : code.substr(s, at - s);
        if ((after != std::string::npos && code[after] == '[') ||
            (head.find('*') == std::string::npos && has_word(head, "auto"))) {
          continue;
        }
      }
      const std::string head =
          from_macro ? head_in_macro(buf.text, at, sd.entity_name) : code.substr(s, at - s);
      /* A forwarding reference is left alone. */
      static const std::regex forwarding("\\bauto\\s*&&");
      if (written_through_using(head, d) || std::regex_search(head, forwarding)) continue;
      qualify_as_written(buf.text.substr(s, at - s), d);
      elaborate_as_written(head, d);
      point_at_keywords(buf, code, d);
      move_to(buf.text, s, d);
      /* One per declaration. */
      if (!out_diags.empty() && out_diags.back().file == d.file && out_diags.back().check == d.check &&
          out_diags.back().line == d.line &&
          out_diags.back().col == d.col && out_diags.back().message == d.message) {
        continue;
      }
    }
    /* IgnoreMacros: a class a macro writes does not have its name here. */
    if (d.check == "cppcoreguidelines-special-member-functions" && sd.entity_name &&
        buf.text.compare(at, strlen(sd.entity_name), sd.entity_name) != 0 &&
        option_bool(d.check, "IgnoreMacros", true)) {
      const size_t word = buf.text.find_first_not_of(" \t", at);
      if (word == std::string::npos || buf.text.compare(word, 6, "class ") != 0) {
        if (buf.text.compare(word, 7, "struct ") != 0) continue;
      }
    }
    if (d.check == "bugprone-easily-swappable-parameters") {
      const size_t s = start_of_declaration(code, at, true);
      qualify_as_written(buf.text.substr(s, at - s), d);
      move_to(buf.text, s, d);
    }
    /* The semantic finding is at the call's `(`; clang-tidy's is at `reset`. */
    if (sd.entity_name && strcmp(sd.entity_name, "reset") == 0 &&
        (d.check == "modernize-make-unique" || d.check == "modernize-make-shared")) {
      const size_t name = buf.text.rfind("reset", at);
      if (name == std::string::npos || at - name > 64) continue;
      move_to(buf.text, name, d);
    }
    /* A cast a system header's macro makes is that header's business. */
    if (d.check == "performance-no-int-to-ptr") {
      static const char *const kSystem[] = {"MAP_FAILED", "SIG_IGN",   "SIG_DFL",      "SIG_ERR",
                                            "SIG_HOLD",   "RTLD_NEXT", "RTLD_DEFAULT", "SEM_FAILED"};
      bool system = false;
      for (const char *m : kSystem) system |= buf.text.compare(at, strlen(m), m) == 0;
      if (system) continue;
    }
    if (d.check == "modernize-use-nodiscard") move_to(buf.text, start_of_declaration(code, at, false), d);
    if (d.check == "performance-enum-size" && at > 0) {
      /* An enum without a name of its own is reported at `enum`. */
      const size_t before = code.find_last_not_of(" \t\r\n", at - 1);
      const size_t key = code.rfind("enum", at);
      const bool named = code[at] != '{' && before != std::string::npos &&
                         (code.compare(before >= 3 ? before - 3 : 0, 4, "enum") == 0 ||
                          code.compare(before >= 4 ? before - 4 : 0, 5, "class") == 0 ||
                          code.compare(before >= 5 ? before - 5 : 0, 6, "struct") == 0 || code[before] == ']');
      if (!named && key != std::string::npos) {
        const std::string was = ":" + std::to_string(d.line) + ":" + std::to_string(d.col) + ")'";
        move_to(buf.text, key, d);
        const size_t p = d.message.find(was);
        if (p != std::string::npos) {
          d.message.replace(p, was.size(), ":" + std::to_string(d.line) + ":" + std::to_string(d.col) + ")'");
        }
      }
    }
    if (d.check == "fuchsia-statically-constructed-objects" ||
        d.check == "bugprone-derived-method-shadowing-base-method" ||
        (d.check == "cppcoreguidelines-pro-type-vararg" &&
         d.message.compare(0, 14, "do not declare") == 0)) {
      size_t s = buf.text.find_last_of(";{}(\n", at);
      s = s == std::string::npos ? 0 : s + 1;
      while (s < at && isspace((unsigned char)buf.text[s])) ++s;
      /* `T a{1}, b{2};`: the later object's finding is at the declaration too. */
      size_t first = at;
      while (d.check == "fuchsia-statically-constructed-objects") {
        const auto before = [&](size_t p) {
          while (p > 0 && isspace((unsigned char)buf.text[p - 1])) --p;
          return p == 0 ? std::string::npos : p - 1;
        };
        const size_t comma = before(first);
        if (comma == std::string::npos || buf.text[comma] != ',') break;
        size_t p = before(comma);
        if (p == std::string::npos || (buf.text[p] != '}' && buf.text[p] != ')')) break;
        for (int depth = 0;; --p) {
          const char c = buf.text[p];
          depth += c == ')' || c == '}' ? 1 : c == '(' || c == '{' ? -1 : 0;
          if (depth == 0 || p == 0) break;
        }
        while (p > 0 && isspace((unsigned char)buf.text[p - 1])) --p;
        while (p > 0 && (isalnum((unsigned char)buf.text[p - 1]) || buf.text[p - 1] == '_')) --p;
        first = p;
      }
      if (first != at) {
        s = buf.text.find_last_of(";{}(\n", first);
        s = s == std::string::npos ? 0 : s + 1;
        while (s < first && isspace((unsigned char)buf.text[s])) ++s;
        move_to(buf.text, s, d);
      } else {
        d.col -= static_cast<uint32_t>(at - s);
      }
    }
    /* Only `return Type(...)` repeating the declared return type. */
    if (d.check == "modernize-return-braced-init-list" &&
        !place_at_repeated_return_type(buf, at, d, sd.entity_name)) {
      continue;
    }
    /* Reported at the constructor: move to the member's initializer. */
    if (sd.entity_name && (d.check == "performance-move-constructor-init" ||
                           d.check == "readability-redundant-member-init" ||
                           (d.check == "modernize-use-default-member-init" && d.message.rfind("member ", 0) == 0))) {
      place_at_initializer(buf, at, sd.entity_name, d);
    }
    if (sd.check_kind == EDG_SEM_USE_OVERRIDE && d.message.find(" redundant ") == std::string::npos) {
      FixIt fix;
      if (compute_override_fixit(buf, sd.line, sd.col, fix)) {
        d.fixes.push_back(std::move(fix));
      }
    }
    out_diags.push_back(std::move(d));
  }

}

}  // namespace

void warmup_host_toolchain() {
  (void)get_host_toolchain();
}

bool any_semantic_check(const CheckFilter &filter) {
  for (const auto &ci : all_checks()) {
    if (ci.tier == 2 && filter.is_enabled(ci.name)) return true;
  }
  /* Token checks whose remaining cases need types. */
  return filter.is_enabled("google-readability-casting") ||
         filter.is_enabled("readability-implicit-bool-conversion") || filter.is_enabled("modernize-use-auto") ||
         filter.is_enabled("modernize-replace-auto-ptr") || filter.is_enabled("modernize-use-nullptr") ||
         filter.is_enabled("hicpp-use-nullptr") || filter.is_enabled("readability-container-size-empty") ||
         filter.is_enabled("cppcoreguidelines-avoid-goto") || filter.is_enabled("cert-flp30-c") ||
         filter.is_enabled("bugprone-reserved-identifier") || filter.is_enabled("cert-dcl51-cpp") ||
         filter.is_enabled("cert-dcl37-c") || filter.is_enabled("modernize-use-bool-literals") ||
         filter.is_enabled("readability-use-std-min-max") || filter.is_enabled("readability-named-parameter") ||
         filter.is_enabled("modernize-min-max-use-initializer-list") || filter.is_enabled("modernize-loop-convert") ||
         filter.is_enabled("readability-avoid-return-with-void-value") ||
         filter.is_enabled("modernize-make-unique") || filter.is_enabled("modernize-make-shared") ||
         filter.is_enabled("modernize-use-std-print") || filter.is_enabled("modernize-use-std-format") ||
         filter.is_enabled("modernize-avoid-bind") || filter.is_enabled("readability-redundant-nested-if");
}

bool run_tier2_checks(const SourceBuffer &buf,
                      bool is_cpp,
                      bool is_cuda,
                      const std::vector<std::string> &extra_flags,
                      const std::string &edg_base_dir,
                      const CheckFilter &filter,
                      const std::vector<std::string> &headers,
                      std::vector<Diagnostic> &out_diags,
                      std::vector<std::string> &crashed) {
  if (!any_semantic_check(filter) && !filter.is_enabled("misc-include-cleaner")) return true;

  /* Check if user specified -std= */
  std::string std_flag;
  bool effective_cpp = is_cpp;
  for (const auto &f : extra_flags) {
    bool cpp_ov = effective_cpp;
    std::string mapped = map_std_flag(f, cpp_ov);
    if (!mapped.empty()) {
      std_flag = mapped;
      effective_cpp = cpp_ov;
    }
  }

  const auto &tc = get_host_toolchain();

  std::vector<std::string> args;
  args.push_back("edg-tidy");
  args.push_back("-w"); /* suppress EDG's own compiler warnings */
  /* Keep unreferenced entities in the IL: they are checked too. */
  args.push_back("--no_remove_unneeded_entities");
  args.push_back("-D_POSIX_SOURCE");
  args.push_back("-D__CHAR_BIT__=8");

  /* Set EDG_BASE if we have an edg-base directory; else disable predefined macro file */
  bool have_base = false;
  if (!edg_base_dir.empty()) {
    struct stat st;
    if (stat(edg_base_dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
      setenv("EDG_BASE", edg_base_dir.c_str(), 1);
      have_base = true;
    }
  }
  if (!have_base) {
    args.push_back("--clear_flag=use_predefined_macro_file");
  }

  if (effective_cpp) {
    args.push_back(std_flag.empty() ? "--c++23" : std_flag);
    args.push_back("--g++");
    args.push_back("-tused");
    /* clang's template depth: EDG's 64 stops a std::tie of many values. */
    args.push_back("--pending_instantiations=1024");
  } else {
    args.push_back("--c");
    args.push_back(std_flag.empty() ? "--c23" : std_flag);
    args.push_back("--gcc");
  }
  if (is_cuda) {
    args.push_back("--cuda");
  }
  if (!tc.gnu_version.empty()) {
    args.push_back("--gnu_version=" + tc.gnu_version);
  }

  /* User / compile_commands flags */
  unsetenv("EDG_TIDY_OPENMP");
  for (size_t i = 0; i < extra_flags.size(); ++i) {
    const std::string &f = extra_flags[i];
    if (f.rfind("-std=", 0) == 0) continue; /* already mapped */
    /* EDG has no OpenMP and rejects the option: openmp-exception-escape
       reads the pragmas itself. */
    if (f.rfind("-fopenmp", 0) == 0) {
      setenv("EDG_TIDY_OPENMP", "1", 1);
      args.push_back("-D_OPENMP=201511");
      continue;
    }
    if (f == "-x" && i + 1 < extra_flags.size()) {
      ++i;
      continue;
    }
    args.push_back(f);
  }

  /* Host GCC/libstdc++ system include paths */
  const auto &sys_incs = effective_cpp ? tc.cxx_sys_includes : tc.c_sys_includes;
  for (const auto &d : sys_incs) {
    args.push_back("--sys_include=" + d);
  }
  if (have_base) {
    args.push_back("--sys_include=" + edg_base_dir + "/include");
  }

  args.push_back(buf.path);

  std::vector<char *> argv;
  argv.reserve(args.size() + 1);
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);

  EdgSemanticDiag *sem_diags = nullptr;
  size_t sem_count = 0;
  std::vector<const char *> header_paths;
  for (const std::string &h : headers) header_paths.push_back(h.c_str());
  const int status = edg_tidy_analyze_file(static_cast<int>(args.size()), argv.data(), header_paths.data(),
                                           header_paths.size(), &sem_diags, &sem_count);

  std::vector<std::vector<const EdgSemanticDiag *>> per_file(headers.size() + 1);
  for (size_t i = 0; i < sem_count; ++i) {
    const size_t file = static_cast<size_t>(sem_diags[i].header + 1);
    if (sem_diags[i].check != nullptr && strcmp(sem_diags[i].check, "@macro") == 0) {
      /* Carried to the parent process, which applies the IgnoreMacros options. */
      out_diags.push_back({buf.path, sem_diags[i].line, sem_diags[i].col, "@macro", sem_diags[i].message, {}, false});
    } else if (sem_diags[i].check != nullptr && strcmp(sem_diags[i].check, "@private-new") == 0) {
      /* A marker for ignore_macros, carried with the findings out of the child process. */
      out_diags.push_back({buf.path, sem_diags[i].line, sem_diags[i].col, "@private-new", "", {}, false});
    } else if (sem_diags[i].check == nullptr) {
      crashed.push_back(headers[file - 1]);
    } else {
      per_file[file].push_back(&sem_diags[i]);
    }
  }
  if (!per_file[0].empty()) place_diags(buf, per_file[0], filter, out_diags);
  for (size_t i = 0; i < headers.size(); ++i) {
    SourceBuffer header;
    if (!per_file[i + 1].empty() && header.load(headers[i])) place_diags(header, per_file[i + 1], filter, out_diags);
  }

  edg_tidy_free_diags(sem_diags, sem_count);
  return status == 0;
}

}  // namespace edgtidy
