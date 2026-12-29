/* audit1: token checks of the abseil..google groups; see ext.h.  The semantic
   ones are in audit1.inc. */
#include <cctype>
#include <cstring>
#include <map>

#include "ext.h"
#include "tier1_checks.h"

namespace edgtidy {
namespace {

struct Macro {
  std::string name;
  bool function_like = false;
  std::vector<std::string> params;
  std::string body;
};

bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

/* The words and punctuators of a macro body; literals are one word. */
std::vector<std::string> words(const std::string &s) {
  std::vector<std::string> out;
  for (size_t i = 0; i < s.size();) {
    const char c = s[i];
    if (isspace((unsigned char)c) || c == '\\') {
      ++i;
      continue;
    }
    size_t j = i + 1;
    if (word_char(c)) {
      while (j < s.size() && word_char(s[j])) ++j;
    } else if (c == '"' || c == '\'') {
      while (j < s.size() && s[j] != c) j += s[j] == '\\' ? 2 : 1;
      j = std::min(j + 1, s.size());
    } else if (s.compare(i, 2, "//") == 0) {
      break;
    } else if (s.compare(i, 2, "/*") == 0) {
      const size_t e = s.find("*/", i + 2);
      i = e == std::string::npos ? s.size() : e + 2;
      continue;
    } else if (s.compare(i, 2, "##") == 0) {
      ++j;
    }
    out.push_back(s.substr(i, j - i));
    i = j;
  }
  return out;
}

/* Every directive of the file as (line, offset of '#', text with the
   continuations joined). */
template <class Fn>
void directives(const std::string &text, const Fn &fn) {
  uint32_t line = 1;
  bool comment = false;
  for (size_t pos = 0; pos < text.size();) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    size_t i = pos;
    while (i < end && (text[i] == ' ' || text[i] == '\t')) ++i;
    const uint32_t first = line;
    if (!comment && i < end && text[i] == '#') {
      std::string joined = text.substr(i, end - i);
      while (end < text.size() && !joined.empty() && joined.back() == '\\') {
        joined.pop_back();
        const size_t from = end + 1;
        end = text.find('\n', from);
        if (end == std::string::npos) end = text.size();
        joined += text.substr(from, end - from);
        ++line;
      }
      fn(first, (uint32_t)(i - pos + 1), joined);
    } else {
      for (size_t k = i; k + 1 < end; ++k) {
        if (!comment && text.compare(k, 2, "//") == 0) break;
        if (text.compare(k, 2, comment ? "*/" : "/*") == 0) {
          comment = !comment;
          ++k;
        }
      }
    }
    pos = end + 1;
    ++line;
  }
}

std::map<std::string, Macro> macros_of(const std::string &text) {
  std::map<std::string, Macro> out;
  directives(text, [&](uint32_t, uint32_t, const std::string &d) {
    size_t i = 1;
    while (i < d.size() && (d[i] == ' ' || d[i] == '\t')) ++i;
    if (d.compare(i, 6, "define") != 0) return;
    i += 6;
    while (i < d.size() && (d[i] == ' ' || d[i] == '\t')) ++i;
    size_t j = i;
    while (j < d.size() && word_char(d[j])) ++j;
    Macro m;
    m.name = d.substr(i, j - i);
    if (j < d.size() && d[j] == '(') {
      m.function_like = true;
      const size_t close = d.find(')', j);
      if (close == std::string::npos) return;
      for (const std::string &w : words(d.substr(j + 1, close - j - 1))) {
        if (w != ",") m.params.push_back(w);
      }
      j = close + 1;
    }
    m.body = d.substr(j);
    if (!m.name.empty()) out[m.name] = m;
  });
  return out;
}

std::string ordinal(size_t n) {
  const char *suffix = n % 100 / 10 == 1 ? "th" : n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
  return std::to_string(n) + suffix;
}

/* A macro that evaluates an argument twice, used with a side effect in it. */
void repeated_side_effects(const TokenPass &pass, const std::map<std::string, Macro> &macros) {
  const char *const check = "bugprone-macro-repeated-side-effects";
  if (!pass.filter.is_enabled(check)) return;
  std::map<std::string, std::vector<size_t>> repeated; /* macro -> parameter indexes */
  for (const auto &entry : macros) {
    const Macro &m = entry.second;
    if (!m.function_like) continue;
    const std::vector<std::string> body = words(m.body);
    for (size_t p = 0; p < m.params.size(); ++p) {
      int uses = 0;
      for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] != m.params[p]) continue;
        if (i > 0 && (body[i - 1] == "#" || body[i - 1] == "##")) continue;
        if (i + 1 < body.size() && (body[i + 1] == "##" || body[i + 1] == "(")) continue;
        ++uses;
      }
      if (uses >= 2) repeated[m.name].push_back(p);
    }
  }
  if (repeated.empty()) return;
  const std::vector<Tok> &toks = pass.toks;
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].kind != EDG_TOK_IDENTIFIER) continue;
    const auto found = repeated.find(toks[i].text);
    if (found == repeated.end() || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(toks, i + 1);
    if (close == std::string::npos) continue;
    size_t arg = 0, start = i + 2;
    int depth = 0;
    for (size_t k = i + 2; k <= close; ++k) {
      const std::string &t = toks[k].text;
      if (k < close && (t == "(" || t == "[" || t == "{")) ++depth;
      if (k < close && (t == ")" || t == "]" || t == "}")) --depth;
      if (k != close && !(depth == 0 && t == ",")) continue;
      for (size_t want : found->second) {
        if (want != arg) continue;
        for (size_t a = start; a < k; ++a) {
          const std::string &o = toks[a].text;
          /* `+ +` cannot be written, so two adjacent signs are one operator */
          const bool incdec = o == "++" || o == "--";
          if (incdec || o == "=") {
            pass.report(toks[start], check,
                        "side effects in the " + ordinal(arg + 1) + " macro argument '" +
                            macros.at(found->first).params[arg] + "' are repeated in macro expansion");
            break;
          }
        }
      }
      ++arg;
      start = k + 1;
    }
  }
}

