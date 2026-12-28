/* remaining: see ext.h.  The last checks clang-tidy has and edg-tidy lacked;
   their semantic halves are in remaining.inc. */
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "ext.h"

namespace edgtidy {

/* The text with comments, string and character literals blanked, offsets kept. */
static std::string rem_blank(const std::string &t) {
  std::string out = t;
  const size_t n = t.size();
  auto wipe = [&](size_t a, size_t b) {
    for (size_t i = a; i < b && i < n; ++i) {
      if (out[i] != '\n') out[i] = ' ';
    }
  };
  for (size_t i = 0; i < n;) {
    if (t.compare(i, 2, "//") == 0) {
      size_t e = t.find('\n', i);
      if (e == std::string::npos) e = n;
      wipe(i, e);
      i = e;
    } else if (t.compare(i, 2, "/*") == 0) {
      size_t e = t.find("*/", i + 2);
      e = e == std::string::npos ? n : e + 2;
      wipe(i, e);
      i = e;
    } else if (t[i] == 'R' && i + 1 < n && t[i + 1] == '"') {
      const size_t open = t.find('(', i + 2);
      if (open == std::string::npos) break;
      const std::string close = ")" + t.substr(i + 2, open - i - 2) + "\"";
      size_t e = t.find(close, open);
      e = e == std::string::npos ? n : e + close.size();
      wipe(i + 2, e - 1);
      i = e;
    } else if (t[i] == '"' || (t[i] == '\'' && !(i > 0 && isalnum((unsigned char)t[i - 1])))) {
      size_t e = i + 1;
      while (e < n && t[e] != t[i] && t[e] != '\n') e += t[e] == '\\' ? 2 : 1;
      wipe(i + 1, e);
      i = e + 1;
    } else {
      ++i;
    }
  }
  return out;
}

namespace {

/* ---- readability-identifier-naming ---- */

const char *const kNaming = "readability-identifier-naming";

enum Case { kAny, kLower, kCamelBack, kUpper, kCamel, kCamelSnake, kCamelSnakeBack, kLeadingUpper, kNone };

struct Style {
  Case casing = kNone;
  std::string prefix, suffix, ignored;
  bool set = false;
};

Case parse_case(const std::string &s) {
  static const std::pair<const char *, Case> cases[] = {
      {"aNy_CasE", kAny},           {"lower_case", kLower},
      {"camelBack", kCamelBack},    {"UPPER_CASE", kUpper},
      {"CamelCase", kCamel},        {"Camel_Snake_Case", kCamelSnake},
      {"camel_Snake_Back", kCamelSnakeBack}, {"Leading_upper_snake_case", kLeadingUpper}};
  for (const auto &c : cases) {
    if (s == c.first) return c.second;
  }
  return kNone;
}

Style style_of(const std::string &kind) {
  Style s;
  s.casing = parse_case(option_string(kNaming, kind + "Case", ""));
  s.prefix = option_string(kNaming, kind + "Prefix", "");
  s.suffix = option_string(kNaming, kind + "Suffix", "");
  s.ignored = option_string(kNaming, kind + "IgnoredRegexp", "");
  s.set = s.casing != kNone || !s.prefix.empty() || !s.suffix.empty() || !s.ignored.empty();
  return s;
}

bool matches_case(const std::string &n, Case c) {
  static const std::regex res[] = {
      std::regex("^.*"),
      std::regex("^[a-z][a-z0-9_]*$"),
      std::regex("^[a-z][a-zA-Z0-9]*$"),
      std::regex("^[A-Z][A-Z0-9_]*$"),
      std::regex("^[A-Z][a-zA-Z0-9]*$"),
      std::regex("^[A-Z]([a-z0-9]*(_[A-Z])?)*$"),
      std::regex("^[a-z]([a-z0-9]*(_[A-Z])?)*$"),
      std::regex("^[A-Z][a-z0-9_]*$")};
  return c == kNone || std::regex_search(n, res[c]);
}

std::vector<std::string> words_of(const std::string &name) {
  static const std::regex splitter("([a-z0-9A-Z]*)(_+)|([A-Z]?[a-z0-9]+)([A-Z]|$)|([A-Z]+)([A-Z]|$)");
  std::vector<std::string> words;
  size_t from = 0;
  while (from <= name.size()) {
    size_t to = name.find('_', from);
    if (to == std::string::npos) to = name.size();
    std::string part = name.substr(from, to - from);
    from = to + 1;
    std::smatch m;
    while (!part.empty() && std::regex_search(part, m, splitter)) {
      size_t used = 0;
      if (m[2].length() != 0) {
        words.push_back(m[1].str());
        used = m[0].length();
      } else if (m[3].length() != 0) {
        words.push_back(m[3].str());
        used = m[0].length() - m[4].length();
      } else if (m[5].length() != 0) {
        words.push_back(m[5].str());
        used = m[0].length() - m[6].length();
      }
      if (used == 0) break;
      part = part.substr(m.position(0) + used);
    }
  }
  return words;
}

std::string lower(std::string s) {
  for (char &c : s) c = (char)tolower((unsigned char)c);
  return s;
}
std::string upper(std::string s) {
  for (char &c : s) c = (char)toupper((unsigned char)c);
  return s;
}
std::string capital(const std::string &s) {
  return s.empty() ? s : upper(s.substr(0, 1)) + lower(s.substr(1));
}

std::string fixup_case(const std::string &name, Case c) {
  const std::vector<std::string> w = words_of(name);
  if (w.empty() || c == kAny || c == kNone) return name;
  std::string out;
  for (size_t i = 0; i < w.size(); ++i) {
    switch (c) {
      case kLower: out += (i ? "_" : "") + lower(w[i]); break;
      case kUpper: out += (i ? "_" : "") + upper(w[i]); break;
      case kCamel: out += capital(w[i]); break;
      case kCamelBack: out += i ? capital(w[i]) : lower(w[i]); break;
      case kCamelSnake: out += (i ? "_" : "") + capital(w[i]); break;
      case kCamelSnakeBack: out += i ? "_" + capital(w[i]) : lower(w[i]); break;
      case kLeadingUpper: out += i ? "_" + lower(w[i]) : capital(w[i]); break;
      default: break;
    }
  }
  return out;
}

/* Does `name` break the style, in a way clang-tidy would rewrite? */
bool violates(const std::string &name, const Style &s) {
  if (!s.ignored.empty()) {
    try {
      if (std::regex_match(name, std::regex(s.ignored))) return false;
    } catch (const std::regex_error &) {
    }
  }
  std::string core = name;
  bool ok = true;
  if (core.size() >= s.prefix.size() && core.compare(0, s.prefix.size(), s.prefix) == 0) {
    core.erase(0, s.prefix.size());
  } else {
    ok = false;
  }
  if (core.size() >= s.suffix.size() &&
      core.compare(core.size() - s.suffix.size(), s.suffix.size(), s.suffix) == 0) {
    core.erase(core.size() - s.suffix.size());
  } else {
    ok = false;
  }
  if (ok && matches_case(core, s.casing)) return false;
  return s.prefix + fixup_case(core, s.casing) + s.suffix != name;
}

/* "GlobalConstantPointer" -> "global constant pointer". */
std::string spelled(const std::string &kind) {
  std::string out;
  for (char c : kind) {
    if (isupper((unsigned char)c) && !out.empty()) out += ' ';
    out += (char)tolower((unsigned char)c);
  }
  return out;
}

/* The kinds that apply to a declaration, most specific first (clang-tidy's
   findStyleKind): the first one with a style decides. */
std::vector<const char *> kinds_of(char kind, const std::string &flags) {
  const auto has = [&](char c) { return flags.find(c) != std::string::npos; };
  std::vector<const char *> k;
  const auto add = [&](bool when, const char *name) {
    if (when) k.push_back(name);
  };
  switch (kind) {
    case 'N':
      add(has('i'), "InlineNamespace");
      add(true, "Namespace");
      break;
    case 'E':
      add(has('d'), "ScopedEnum");
      add(true, "Enum");
      break;
    case 'C':
      add(has('d'), "ScopedEnumConstant");
      add(true, "EnumConstant");
      add(true, "Constant");
      break;
    case 'T': add(true, "Typedef"); break;
    case 'A': add(true, "TypeAlias"); break;
    case 'O': add(true, "Concept"); break;
    case 'R':
      add(has('a'), "AbstractClass");
      if (has('S')) {
        add(true, "Struct");
        add(true, "Class");
      } else if (has('K')) {
        add(true, "Class");
        add(true, "Struct");
      } else {
        add(true, "Union");
      }
      break;
    case 'D':
      if (has('c')) {
        add(true, "ConstantMember");
        add(true, "Constant");
      }
      add(has('R'), "PrivateMember");
      add(has('T'), "ProtectedMember");
      add(has('U'), "PublicMember");
      add(true, "Member");
      break;
    case 'P':
      add(has('x'), "ConstexprVariable");
      if (has('c')) {
        add(has('p'), "ConstantPointerParameter");
        add(true, "ConstantParameter");
        add(true, "Constant");
      }
      add(has('k'), "ParameterPack");
      add(has('p'), "PointerParameter");
      add(true, "Parameter");
      break;
    case 'V':
      add(has('x'), "ConstexprVariable");
      if (has('c')) {
        add(has('m'), "ClassConstant");
        add(has('g') && has('p'), "GlobalConstantPointer");
        add(has('g'), "GlobalConstant");
        add(has('s'), "StaticConstant");
        add(has('l') && has('p'), "LocalConstantPointer");
        add(has('l'), "LocalConstant");
        add(true, "Constant");
      }
      add(has('m'), "ClassMember");
      add(has('g') && has('p'), "GlobalPointer");
      add(has('g'), "GlobalVariable");
      add(has('s'), "StaticVariable");
      add(has('l') && has('p'), "LocalPointer");
      add(has('l'), "LocalVariable");
      add(true, "Variable");
      break;
    case 'M':
      add(has('x'), "ConstexprMethod");
      add(has('x'), "ConstexprFunction");
      add(has('s'), "ClassMethod");
      add(has('v'), "VirtualMethod");
      add(has('R'), "PrivateMethod");
      add(has('T'), "ProtectedMethod");
      add(has('U'), "PublicMethod");
      add(true, "Method");
      add(true, "Function");
      break;
    case 'F':
      add(has('x'), "ConstexprFunction");
      add(has('g'), "GlobalFunction");
      add(true, "Function");
      break;
    case 'Y':
      add(true, "TypeTemplateParameter");
      add(true, "TemplateParameter");
      break;
    case 'W':
      add(true, "ValueTemplateParameter");
      add(true, "TemplateParameter");
      break;
    case 'Z':
      add(true, "TemplateTemplateParameter");
      add(true, "TemplateParameter");
      break;
    case 'm': add(true, "MacroDefinition"); break;
    default: break;
  }
  return k;
}

/* The message for `name` declared as `kind`, or "" when it is fine. */
std::string naming_message(char kind, const std::string &flags, const std::string &name) {
  for (const char *k : kinds_of(kind, flags)) {
    const Style s = style_of(k);
    if (!s.set) continue;
    if (!violates(name, s)) return "";
    return "invalid case style for " + spelled(k) + " '" + name + "'";
  }
  return "";
}

bool ident(char c) { return isalnum((unsigned char)c) || c == '_'; }

const std::string &blanked(const SourceBuffer &buf) {
  static std::string path, text;
  static size_t size = (size_t)-1;
  if (path != buf.path || size != buf.text.size()) {
    path = buf.path;
    size = buf.text.size();
    text = rem_blank(buf.text);
  }
  return text;
}

struct Word {
  size_t at;
  std::string text;
};

/* The name of parameter `index` of the list opening after `at`, if written. */
bool parameter_name(const std::string &t, size_t at, int index, Word *out) {
  size_t i = t.find_first_of("(;{}", at);
  if (i == std::string::npos || t[i] != '(') return false;
  if (i >= 8 && t.compare(i - 8, 8, "operator") == 0) i = t.find('(', i + 2);
  int depth = 0, param = 0;
  std::vector<Word> words;
  bool defaulted = false;
  for (++i; i < t.size(); ++i) {
    const char c = t[i];
    if (depth == 0 && (c == ',' || c == ')')) {
      if (param == index) break;
      if (c == ')') return false;
      ++param;
      words.clear();
      defaulted = false;
      continue;
    }
    if (c == '(' || c == '<' || c == '{' || c == '[') {
      /* `(*name)` declares; other brackets hide what is inside. */
      if (c == '(' && !defaulted) {
        size_t j = i + 1;
        while (j < t.size() && isspace((unsigned char)t[j])) ++j;
        if (j < t.size() && (t[j] == '*' || t[j] == '&')) {
          while (j < t.size() && (t[j] == '*' || t[j] == '&' || isspace((unsigned char)t[j]))) ++j;
          size_t e = j;
          while (e < t.size() && ident(t[e])) ++e;
          if (e > j && param == index) {
            *out = {j, t.substr(j, e - j)};
            return true;
          }
        }
      }
      ++depth;
    } else if (c == ')' || (c == '>' && t[i - 1] != '-') || c == '}' || c == ']') {
      --depth;
    } else if (depth == 0 && c == '=') {
      defaulted = true;
    } else if (depth == 0 && !defaulted) {
      if (ident(c)) {
        size_t e = i;
        while (e < t.size() && ident(t[e])) ++e;
        words.push_back({i, t.substr(i, e - i)});
        i = e - 1;
      } else if (c == '*' || c == '&' || c == ':') {
        words.push_back({i, std::string(1, c)});
      } else if (c == '.') {
        words.push_back({i, "."});
      }
    } else if (depth == 1 && c == '>') {
      --depth;
    }
    if (depth == 0 && c == '>' && !defaulted) words.push_back({i, ">"});
  }
  if (words.size() < 2) return false;
  const Word &last = words.back();
  if (!ident(last.text[0]) || isdigit((unsigned char)last.text[0])) return false;
  static const std::unordered_set<std::string> types = {
      "const", "volatile", "struct", "class", "enum", "union", "typename", "unsigned", "signed",
      "int", "char", "long", "short", "float", "double", "bool", "void", "auto", "wchar_t"};
  if (types.count(last.text) || words[words.size() - 2].text == ":") return false;
  bool typed = false;
  for (size_t w = 0; w + 1 < words.size(); ++w) {
    const std::string &s = words[w].text;
    typed |= s != "const" && s != "volatile" && s != "struct" && s != "class" && s != "enum" && s != "union" &&
             s != "typename" && s != ":" && s != "register";
  }
  if (!typed) return false;
  *out = last;
  return true;
}

/* `name` among the arguments of the call at `at`, written once. */
bool macro_argument(const std::string &t, size_t at, const std::string &name, size_t *out) {
  size_t i = at;
  while (i < t.size() && ident(t[i])) ++i;
  while (i < t.size() && isspace((unsigned char)t[i])) ++i;
  if (i == at || i >= t.size() || t[i] != '(') return false;
  int depth = 0;
  for (; i < t.size(); ++i) {
    if (t[i] == '(') ++depth;
    if (t[i] == ')' && --depth == 0) return false;
    if (ident(t[i])) {
      size_t e = i;
      while (e < t.size() && ident(t[e])) ++e;
      if (t.compare(i, e - i, name) == 0) {
        *out = i;
        return true;
      }
      i = e - 1;
    }
  }
  return false;
}

/* Is the name at `at` an item of a lambda introducer? */
bool in_capture_list(const std::string &t, size_t at) {
  size_t i = at;
  while (i > 0 && (isspace((unsigned char)t[i - 1]) || t[i - 1] == '&' || t[i - 1] == '.')) --i;
  if (i == 0 || (t[i - 1] != '[' && t[i - 1] != ',')) return false;
  int depth = 0;
  for (; i > 0; --i) {
    const char c = t[i - 1];
    if (c == ')' || c == ']' || c == '}') ++depth;
    if (c == '(' || c == '{') {
      if (depth == 0) return false;
      --depth;
    }
    if (c == '[') {
      if (depth == 0) break;
      --depth;
    }
    if (c == ';') return false;
  }
  if (i == 0) return false;
  size_t b = i - 1;
  while (b > 0 && isspace((unsigned char)t[b - 1])) --b;
  if (b == 0) return true;
  if (t[b - 1] == ')' || t[b - 1] == ']') return false;
  if (!ident(t[b - 1])) return true;
  size_t w = b;
  while (w > 0 && ident(t[w - 1])) --w;
  return t.compare(w, b - w, "return") == 0;
}

void place(const SourceBuffer &buf, size_t at, Diagnostic &d) {
  const auto it = std::upper_bound(buf.line_offsets.begin(), buf.line_offsets.end(), at);
  const size_t line = (size_t)(it - buf.line_offsets.begin());
  d.line = (uint32_t)line;
  d.col = (uint32_t)(at - buf.line_offsets[line - 1] + 1);
}

bool naming_post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  if (entity == nullptr) return false;
  const std::string e = entity;
  const size_t a = e.find('|'), b = e.find('|', a + 1);
  if (a == std::string::npos || b == std::string::npos) return false;
  char kind = e[0];
  std::string flags = e.substr(a + 1, b - a - 1), name = e.substr(b + 1);
  if (at >= buf.text.size()) return false;
  if (kind == 'p') {
    Word w;
    if (!parameter_name(blanked(buf), at, atoi(flags.c_str()), &w)) return false;
    kind = 'P';
    flags.erase(0, flags.find('#') + 1);
    name = w.text;
    place(buf, w.at, d);
  } else if (kind == 'O') {
    /* EDG's position is the header's: the name follows `concept`. */
    const std::string &t = blanked(buf);
    size_t c = t.find("concept", at);
    if (c == std::string::npos) return false;
    c = t.find(name, c + 7);
    if (c == std::string::npos) return false;
    place(buf, c, d);
  } else if (buf.text.compare(at, name.size(), name) != 0) {
    /* Not written here: clang-tidy still names what a macro argument spells. */
    size_t w = 0;
    if (!macro_argument(blanked(buf), at, name, &w)) return false;
    place(buf, w, d);
  }
  if (kind == 'I') {
    const std::string &t = blanked(buf);
    size_t c = at + name.size();
    while (c < t.size() && isspace((unsigned char)t[c])) ++c;
    if (c >= t.size() || (t[c] != '=' && t[c] != '{' && t[c] != '(') || !in_capture_list(t, at)) return false;
    kind = 'V';
  }
  d.message = naming_message(kind, flags, name);
  return !d.message.empty();
}

void naming_macros(const TokenPass &pass) {
  const std::string &t = blanked(pass.buf);
  for (size_t i = 0; i < t.size();) {
    size_t p = i;
    while (p < t.size() && (t[p] == ' ' || t[p] == '\t')) ++p;
    size_t end = t.find('\n', i);
    if (end == std::string::npos) end = t.size();
    if (p < end && t[p] == '#') {
      size_t q = p + 1;
      while (q < end && (t[q] == ' ' || t[q] == '\t')) ++q;
      if (t.compare(q, 6, "define") == 0) {
        q += 6;
        while (q < end && (t[q] == ' ' || t[q] == '\t')) ++q;
        size_t e = q;
        while (e < end && ident(t[e])) ++e;
        const std::string msg = naming_message('m', "", t.substr(q, e - q));
        if (e > q && !msg.empty()) {
          const uint32_t line = (uint32_t)(std::upper_bound(pass.buf.line_offsets.begin(),
                                                            pass.buf.line_offsets.end(), i) -
                                           pass.buf.line_offsets.begin());
          pass.report(line, (uint32_t)(q - i + 1), kNaming, msg);
        }
      }
    }
    i = end + 1;
  }
}

/* Does `name` pass the comma-separated globs of `list`? The last match wins. */
bool glob_allows(const std::string &list, const std::string &name) {
  CheckFilter f;
  f.add_rules(list);
  return f.is_enabled(name, false);
}

bool restrict_include_post(const SourceBuffer &buf, const char *entity, Diagnostic &d) {
  const std::string name = entity != nullptr ? entity : "";
  if (name.empty() || glob_allows(option_string(d.check, "Includes", "*"), name)) return false;
  const std::string &t = blanked(buf);
  for (size_t i = 0; i < buf.text.size();) {
    size_t end = buf.text.find('\n', i);
    if (end == std::string::npos) end = buf.text.size();
    size_t p = i;
    while (p < end && (t[p] == ' ' || t[p] == '\t')) ++p;
    if (p < end && t[p] == '#') {
      const std::string line = buf.text.substr(p + 1, end - p - 1);
      const size_t w = line.find_first_not_of(" \t");
      if (w != std::string::npos && line.compare(w, 7, "include") == 0 &&
          (line.find('<' + name + '>') != std::string::npos ||
           line.find('"' + name + '"') != std::string::npos)) {
        place(buf, p, d);
        d.message = "system include " + name + " not allowed";
        return true;
      }
    }
    i = end + 1;
  }
  return false;
}

/* Is the third argument of the call at `at` a lone `sizeof`? */
bool sizeof_size(const std::string &t, size_t at) {
  size_t i = t.find('(', at);
  if (i == std::string::npos) return false;
  int depth = 0, commas = 0;
  size_t third = std::string::npos;
  for (; i < t.size(); ++i) {
    if (t[i] == '(' || t[i] == '[' || t[i] == '{') ++depth;
    if (t[i] == ')' || t[i] == ']' || t[i] == '}') --depth;
    if (depth == 0) break;
    if (depth == 1 && t[i] == ',' && ++commas == 2) third = i + 1;
  }
  if (third == std::string::npos) return false;
  std::string a = t.substr(third, i - third);
  const auto trim = [](std::string &s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    size_t b = 0;
    while (b < s.size() && isspace((unsigned char)s[b])) ++b;
    s.erase(0, b);
  };
  trim(a);
  while (a.size() > 1 && a.front() == '(' && a.back() == ')') {
    a = a.substr(1, a.size() - 2);
    trim(a);
  }
  if (a.compare(0, 6, "sizeof") != 0 || (a.size() > 6 && ident(a[6]))) return false;
  std::string rest = a.substr(6);
  trim(rest);
  if (rest.empty()) return false;
  if (rest[0] != '(') return rest.find_first_of("+*/-<> ") == std::string::npos;
  int p = 0;
  for (size_t k = 0; k < rest.size(); ++k) {
    if (rest[k] == '(') ++p;
    if (rest[k] == ')' && --p == 0) return k + 1 == rest.size();
  }
  return false;
}

/* ---- fuchsia-temporary-objects, zircon-temporary-objects ---- */

struct FileClass {
  std::string qualified;
  bool constructor = false, destructor = false;
};

/* Is the brace at `i` of a namespace (1), a class (2) or anything else (0)? */
int brace_kind(const std::vector<Tok> &k, size_t i, std::string *name) {
  size_t j = i;
  while (j > 0 && k[j - 1].text != ";" && k[j - 1].text != "{" && k[j - 1].text != "}" && k[j - 1].text != ")" &&
         k[j - 1].text != "(" && k[j - 1].text != "=") {
    --j;
    const std::string &w = k[j].text;
    if (w == "namespace" || w == "class" || w == "struct" || w == "union") {
      if (j > 0 && k[j - 1].text == "enum") return 0;
      size_t n = j + 1;
      while (n < i && k[n].kind == EDG_TOK_IDENTIFIER && n + 1 < i && k[n + 1].text == "::") n += 2;
      if (n < i && k[n].kind == EDG_TOK_IDENTIFIER) *name = k[n].text;
      return w == "namespace" ? 1 : 2;
    }
  }
  return 0;
}

struct Scopes {
  std::vector<std::pair<int, std::string>> stack;
  bool code() const {
    for (const auto &s : stack) {
      if (s.first == 0) return true;
    }
    return false;
  }
  void step(const std::vector<Tok> &k, size_t i) {
    if (k[i].text == "{") {
      std::string name;
      const int kind = brace_kind(k, i, &name);
      stack.push_back({kind, name});
    } else if (k[i].text == "}" && !stack.empty()) {
      stack.pop_back();
    }
  }
};

std::unordered_map<std::string, FileClass> file_classes(const std::vector<Tok> &k) {
  std::unordered_map<std::string, FileClass> out;
  Scopes sc;
  for (size_t i = 0; i < k.size(); ++i) {
    sc.step(k, i);
    if (k[i].text == "{" && !sc.stack.empty() && sc.stack.back().first == 2 && !sc.stack.back().second.empty()) {
      std::string q;
      for (const auto &s : sc.stack) {
        if (s.first != 0 && !s.second.empty()) q += (q.empty() ? "" : "::") + s.second;
      }
      out[sc.stack.back().second].qualified = q;
    } else if (!sc.stack.empty() && sc.stack.back().first == 2 && i + 1 < k.size() && k[i + 1].text == "(" &&
               k[i].text == sc.stack.back().second && i > 0) {
      const std::string &p = k[i - 1].text;
      if (p == "~") out[k[i].text].destructor = true;
      else if (p == "{" || p == ";" || p == "}" || p == ":" || p == "explicit" || p == "constexpr" ||
               p == "inline") {
        out[k[i].text].constructor = true;
      }
    }
  }
  return out;
}

/* Is the `:` or `,` before `i` part of a constructor's initializer list? */
bool in_mem_init(const std::vector<Tok> &k, size_t i) {
  int depth = 0, questions = 0;
  for (size_t j = i; j > 0; --j) {
    const std::string &w = k[j - 1].text;
    if (w == ")" || w == "}" || w == "]") ++depth;
    else if (w == "(" || w == "{" || w == "[") {
      if (depth == 0) return false;
      --depth;
    } else if (depth != 0) {
      continue;
    } else if (w == ";") {
      return false;
    } else if (w == "?") {
      ++questions;
    } else if (w == ":") {
      if (questions-- > 0) return false;
      return j > 1 && (k[j - 2].text == ")" || k[j - 2].text == "noexcept" || k[j - 2].text == "try");
    }
  }
  return false;
}

void temporary_objects(const TokenPass &pass, const char *check) {
  const std::vector<std::string> names = option_list(check, "Names", "");
  if (names.empty()) return;
  const std::vector<Tok> &k = pass.toks;
  const auto classes = file_classes(k);
  Scopes sc;
  for (size_t i = 0; i < k.size(); ++i) {
    sc.step(k, i);
    if (k[i].kind != EDG_TOK_IDENTIFIER) continue;
    const std::string &w = k[i].text;
    for (const std::string &n : names) {
      const size_t c = n.rfind("::");
      if (w != (c == std::string::npos ? n : n.substr(c + 2))) continue;
      /* The qualifiers written before the name must be the pattern's. */
      size_t start = i;
      std::string written = w;
      while (start >= 2 && k[start - 1].text == "::" && k[start - 2].kind == EDG_TOK_IDENTIFIER) {
        start -= 2;
        written = k[start].text + "::" + written;
      }
      if (start != i && k[i - 2].text == w) break; /* a constructor's definition */
      const std::string &longer = written.size() > n.size() ? written : n;
      const std::string &shorter = written.size() > n.size() ? n : written;
      if (longer.size() != shorter.size() &&
          longer.compare(longer.size() - shorter.size() - 2, std::string::npos, "::" + shorter) != 0) {
        break;
      }
      if (start > 0 && k[start - 1].text == "::") --start;
      size_t open = i + 1;
      std::string targs;
      if (open < k.size() && k[open].text == "<") {
        int depth = 0;
        for (; open < k.size(); ++open) {
          const std::string &t = k[open].text;
          targs += (t == "," ? ", " : t);
          if (t == "<") ++depth;
          if (t == ">") --depth;
          if (t == ">>") depth -= 2;
          if (depth <= 0 || t == ";") break;
        }
        ++open;
      }
      if (open >= k.size() || (k[open].text != "(" && k[open].text != "{") || start == 0) break;
      const size_t close = find_matching(k, open);
      if (close == std::string::npos) break;
      const std::string &p = k[start - 1].text;
      const bool statement = p == "{" || p == ";" || p == "}" || p == ")" || p == "else" || p == "do";
      bool expression = p == "=" || p == "(" || p == "return" || p == "?" || p == "throw" || p == "+" ||
                        p == "[" || p == "&&" || p == "||" || p == "==" || p == "<<";
      if (p == "," || p == ":") expression = !in_mem_init(k, start) && (p == "," || sc.code());
      /* `T(x);` declares x, but `T(1);` cannot. */
      const bool literal = open + 1 < close && k[open + 1].kind != EDG_TOK_IDENTIFIER &&
                           !k[open + 1].text.empty() &&
                           (isdigit((unsigned char)k[open + 1].text[0]) || k[open + 1].text[0] == '"');
      if (statement) expression = sc.code() && (close == open + 1 || k[open].text == "{" || literal ||
                                                (close + 1 < k.size() && k[close + 1].text == "."));
      if (p == "{" && !sc.stack.empty() && sc.stack.back().first == 2) expression = false;
      if (!expression) break;
      /* `T(x)` is a cast, which clang-tidy misses when T has a destructor. */
      int depth = 0;
      size_t commas = 0;
      for (size_t j = open + 1; j < close; ++j) {
        if (k[j].text == "(" || k[j].text == "{" || k[j].text == "[") ++depth;
        if (k[j].text == ")" || k[j].text == "}" || k[j].text == "]") --depth;
        if (depth == 0 && k[j].text == ",") ++commas;
      }
      const auto it = classes.find(w);
      const bool single = k[open].text == "(" && close > open + 1 && commas == 0;
      if (single && it != classes.end() && it->second.destructor) break;
      /* Braces around values of an aggregate construct nothing. */
      if (it != classes.end() && !it->second.constructor && k[open].text == "{") break;
      std::string type = it != classes.end() && targs.empty() ? it->second.qualified : written;
      if (c != std::string::npos && written.size() < n.size() && it == classes.end()) type = n;
      pass.report(k[start], check, "creating a temporary object of type '" + type + targs + "' is prohibited");
      break;
    }
  }
}

void tokens(const TokenPass &pass) {
  if (pass.filter.is_enabled(kNaming)) naming_macros(pass);
  if (!pass.is_cpp) return;
  if (pass.filter.is_enabled("fuchsia-temporary-objects") || pass.filter.is_enabled("zircon-temporary-objects")) {
    temporary_objects(pass, "fuchsia-temporary-objects");
  }
}

bool post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  if (d.check == kNaming) return naming_post(buf, at, entity, d);
  if (d.check == "portability-restrict-system-includes") return restrict_include_post(buf, entity, d);
  if (d.check == "bugprone-raw-memory-call-on-non-trivial-type") return sizeof_size(blanked(buf), at);
  return true;
}

