/* bugprone: see ext.h. */
#include <cstdlib>
#include <cstring>
#include "ext.h"

#include <cctype>
#include <set>

namespace edgtidy {
namespace {

/* ---- filters over the semantic diagnostics ---- */

/* Places `d` at byte `pos` of the file. */
void move_to(const SourceBuffer &buf, size_t pos, Diagnostic &d) {
  size_t line = buf.line_offsets.size();
  while (line > 1 && buf.line_offsets[line - 1] > pos) --line;
  d.line = static_cast<uint32_t>(line);
  d.col = static_cast<uint32_t>(pos - buf.line_offsets[line - 1] + 1);
}

size_t skip_space_back(const std::string &s, size_t p) {
  while (p > 0 && isspace(static_cast<unsigned char>(s[p - 1]))) --p;
  return p;
}

size_t skip_space(const std::string &s, size_t p) {
  while (p < s.size() && isspace(static_cast<unsigned char>(s[p]))) ++p;
  return p;
}

bool word_char(char c) { return isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

/* Names match regardless of case and of underscores at either end. */
std::string comparable(const std::string &n) {
  const size_t a = n.find_first_not_of('_'), b = n.find_last_not_of('_');
  std::string out = a == std::string::npos ? "" : n.substr(a, b - a + 1);
  for (char &c : out) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return out;
}

/* `at` is an argument; the check is about the `name=` comment before it. */
/* The Comment*Literals and Comment*InitLists options: the argument at `at` has no
   comment naming its parameter. */
bool missing_comment(const SourceBuffer &buf, size_t at, const char *param, Diagnostic &d) {
  const std::string &s = buf.text;
  const char *check = "bugprone-argument-comment";
  auto on = [&](const char *option) { return option_bool(check, option, false); };
  auto quoted_end = [&](size_t q) {
    const char quote = s[q];
    for (++q; q < s.size() && s[q] != quote; ++q) {
      if (s[q] == '\\') ++q;
    }
    return q + 1;
  };
  size_t p = at;
  if (p < s.size() && (s[p] == '-' || s[p] == '+')) p = skip_space(s, p + 1);
  size_t word = p;
  while (word < s.size() && word_char(s[word])) ++word;
  const std::string head = s.substr(p, word - p);
  const char *kind = nullptr;
  bool literal = true;
  size_t end = word;
  if (p >= s.size()) return false;
  if (head == "true" || head == "false") kind = "CommentBoolLiterals";
  else if (head == "nullptr") kind = "CommentNullPtrs";
  else if (isdigit(static_cast<unsigned char>(s[p])) || (s[p] == '.' && isdigit(static_cast<unsigned char>(s[p + 1])))) {
    while (end < s.size() && (word_char(s[end]) || s[end] == '.' || s[end] == '\'' ||
                              ((s[end] == '+' || s[end] == '-') && strchr("eEpP", s[end - 1]) != nullptr))) {
      ++end;
    }
    const std::string number = s.substr(p, end - p);
    const bool hex = number.compare(0, 2, "0x") == 0 || number.compare(0, 2, "0X") == 0;
    if (number.find('_') != std::string::npos) kind = "CommentUserDefinedLiterals";
    else if (number.find('.') != std::string::npos || (!hex && number.find_first_of("eE") != std::string::npos)) {
      kind = "CommentFloatLiterals";
    } else {
      kind = "CommentIntegerLiterals";
    }
  } else if (s[p] == '\'' || ((head == "L" || head == "u" || head == "U" || head == "u8") && s[word] == '\'')) {
    kind = "CommentCharacterLiterals";
    end = quoted_end(s[p] == '\'' ? p : word);
  } else if (s[p] == '"' || ((head == "L" || head == "u" || head == "U" || head == "u8") && s[word] == '"')) {
    kind = "CommentStringLiterals";
    end = quoted_end(s[p] == '"' ? p : word);
  } else if ((head == "R" || head == "LR" || head == "uR" || head == "UR" || head == "u8R") && s[word] == '"') {
    kind = "CommentStringLiterals";
    const size_t open = s.find('(', word);
    if (open == std::string::npos) return false;
    const size_t close = s.find(")" + s.substr(word + 1, open - word - 1) + "\"", open);
    if (close == std::string::npos) return false;
    end = close + open - word + 1;
  } else {
    literal = false;
    size_t q = word;
    while (q + 1 < s.size() && s[q] == ':' && s[q + 1] == ':') {
      for (q += 2; q < s.size() && word_char(s[q]); ++q) {
      }
    }
    q = skip_space(s, q);
    if (q >= s.size() || s[q] != '{') return false;
    kind = q == p ? "CommentAnonymousInitLists" : "CommentTypedInitLists";
    int depth = 0;
    for (end = q; end < s.size(); ++end) {
      if (s[end] == '{') ++depth;
      else if (s[end] == '}' && --depth == 0) break;
    }
    ++end;
  }
  end = skip_space(s, end);
  if (end >= s.size() || (s[end] != ',' && s[end] != ')') || !on(kind)) return false;
  const size_t before = skip_space_back(s, at);
  if (before == 0 || (s[before - 1] != '(' && s[before - 1] != ',' && s[before - 1] != '{')) return false;
  if (s[end] == ')' && s[before - 1] != ',' && on("IgnoreSingleArgument")) return false;
  /* `f((1))`: the argument is the parenthesized expression. */
  if (s[before - 1] == '(') {
    const size_t outer = skip_space_back(s, before - 1);
    if (outer > 0 && (s[outer - 1] == '(' || s[outer - 1] == ',')) return false;
  }
  d.message = std::string("argument comment missing for ") + (literal ? "literal " : "") + "argument '" + param + "'";
  return true;
}

/* Argument `index` of the call whose '(' is the first at or after `at`. */
size_t argument_start(const std::string &s, size_t at, int index) {
  size_t p = s.find('(', at);
  if (p == std::string::npos) return p;
  int depth = 0;
  for (++p; p < s.size() && index > 0; ++p) {
    const char c = s[p];
    if (c == '(' || c == '{' || c == '[') ++depth;
    else if (c == ')' || c == '}' || c == ']') --depth;
    else if (c == ',' && depth == 0) --index;
  }
  /* The comment written for it comes first. */
  for (p = skip_space(s, p); s.compare(p, 2, "/*") == 0;) {
    const size_t end = s.find("*/", p + 2);
    if (end == std::string::npos) return end;
    p = skip_space(s, end + 2);
  }
  return p;
}

/* `T()` or `T(a, b)` at `at`: the comment a parenthesized temporary lacks. */
bool missing_temporary_comment(const SourceBuffer &buf, size_t at, const char *param, Diagnostic &d) {
  const std::string &s = buf.text;
  if (!option_bool("bugprone-argument-comment", "CommentParenthesizedTemporaries", false)) return false;
  size_t p = at;
  while (p < s.size() && (word_char(s[p]) || s[p] == ':')) ++p;
  if (p == at) return false;
  p = skip_space(s, p);
  int angle = 0;
  if (p < s.size() && s[p] == '<') {
    do {
      if (s[p] == '<') ++angle;
      else if (s[p] == '>') --angle;
      ++p;
    } while (p < s.size() && angle > 0);
    p = skip_space(s, p);
  }
  if (p >= s.size() || s[p] != '(') return false;
  int depth = 0;
  bool comma = false, empty = skip_space(s, p + 1) < s.size() && s[skip_space(s, p + 1)] == ')';
  for (; p < s.size(); ++p) {
    if (s[p] == '(' || s[p] == '{' || s[p] == '[' || s[p] == '<') ++depth;
    else if (s[p] == ')' || s[p] == '}' || s[p] == ']' || s[p] == '>') {
      if (--depth == 0 && s[p] == ')') break;
    } else if (s[p] == ',' && depth == 1) comma = true;
  }
  if (!empty && !comma) return false;
  p = skip_space(s, p + 1);
  const size_t before = skip_space_back(s, at);
  if (p >= s.size() || (s[p] != ',' && s[p] != ')') || before == 0 || (s[before - 1] != '(' && s[before - 1] != ',')) {
    return false;
  }
  if (s[p] == ')' && s[before - 1] != ',' && option_bool("bugprone-argument-comment", "IgnoreSingleArgument", false)) {
    return false;
  }
  d.message = std::string("argument comment missing for argument '") + param + "'";
  return true;
}

bool argument_comment(const SourceBuffer &buf, size_t at, const char *param, Diagnostic &d) {
  const std::string &s = buf.text;
  if (param == nullptr) return false;
  if (*param == '\001') {
    char *name = nullptr;
    const long index = std::strtol(param + 1, &name, 10);
    at = argument_start(s, at, static_cast<int>(index));
    if (at == std::string::npos || at >= s.size() || s[at] != '{') return false;
    move_to(buf, at, d);
    param = name + 1;
  }
  const bool temporary = *param == '\002';
  if (temporary) ++param;
  const size_t end = skip_space_back(s, at);
  if (end < 4 || s.compare(end - 2, 2, "*/") != 0) {
    return temporary && missing_temporary_comment(buf, at, param, d) ? true : missing_comment(buf, at, param, d);
  }
  const size_t open = s.rfind("/*", end - 2);
  if (open == std::string::npos) return false;
  size_t p = skip_space(s, open + 2);
  const size_t from = p;
  while (p < end - 2 && word_char(s[p])) ++p;
  const std::string word = s.substr(from, p - from);
  p = skip_space(s, p);
  if (word.empty() || p >= end - 2 || s[p] != '=' || skip_space(s, p + 1) != end - 2) return false;
  if (option_bool("bugprone-argument-comment", "StrictMode", false) ? word == param
                                                                    : comparable(word) == comparable(param)) {
    return false;
  }
  d.message = "argument name '" + word + "' in comment does not match parameter name '" + param +
              "'";
  move_to(buf, open, d);
  return true;
}

/* Reported at the method's name: clang points at the start of its declaration. */
bool declaration_start(const SourceBuffer &buf, size_t at, Diagnostic &d) {
  const std::string &s = buf.text;
  size_t p = at;
  while (p > 0) {
    const char c = s[p - 1];
    if (c == ';' || c == '{' || c == '}') break;
    if (c == ':' && !(p >= 2 && s[p - 2] == ':') && !(p < s.size() && s[p] == ':')) break;
    --p;
  }
  move_to(buf, skip_space(s, p), d);
  return true;
}

/* Elements of the braced list opening at `open`, or -1. */
long list_length(const std::string &s, size_t open) {
  int depth = 0;
  long commas = 0;
  bool any = false, pending = false;
  for (size_t p = open; p < s.size(); ++p) {
    const char c = s[p];
    if (c == '{' || c == '(' || c == '[') {
      if (depth++ == 1) any = pending = true;
    } else if (c == '}' || c == ')' || c == ']') {
      if (--depth == 0) return any ? commas + (pending ? 1 : 0) : 0;
    } else if (depth == 1 && c == ',') {
      ++commas;
      pending = false;
    } else if (depth >= 1 && !isspace(static_cast<unsigned char>(c))) {
      any = pending = true;
    }
  }
  return -1;
}

/* `at` is a variable's name; `entity` is "array bound:enum name". */
bool enum_initializer(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  if (entity == nullptr) return false;
  std::string e = entity;
  /* A member's initializer may also be `name()` or `name{}`. */
  const bool member = !e.empty() && (e[0] == 'm' || e[0] == 'n');
  const bool parens = member && e[0] == 'm'; /* a struct needs braces */
  if (member) e.erase(0, 1);
  const size_t colon = e.find(':');
  const std::string bound = e.substr(0, colon), type = e.substr(colon + 1);
  const std::string &s = buf.text;
  size_t p = at;
  while (p < s.size() && word_char(s[p])) ++p;
  p = skip_space(s, p);
  while (p < s.size() && s[p] == '[') {
    p = s.find(']', p);
    if (p == std::string::npos) return false;
    p = skip_space(s, p + 1);
  }
  const bool assigned = p < s.size() && s[p] == '=';
  if (assigned) p = skip_space(s, p + 1);
  if (p >= s.size()) return false;
  if (member && ((s[p] == '(' && parens) || (s[p] == '{' && !assigned))) {
    /* `name(Enum())` and `name{Enum{}}` are reported at the inner value. */
    const size_t q = skip_space(s, p + 1);
    if (s.compare(q, type.size(), type) == 0) p = q;
  }
  if (s[p] == '{' || (parens && s[p] == '(')) {
    const long n = list_length(s, p);
    if (n < 0 || (bound.empty() ? n != 0 : n >= atol(bound.c_str()))) return false;
  } else if ((assigned || member) && s.compare(p, type.size(), type) == 0) {
    const size_t q = skip_space(s, p + type.size());
    const size_t r = q < s.size() ? skip_space(s, q + 1) : q;
    if (r >= s.size() || !((s[q] == '(' && s[r] == ')') || (s[q] == '{' && s[r] == '}'))) {
      return false;
    }
    if (s[q] == '{') p = q; /* `Enum{}` is at its brace */
  } else {
    return false;
  }
  move_to(buf, p, d);
  return true;
}

bool post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  if (d.check == "bugprone-argument-comment") return argument_comment(buf, at, entity, d);
  if (d.check == "bugprone-multi-level-implicit-pointer-conversion" &&
      !option_bool(d.check, "EnableInC", true) && buf.path.size() > 2 && buf.path.compare(buf.path.size() - 2, 2, ".c") == 0) {
    return false;
  }
  if (d.check == "bugprone-misleading-setter-of-reference") return declaration_start(buf, at, d);
  if (d.check == "bugprone-invalid-enum-default-initialization") {
    return enum_initializer(buf, at, entity, d);
  }
  return true;
}

/* ---- token checks ---- */

bool is(const std::vector<Tok> &t, size_t i, const char *text) {
  return i < t.size() && t[i].text == text;
}

/* The `>` closing the `<` at `i`, or npos. */
size_t angle_end(const std::vector<Tok> &t, size_t i) {
  int angles = 0, parens = 0;
  for (size_t j = i; j < t.size(); ++j) {
    const std::string &x = t[j].text;
    if (x == "(" || x == "[" || x == "{") ++parens;
    else if (x == ")" || x == "]" || x == "}") --parens;
    else if (x == ";") return std::string::npos;
    if (parens != 0) continue;
    if (x == "<") ++angles;
    else if (x == ">") --angles;
    else if (x == ">>") angles -= 2;
    if (angles <= 0) return j;
  }
  return std::string::npos;
}

/* The comma-separated pieces of (open, close) at the outer level. */
std::vector<std::pair<size_t, size_t>> pieces(const std::vector<Tok> &t, size_t open,
                                              size_t close) {
  std::vector<std::pair<size_t, size_t>> out;
  int depth = 0;
  size_t from = open + 1;
  for (size_t j = open + 1; j < close; ++j) {
    const std::string &x = t[j].text;
    if (x == "(" || x == "[" || x == "{" || x == "<") ++depth;
    else if (x == ")" || x == "]" || x == "}" || x == ">") --depth;
    else if (x == ">>") depth -= 2;
    else if (x == "," && depth == 0) {
      out.emplace_back(from, j);
      from = j + 1;
    }
  }
  if (from < close) out.emplace_back(from, close);
  return out;
}

/* The single (non-pack) type parameters of a template head. */
std::set<std::string> type_params(const std::vector<Tok> &t, size_t open, size_t close) {
  std::set<std::string> out;
  for (const auto &p : pieces(t, open, close)) {
    size_t j = p.first;
    if (!(is(t, j, "typename") || is(t, j, "class"))) continue;
    if (j + 1 < p.second && t[j + 1].kind == EDG_TOK_IDENTIFIER) out.insert(t[j + 1].text);
  }
  return out;
}

bool mentions(const std::vector<Tok> &t, size_t from, size_t to, const char *word) {
  for (size_t j = from; j < to && j < t.size(); ++j) {
    if (t[j].text.find(word) != std::string::npos) return true;
  }
  return false;
}

/* `T &&name` for one of `params`: the name, or "" for an unnamed one; false otherwise. */
bool forwarding_param(const std::vector<Tok> &t, size_t from, size_t to,
                      const std::set<std::string> &params, std::string *name) {
  if (to - from < 2 || params.count(t[from].text) == 0 || !is(t, from + 1, "&&")) return false;
  size_t j = from + 2;
  if (j < to && is(t, j, "...")) ++j;
  *name = j < to && t[j].kind == EDG_TOK_IDENTIFIER ? t[j].text : "";
  return true;
}

void forwarding_overload(const TokenPass &pass) {
  const std::vector<Tok> &t = pass.toks;
  struct Body {
    size_t open, close;
    std::string name;
    int deleted; /* copy and move constructors declared `= delete` */
  };
  std::vector<Body> classes;
  for (size_t i = 0; i + 2 < t.size(); ++i) {
    if (!(is(t, i, "class") || is(t, i, "struct")) || t[i + 1].kind != EDG_TOK_IDENTIFIER) continue;
    size_t j = i + 2;
    if (is(t, j, "final")) ++j;
    while (j < t.size() && !is(t, j, "{") && !is(t, j, ";") && !is(t, j, "(") && !is(t, j, ")")) ++j;
    if (!is(t, j, "{")) continue;
    const size_t close = find_matching(t, j);
    if (close == std::string::npos) continue;
    classes.push_back({j, close, t[i + 1].text, 0});
  }
  for (const Body &c : classes) {
    std::vector<size_t> found;
    int deleted = 0;
    for (size_t i = c.open + 1; i < c.close; ++i) {
      if (is(t, i, "{")) { /* member bodies and nested classes */
        const size_t e = find_matching(t, i);
        if (e != std::string::npos) i = e;
        continue;
      }
      if (t[i].text == c.name && is(t, i + 1, "(")) {
        const size_t rp = find_matching(t, i + 1);
        if (rp != std::string::npos && is(t, rp + 1, "=") && is(t, rp + 2, "delete") &&
            mentions(t, i + 2, rp, c.name.c_str()) &&
            (mentions(t, i + 2, rp, "&&") || mentions(t, i + 2, rp, "&"))) {
          ++deleted;
        }
        continue;
      }
      if (!is(t, i, "template") || !is(t, i + 1, "<")) continue;
      const size_t head = angle_end(t, i + 1);
      if (head == std::string::npos) continue;
      size_t j = head + 1;
      while (is(t, j, "explicit") || is(t, j, "constexpr") || is(t, j, "inline")) ++j;
      if (!(j < c.close && t[j].text == c.name && is(t, j + 1, "("))) continue;
      const size_t rp = find_matching(t, j + 1);
      if (rp == std::string::npos) continue;
      if (mentions(t, i + 2, head, "enable_if") || mentions(t, i + 2, head, "requires") ||
          mentions(t, j + 2, rp, "enable_if") || is(t, rp + 1, "requires")) {
        continue;
      }
      const auto params = pieces(t, j + 1, rp);
      std::string name;
      if (params.empty() || is(t, params[0].first + 2, "...") ||
          !forwarding_param(t, params[0].first, params[0].second,
                            type_params(t, i + 1, head), &name)) {
        continue;
      }
      bool rest_defaulted = true;
      for (size_t k = 1; k < params.size(); ++k) {
        bool def = false;
        for (size_t q = params[k].first; q < params[k].second; ++q) def = def || is(t, q, "=");
        rest_defaulted = rest_defaulted && def;
      }
      if (rest_defaulted) found.push_back(j);
    }
    if (deleted >= 2) continue;
    for (size_t j : found) {
      pass.report(t[j], "bugprone-forwarding-reference-overload",
                  "constructor accepting a forwarding reference can hide the copy and move "
                  "constructors");
    }
  }
}

/* std::move applied to the parameter `name` inside (open, close), lambdas excluded. */
void moves_of(const TokenPass &pass, size_t open, size_t close, const std::string &name) {
  const std::vector<Tok> &t = pass.toks;
  for (size_t i = open + 1; i < close; ++i) {
    if (is(t, i, "[") && i > 0 && t[i - 1].kind != EDG_TOK_IDENTIFIER && !is(t, i - 1, ")") &&
        !is(t, i - 1, "]") && !is(t, i + 1, "[")) {
      size_t j = find_matching(t, i);
      if (j == std::string::npos) continue;
      ++j;
      if (is(t, j, "(")) j = find_matching(t, j);
      while (j < close && !is(t, j, "{") && !is(t, j, ";")) ++j;
      if (j < close && is(t, j, "{")) {
        const size_t e = find_matching(t, j);
        if (e != std::string::npos) i = e;
      }
      continue;
    }
    /* `move(x)` after `using std::move;` or `using namespace std;` too. */
    bool bare = false;
    if (is(t, i, "move") && is(t, i + 1, "(") && i > 0 && !is(t, i - 1, "::") && !is(t, i - 1, ".") &&
        !is(t, i - 1, "->") && i + 3 < t.size() && t[i + 2].text == name && is(t, i + 3, ")")) {
      for (size_t u = 0; u + 3 < i && !bare; ++u) {
        bare = is(t, u, "using") && ((is(t, u + 1, "std") && is(t, u + 2, "::") && is(t, u + 3, "move")) ||
                                     (is(t, u + 1, "namespace") && is(t, u + 2, "std")));
      }
    }
    if (bare || (is(t, i, "std") && is(t, i + 1, "::") && is(t, i + 2, "move") && is(t, i + 3, "(") &&
                 i + 5 < t.size() && t[i + 4].text == name && is(t, i + 5, ")"))) {
      pass.report(t[i], "bugprone-move-forwarding-reference",
                  "forwarding reference passed to std::move(), which may unexpectedly cause "
                  "lvalues to be moved; use std::forward() instead");
    }
  }
}

/* The body of the function or lambda whose parameter list closes at `rp`. */
void forwarded_body(const TokenPass &pass, size_t rp, const std::vector<std::string> &names) {
  const std::vector<Tok> &t = pass.toks;
  size_t j = rp + 1;
  int parens = 0;
  for (; j < t.size(); ++j) {
    if (is(t, j, "(")) ++parens;
    else if (is(t, j, ")")) --parens;
    else if (parens == 0 && (is(t, j, "{") || is(t, j, ";"))) break;
  }
  if (!is(t, j, "{")) return;
  const size_t e = find_matching(t, j);
  if (e == std::string::npos) return;
  for (const std::string &n : names) moves_of(pass, j, e, n);
}

void move_forwarding(const TokenPass &pass) {
  const std::vector<Tok> &t = pass.toks;
  for (size_t i = 0; i + 1 < t.size(); ++i) {
    size_t lp = std::string::npos;
    std::set<std::string> params;
    if (is(t, i, "template") && is(t, i + 1, "<")) {
      const size_t head = angle_end(t, i + 1);
      if (head == std::string::npos) continue;
      params = type_params(t, i + 1, head);
      if (params.empty()) continue;
      for (size_t j = head + 1; j < t.size(); ++j) {
        if (is(t, j, "{") || is(t, j, ";") || is(t, j, "class") || is(t, j, "struct")) break;
        if (is(t, j, "(") && t[j - 1].kind == EDG_TOK_IDENTIFIER) {
          lp = j;
          break;
        }
      }
    } else if (is(t, i, "]") && is(t, i + 1, "(")) {
      lp = i + 1;
      params.insert("auto");
    }
    if (lp == std::string::npos) continue;
    const size_t rp = find_matching(t, lp);
    if (rp == std::string::npos) continue;
    std::vector<std::string> names;
    for (const auto &p : pieces(t, lp, rp)) {
      std::string name;
      if (forwarding_param(t, p.first, p.second, params, &name) && !name.empty()) {
        names.push_back(name);
      }
    }
    if (!names.empty()) forwarded_body(pass, rp, names);
  }
}

/* Forward declarations whose only definition or twin lives in another namespace. */
void forward_declarations(const TokenPass &pass) {
  const std::vector<Tok> &t = pass.toks;
  struct Record {
    size_t tok;
    std::string ns;
    bool defined;
  };
  std::vector<Record> records;
  std::vector<std::string> stack; /* "" for a brace that is not a namespace's */
  std::vector<std::string> where(t.size());
  std::string ns;
  int other = 0;
  auto current = [&stack]() {
    std::string out;
    for (const std::string &s : stack) {
      if (s.empty() || s == "extern") continue;
      out += out.empty() ? s : "::" + s;
    }
    return out;
  };
  for (size_t i = 0; i < t.size(); ++i) {
    where[i] = ns;
    if (is(t, i, "namespace") && !(i > 0 && is(t, i - 1, "using"))) {
      std::string name;
      size_t j = i + 1;
      for (; j < t.size() && !is(t, j, "{") && !is(t, j, ";") && !is(t, j, "="); ++j) {
        if (t[j].kind == EDG_TOK_IDENTIFIER && t[j].text != "inline") {
          name += name.empty() ? t[j].text : "::" + t[j].text;
        }
      }
      if (!is(t, j, "{")) continue;
      stack.push_back(name.empty() ? "(anonymous namespace)" : name);
      ns = current();
      i = j;
    } else if (is(t, i, "{")) {
      const bool linkage = i >= 2 && is(t, i - 2, "extern") && t[i - 1].kind == EDG_TOK_STRING;
      stack.push_back(linkage ? "extern" : "");
      if (!linkage) ++other;
    } else if (is(t, i, "}")) {
      if (!stack.empty()) {
        if (stack.back().empty()) --other;
        stack.pop_back();
        ns = current();
      }
    } else if ((is(t, i, "class") || is(t, i, "struct")) && other == 0 && i + 2 < t.size() &&
               t[i + 1].kind == EDG_TOK_IDENTIFIER) {
      if (i > 0 && (is(t, i - 1, ">") || is(t, i - 1, "friend") || is(t, i - 1, "enum") ||
                    is(t, i - 1, "<") || is(t, i - 1, ",") || is(t, i - 1, "typedef"))) {
        continue;
      }
      if (is(t, i + 2, ";")) records.push_back({i + 1, ns, false});
      else if (is(t, i + 2, "{") || is(t, i + 2, ":") || is(t, i + 2, "final"))
        records.push_back({i + 1, ns, true});
    }
  }
  if (records.empty()) return;
  std::unordered_map<std::string, std::vector<size_t>> by_name;
  std::unordered_set<size_t> declaring;
  for (size_t r = 0; r < records.size(); ++r) {
    by_name[t[records[r].tok].text].push_back(r);
    declaring.insert(records[r].tok);
  }
  /* Namespaces in which each name is used other than to declare it. */
  std::unordered_map<std::string, std::unordered_set<std::string>> used;
  for (size_t i = 0; i < t.size(); ++i) {
    if (t[i].kind != EDG_TOK_IDENTIFIER || declaring.count(i) != 0) continue;
    if (i >= 2 && is(t, i - 2, "friend")) continue;
    if (by_name.count(t[i].text) != 0) used[t[i].text].insert(where[i]);
  }
  for (const Record &d : records) {
    if (d.defined) continue;
    const std::string &name = t[d.tok].text;
    bool here = false;
    const Record *def = nullptr, *twin = nullptr;
    std::unordered_set<std::string> declared_in;
    for (size_t r : by_name[name]) {
      const Record &o = records[r];
      declared_in.insert(o.ns);
      if (o.ns == d.ns) {
        here = here || o.defined;
      } else if (o.defined && def == nullptr) {
        def = &o;
      } else if (!o.defined && twin == nullptr) {
        twin = &o;
      }
    }
    if (here || (def == nullptr && twin == nullptr)) continue;
    /* A use counts unless its namespace declares a record of that name itself. */
    bool referenced = false;
    for (const std::string &u : used[name]) {
      referenced = referenced || u == d.ns || declared_in.count(u) == 0;
    }
    if (referenced) continue;
    const auto say = [&](const Record *o, bool definition) {
      const std::string other_ns = o->ns.empty() ? "(global)" : o->ns;
      pass.report(t[d.tok], "bugprone-forward-declaration-namespace",
                  definition ? "no definition found for '" + name + "', but a definition with the same name '" +
                                   name + "' found in another namespace '" + other_ns + "'"
                             : "declaration '" + name +
                                   "' is never referenced, but a declaration with the same name found in "
                                   "another namespace '" + other_ns + "'");
    };
    /* A namespace that declares and defines the name gets both messages. */
    if (twin != nullptr && (def == nullptr || def->ns == twin->ns)) say(twin, false);
    if (def != nullptr) say(def, true);
  }
}

void tokens(const TokenPass &pass) {
  if (!pass.is_cpp) return;
  if (pass.filter.is_enabled("bugprone-forwarding-reference-overload")) forwarding_overload(pass);
  if (pass.filter.is_enabled("bugprone-move-forwarding-reference")) move_forwarding(pass);
  if (pass.filter.is_enabled("bugprone-forward-declaration-namespace")) forward_declarations(pass);
}

const RegisterExtension reg({
    {
     {"bugprone-multiple-new-in-one-expression", 2, false, nullptr},
     {"bugprone-unhandled-exception-at-new", 2, false, nullptr},
     {"bugprone-too-small-loop-variable", 2, false, nullptr},
     {"bugprone-swapped-arguments", 2, false, nullptr},
     {"bugprone-misplaced-widening-cast", 2, false, nullptr},
     {"bugprone-suspicious-enum-usage", 2, false, nullptr},
     {"bugprone-multi-level-implicit-pointer-conversion", 2, false, nullptr},
     {"bugprone-fold-init-type", 2, false, nullptr},
     {"bugprone-stringview-nullptr", 2, false, nullptr},
     {"bugprone-suspicious-stringview-data-usage", 2, false, nullptr},
     {"bugprone-optional-value-conversion", 2, false, nullptr},
     {"bugprone-unintended-char-ostream-output", 2, false, nullptr},
     {"bugprone-nondeterministic-pointer-iteration-order", 2, false, nullptr},
     {"bugprone-pointer-arithmetic-on-polymorphic-object", 2, false, nullptr},
     {"bugprone-bitwise-pointer-cast", 2, false, nullptr},
     {"bugprone-compare-pointer-to-member-virtual-function", 2, false, nullptr},
     {"bugprone-missing-end-comparison", 2, false, nullptr},
     {"bugprone-unhandled-code-paths", 2, false, nullptr},
     {"bugprone-exception-escape", 2, false, nullptr},
     {"bugprone-unsafe-to-allow-exceptions", 2, false, nullptr},
     {"bugprone-argument-comment", 2, false, nullptr},
     {"bugprone-incorrect-enable-shared-from-this", 2, false, nullptr},
     {"bugprone-crtp-constructor-accessibility", 2, false, nullptr},
     {"bugprone-tagged-union-member-count", 2, false, nullptr},
     {"bugprone-capturing-this-in-member-variable", 2, false, nullptr},
     {"bugprone-misleading-setter-of-reference", 2, false, nullptr},
     {"bugprone-invalid-enum-default-initialization", 2, false, nullptr},
     {"bugprone-forwarding-reference-overload", 1, false, nullptr},
     {"bugprone-move-forwarding-reference", 1, false, nullptr},
     {"bugprone-forward-declaration-namespace", 1, false, nullptr},
     {"cert-ctr56-cpp", 2, false, "bugprone-pointer-arithmetic-on-polymorphic-object"},
     {"bugprone-unchecked-string-to-number-conversion", 2, false, nullptr},
    },
    {},
    {},
    tokens,
    post,
});

}  // namespace
}  // namespace edgtidy