/* A macro of several statements as the unbraced body of `if` or a loop. */
void multiple_statement(const TokenPass &pass, const std::map<std::string, Macro> &macros) {
  const char *const check = "bugprone-multiple-statement-macro";
  if (!pass.filter.is_enabled(check)) return;
  const auto several = [&](const Macro &m) {
    const std::vector<std::string> body = words(m.body);
    if (body.empty() || body[0] == "do" || body[0] == "{" || body[0] == "if") return false;
    int depth = 0;
    for (size_t i = 0; i < body.size(); ++i) {
      if (body[i] == "(" || body[i] == "{") ++depth;
      if (body[i] == ")" || body[i] == "}") --depth;
      if (depth == 0 && body[i] == ";" && i + 1 < body.size()) return true;
    }
    return false;
  };
  const std::vector<Tok> &toks = pass.toks;
  std::unordered_set<size_t> bodies; /* first token of an unbraced body */
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].is_id("else")) bodies.insert(i + 1);
    if ((toks[i].is_id("if") || toks[i].is_id("while") || toks[i].is_id("for")) &&
        toks[i + 1].kind == EDG_TOK_LPAREN) {
      const size_t close = find_matching(toks, i + 1);
      if (close != std::string::npos) bodies.insert(close + 1);
    }
  }
  for (size_t i : bodies) {
    if (i >= toks.size() || toks[i].kind != EDG_TOK_IDENTIFIER) continue;
    const auto m = macros.find(toks[i].text);
    if (m != macros.end() && several(m->second)) {
      pass.report(toks[i], check,
                  "multiple statement macro used without braces; some statements will be unconditionally executed");
    }
  }
}