#define REM_SEM(n) {n, 2, false, nullptr}
static RegisterExtension reg({{{"readability-identifier-naming", 1, false, nullptr},
                               REM_SEM("readability-identifier-naming"),
                               REM_SEM("bugprone-default-operator-new-on-overaligned-type"),
                               {"cert-mem57-cpp", 2, false, "bugprone-default-operator-new-on-overaligned-type"},
                               REM_SEM("bugprone-raw-memory-call-on-non-trivial-type"),
                               REM_SEM("portability-restrict-system-includes"),
                               REM_SEM("portability-template-virtual-member-function"),
                               REM_SEM("misc-confusable-identifiers"),
                               {"fuchsia-temporary-objects", 1, false, nullptr},
                               {"zircon-temporary-objects", 1, false, "fuchsia-temporary-objects"}},
                              {"readability-identifier-naming", "portability-restrict-system-includes",
                               "bugprone-default-operator-new-on-overaligned-type", "cert-mem57-cpp",
                               "bugprone-raw-memory-call-on-non-trivial-type",
                               "portability-template-virtual-member-function", "misc-confusable-identifiers",
                               "fuchsia-temporary-objects", "zircon-temporary-objects"},
                              {"cert-mem57-cpp", "zircon-temporary-objects"},
                              tokens,
                              post});

}  // namespace
}  // namespace edgtidy