/* `__func__` in a lambda names its call operator. */
void lambda_function_name(const TokenPass &pass, const std::map<std::string, Macro> &macros) {
  const char *const check = "bugprone-lambda-function-name";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const std::vector<Tok> &toks = pass.toks;
  std::map<std::string, std::string> named; /* macro that expands to one */
  for (const auto &entry : macros) {
    for (const std::string &w : words(entry.second.body)) {
      if (w == "__func__" || w == "__FUNCTION__") named[entry.first] = w;
    }
  }
  std::unordered_set<size_t> reported;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != EDG_TOK_LBRACKET) continue;
    if (i > 0 && (toks[i - 1].kind == EDG_TOK_IDENTIFIER || toks[i - 1].kind == EDG_TOK_RPAREN ||
                  toks[i - 1].kind == EDG_TOK_RBRACKET)) {
      continue; /* a subscript */
    }
    size_t k = find_matching(toks, i);
    if (k == std::string::npos || ++k >= toks.size()) continue;
    if (toks[k].kind == EDG_TOK_LT) {
      for (int d = 0; k < toks.size(); ++k) {
        if (toks[k].text == "<") ++d;
        if (toks[k].text == ">" && --d == 0) break;
      }
      ++k;
    }
    if (k < toks.size() && toks[k].kind == EDG_TOK_LPAREN) {
      const size_t close = find_matching(toks, k);
      if (close == std::string::npos) continue;
      k = close + 1;
    }
    while (k < toks.size() && toks[k].text != "{" && toks[k].text != ";" && toks[k].text != ")" &&
           toks[k].text != "]" && toks[k].text != ",") {
      ++k; /* mutable, noexcept, the return type */
    }
    if (k >= toks.size() || toks[k].text != "{") continue;
    const size_t end = find_matching(toks, k);
    for (size_t b = k + 1; end != std::string::npos && b < end; ++b) {
      std::string what = toks[b].text;
      /* A local class in the lambda has functions of its own. */
      if (what == "class" || what == "struct" || what == "union") {
        size_t o = b + 1;
        while (o < end && toks[o].text != "{" && toks[o].text != ";" && toks[o].text != ")") ++o;
        if (o < end && toks[o].text == "{") {
          const size_t c = find_matching(toks, o);
          if (c != std::string::npos) b = c;
        }
        continue;
      }
      const auto m = named.find(what);
      if (m != named.end()) what = m->second;
      if ((what == "__func__" || what == "__FUNCTION__") && reported.insert(b).second) {
        pass.report(toks[b], check,
                    "inside a lambda, '" + what +
                        "' expands to the name of the function call operator; consider capturing the name of the "
                        "enclosing function explicitly");
      }
    }
  }
}

void suspicious_include(const TokenPass &pass) {
  const char *const check = "bugprone-suspicious-include";
  if (!pass.filter.is_enabled(check)) return;
  directives(pass.buf.text, [&](uint32_t line, uint32_t col, const std::string &d) {
    size_t i = 1;
    while (i < d.size() && (d[i] == ' ' || d[i] == '\t')) ++i;
    if (d.compare(i, 7, "include") != 0) return;
    const size_t open = d.find_first_of("\"<", i + 7);
    if (open == std::string::npos) return;
    const size_t close = d.find(d[open] == '<' ? '>' : '"', open + 1);
    if (close == std::string::npos) return;
    const std::string name = d.substr(open + 1, close - open - 1);
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos) return;
    const std::string ext = name.substr(dot + 1);
    if (ext != "c" && ext != "cc" && ext != "cpp" && ext != "cxx") return;
    pass.report(line, col + (uint32_t)open + 1, check, "suspicious #include of file with '." + ext + "' extension");
  });
}

void bad_signal(const TokenPass &pass, const std::map<std::string, Macro> &macros) {
  const char *const check = "bugprone-bad-signal-to-kill-thread";
  if (!pass.filter.is_enabled(check)) return;
  const std::vector<Tok> &toks = pass.toks;
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if (!toks[i].is_id("pthread_kill") || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(toks, i + 1);
    if (close == std::string::npos) continue;
    size_t last = close - 1;
    while (last > i + 2 && toks[last].kind == EDG_TOK_RPAREN) --last;
    size_t comma = last - 1;
    while (comma > i + 1 && toks[comma].kind == EDG_TOK_LPAREN) --comma;
    if (toks[comma].text != ",") continue;
    /* Follow `#define NAME OTHER` chains to what the argument expands to. */
    std::string value = toks[last].text;
    for (int depth = 0; depth < 8 && value != "SIGTERM" && value != "15"; ++depth) {
      const auto m = macros.find(value);
      if (m == macros.end()) break;
      const std::vector<std::string> body = words(m->second.body);
      if (body.size() != 1) break;
      value = body[0];
    }
    if (value == "SIGTERM" || value == "15") {
      const size_t at = i > 0 && toks[i - 1].kind == EDG_TOK_COLON_COLON ? i - 1 : i;
      pass.report(toks[at], check, "thread should not be terminated by raising the 'SIGTERM' signal");
    }
  }
}

/* A `//` comment that opens with TODO and names nobody. */
void todo(const TokenPass &pass) {
  const char *const check = "google-readability-todo";
  if (!pass.filter.is_enabled(check)) return;
  const std::string &s = pass.buf.text;
  uint32_t line = 1;
  size_t start = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\n') {
      ++line;
      start = i + 1;
    } else if (s[i] == '"' || (s[i] == '\'' && (i == 0 || !word_char(s[i - 1])))) {
      const char quote = s[i];
      for (++i; i < s.size() && s[i] != quote && s[i] != '\n'; ++i) {
        if (s[i] == '\\') ++i;
      }
      if (i < s.size() && s[i] == '\n') --i;
    } else if (s.compare(i, 2, "/*") == 0) {
      for (i += 2; i < s.size() && s.compare(i, 2, "*/") != 0; ++i) {
        if (s[i] == '\n') {
          ++line;
          start = i + 1;
        }
      }
      ++i;
    } else if (s.compare(i, 2, "//") == 0) {
      size_t k = i + 2;
      while (k < s.size() && s[k] == ' ') ++k;
      if (s.compare(k, 4, "TODO") == 0) {
        size_t a = k + 4;
        while (a < s.size() && s[a] == ' ') ++a;
        const size_t eol = s.find('\n', i);
        const std::string rest = s.substr(a, eol == std::string::npos ? std::string::npos : eol - a);
        /* `TODO(name)`, or the `TODO: <link> - text` form */
        const bool owned = !rest.empty() && (rest[0] == '(' || (rest[0] == ':' && rest.find(" - ") != std::string::npos));
        if (!owned) pass.report(line, (uint32_t)(i - start + 1), check, "missing username/bug in TODO");
      }
      while (i + 1 < s.size() && s[i + 1] != '\n') ++i;
    }
  }
}

void make_pair(const TokenPass &pass) {
  const char *const check = "google-build-explicit-make-pair";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const std::vector<Tok> &toks = pass.toks;
  for (size_t i = 2; i + 1 < toks.size(); ++i) {
    if (!toks[i].is_id("make_pair") || toks[i + 1].kind != EDG_TOK_LT) continue;
    if (toks[i - 1].kind != EDG_TOK_COLON_COLON || !toks[i - 2].is_id("std")) continue;
    const size_t from = i >= 3 && toks[i - 3].kind == EDG_TOK_COLON_COLON ? i - 3 : i - 2;
    pass.report(toks[from], check, "for C++11-compatibility, omit template arguments from make_pair");
  }
}

void command_processor(const TokenPass &pass) {
  if (!pass.filter.is_enabled("cert-env33-c") && !pass.filter.is_enabled("bugprone-command-processor")) return;
  const std::vector<Tok> &toks = pass.toks;
  for (size_t i = 0; i + 2 < toks.size(); ++i) {
    if (!(toks[i].is_id("system") || toks[i].is_id("popen") || toks[i].is_id("_popen"))) continue;
    if (toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    if (i > 0 && (toks[i - 1].text == "." || toks[i - 1].text == "->" || toks[i - 1].kind == EDG_TOK_IDENTIFIER)) {
      if (!toks[i - 1].is_id("return")) continue;
    }
    /* `system(NULL)` only asks whether there is a command processor */
    const std::string &a = toks[i + 2].text;
    if (i + 3 < toks.size() && toks[i + 3].text == ")" && (a == "0" || a == "NULL" || a == "nullptr")) continue;
    size_t from = i;
    if (from > 0 && toks[from - 1].text == "::") from -= from > 1 && toks[from - 2].is_id("std") ? 2 : 1;
    pass.report(toks[from], "cert-env33-c", "calling '" + toks[i].text + "' uses a command processor");
  }
}

void audit1_tokens(const TokenPass &pass) {
  const std::map<std::string, Macro> macros = macros_of(pass.buf.text);
  repeated_side_effects(pass, macros);
  multiple_statement(pass, macros);
  lambda_function_name(pass, macros);
  suspicious_include(pass);
  bad_signal(pass, macros);
  todo(pass);
  make_pair(pass);
  command_processor(pass);
}

RegisterExtension reg({{}, {}, {}, audit1_tokens, nullptr});

}  // namespace
}  // namespace edgtidy
