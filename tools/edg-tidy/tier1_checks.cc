#include "tier1_checks.h"
#include "ext.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edgtidy {

static bool builtin_type_word(const std::string &w);

static bool matches_any(const std::vector<std::string> &patterns, const std::string &text) {
  for (const std::string &p : patterns) {
    if (edg_tidy_regex_found(p.c_str(), text.c_str())) return true;
  }
  return false;
}



namespace {

bool is_floating_literal(const std::string &text) {
  const bool hex = text.size() > 1 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
  const bool binary = text.size() > 1 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B');
  return !binary && text.find_first_of(hex ? ".pP" : ".eE") != std::string::npos;
}

/* readability-magic-numbers' IgnoredIntegerValues / IgnoredFloatingPointValues /
   IgnorePowersOf2IntegerValues; zero is always ignored. */
bool is_ignored_number(const std::string &text) {
  const char *check = "readability-magic-numbers";
  std::string digits;
  for (char c : text) {
    if (c != '\'') digits += c;
  }
  const bool binary = digits.size() > 1 && digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B');
  if (option_bool(check, "IgnoreUserDefinedLiterals", false) && digits.find('_') != std::string::npos) return true;
  if (is_floating_literal(digits)) {
    if (option_bool(check, "IgnoreAllFloatingPointValues", false)) return true;
    const double v = std::strtod(digits.c_str(), nullptr);
    if (v == 0.0) return true;
    for (const std::string &s : option_list(check, "IgnoredFloatingPointValues", "1.0;100.0;")) {
      if (std::strtod(s.c_str(), nullptr) == v) return true;
    }
    return false;
  }
  const unsigned long long v = std::strtoull(digits.c_str() + (binary ? 2 : 0), nullptr, binary ? 2 : 0);
  if (v == 0) return true;
  if ((v & (v - 1)) == 0 && option_bool(check, "IgnorePowersOf2IntegerValues", false)) return true;
  for (const std::string &s : option_list(check, "IgnoredIntegerValues", "1;2;3;4;")) {
    if (std::strtoull(s.c_str(), nullptr, 10) == v) return true;
  }
  return false;
}

struct MacroDef {
  std::string name;
  uint32_t line = 0;
  std::unordered_set<std::string> params;
  std::vector<Tok> body;
};

struct IncludeDir {
  std::string header;
  uint32_t line = 0;
  uint32_t col = 0;
  size_t offset = 0;
  uint32_t len = 0;
  int if_depth = 0;
};

struct RawDefine {
  std::string name;
  uint32_t line = 0;
  uint32_t col = 0;
  bool is_func_like = false;
  bool has_value = false;
  bool is_int_const = false;
  /* for cppcoreguidelines-macro-usage */
  bool empty_body = true;
  bool literal_body = true;   /* nothing but literals */
  bool variadic = false;
  bool uses_hash = false;     /* `#`, `##` or `__attribute__` */
  /* An integer constant expression in no conditional block (include guard aside). */
  bool enumerable = false;
};

/* Split raw EDG token stream into:
   1. `code`: non-newline, non-preprocessor tokens
   2. `macros`: function-like `#define` macros for bugprone-macro-parentheses / repeated-side-effects
   3. `includes`: `#include` directives for deprecated-headers / duplicate-include
   4. `defines`: all `#define` directives for cppcoreguidelines-macro-usage */
/* Integer and character literals joined by operators and parentheses. */
bool is_int_expression(const std::vector<Tok> &dir, size_t from) {
  int operands = 0;
  for (size_t i = from; i < dir.size(); ++i) {
    const std::string &t = dir[i].text;
    if (t.empty()) return false;
    const bool hex = t.size() > 1 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
    if (std::isdigit((unsigned char)t[0]) || t[0] == '.') {
      if (t.find('.') != std::string::npos || t.find_first_of(hex ? "pP" : "eE") != std::string::npos) return false;
      ++operands;
    } else if (t[0] == '\'') {
      ++operands;
    } else if (t.find_first_not_of("()+-*/%<>&|^~!") != std::string::npos) {
      return false;
    }
  }
  return operands > 0;
}

void partition_tokens(const SourceBuffer &buf,
                      const EdgRawToken *raw,
                      size_t count,
                      std::vector<Tok> &code,
                      std::vector<MacroDef> &macros,
                      std::vector<IncludeDir> &includes,
                      std::vector<RawDefine> &defines,
                      std::vector<MacroDef> *every = nullptr) {
  size_t i = 0;
  bool at_line_start = true;
  int if_depth = 0, guard_depth = 0, directives = 0;
  std::string guard_name;
  while (i < count) {
    const EdgRawToken &r = raw[i];
    if (r.kind == EDG_TOK_NEWLINE) {
      at_line_start = true;
      ++i;
      continue;
    }
    if (at_line_start && r.kind == EDG_TOK_SHARP) {
      std::vector<Tok> dir;
      while (i < count) {
        if (raw[i].kind == EDG_TOK_NEWLINE) {
          if (!dir.empty() && dir.back().kind == EDG_TOK_BACKSLASH) {
            dir.pop_back();
            ++i;
            continue;
          }
          ++i;
          break;
        }
        Tok t;
        t.kind = raw[i].kind;
        t.line = raw[i].line;
        t.col = raw[i].col;
        t.len = raw[i].len;
        t.offset = buf.offset_of(t.line, t.col);
        t.text = raw[i].text ? raw[i].text : "";
        dir.push_back(std::move(t));
        ++i;
      }
      at_line_start = true;

      if (dir.size() >= 2 && dir[1].kind == EDG_TOK_IDENTIFIER) {
        const std::string &dn = dir[1].text;
        if (++directives == 1 && dn == "ifndef" && dir.size() == 3) guard_name = dir[2].text;
        if (dn == "if" || dn == "ifdef" || dn == "ifndef") {
          ++if_depth;
        } else if (dn == "endif" && if_depth > 0) {
          --if_depth;
        } else if (dn == "include" && dir.size() >= 3 &&
                   (dir[2].kind == EDG_TOK_HEADER_NAME || dir[2].kind == EDG_TOK_STRING)) {
          IncludeDir inc;
          inc.header = dir[2].text;
          inc.line = dir[2].line;
          inc.col = dir[2].col;
          inc.offset = dir[2].offset;
          inc.len = dir[2].len;
          inc.if_depth = if_depth;
          includes.push_back(std::move(inc));
        } else if (dn == "define" && dir.size() >= 3 && !dir[2].text.empty() &&
                   /* a name the lexer takes for a keyword is defined all the same */
                   (isalpha((unsigned char)dir[2].text[0]) || dir[2].text[0] == '_')) {
          bool is_fn = (dir.size() >= 4 && dir[3].kind == EDG_TOK_LPAREN &&
                        dir[3].line == dir[2].line &&
                        dir[3].col == dir[2].col + dir[2].len);
          RawDefine rd;
          rd.name = dir[2].text;
          rd.line = dir[2].line;
          rd.col = dir[2].col;
          rd.is_func_like = is_fn;
          rd.has_value = (dir.size() > 3);
          rd.is_int_const = (!is_fn && dir.size() == 4 && dir[3].kind == EDG_TOK_NUMBER &&
                             dir[3].text.find('.') == std::string::npos);
          size_t body = 3;
          if (is_fn) {
            for (body = 4; body < dir.size() && dir[body].kind != EDG_TOK_RPAREN; ++body) {
              rd.variadic |= dir[body].text == "...";
            }
            ++body;
          }
          const size_t body_from = body;
          for (; body < dir.size(); ++body) {
            const Tok &b = dir[body];
            rd.empty_body = false;
            rd.literal_body &= b.kind == EDG_TOK_NUMBER || b.kind == EDG_TOK_STRING ||
                               (!b.text.empty() && b.text.back() == '\'');
            rd.uses_hash |= b.text == "#" || b.text == "##" || b.text == "__attribute__";
          }
          rd.enumerable = !is_fn && if_depth <= guard_depth && is_int_expression(dir, 3);
          if (guard_depth == 0 && if_depth == 1 && rd.name == guard_name) guard_depth = 1;
          defines.push_back(std::move(rd));

          if (every) {
            MacroDef m;
            m.name = dir[2].text;
            m.line = dir[2].line;
            for (size_t j = 4; is_fn && j < body_from && j < dir.size(); ++j) {
              if (dir[j].kind == EDG_TOK_IDENTIFIER) m.params.insert(dir[j].text);
            }
            if (body_from < dir.size()) m.body.assign(dir.begin() + body_from, dir.end());
            if (!m.body.empty()) every->push_back(std::move(m));
          }

          if (is_fn) {
            MacroDef m;
            m.name = dir[2].text;
            m.line = dir[2].line;
            size_t j = 4;
            while (j < dir.size() && dir[j].kind != EDG_TOK_RPAREN) {
              if (dir[j].kind == EDG_TOK_IDENTIFIER) {
                m.params.insert(dir[j].text);
              }
              ++j;
            }
            if (j < dir.size() && dir[j].kind == EDG_TOK_RPAREN) {
              ++j;
              for (; j < dir.size(); ++j) {
                m.body.push_back(dir[j]);
              }
              if (!m.params.empty() && !m.body.empty()) {
                macros.push_back(std::move(m));
              }
            }
          }
        }
      }
      continue;
    }

    at_line_start = false;
    Tok t;
    t.kind = r.kind;
    t.line = r.line;
    t.col = r.col;
    t.len = r.len;
    t.offset = buf.offset_of(t.line, t.col);
    t.text = r.text ? r.text : "";
    code.push_back(std::move(t));
    ++i;
  }
}

/* Match `(` -> `)`, `{` -> `}`, `[` -> `]`, `<` -> `>`. Returns closing index or npos. */
}  // namespace

size_t find_matching(const std::vector<Tok> &toks, size_t open_idx) {
  int open_k = toks[open_idx].kind;
  int close_k = (open_k == EDG_TOK_LPAREN) ? EDG_TOK_RPAREN
              : (open_k == EDG_TOK_LBRACE) ? EDG_TOK_RBRACE
              : (open_k == EDG_TOK_LT)     ? EDG_TOK_GT
                                           : EDG_TOK_RBRACKET;
  int depth = 0;
  for (size_t i = open_idx; i < toks.size(); ++i) {
    if (toks[i].kind == open_k) ++depth;
    else if (toks[i].kind == close_k) {
      --depth;
      if (depth == 0) return i;
    }
  }
  return std::string::npos;
}

/* Where clang-tidy reports the assembler at `toks[i]` (`asm` and its
   spellings): the statement itself, the name of the variable it labels, or
   nowhere for the label of a function (returns npos). */
static size_t asm_site(const std::vector<Tok> &toks, size_t i) {
  const size_t npos = std::string::npos;
  if (i == 0 || (i + 1 < toks.size() && toks[i + 1].kind != EDG_TOK_LPAREN)) return i;
  /* The `(` of the group that ends at `close`. */
  auto opener = [&](size_t close, int open_kind, int close_kind) {
    for (int depth = 0;; --close) {
      if (toks[close].kind == close_kind) ++depth;
      else if (toks[close].kind == open_kind && --depth == 0) return close;
      if (close == 0) return npos;
    }
  };
  size_t k = i - 1;
  while (k > 0) {
    if (toks[k].kind == EDG_TOK_RPAREN) {
      const size_t open = opener(k, EDG_TOK_LPAREN, EDG_TOK_RPAREN);
      if (open == npos || open == 0) return i;
      const std::string &before = toks[open - 1].text;
      if (before == "if" || before == "for" || before == "while" || before == "switch") return i;
      if (before == "__attribute__" || before == "__attribute") {
        k = open >= 2 ? open - 2 : 0;
        continue;
      }
      /* `(*name)(args)` declares a pointer to a function: a variable. */
      if (toks[open - 1].kind == EDG_TOK_RPAREN && open >= 2) {
        const size_t inner = opener(open - 1, EDG_TOK_LPAREN, EDG_TOK_RPAREN);
        if (inner != npos && inner + 2 < open && toks[inner + 1].text == "*") return inner + 2;
      }
      return npos;
    }
    if (toks[k].kind == EDG_TOK_RBRACKET) {
      const size_t open = opener(k, EDG_TOK_LBRACKET, EDG_TOK_RBRACKET);
      if (open == npos || open == 0) return i;
      k = open - 1;
      continue;
    }
    const std::string &s = toks[k].text;
    if (s == "const" || s == "noexcept" || s == "volatile" || s == "override" || s == "final") return npos;
    if (s == "else" || s == "do") return i;
    return toks[k].kind == EDG_TOK_IDENTIFIER ? k : i;
  }
  return i;
}


namespace {

/* Find the end index (inclusive) of a single statement starting at `start`. */
}  // namespace

/* Where clang-tidy puts the closing brace of a body whose last token ends at
   `p`: after the trailing comments of its line, before what follows them.
   `ended` says that token is the `;` or `}` of the statement. */
size_t closing_brace_position(const std::string &s, size_t p, bool ended) {
  const size_t n = s.size();
  if (!ended) {
    for (;;) {
      while (p < n && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
      if (s.compare(p, 2, "//") == 0) p = std::min(s.find('\n', p), n);
      else if (s.compare(p, 2, "/*") == 0) p = std::min(s.find("*/", p + 2), n - 2) + 2;
      else break;
    }
    if (p < n && s[p] == ';') ++p;
  }
  for (;;) {
    while (p < n && (s[p] == ' ' || s[p] == '\t' || s[p] == '\v' || s[p] == '\f')) ++p;
    if (s.compare(p, 2, "//") == 0) {
      p = std::min(s.find_first_of("\r\n", p), n);
    } else if (s.compare(p, 2, "/*") == 0) {
      const size_t e = s.find("*/", p + 2);
      if (e == std::string::npos || s.find('\n', p) < e) break;
      p = e + 2;
    } else {
      break;
    }
  }
  return p;
}

size_t find_statement_end(const std::vector<Tok> &toks, size_t start) {
  if (start >= toks.size()) return std::string::npos;
  if (toks[start].kind == EDG_TOK_LBRACE) {
    return find_matching(toks, start);
  }
  if (toks[start].kind == EDG_TOK_SEMI) {
    return start;
  }
  /* Handle nested control statements as single statements */
  if (toks[start].is_id("if") || toks[start].is_id("for") ||
      toks[start].is_id("while") || toks[start].is_id("switch")) {
    size_t p = start + 1;
    if (toks[start].is_id("if") && p < toks.size() && toks[p].is_id("constexpr")) ++p;
    if (p < toks.size() && toks[p].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, p);
      if (rp != std::string::npos && rp + 1 < toks.size()) {
        size_t body_end = find_statement_end(toks, rp + 1);
        if (body_end != std::string::npos && toks[start].is_id("if") &&
            body_end + 1 < toks.size() && toks[body_end + 1].is_id("else")) {
          size_t else_end = find_statement_end(toks, body_end + 2);
          if (else_end != std::string::npos) return else_end;
        }
        return body_end;
      }
    }
  }
  if (toks[start].is_id("try") && start + 1 < toks.size() && toks[start + 1].kind == EDG_TOK_LBRACE) {
    size_t end = find_matching(toks, start + 1);
    while (end != std::string::npos && end + 2 < toks.size() && toks[end + 1].is_id("catch") &&
           toks[end + 2].kind == EDG_TOK_LPAREN) {
      const size_t rp = find_matching(toks, end + 2);
      if (rp == std::string::npos || rp + 1 >= toks.size() || toks[rp + 1].kind != EDG_TOK_LBRACE) break;
      end = find_matching(toks, rp + 1);
    }
    return end;
  }
  if (toks[start].is_id("do") && start + 1 < toks.size()) {
    size_t body_end = find_statement_end(toks, start + 1);
    if (body_end != std::string::npos && body_end + 1 < toks.size() &&
        toks[body_end + 1].is_id("while") && body_end + 2 < toks.size() &&
        toks[body_end + 2].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, body_end + 2);
      if (rp != std::string::npos && rp + 1 < toks.size() &&
          toks[rp + 1].kind == EDG_TOK_SEMI) {
        return rp + 1;
      }
    }
  }

  int pdepth = 0, bdepth = 0, cdepth = 0;
  for (size_t i = start; i < toks.size(); ++i) {
    int k = toks[i].kind;
    if (k == EDG_TOK_LPAREN) ++pdepth;
    else if (k == EDG_TOK_RPAREN) { if (pdepth > 0) --pdepth; }
    else if (k == EDG_TOK_LBRACKET) ++bdepth;
    else if (k == EDG_TOK_RBRACKET) { if (bdepth > 0) --bdepth; }
    else if (k == EDG_TOK_LBRACE) ++cdepth;
    else if (k == EDG_TOK_RBRACE) {
      if (cdepth > 0) {
        --cdepth;
      } else {
        return std::string::npos;
      }
    } else if (k == EDG_TOK_SEMI && pdepth == 0 && bdepth == 0 && cdepth == 0) {
      return i;
    }
  }
  return std::string::npos;
}

struct FunctionSpan {
  size_t name, open, close, body, end;
};
static std::vector<FunctionSpan> function_definitions(const std::vector<Tok> &toks);

namespace {

/* clang-tidy wraps whatever it reports, a type or a statement too; the
   fix is left out where the parentheses would not compile. */
bool macro_text_is(const Tok &t, std::initializer_list<const char *> texts) {
  for (const char *x : texts) {
    if (t.text == x) return true;
  }
  return false;
}

void parenthesize(const SourceBuffer &buf, const Tok &first, const Tok &last, Diagnostic &d) {
  d.fixes.push_back({buf.offset_of(first.line, first.col), 0, "("});
  d.fixes.push_back({buf.offset_of(last.line, last.col) + last.text.size(), 0, ")"});
}

/* A constant's name: `A * B` of two of these declares nothing. */
bool macro_constant(const Tok &t) {
  if (t.kind == EDG_TOK_NUMBER || t.text == "(" || t.text == ")") return true;
  if (t.kind != EDG_TOK_IDENTIFIER) return false;
  return std::none_of(t.text.begin(), t.text.end(), [](unsigned char c) { return std::islower(c); });
}

bool macro_declaration_keyword(const Tok &t) {
  return macro_text_is(t, {"bool", "char", "short", "int", "long", "float", "double", "const", "enum", "inline",
                           "static", "struct", "signed", "unsigned"});
}

/* As clang-tidy guesses that a replacement list declares a variable. */
bool macro_declares(const std::vector<Tok> &b) {
  if (b.empty()) return false;
  if (macro_declaration_keyword(b[0])) return true;
  /* Keywords are not identifiers to clang-tidy. */
  auto name = [](const Tok &t) {
    return (t.kind == EDG_TOK_IDENTIFIER || t.text == "::") &&
           !macro_text_is(t, {"static_cast", "reinterpret_cast", "const_cast", "dynamic_cast", "sizeof", "alignof",
                              "decltype", "typeid", "new", "delete", "throw", "this", "return", "goto", "true",
                              "false", "nullptr", "do", "if", "for", "while", "switch", "operator", "typename"});
  };
  if (!name(b[0])) return false;
  size_t i = 0;
  while (i < b.size() && !macro_declaration_keyword(b[i]) && b[i].text != "sizeof" &&
         (name(b[i]) || macro_text_is(b[i], {"*", "&", "&&", "<", ">"}))) {
    ++i;
  }
  return i == b.size() || macro_text_is(b[i], {"=", ";", "[", "("}) || macro_declaration_keyword(b[i]);
}

/* Whether the replacement list reads as one expression. */
bool macro_expression(const std::vector<Tok> &b) {
  const Tok &first = b.front(), &last = b.back();
  const bool negative = first.text == "-" && b.size() > 1 && (b[1].kind == EDG_TOK_NUMBER || b[1].text == "(") &&
                        b[1].line == first.line && b[1].col == first.col + 1;
  if (!(first.kind == EDG_TOK_IDENTIFIER || first.kind == EDG_TOK_NUMBER || negative ||
        macro_text_is(first, {"(", "!", "~", "::", "sizeof"}))) {
    return false;
  }
  if (!(last.kind == EDG_TOK_IDENTIFIER || last.kind == EDG_TOK_NUMBER || macro_text_is(last, {")", "]"}))) return false;
  int depth = 0, questions = 0;
  for (size_t i = 0; i < b.size(); ++i) {
    const Tok &t = b[i];
    if (macro_text_is(t, {"goto", "return", "break", "continue", "case", "default", "static", "extern", "typedef",
                          "namespace", "template", "typename", "using", "do", "while", "for", "if", "else",
                          "switch", "operator", "asm", "__asm__", "#", "##", "__VA_ARGS__"})) {
      return false;
    }
    if (macro_text_is(t, {"(", "[", "{"})) ++depth;
    if (macro_text_is(t, {")", "]", "}"})) --depth;
    if (depth != 0) continue;
    if (macro_text_is(t, {"struct", "class", "union", "enum", "const", "volatile", "constexpr", "inline", "auto",
                          "__attribute__", "__declspec", "noexcept", "=", "{", "}"})) {
      return false;
    }
    if (t.text == "?") ++questions;
    if (t.text == ":" && questions-- <= 0) return false;
    if ((t.text == "*" || t.text == "&") && i > 0 && i + 1 < b.size() &&
        !(macro_constant(b[i - 1]) || macro_constant(b[i + 1]) || macro_text_is(b[i + 1], {">", ",", "*", "&"}))) {
      return false; /* `Type *name` */
    }
  }
  return depth == 0;
}

/* Whether the parameter `b[i]` is used as a value there. */
bool macro_value_use(const std::vector<Tok> &b, const std::unordered_set<std::string> &params, size_t i) {
  const Tok &p = b[i - 1], &n = b[i + 1];
  if (macro_text_is(p, {"new", "goto", "class", "struct", "union", "enum", "operator", "~", "typename"})) return false;
  if (macro_text_is(n, {"{", "...", "##"})) return false;
  if (n.text == "<") {
    /* `x<T>(...)`: a template, not a comparison. */
    int depth = 0;
    for (size_t j = i + 1; j < b.size(); ++j) {
      if (b[j].text == "<") ++depth;
      else if (b[j].text == ">" || b[j].text == ">>") return false;
      else if (macro_text_is(b[j], {";", "&&", "||"})) break;
    }
    return depth > 0;
  }
  if (n.text == "*" || n.text == "&" || n.text == "&&") {
    if (i + 2 >= b.size() || macro_text_is(p, {"<", "{", ";", "}"})) return false;
    const Tok &after = b[i + 2];
    if (after.kind == EDG_TOK_NUMBER || after.text == "(") return true;
    if (after.kind != EDG_TOK_IDENTIFIER || after.text == "const") return false;
    /* `T *v = 0;` and `f(T &r)` declare: another name beside the parameter
       is taken for an operand only next to another operator. */
    if (!(params.count(after.text) || macro_constant(after) ||
          macro_text_is(p, {"+", "-", "/", "%", "=", "==", "!=", "?", ":", "return"}))) {
      return false;
    }
    return i + 3 >= b.size() || !macro_text_is(b[i + 3], {"=", ";", "[", "{", ":"});
  }
  return true;
}

/* The replacement list of an object-like or function-like macro: an operator outside all brackets, as
   clang-tidy's check reads the tokens. */
void check_macro_replacement(const SourceBuffer &buf, const MacroDef &m, std::vector<Diagnostic> &out) {
  const auto &b = m.body;
  if (macro_declares(b)) return;
  int depth = 0;
  const Tok *op = nullptr; /* the last one is the one reported */
  for (size_t i = 0; i < b.size(); ++i) {
    const std::string &t = b[i].text;
    if (t == "(" || t == "[" || t == "{") ++depth;
    else if (t == ")" || t == "]" || t == "}") --depth;
    else if (depth != 0) continue;
    else if (t == "," || t == ";" || t == "if" || t == "while" || t == "for" || t == "do" || t == "using") return;
    else if (t == "+" || t == "-" || t == "*" || t == "/" || t == "%" || t == "&" || t == "|" || t == "^") {
      /* `* 10` is not meant to stand alone. */
      if (i == 0 && t != "+" && t != "-") return;
      op = &b[i];
    }
  }
  if (!op || b.back().text == "*") return;
  /* Nor is a call or a subscript with more after it. */
  if (b[0].kind == EDG_TOK_IDENTIFIER && b[0].text != "sizeof" && b.size() > 1 && (b[1].text == "(" || b[1].text == "[")) return;
  Diagnostic d;
  d.file = buf.path;
  d.line = op->line;
  d.col = op->col;
  d.check = "bugprone-macro-parentheses";
  d.message = "macro replacement list should be enclosed in parentheses";
  if (macro_expression(b)) parenthesize(buf, b.front(), b.back(), d);
  out.push_back(std::move(d));
}

void check_macro_parentheses(const SourceBuffer &buf,
                             const std::vector<MacroDef> &macros,
                             std::vector<Diagnostic> &out) {
  for (const auto &m : macros) {
    check_macro_replacement(buf, m, out);
    const auto &b = m.body;
    bool declaration = macro_declares(b);
    /* The first and the last token of the list are never reported. */
    for (size_t i = 1; i + 1 < b.size(); ++i) {
      if (declaration) {
        if (macro_text_is(b[i], {"=", ";", "[", "("})) declaration = false;
        continue;
      }
      if (b[i].kind != EDG_TOK_IDENTIFIER) continue;
      if (m.params.find(b[i].text) == m.params.end()) continue;
      const Tok &p = b[i - 1], &n = b[i + 1];
      auto one_of = [](const Tok &t, std::initializer_list<const char *> texts) {
        for (const char *x : texts) {
          if (t.text == x) return true;
        }
        return false;
      };
      if (one_of(p, {"(", "{", "[", ",", ";"}) && one_of(n, {")", "}", "]", ",", ";"})) continue;
      if (one_of(p, {"#", "##"}) || n.text == "##") continue;
      if (one_of(p, {".", "->", "::", "->*", ".*"}) || n.text == "::") continue;
      if (p.kind == EDG_TOK_STRING || n.kind == EDG_TOK_STRING) continue;
      if (one_of(p, {"=", "return"}) && n.text == ";") continue;
      /* A template argument, a cast to a pointer, and the name in a declaration. */
      if (one_of(p, {"<", ","}) && one_of(n, {">", ","})) continue;
      if (n.text == "*" && i + 2 < b.size() && b[i + 2].text == ")") continue;
      if (n.kind == EDG_TOK_IDENTIFIER || n.text == "(") continue;
      if (p.kind == EDG_TOK_IDENTIFIER && !one_of(p, {"goto", "new", "class", "unsigned", "signed", "throw", "delete"}))
        continue;
      Diagnostic d;
      d.file = buf.path;
      d.line = b[i].line;
      d.col = b[i].col;
      d.check = "bugprone-macro-parentheses";
      d.message = "macro argument should be enclosed in parentheses";
      if (macro_value_use(b, m.params, i)) parenthesize(buf, b[i], b[i], d);
      out.push_back(std::move(d));
    }
  }
}

/* Check if `while` at `while_idx` is part of `do ... while (...)`. */
bool is_do_while(const std::vector<Tok> &toks, size_t while_idx) {
  if (while_idx == 0) return false;
  size_t prev = while_idx - 1;
  if (toks[prev].kind == EDG_TOK_RBRACE) {
    /* Walk back to matching `{` */
    int depth = 0;
    for (size_t i = prev + 1; i-- > 0; ) {
      if (toks[i].kind == EDG_TOK_RBRACE) ++depth;
      else if (toks[i].kind == EDG_TOK_LBRACE) {
        --depth;
        if (depth == 0) {
          return i > 0 && toks[i - 1].is_id("do");
        }
      }
    }
  } else if (toks[prev].kind == EDG_TOK_SEMI) {
    /* Single-statement do stmt; while (...); */
    for (size_t i = prev; i-- > 0; ) {
      if (toks[i].kind == EDG_TOK_SEMI || toks[i].kind == EDG_TOK_LBRACE ||
          toks[i].kind == EDG_TOK_RBRACE) {
        return false;
      }
      if (toks[i].is_id("do")) return true;
    }
  }
  return false;
}

/* What readability-function-size counts in the body `lb`..`rb` besides lines
   and statements. */
struct BodyCounts {
  long long branches = 0, variables = 0, nesting = 0;
};

/* How many initializers stand between the parameter list closing at `rp` and
   the body at `lb`. */
static int member_initializers(const std::vector<Tok> &toks, size_t rp, size_t lb) {
  size_t k = rp + 1;
  for (int depth = 0; k < lb && !(depth == 0 && toks[k].kind == EDG_TOK_COLON); ++k) {
    if (toks[k].kind == EDG_TOK_LPAREN) ++depth;
    else if (toks[k].kind == EDG_TOK_RPAREN) --depth;
  }
  if (k >= lb) return 0;
  int count = 1;
  for (int depth = 0; ++k < lb;) {
    const int kind = toks[k].kind;
    if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LBRACE || kind == EDG_TOK_LT) ++depth;
    else if (kind == EDG_TOK_RPAREN || kind == EDG_TOK_RBRACE || kind == EDG_TOK_GT) --depth;
    else if (kind == EDG_TOK_GT_GT) depth -= 2;
    else if (kind == EDG_TOK_COMMA && depth == 0) ++count;
  }
  return count;
}

static BodyCounts body_counts(const std::vector<Tok> &toks, size_t lb, size_t rb) {
  BodyCounts c;
  long long depth = 0;
  std::vector<bool> block; /* per open brace: a statement block, not an initializer list */
  size_t lambda_end = 0;
  for (size_t i = lb; i <= rb; ++i) {
    const Tok &t = toks[i];
    if (t.kind == EDG_TOK_LBRACE) {
      const Tok *p = i > lb ? &toks[i - 1] : nullptr;
      const bool is_block = !p || p->kind == EDG_TOK_RPAREN || p->kind == EDG_TOK_SEMI || p->kind == EDG_TOK_LBRACE ||
                            p->kind == EDG_TOK_RBRACE || p->kind == EDG_TOK_COLON || p->is_id("else") ||
                            p->is_id("do") || p->is_id("try") || p->is_id("const") || p->is_id("noexcept") ||
                            p->is_id("mutable") || p->kind == EDG_TOK_RBRACKET;
      block.push_back(is_block);
      if (is_block) c.nesting = std::max(c.nesting, ++depth);
      /* A lambda's own variables are not the function's. */
      if (is_block && i > lambda_end && p && (p->kind == EDG_TOK_RPAREN || p->kind == EDG_TOK_RBRACKET)) {
        size_t q = i - 1;
        if (p->kind == EDG_TOK_RPAREN) {
          for (int d = 0; q > lb; --q) {
            if (toks[q].kind == EDG_TOK_RPAREN) ++d;
            else if (toks[q].kind == EDG_TOK_LPAREN && --d == 0) break;
          }
          if (q > lb) --q;
        }
        if (toks[q].kind == EDG_TOK_RBRACKET) lambda_end = find_matching(toks, i);
      }
    } else if (t.kind == EDG_TOK_RBRACE && !block.empty()) {
      if (block.back()) --depth;
      block.pop_back();
    }
    if (t.is_id("if") || t.is_id("for") || t.is_id("switch") || t.is_id("do") ||
        (t.is_id("while") && !is_do_while(toks, i))) {
      ++c.branches;
    }
    const bool starts = t.kind == EDG_TOK_LBRACE || t.kind == EDG_TOK_SEMI || t.kind == EDG_TOK_RBRACE ||
                        (t.kind == EDG_TOK_LPAREN && i > lb && toks[i - 1].is_id("for"));
    if (!starts || i <= lambda_end || i + 2 >= rb || (i > lb && toks[i - 1].is_id("for"))) {
      if (!(starts && t.kind == EDG_TOK_LPAREN)) continue;
    }
    size_t j = i + 1, words = 0;
    if (toks[j].is_id("return") || toks[j].is_id("delete") || toks[j].is_id("throw") || toks[j].is_id("goto") ||
        toks[j].is_id("new") || toks[j].is_id("using") || toks[j].is_id("typedef") || toks[j].is_id("case")) {
      continue;
    }
    for (int angle = 0; j < rb; ++j) {
      const Tok &w = toks[j];
      if (w.kind == EDG_TOK_LT) ++angle;
      else if (w.kind == EDG_TOK_GT && angle > 0) --angle;
      else if (w.kind == EDG_TOK_GT_GT && angle > 1) angle -= 2;
      else if (angle > 0) continue;
      else if (w.kind == EDG_TOK_COLON_COLON || w.text == "*" || w.text == "&" || w.text == "&&") continue;
      else if (w.text.empty() || !(std::isalpha(static_cast<unsigned char>(w.text[0])) || w.text[0] == '_')) break;
      else if (!(j > i + 1 && toks[j - 1].kind == EDG_TOK_COLON_COLON)) ++words;
    }
    if (words < 2 || j >= rb) continue;
    const int k = toks[j].kind;
    if (!(toks[j].text == "=" || k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_LPAREN ||
          k == EDG_TOK_LBRACKET || k == EDG_TOK_COMMA || k == EDG_TOK_COLON)) {
      continue;
    }
    ++c.variables;
    for (int d = 0; j < rb; ++j) { /* the further declarators */
      const int kj = toks[j].kind;
      if (kj == EDG_TOK_LPAREN || kj == EDG_TOK_LBRACE || kj == EDG_TOK_LBRACKET) ++d;
      else if (kj == EDG_TOK_RPAREN || kj == EDG_TOK_RBRACE || kj == EDG_TOK_RBRACKET) --d;
      if (d < 0 || (d == 0 && (kj == EDG_TOK_SEMI || kj == EDG_TOK_COLON))) break;
      if (d == 0 && kj == EDG_TOK_COMMA) ++c.variables;
    }
  }
  return c;
}

/* What `readability-else-after-return` needs of an `if`'s `else` for its options. */
struct ElseShape {
  bool last = false;                    /* the `if` ends its block */
  bool declares = false;                /* the `else` block declares a name of its own */
  bool uses_condition_variable = false; /* ... or uses one declared in the condition */
};

/* `[type] name =` or `{`: the name a segment of an `if` head declares, or empty. */
static std::string declared_in(const std::vector<Tok> &toks, size_t from, size_t to) {
  int depth = 0;
  for (size_t i = from; i < to; ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET) ++depth;
    else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET) --depth;
    else if (depth == 0 && i >= from + 2 && (toks[i].text == "=" || k == EDG_TOK_LBRACE)) {
      const Tok &name = toks[i - 1], &type = toks[i - 2];
      const bool typed = type.kind == EDG_TOK_IDENTIFIER || type.text == "*" || type.text == "&" ||
                         type.text == "&&" || type.text == ">" || type.text == "auto" || type.text == "]";
      return name.kind == EDG_TOK_IDENTIFIER && typed ? name.text : std::string();
    }
  }
  return std::string();
}

static ElseShape else_shape(const std::vector<Tok> &toks, size_t if_at, size_t close, size_t else_at) {
  ElseShape shape;
  const size_t n = toks.size();
  const size_t else_end = find_statement_end(toks, else_at + 1);
  if (else_end == std::string::npos) return shape;
  shape.last = else_end + 1 >= n || toks[else_end + 1].kind == EDG_TOK_RBRACE;
  size_t open = if_at + 1;
  while (open < close && toks[open].kind != EDG_TOK_LPAREN) ++open;
  std::vector<std::string> names;
  for (size_t i = open + 1, from = i; i <= close; ++i) {
    if (i < close && toks[i].kind != EDG_TOK_SEMI) continue;
    const std::string name = declared_in(toks, from, i);
    if (!name.empty()) names.push_back(name);
    from = i + 1;
  }
  for (size_t i = else_at + 1; i <= else_end && !names.empty(); ++i) {
    if (toks[i].kind != EDG_TOK_IDENTIFIER || toks[i - 1].text == "." || toks[i - 1].text == "->") continue;
    if (std::find(names.begin(), names.end(), toks[i].text) != names.end()) shape.uses_condition_variable = true;
  }
  if (toks[else_at + 1].kind != EDG_TOK_LBRACE) return shape;
  /* A statement of the `else` block that is `type name ...;`, or declares a type. */
  int depth = 0;
  for (size_t i = else_at + 1; i < else_end; ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_LBRACE || k == EDG_TOK_LPAREN) ++depth;
    else if (k == EDG_TOK_RBRACE || k == EDG_TOK_RPAREN) --depth;
    const bool starts = (k == EDG_TOK_LBRACE && i == else_at + 1) ||
                        (depth == 1 && (k == EDG_TOK_SEMI || k == EDG_TOK_RBRACE));
    if (!starts) continue;
    size_t j = i + 1;
    if (j >= else_end) break;
    if (toks[j].is_id("using") || toks[j].is_id("typedef") || toks[j].is_id("struct") ||
        toks[j].is_id("class") || toks[j].is_id("enum")) {
      shape.declares = true;
      break;
    }
    if (toks[j].is_id("return") || toks[j].is_id("delete") || toks[j].is_id("throw") || toks[j].is_id("goto") ||
        toks[j].is_id("new") || toks[j].is_id("co_return") || toks[j].is_id("co_yield") || toks[j].is_id("co_await")) {
      continue;
    }
    /* Qualified name and template arguments, then `*`/`&`, then the declared name. */
    int angle = 0;
    size_t words = 0;
    for (; j < else_end; ++j) {
      const Tok &t = toks[j];
      if (t.kind == EDG_TOK_LT) ++angle;
      else if (t.kind == EDG_TOK_GT && angle > 0) --angle;
      else if (angle > 0) continue;
      else if (t.kind == EDG_TOK_IDENTIFIER || t.text == "auto" || t.text == "const" || t.text == "int" ||
               t.text == "unsigned" || t.text == "char" || t.text == "bool" || t.text == "long" ||
               t.text == "double" || t.text == "float" || t.text == "static" || t.text == "short") {
        if (j > i + 1 && toks[j - 1].kind == EDG_TOK_COLON_COLON) continue;
        ++words;
      } else if (t.kind != EDG_TOK_COLON_COLON && t.text != "*" && t.text != "&" && t.text != "&&") {
        break;
      }
    }
    if (words >= 2 && j < else_end &&
        (toks[j].text == "=" || toks[j].kind == EDG_TOK_SEMI || toks[j].kind == EDG_TOK_LBRACE ||
         toks[j].kind == EDG_TOK_LPAREN || toks[j].kind == EDG_TOK_LBRACKET || toks[j].text == ",")) {
      shape.declares = true;
      break;
    }
  }
  return shape;
}

/* Check if branch [start..end] unconditionally ends with return/break/continue/throw.
   Returns the keyword name or nullptr. */
const char *branch_terminating_keyword(const std::vector<Tok> &toks, size_t start, size_t end) {
  if (start > end || end >= toks.size()) return nullptr;
  auto check_kw = [](const Tok &t) -> const char * {
    if (t.is_id("return")) return "return";
    if (t.is_id("break")) return "break";
    if (t.is_id("continue")) return "continue";
    if (t.is_id("throw")) return "throw";
    return nullptr;
  };
  if (toks[start].kind != EDG_TOK_LBRACE) {
    return check_kw(toks[start]);
  }
  if (end <= start + 1) return nullptr;
  /* Find the start of the last top-level statement inside `{ ... }` */
  size_t last_stmt_start = start + 1;
  int cdepth = 0, pdepth = 0;
  for (size_t i = start + 1; i < end; ++i) {
    int k = toks[i].kind;
    if (k == EDG_TOK_LBRACE) ++cdepth;
    else if (k == EDG_TOK_RBRACE) {
      if (cdepth > 0) --cdepth;
      if (cdepth == 0 && i + 1 < end) last_stmt_start = i + 1;
    } else if (k == EDG_TOK_LPAREN) ++pdepth;
    else if (k == EDG_TOK_RPAREN) { if (pdepth > 0) --pdepth; }
    else if (k == EDG_TOK_SEMI && cdepth == 0 && pdepth == 0) {
      if (i + 1 < end) last_stmt_start = i + 1;
    }
  }
  if (last_stmt_start < end) {
    return check_kw(toks[last_stmt_start]);
  }
  return nullptr;
}

/* Compare two branches [a_s..a_e] and [b_s..b_e] ignoring outer `{}` */
bool branches_equal(const std::vector<Tok> &toks,
                    size_t a_s, size_t a_e,
                    size_t b_s, size_t b_e) {
  if (a_s <= a_e && toks[a_s].kind == EDG_TOK_LBRACE && toks[a_e].kind == EDG_TOK_RBRACE) {
    ++a_s;
    --a_e;
  }
  if (b_s <= b_e && toks[b_s].kind == EDG_TOK_LBRACE && toks[b_e].kind == EDG_TOK_RBRACE) {
    ++b_s;
    --b_e;
  }
  if (a_s > a_e || b_s > b_e) return a_s > a_e && b_s > b_e;
  size_t len_a = a_e - a_s + 1;
  size_t len_b = b_e - b_s + 1;
  if (len_a != len_b) return false;
  for (size_t i = 0; i < len_a; ++i) {
    if (toks[a_s + i].kind != toks[b_s + i].kind ||
        toks[a_s + i].text != toks[b_s + i].text) {
      return false;
    }
  }
  return true;
}

/* What a braceless body that begins with a macro of this file is to clang-tidy:
   '{' a compound statement, ';' several statements, 0 one statement. */
char macro_statement_shape(const std::string &body) {
  size_t i = body.find_first_not_of(" \t\r\n\\");
  if (i == std::string::npos) return 0;
  if (body[i] == '{') return '{';
  int depth = 0;
  for (; i < body.size(); ++i) {
    const char c = body[i];
    if (c == '"' || c == '\'') {
      while (++i < body.size() && body[i] != c) i += body[i] == '\\';
    } else if (c == '(' || c == '{') {
      ++depth;
    } else if (c == ')' || c == '}') {
      --depth;
    } else if (c == ';' && depth == 0) {
      return ';';
    }
  }
  return 0;
}

void check_control_flow(const SourceBuffer &buf,
                        const std::vector<Tok> &toks,
                        bool do_braces,
                        bool do_semi,
                        bool do_clone,
                        bool do_else_after_ret,
                        const std::unordered_map<std::string, char> &macro_shapes,
                        std::vector<Diagnostic> &out) {
  const size_t n = toks.size();
  std::set<size_t> forced_primary, forced_google; /* bodies an earlier branch forces */
  const std::vector<bool> in_argument = do_braces ? macro_argument_tokens(buf, toks) : std::vector<bool>(n, false);
  for (size_t i = 0; i < n; ++i) {
    bool is_if = toks[i].is_id("if");
    bool is_for = toks[i].is_id("for");
    bool is_while = toks[i].is_id("while") && !is_do_while(toks, i);
    bool is_else = toks[i].is_id("else");
    /* `do stmt; while (...)`: only its braces. */
    const bool is_do = do_braces && toks[i].is_id("do");

    if (!is_if && !is_for && !is_while && !is_else && !is_do) continue;

    size_t head_end = i;
    size_t body_start = std::string::npos;

    if (is_if || is_for || is_while) {
      size_t lp = i + 1;
      if (is_if && lp < n && toks[lp].is_id("constexpr")) ++lp;
      if (lp >= n || toks[lp].kind != EDG_TOK_LPAREN) continue;
      size_t rp = find_matching(toks, lp);
      if (rp == std::string::npos || rp + 1 >= n) continue;
      head_end = rp;
      body_start = rp + 1;
    } else if (is_do) {
      if (i + 1 >= n) continue;
      body_start = i + 1;
    } else {
      /* else */
      if (i + 1 >= n) continue;
      if (toks[i + 1].is_id("if")) continue; /* else if is standard */
      head_end = i;
      body_start = i + 1;
    }

    /* 1. bugprone-suspicious-semicolon */
    if ((is_if || is_for || is_while) && toks[body_start].kind == EDG_TOK_SEMI) {
      /* Meant only when nothing suggests otherwise: not before an `else` or in
         `if constexpr`, and what follows is a block, shares the line or is
         indented as a body would be. */
      const bool constant = is_if && i + 1 < n && toks[i + 1].is_id("constexpr");
      bool meant = constant;
      const bool loop = is_for || is_while;
      if (body_start + 1 < n) {
        const auto &next = toks[body_start + 1];
        meant = meant || (is_if && next.is_id("else")) ||
                (loop && next.kind != EDG_TOK_LBRACE && next.line != toks[body_start].line && next.col <= toks[i].col);
      }
      if (do_semi && !meant) {
        Diagnostic d;
        d.file = buf.path;
        d.line = toks[body_start].line;
        d.col = toks[body_start].col;
        d.check = "bugprone-suspicious-semicolon";
        d.message = "potentially unintended semicolon";
        out.push_back(std::move(d));
      }
      /* An empty statement still wants braces. */
    }

    /* 2. readability-braces-around-statements */
    bool keep_primary = true, keep_google = true;
    const auto macro = macro_shapes.find(toks[body_start].text);
    const char shape = macro == macro_shapes.end() ? 0 : macro->second;
    if (do_braces) {
      const bool braced = toks[body_start].kind == EDG_TOK_LBRACE || shape == '{';
      const size_t body_end = find_statement_end(toks, body_start);
      long long span = 0;
      bool before_else = false;
      if (body_end != std::string::npos) {
        before_else = is_if && body_end + 1 < n && toks[body_end + 1].is_id("else");
        /* clang-tidy measures a then branch up to its `else`. */
        span = static_cast<long long>(toks[before_else ? body_end + 1 : body_end].line) -
               static_cast<long long>(toks[head_end].line);
      }
      /* A branch with braces, its own or asked for, asks for them in the branches after it. */
      auto wanted = [&](long long limit, std::set<size_t> &forced) {
        const bool inherited = forced.count(is_if ? i : body_start) != 0;
        const bool report = !braced && (inherited || body_end == std::string::npos || span >= limit);
        if (before_else && (braced || report || inherited)) forced.insert(body_end + 2);
        return report;
      };
      keep_primary = wanted(option_int("readability-braces-around-statements", "ShortStatementLines", 0),
                            forced_primary);
      keep_google = wanted(
          option_int("google-readability-braces-around-statements", "ShortStatementLines", 1), forced_google);
    }
    /* In a macro's argument clang-tidy cannot find where an `if` or a `while`
       head ends, and says nothing; a `for` it places by its body. */
    if (do_braces && toks[body_start].kind != EDG_TOK_LBRACE && shape != '{' &&
        keep_primary && (is_for || is_do || !in_argument[i])) {
      size_t body_end = find_statement_end(toks, body_start);
      Diagnostic d;
      d.file = buf.path;
      d.line = toks[head_end].line;
      d.col = toks[head_end].col + toks[head_end].len;
      d.check = "readability-braces-around-statements";
      d.message = "statement should be inside braces";
      if (!keep_google) d.not_alias = "google-readability-braces-around-statements";
      /* A macro of several statements cannot be enclosed where it is used. */
      if (body_end != std::string::npos && shape != ';') {
        d.fixes.push_back(FixIt{toks[head_end].offset + toks[head_end].len, 0, " {"});
        if (is_if && body_end + 1 < n && toks[body_end + 1].is_id("else")) {
          d.fixes.push_back(FixIt{toks[body_end + 1].offset, 0, "} "});
        } else {
          const bool ended = toks[body_end].kind == EDG_TOK_SEMI || toks[body_end].kind == EDG_TOK_RBRACE;
          d.fixes.push_back(FixIt{closing_brace_position(buf.text, toks[body_end].offset + toks[body_end].len, ended),
                                  0, "\n}"});
        }
      }
      out.push_back(std::move(d));
    }

    /* 3 & 4: branch-clone & else-after-return on `if` */
    if (is_if && toks[body_start].kind != EDG_TOK_SEMI && (do_clone || do_else_after_ret)) {
      size_t then_end = find_statement_end(toks, body_start);
      if (then_end != std::string::npos && then_end + 1 < n &&
          toks[then_end + 1].is_id("else")) {
        size_t else_idx = then_end + 1;

        /* readability-else-after-return */
        /* clang looks only at an `if` that is a statement of a block. */
        const bool in_block = i > 0 && (toks[i - 1].kind == EDG_TOK_LBRACE || toks[i - 1].kind == EDG_TOK_RBRACE ||
                                        toks[i - 1].kind == EDG_TOK_SEMI);
        if (do_else_after_ret && in_block) {
          if (const char *kw = branch_terminating_keyword(toks, body_start, then_end)) {
            Diagnostic d;
            d.file = buf.path;
            const ElseShape shape = else_shape(toks, i, head_end, else_idx);
            auto reports = [&](const char *name, bool def) {
              const bool vars = option_exact(name, "WarnOnConditionVariables", def);
              const bool unfixable = option_exact(name, "WarnOnUnfixable", def);
              if (shape.declares && !shape.last) return unfixable;
              if (shape.uses_condition_variable) return vars && (shape.last || unfixable);
              return true;
            };
            const bool mine = reports("readability-else-after-return", true);
            if (!reports("llvm-else-after-return", false)) d.not_alias = "llvm-else-after-return";
            else if (!mine) d.only_alias = "llvm-else-after-return";
            d.line = toks[else_idx].line;
            d.col = toks[else_idx].col;
            d.check = "readability-else-after-return";
            d.message = std::string("do not use 'else' after '") + kw + "'";
            if (mine || d.only_alias != nullptr) out.push_back(std::move(d));
          }
        }

        /* bugprone-branch-clone (skip `else if`) */
        if (do_clone && else_idx + 1 < n && !toks[else_idx + 1].is_id("if") &&
            !(i > 0 && toks[i - 1].is_id("else"))) { /* a chain is ext/misses.cc's */
          size_t else_end = find_statement_end(toks, else_idx + 1);
          if (else_end != std::string::npos &&
              branches_equal(toks, body_start, then_end, else_idx + 1, else_end)) {
            Diagnostic d;
            d.file = buf.path;
            d.line = toks[i].line;
            d.col = toks[i].col;
            d.check = "bugprone-branch-clone";
            d.message = "if with identical then and else branches";
            out.push_back(std::move(d));
          }
        }
      }
    }
  }
}

/* Whether the `<` at `at` opens a template argument list: a `>` closes it
   before the statement ends. */
bool template_opens(const std::vector<Tok> &toks, size_t at) {
  if (toks[at].kind != EDG_TOK_LT) return false;
  int depth = 0;
  for (size_t i = at; i < toks.size(); ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE) break;
    if (k == EDG_TOK_LT) ++depth;
    else if (k == EDG_TOK_GT || k == EDG_TOK_GT_GT) depth -= k == EDG_TOK_GT ? 1 : 2;
    if (depth <= 0) return true;
  }
  return false;
}

bool is_builtin_type_kw(const Tok &t) {
  return t.is_id("int") || t.is_id("char") || t.is_id("short") || t.is_id("long") ||
         t.is_id("float") || t.is_id("double") || t.is_id("bool") || t.is_id("void") ||
         t.is_id("unsigned") || t.is_id("signed") || t.is_id("size_t") ||
         t.is_id("uint8_t") || t.is_id("uint16_t") || t.is_id("uint32_t") ||
         t.is_id("uint64_t") || t.is_id("int8_t") || t.is_id("int16_t") ||
         t.is_id("int32_t") || t.is_id("int64_t");
}

/* Where the condition of the `?` at `q` starts, if that conditional is a whole
   branch of another one (but for parentheses); else npos. */
size_t direct_operand_start(const std::vector<Tok> &toks, size_t q) {
  size_t s = q;
  int depth = 0;
  for (; s > 0; --s) {
    const Tok &p = toks[s - 1];
    if (p.kind == EDG_TOK_RPAREN || p.kind == EDG_TOK_RBRACKET || p.kind == EDG_TOK_RBRACE) {
      ++depth;
    } else if (p.kind == EDG_TOK_LPAREN || p.kind == EDG_TOK_LBRACKET || p.kind == EDG_TOK_LBRACE) {
      if (depth == 0) break;
      --depth;
    } else if (depth == 0 && (p.kind == EDG_TOK_QUESTION || p.kind == EDG_TOK_COLON || p.kind == EDG_TOK_SEMI ||
                              p.kind == EDG_TOK_COMMA || p.kind == EDG_TOK_ASSIGN || p.is_id("return") ||
                              (p.text.size() >= 2 && p.text.back() == '=' && p.text != "==" && p.text != "!=" &&
                               p.text != "<=" && p.text != ">="))) {
      break;
    }
  }
  /* Out of any parentheses around the whole of it. */
  size_t open = s;
  while (open > 0 && toks[open - 1].kind == EDG_TOK_LPAREN) {
    const size_t close = find_matching(toks, open - 1);
    if (close == std::string::npos || close + 1 >= toks.size()) return std::string::npos;
    const int after = toks[close + 1].kind;
    if (after != EDG_TOK_COLON && after != EDG_TOK_RPAREN && after != EDG_TOK_SEMI && after != EDG_TOK_COMMA &&
        after != EDG_TOK_QUESTION) {
      return std::string::npos;
    }
    --open;
  }
  if (open == 0) return std::string::npos;
  const int before = toks[open - 1].kind;
  return before == EDG_TOK_QUESTION || before == EDG_TOK_COLON ? s : std::string::npos;
}

/* ---- modernize-use-auto ---- */

/* A type as a declaration or a cast spells it. */
struct SpelledType {
  std::string name; /* without qualifiers, `*` and `&` */
  bool constant = false;
  int stars = 0;
  bool reference = false;
  size_t at = 0; /* the first token of the name */
};

static bool is_builtin_word(const Tok &t) {
  return t.is_id("int") || t.is_id("char") || t.is_id("short") || t.is_id("long") || t.is_id("float") ||
         t.is_id("double") || t.is_id("bool") || t.is_id("unsigned") || t.is_id("signed") || t.is_id("wchar_t");
}

/* Reads the type starting at `k`; returns the token after it, or `k` if none. */
static size_t read_spelled_type(const std::vector<Tok> &toks, size_t k, SpelledType &type) {
  const size_t n = toks.size(), from = k;
  const auto qualifier = [&]() {
    for (; k < n && (toks[k].is_id("const") || toks[k].is_id("volatile")); ++k) type.constant |= toks[k].is_id("const");
  };
  qualifier();
  if (k >= n || toks[k].kind != EDG_TOK_IDENTIFIER) {
    if (k >= n || toks[k].kind != EDG_TOK_COLON_COLON) return from;
  }
  type.at = k;
  if (is_builtin_word(toks[k])) {
    for (; k < n && is_builtin_word(toks[k]); ++k) type.name += (type.name.empty() ? "" : " ") + toks[k].text;
  } else {
    if (toks[k].kind == EDG_TOK_COLON_COLON) type.name += toks[k++].text;
    while (k < n && toks[k].kind == EDG_TOK_IDENTIFIER) {
      type.name += toks[k++].text;
      if (k < n && toks[k].kind == EDG_TOK_LT) {
        int depth = 0;
        for (; k < n; ++k) {
          if (toks[k].kind == EDG_TOK_LT) ++depth;
          else if (toks[k].kind == EDG_TOK_GT) --depth;
          else if (toks[k].kind == EDG_TOK_GT_GT) depth -= 2;
          else if (toks[k].kind == EDG_TOK_SEMI || toks[k].kind == EDG_TOK_LBRACE) return from;
          type.name += toks[k].text;
          if (depth <= 0) break;
        }
        if (k >= n || depth < 0) return from;
        ++k;
      }
      if (k + 1 >= n || toks[k].kind != EDG_TOK_COLON_COLON) break;
      type.name += toks[k++].text;
    }
  }
  qualifier();
  for (; k < n; ++k) {
    if (toks[k].kind == EDG_TOK_STAR) ++type.stars;
    else if (toks[k].kind == EDG_TOK_AMP) type.reference = true;
    else if (!toks[k].is_id("const")) break; /* a const pointer itself */
  }
  return k;
}

static bool is_iterator_name(const std::string &name) {
  if (name.rfind("std::", 0) != 0 && name.rfind("::std::", 0) != 0) return false;
  for (const char *last : {"::iterator", "::const_iterator", "::reverse_iterator", "::const_reverse_iterator"}) {
    const size_t len = std::strlen(last);
    if (name.size() > len && name.compare(name.size() - len, len, last) == 0) return true;
  }
  return false;
}

/* `f<T>(...)` of a function template, maybe through an object or namespace:
   sets `to` to `T`. The library's own (`std::max<T>`) return references or
   wrappers, not a `T` or a `T *`. */
static bool is_template_call(const std::vector<Tok> &toks, size_t k, size_t end, SpelledType &to) {
  if (k < end && toks[k].is_id("std")) return false;
  if (k < end && toks[k].kind == EDG_TOK_COLON_COLON) ++k;
  while (k + 2 < end && toks[k].kind == EDG_TOK_IDENTIFIER && toks[k + 1].kind != EDG_TOK_LT) {
    const std::string &sep = toks[k + 1].text;
    if (sep != "." && sep != "->" && sep != "::") return false;
    k += 2;
  }
  if (k + 3 >= end || toks[k].kind != EDG_TOK_IDENTIFIER || toks[k + 1].kind != EDG_TOK_LT) return false;
  if (toks[k].text.find("_cast") != std::string::npos && toks[k].text.compare(0, 4, "dyn_") != 0) return false;
  const size_t m = read_spelled_type(toks, k + 2, to);
  return m != k + 2 && m + 1 < end && toks[m].kind == EDG_TOK_GT && toks[m + 1].kind == EDG_TOK_LPAREN &&
         find_matching(toks, m + 1) == end - 1;
}

/* The token ending the initializer that starts at `k`: `;`, `,` or an unmatched
   `)`. `plain` is cleared by an operator that would apply to a C-style cast. */
static size_t initializer_end(const std::vector<Tok> &toks, size_t k, bool &plain) {
  int depth = 0;
  plain = true;
  for (size_t first = k; k < toks.size(); ++k) {
    const int kind = toks[k].kind;
    if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LBRACKET || kind == EDG_TOK_LBRACE) {
      ++depth;
    } else if (kind == EDG_TOK_RPAREN || kind == EDG_TOK_RBRACKET || kind == EDG_TOK_RBRACE) {
      if (depth-- == 0) return k;
    } else if (depth == 0) {
      if (kind == EDG_TOK_SEMI || kind == EDG_TOK_COMMA) return k;
      const std::string &o = toks[k].text;
      if (k != first && (o == "+" || o == "-" || o == "*" || o == "/" || o == "%" || o == "?" || o == "|" ||
                         o == "&" || o == "^" || o == "<<" || o == ">>" || o == "&&" || o == "||" || o == "==" ||
                         o == "!=" || o == "<" || o == ">" || o == "<=" || o == ">=")) {
        plain = false;
      }
    }
  }
  return k;
}

enum class Initialized { cast, made, templated };

/* Whether `toks[k..end)` creates or casts to the declared type; `how` tells which. */
static bool repeats_type(const std::vector<Tok> &toks, size_t k, const SpelledType &declared, Initialized &how) {
  bool plain = true;
  const size_t end = initializer_end(toks, k, plain);
  if (k + 1 >= end) return false;
  const auto closes_at_end = [&](size_t open) {
    return open < end && toks[open].kind == EDG_TOK_LPAREN && find_matching(toks, open) == end - 1;
  };
  SpelledType to;
  how = toks[k].is_id("new") ? Initialized::made : Initialized::cast;
  if (how == Initialized::made) {
    size_t m = k + 1;
    if (m < end && toks[m].kind == EDG_TOK_LPAREN) {
      m = find_matching(toks, m);
      if (m == std::string::npos) return false;
      ++m;
    }
    if (read_spelled_type(toks, m, to) == m) return false;
    return declared.stars == to.stars + 1 && !declared.reference && declared.name == to.name &&
           declared.constant == to.constant;
  }
  const bool named = toks[k].is_id("static_cast") || toks[k].is_id("reinterpret_cast") ||
                     toks[k].is_id("dynamic_cast") || toks[k].is_id("const_cast");
  if (named) {
    if (toks[k + 1].kind != EDG_TOK_LT) return false;
    const size_t m = read_spelled_type(toks, k + 2, to);
    if (m == k + 2 || m >= end || toks[m].text[0] != '>' || !closes_at_end(m + 1)) return false;
  } else if (toks[k].kind == EDG_TOK_LPAREN) {
    const size_t m = read_spelled_type(toks, k + 1, to);
    if (m == k + 1 || m + 1 >= end || toks[m].kind != EDG_TOK_RPAREN) return false;
    initializer_end(toks, m + 1, plain); /* a leading `&` or `*` of the operand is unary */
    if (!plain) return false;
  } else if (is_template_call(toks, k, end, to)) {
    how = Initialized::templated;
    return declared.name == to.name && to.stars == 0 && declared.stars <= 1 && !declared.reference;
  } else {
    /* Only a cast when the type is a built-in one; `T(x)` of a class constructs. */
    if (!is_builtin_word(toks[k]) || read_spelled_type(toks, k, to) == k || !closes_at_end(k + to.name.empty() + 1)) {
      size_t m = k;
      while (m < end && is_builtin_word(toks[m])) ++m;
      if (m == k || !closes_at_end(m)) return false;
      to = SpelledType{};
      for (size_t w = k; w < m; ++w) to.name += (to.name.empty() ? "" : " ") + toks[w].text;
    }
  }
  const bool qualifies_pointee = declared.stars > 0 || declared.reference;
  return declared.name == to.name && declared.stars == to.stars && declared.reference == to.reference &&
         (!qualifies_pointee || declared.constant == to.constant);
}

static void use_auto(const SourceBuffer &buf, const std::vector<Tok> &toks, size_t i, long long min_length,
                     std::vector<Diagnostic> &out) {
  const size_t n = toks.size();
  if (i > 0) {
    const int before = toks[i - 1].kind;
    const bool opens = before == EDG_TOK_LPAREN && i > 1 &&
                       (toks[i - 2].is_id("for") || toks[i - 2].is_id("if") || toks[i - 2].is_id("while") ||
                        toks[i - 2].is_id("switch"));
    if (!opens && before != EDG_TOK_SEMI && before != EDG_TOK_LBRACE && before != EDG_TOK_RBRACE &&
        toks[i - 1].text != ":") {
      return;
    }
  }
  size_t k = i;
  while (k < n && (toks[k].is_id("static") || toks[k].is_id("constexpr") || toks[k].is_id("thread_local") ||
                   toks[k].is_id("register"))) {
    ++k;
  }
  if (k >= n || toks[k].is_id("auto") || toks[k].is_id("return") || toks[k].is_id("delete") ||
      toks[k].is_id("using") || toks[k].is_id("typedef")) {
    return;
  }
  SpelledType declared;
  size_t m = read_spelled_type(toks, k, declared);
  if (m == k || declared.name.empty()) return;
  const bool iterator = is_iterator_name(declared.name) && declared.stars == 0 && !declared.reference;
  Initialized how = Initialized::cast, first_how = Initialized::cast;
  bool first = true;
  for (;;) {
    /* the name of a declarator, then `=` or `(` */
    if (m + 2 >= n || toks[m].kind != EDG_TOK_IDENTIFIER) return;
    const bool parens = toks[m + 1].kind == EDG_TOK_LPAREN;
    if (!parens && toks[m + 1].kind != EDG_TOK_ASSIGN) return;
    bool plain = true;
    const size_t value = m + 2;
    size_t end = 0;
    if (parens) {
      const size_t close = find_matching(toks, m + 1);
      if (close == std::string::npos || close + 1 >= n || close == value) return;
      end = close + 1;
      if (toks[end].kind != EDG_TOK_SEMI && toks[end].kind != EDG_TOK_COMMA) return;
    } else {
      end = initializer_end(toks, value, plain);
      if (end >= n) return;
    }
    if (!iterator) {
      /* A parenthesized initializer ends one token early. */
      if (parens ? !(toks[value].text.find("_cast") != std::string::npos && repeats_type(toks, value, declared, how))
                 : !repeats_type(toks, value, declared, how)) {
        return;
      }
      if (first) first_how = how;
    }
    first = false;
    if (toks[end].kind != EDG_TOK_COMMA) break;
    SpelledType next = declared;
    next.stars = 0;
    next.reference = false;
    for (m = end + 1; m < n && (toks[m].kind == EDG_TOK_STAR || toks[m].kind == EDG_TOK_AMP); ++m) {
      if (toks[m].kind == EDG_TOK_STAR) ++next.stars;
      else next.reference = true;
    }
    if (next.stars != declared.stars || next.reference != declared.reference) return;
  }
  const Tok &at = toks[declared.at];
  if (iterator) {
    out.push_back({buf.path, at.line, at.col, "modernize-use-auto", "use auto when declaring iterators", {}, false});
  } else if (static_cast<long long>(declared.name.size()) >= min_length) {
    out.push_back({buf.path, at.line, at.col, "modernize-use-auto",
                   first_how == Initialized::made ? "use auto when initializing with new to avoid duplicating the type name"
                   : first_how == Initialized::templated
                       ? "use auto when initializing with a template cast to avoid duplicating the type name"
                       : "use auto when initializing with a cast to avoid duplicating the type name",
                   {}, false});
  }
}

/* What encloses each token. */
struct Scope {
  bool code = false;     /* a function body or a block in one */
  bool extern_c = false; /* `extern "C"` */
};

/* A check the semantic pass does better keeps its token form for the runs
   without one. */
static bool by_token(const CheckFilter &filter, const char *check) {
  return !edg_tidy_semantic_run && filter.is_enabled(check);
}

bool is_reserved_spelling(const std::string &s) {
  if (s.size() < 2 || s.rfind("__builtin_", 0) == 0) return false;
  /* Spelled like names, but keywords. */
  static const std::unordered_set<std::string> keywords = {
      "__func__", "__FUNCTION__", "__PRETTY_FUNCTION__", "__attribute__", "__asm__", "__restrict", "__restrict__",
      "__global__", "__device__", "__host__", "__shared__", "__constant__", "__inline__", "__inline",
      "__extension__", "__typeof__", "__volatile__", "__int128", "__launch_bounds__", "__forceinline",
      "__forceinline__", "__declspec", "__cdecl", "__stdcall", "__thread", "_Alignas", "_Alignof", "_Atomic",
      "_Bool", "_Complex", "_Noreturn", "_Static_assert", "_Thread_local", "_Generic", "__alignof__", "_Pragma"};
  return !keywords.count(s) && (s[0] == '_' || s.find("__") != std::string::npos);
}

/* Is toks[i] the name a declaration introduces?  A guess from its neighbours. */
bool declares_name(const std::vector<Tok> &toks, size_t i) {
  if (i == 0) return false;
  const Tok &prev = toks[i - 1];
  if (prev.is_id("class") || prev.is_id("struct") || prev.is_id("union") || prev.is_id("enum") ||
      prev.is_id("namespace") || prev.is_id("typename") || prev.is_id("define") ||
      (prev.is_id("using") && i + 1 < toks.size() && toks[i + 1].kind == EDG_TOK_ASSIGN)) {
    return true;
  }
  /* `struct alignas(4) X`, `class __attribute__((packed)) X` */
  if (prev.kind == EDG_TOK_RPAREN) {
    int depth = 0;
    for (size_t k = i - 1; k > 1; --k) {
      if (toks[k].kind == EDG_TOK_RPAREN) ++depth;
      else if (toks[k].kind == EDG_TOK_LPAREN && --depth == 0) {
        if ((toks[k - 1].text == "alignas" || toks[k - 1].text == "__attribute__" ||
             toks[k - 1].text == "__declspec") &&
            (toks[k - 2].text == "struct" || toks[k - 2].text == "class" || toks[k - 2].text == "union")) {
          return true;
        }
        break;
      }
    }
  }
  if (i + 1 >= toks.size()) return false;
  const int next = toks[i + 1].kind;
  /* An enumerator: back to the brace of an `enum`. */
  if (prev.kind == EDG_TOK_LBRACE || prev.kind == EDG_TOK_COMMA) {
    for (size_t k = i; k-- > 0;) {
      if (toks[k].kind == EDG_TOK_SEMI || toks[k].kind == EDG_TOK_RPAREN) break;
      if (toks[k].is_id("enum")) return true;
    }
  }
  if (next != EDG_TOK_SEMI && next != EDG_TOK_ASSIGN && next != EDG_TOK_COMMA && next != EDG_TOK_RPAREN &&
      next != EDG_TOK_LPAREN && next != EDG_TOK_LBRACKET && next != EDG_TOK_LBRACE && next != EDG_TOK_COLON &&
      next != EDG_TOK_GT &&
      /* `extern int x __asm__("y");` */
      toks[i + 1].text != "__asm__" && toks[i + 1].text != "asm" && toks[i + 1].text != "__attribute__") {
    return false;
  }
  /* The type before the name. */
  size_t k = i - 1;
  bool declarator = false;
  while (k > 0 && (toks[k].kind == EDG_TOK_STAR || toks[k].kind == EDG_TOK_AMP)) --k, declarator = true;
  const Tok &type = toks[k];
  if (type.kind == EDG_TOK_GT || type.kind == EDG_TOK_RBRACE) return true;
  static const std::unordered_set<std::string> not_types = {"return", "case",   "goto",  "new",   "delete",
                                                            "throw",  "sizeof", "else",  "using", "operator",
                                                            "co_return", "co_await", "co_yield"};
  /* Keywords such as `int` and `void` are not identifier tokens. */
  const bool word = !type.text.empty() && (isalpha((unsigned char)type.text[0]) || type.text[0] == '_');
  if (!word || not_types.count(type.text)) return false;
  if (!declarator) return true;
  /* `a * b` is a declaration only where one can start. */
  if (k == 0) return true;
  const int before = toks[k - 1].kind;
  static const std::unordered_set<std::string> specifiers = {
      "const", "static", "extern", "inline", "virtual", "constexpr", "friend", "mutable", "volatile",
      "typedef", "struct", "class", "union", "enum", "unsigned", "signed"};
  if (specifiers.count(toks[k - 1].text)) return true;
  if (before == EDG_TOK_COLON && k > 1 &&
      (toks[k - 2].is_id("public") || toks[k - 2].is_id("private") || toks[k - 2].is_id("protected"))) {
    return true;
  }
  /* `__attribute__((used)) void *f(void)` */
  if (before == EDG_TOK_RPAREN) {
    int depth = 0;
    for (size_t j = k - 1; j > 0; --j) {
      if (toks[j].kind == EDG_TOK_RPAREN) ++depth;
      else if (toks[j].kind == EDG_TOK_LPAREN && --depth == 0) {
        return toks[j - 1].text == "__attribute__" || toks[j - 1].text == "alignas" ||
               toks[j - 1].text == "__declspec";
      }
    }
  }
  return before == EDG_TOK_SEMI || before == EDG_TOK_LBRACE || before == EDG_TOK_RBRACE ||
         before == EDG_TOK_LPAREN || before == EDG_TOK_COMMA || before == EDG_TOK_STRING /* extern "C" */ ||
         before == EDG_TOK_COLON_COLON;
}

std::vector<Scope> token_scopes(const std::vector<Tok> &toks) {
  std::vector<Scope> out(toks.size());
  std::vector<Scope> stack(1);
  size_t head = 0; /* first token after the last `;`, `{` or `}` */
  for (size_t i = 0; i < toks.size(); ++i) {
    out[i] = stack.back();
    /* `extern "C" int f(void);` has C linkage without braces too. */
    out[i].extern_c |= head + 1 < toks.size() && toks[head].is_id("extern") && toks[head + 1].text == "\"C\"";
    if (toks[i].kind == EDG_TOK_LBRACE) {
      size_t b = head;
      if (b < i && toks[b].is_id("template") && b + 1 < i && toks[b + 1].kind == EDG_TOK_LT) {
        int angle = 0;
        for (++b; b < i; ++b) {
          if (toks[b].kind == EDG_TOK_LT) ++angle;
          else if (toks[b].kind == EDG_TOK_GT) --angle;
          else if (toks[b].kind == EDG_TOK_GT_GT) angle -= 2;
          if (angle <= 0) break;
        }
      }
      bool aggregate = false, ns = false, paren = false, linkage = false;
      for (size_t k = b; k < i; ++k) {
        if (toks[k].is_id("class") || toks[k].is_id("struct") || toks[k].is_id("union") || toks[k].is_id("enum")) {
          aggregate = true;
        }
        ns |= toks[k].is_id("namespace");
        paren |= toks[k].kind == EDG_TOK_LPAREN;
        linkage |= toks[k].is_id("extern") && k + 1 < i && toks[k + 1].text == "\"C\"";
      }
      Scope in = stack.back();
      in.extern_c |= linkage;
      if (ns || (linkage && !paren) || (aggregate && !paren)) in.code = false;
      else if (!in.code) in.code = i == b || toks[i - 1].kind != EDG_TOK_ASSIGN;
      stack.push_back(in);
      head = i + 1;
    } else if (toks[i].kind == EDG_TOK_RBRACE) {
      if (stack.size() > 1) stack.pop_back();
      head = i + 1;
    } else if (toks[i].kind == EDG_TOK_SEMI) {
      head = i + 1;
    }
  }
  return out;
}

/* Whether each `0` is compared with or stored into a pointer: by the
   declaration of the other operand that is in scope. */
class PointerNames {
 public:
  explicit PointerNames(const std::vector<Tok> &toks) : toks_(toks), scopes_(1) {
    /* `typedef T *P;` and `using P = T *;` name pointers. */
    for (size_t i = 0; i + 2 < toks.size(); ++i) {
      if (toks[i].is_id("using") && toks[i + 2].kind == EDG_TOK_ASSIGN) {
        size_t j = i + 3;
        while (j < toks.size() && toks[j].kind != EDG_TOK_SEMI) ++j;
        if (j < toks.size() && (toks[j - 1].kind == EDG_TOK_STAR ||
                                (toks[j - 1].text == "const" && toks[j - 2].kind == EDG_TOK_STAR))) {
          aliases_.insert(toks[i + 1].text);
        }
      } else if (toks[i].is_id("typedef")) {
        size_t j = i + 1;
        while (j < toks.size() && toks[j].kind != EDG_TOK_SEMI && toks[j].kind != EDG_TOK_LBRACE) ++j;
        if (j < toks.size() && toks[j].kind == EDG_TOK_SEMI && toks[j - 2].kind == EDG_TOK_STAR) {
          aliases_.insert(toks[j - 1].text);
        }
      }
    }
  }

  void see(size_t i) {
    const int k = toks_[i].kind;
    if (k == EDG_TOK_LBRACE) scopes_.emplace_back();
    if (k == EDG_TOK_RBRACE && scopes_.size() > 1) scopes_.pop_back();
    if (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE) declaring_ = false;
    if (k != EDG_TOK_IDENTIFIER || i == 0 || i + 1 >= toks_.size()) return;
    const int next = toks_[i + 1].kind;
    if (next != EDG_TOK_ASSIGN && next != EDG_TOK_SEMI && next != EDG_TOK_COMMA && next != EDG_TOK_RPAREN &&
        next != EDG_TOK_LBRACKET && next != EDG_TOK_LBRACE && toks_[i + 1].text != ":") {
      return;
    }
    size_t j = i - 1;
    int star = 0;
    while (j > 0 && (toks_[j].kind == EDG_TOK_STAR || toks_[j].text == "&" || toks_[j].text == "&&" ||
                     toks_[j].text == "const")) {
      star += toks_[j].kind == EDG_TOK_STAR;
      --j;
    }
    if (!star && aliases_.count(toks_[j].text)) star = 1;
    if (toks_[j].kind == EDG_TOK_COMMA && declaring_) {
      scopes_.back()[toks_[i].text] = star;
      return;
    }
    const std::string &t = toks_[j].text;
    const bool typed = toks_[j].kind == EDG_TOK_GT || toks_[j].kind == EDG_TOK_GT_GT || is_builtin_type_kw(toks_[j]) ||
                       t == "auto" || (toks_[j].kind == EDG_TOK_IDENTIFIER && t != "return" && t != "throw" &&
                                       t != "case" && t != "delete" && t != "else" && t != "goto");
    if (!typed) return;
    /* `a * b` is a product unless a declaration can start at `a`. */
    if (star) {
      for (const auto &scope : scopes_) {
        if (scope.count(toks_[j].text) != 0) return; /* `(a * b)`: `a` is a variable */
      }
      size_t h = j;
      while (h >= 2 && toks_[h - 1].kind == EDG_TOK_COLON_COLON) h -= 2;
      while (h > 0 && (toks_[h - 1].text == "const" || toks_[h - 1].text == "static" ||
                       toks_[h - 1].text == "struct" || toks_[h - 1].text == "constexpr")) {
        --h;
      }
      if (h > 0) {
        const int b = toks_[h - 1].kind;
        if (b != EDG_TOK_SEMI && b != EDG_TOK_LBRACE && b != EDG_TOK_RBRACE && b != EDG_TOK_LPAREN &&
            b != EDG_TOK_COMMA && toks_[h - 1].text != ":") {
          return;
        }
      }
    }
    scopes_.back()[toks_[i].text] = star;
    declaring_ = true;
  }

  /* `members` are the pointer members, for a name declared nowhere nearer. */
  bool pointer(size_t i, const std::unordered_set<std::string> &members) const {
    const std::string &name = toks_[i].text;
    /* Unary `*`s in front: what is compared or assigned is what it points at. */
    int derefs = 0;
    size_t j = i;
    while (j >= 2 && (toks_[j - 1].kind == EDG_TOK_DOT || toks_[j - 1].kind == EDG_TOK_ARROW) &&
           toks_[j - 2].kind == EDG_TOK_IDENTIFIER) {
      j -= 2; /* `*a.b` */
    }
    while (j > 0 && toks_[j - 1].kind == EDG_TOK_STAR) {
      --j;
      ++derefs;
    }
    /* A product is not assigned to, so a `*` before `name =` dereferences. */
    if (derefs > 0 && j > 0 && !(i + 1 < toks_.size() && toks_[i + 1].kind == EDG_TOK_ASSIGN)) {
      const Tok &b = toks_[j - 1];
      /* after an operand it multiplies */
      if (b.kind == EDG_TOK_NUMBER || b.kind == EDG_TOK_RPAREN || b.kind == EDG_TOK_RBRACKET ||
          (b.kind == EDG_TOK_IDENTIFIER && b.text != "return")) {
        derefs = 0;
      }
    }
    /* The `*` of `T *p = 0` declares: nothing is dereferenced. */
    if (derefs > 0 && j > 0 && i + 1 < toks_.size() && toks_[i + 1].kind == EDG_TOK_ASSIGN &&
        (toks_[j - 1].kind == EDG_TOK_IDENTIFIER || toks_[j - 1].kind == EDG_TOK_GT) && toks_[j - 1].text != "else" &&
        toks_[j - 1].text != "do" &&
        toks_[j - 1].text != "return" && toks_[j - 1].text != "co_return") {
      derefs = 0;
    }
    const bool member = i > 0 && (toks_[i - 1].kind == EDG_TOK_DOT || toks_[i - 1].kind == EDG_TOK_ARROW);
    if (!member) {
      for (auto s = scopes_.rbegin(); s != scopes_.rend(); ++s) {
        const auto found = s->find(name);
        if (found != s->end()) return found->second > derefs;
      }
    }
    return derefs == 0 && members.count(name) != 0;
  }

 private:
  const std::vector<Tok> &toks_;
  std::vector<std::unordered_map<std::string, int>> scopes_;
  std::unordered_set<std::string> aliases_;
  bool declaring_ = false;
};

void check_use_nullptr(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       std::vector<Diagnostic> &out) {
  /* Members may be declared after the functions that use them. */
  std::unordered_set<std::string> members, others;
  const std::vector<Scope> scopes = token_scopes(toks);
  const size_t n = toks.size();
  for (size_t i = 1; i + 1 < n; ++i) {
    if (!scopes[i].code && toks[i].kind == EDG_TOK_IDENTIFIER && toks[i - 1].kind == EDG_TOK_STAR &&
        (toks[i + 1].kind == EDG_TOK_SEMI || toks[i + 1].kind == EDG_TOK_ASSIGN)) {
      members.insert(toks[i].text);
    } else if (!scopes[i].code && toks[i].kind == EDG_TOK_IDENTIFIER && toks[i - 1].kind == EDG_TOK_IDENTIFIER &&
               (toks[i + 1].kind == EDG_TOK_SEMI || toks[i + 1].kind == EDG_TOK_ASSIGN)) {
      others.insert(toks[i].text);
    }
  }
  /* A name some class holds as a number says nothing of another's object. */
  for (const std::string &name : others) members.erase(name);
  PointerNames names(toks);

  const std::vector<std::string> null_macros = option_list("modernize-use-nullptr", "NullMacros", "NULL");
  auto pointer = [&](size_t at) { return names.pointer(at, members); };
  for (size_t i = 0; i < n; ++i) {
    names.see(i);
    if (toks[i].kind == EDG_TOK_IDENTIFIER &&
        std::find(null_macros.begin(), null_macros.end(), toks[i].text) != null_macros.end()) {
      Diagnostic d;
      d.file = buf.path;
      d.line = toks[i].line;
      d.col = toks[i].col;
      d.check = "modernize-use-nullptr";
      d.message = "use nullptr";
      d.fixes.push_back(FixIt{toks[i].offset, toks[i].len, "nullptr"});
      out.push_back(std::move(d));
      continue;
    }

    if (toks[i].kind == EDG_TOK_NUMBER && toks[i].text[0] == '0' &&
        toks[i].text.find_first_not_of("uUlL", 1) == std::string::npos) {
      bool is_ptr_zero = false;
      /* Pattern 1: `T *p = 0` or `p = 0` where p is a known pointer var */
      if (i >= 2 && toks[i - 1].kind == EDG_TOK_ASSIGN &&
          toks[i - 2].kind == EDG_TOK_IDENTIFIER) {
        if (pointer(i - 2)) {
          /* Make sure `0` is the whole initializer (followed by `;`, `,`, `)`) */
          if (i + 1 == n || toks[i + 1].kind == EDG_TOK_SEMI ||
              toks[i + 1].kind == EDG_TOK_COMMA || toks[i + 1].kind == EDG_TOK_RPAREN) {
            is_ptr_zero = true;
          }
        }
      }
      /* Pattern 2: `p == 0` / `p != 0` where p is a known pointer var */
      if (!is_ptr_zero && i >= 2 &&
          (toks[i - 1].kind == EDG_TOK_EQ_EQ || toks[i - 1].kind == EDG_TOK_EXCLAIM_EQ) &&
          toks[i - 2].kind == EDG_TOK_IDENTIFIER &&
          pointer(i - 2)) {
        is_ptr_zero = true;
      }
      /* Pattern 3: `0 == p` / `0 != p` where p is a known pointer var */
      if (!is_ptr_zero && i + 2 < n &&
          (toks[i + 1].kind == EDG_TOK_EQ_EQ || toks[i + 1].kind == EDG_TOK_EXCLAIM_EQ) &&
          toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
          pointer(i + 2)) {
        is_ptr_zero = true;
      }

      if (is_ptr_zero) {
        Diagnostic d;
        d.file = buf.path;
        d.line = toks[i].line;
        d.col = toks[i].col;
        d.check = "modernize-use-nullptr";
        d.message = "use nullptr";
        d.fixes.push_back(FixIt{toks[i].offset, toks[i].len, "nullptr"});
        out.push_back(std::move(d));
      }
    }
  }
}

bool is_expr_delim(const Tok &t, int op_kind) {
  switch (t.kind) {
    case EDG_TOK_SEMI:
    case EDG_TOK_COMMA:
    case EDG_TOK_LBRACE:
    case EDG_TOK_RBRACE:
    case EDG_TOK_QUESTION:
    case EDG_TOK_COLON:
    case EDG_TOK_ASSIGN:
    case EDG_TOK_ASSIGN_OP:
      return true;
    case EDG_TOK_AMP_AMP:
    case EDG_TOK_PIPE_PIPE:
      /* && / || delimit == / != and each other */
      return true;
    case EDG_TOK_IDENTIFIER:
      return t.text == "return" || t.text == "case" || t.text == "throw" ||
             t.text == "co_return" || t.text == "co_yield";
    default:
      (void)op_kind;
      return false;
  }
}

/* The precedence of the binary operator at `i`, or 0: the lower, the looser. */
static int binary_precedence(const std::vector<Tok> &toks, size_t i) {
  const Tok &t = toks[i];
  const auto after_operand = [&]() {
    if (i == 0) return false;
    const Tok &p = toks[i - 1];
    return (p.kind == EDG_TOK_IDENTIFIER && !p.is_id("return") && !p.is_id("case") && !p.is_id("operator")) ||
           p.kind == EDG_TOK_NUMBER || p.kind == EDG_TOK_STRING || p.kind == EDG_TOK_CHAR ||
           p.kind == EDG_TOK_RPAREN || p.kind == EDG_TOK_RBRACKET;
  };
  switch (t.kind) {
    case EDG_TOK_PIPE_PIPE: return 3;
    case EDG_TOK_AMP_AMP: return after_operand() ? 4 : 0;
    case EDG_TOK_PIPE: return 5;
    case EDG_TOK_CARET: return 6;
    case EDG_TOK_AMP: return after_operand() ? 7 : 0;
    case EDG_TOK_EQ_EQ: case EDG_TOK_EXCLAIM_EQ: return 8;
    case EDG_TOK_LT: case EDG_TOK_GT: case EDG_TOK_LE: case EDG_TOK_GE: return 9;
    case EDG_TOK_LT_LT: case EDG_TOK_GT_GT: return 10;
    case EDG_TOK_PLUS: case EDG_TOK_MINUS: return after_operand() ? 11 : 0;
    case EDG_TOK_STAR: return after_operand() ? 12 : 0;
    case EDG_TOK_SLASH: case EDG_TOK_PERCENT: return 12;
    default: return 0;
  }
}

void check_redundant_expression(const SourceBuffer &buf,
                                const std::vector<Tok> &toks,
                                std::vector<Diagnostic> &out) {
  const size_t n = toks.size();
  const auto ends = [&](size_t j, int op_kind) {
    return is_expr_delim(toks[j], op_kind) && toks[j].kind != EDG_TOK_AMP_AMP && toks[j].kind != EDG_TOK_PIPE_PIPE;
  };
  for (size_t i = 1; i + 1 < n; ++i) {
    const int k = toks[i].kind;
    const bool ternary = k == EDG_TOK_COLON;
    int precedence = ternary ? 1 : binary_precedence(toks, i);
    /* `+`, `*`, shifts and `>` are often meant twice, or close a template */
    if (precedence == 0 || k == EDG_TOK_PLUS || k == EDG_TOK_STAR || k == EDG_TOK_LT_LT || k == EDG_TOK_GT_GT ||
        k == EDG_TOK_GT) {
      continue;
    }

    /* The left operand: back to anything that binds looser. */
    size_t lhs_start = i;
    int depth = 0;
    bool question = false;
    for (size_t j = i; j-- > 0;) {
      const int tk = toks[j].kind;
      if (tk == EDG_TOK_RPAREN || tk == EDG_TOK_RBRACKET) ++depth;
      else if (tk == EDG_TOK_LPAREN || tk == EDG_TOK_LBRACKET) {
        if (depth == 0) break;
        --depth;
      } else if (depth == 0) {
        if (ternary && tk == EDG_TOK_QUESTION) {
          question = true;
          break;
        }
        const int p = binary_precedence(toks, j);
        if (ends(j, k) || (p != 0 && p < precedence)) break;
      }
      lhs_start = j;
    }
    if (lhs_start == i || depth != 0 || (ternary && !question)) continue;

    /* The right one: up to anything that binds no tighter. */
    size_t rhs_end = i;
    depth = 0;
    for (size_t j = i + 1; j < n; ++j) {
      const int tk = toks[j].kind;
      if (tk == EDG_TOK_LPAREN || tk == EDG_TOK_LBRACKET) ++depth;
      else if (tk == EDG_TOK_RPAREN || tk == EDG_TOK_RBRACKET) {
        if (depth == 0) break;
        --depth;
      } else if (depth == 0) {
        const int p = binary_precedence(toks, j);
        if (ends(j, k) || (p != 0 && p <= precedence)) break;
      }
      rhs_end = j;
    }
    const size_t len = i - lhs_start;
    if (rhs_end - i != len || depth != 0 || len == 0) continue;
    bool same = true, effect = false;
    for (size_t t = 0; t < len && same; ++t) {
      const Tok &a = toks[lhs_start + t], &b = toks[i + 1 + t];
      same = a.kind == b.kind && a.text == b.text;
      effect |= a.kind == EDG_TOK_PLUS_PLUS || a.kind == EDG_TOK_MINUS_MINUS || a.kind == EDG_TOK_ASSIGN ||
                a.kind == EDG_TOK_ASSIGN_OP || a.is_id("new");
    }
    /* `0 - 0`-like constants of one token are still reported; calls repeat their effect to clang too */
    /* `std::vector<std::vector<int>>` is not a comparison, nor are two constructions of a template equal for it */
    for (size_t t = lhs_start; same && t < i; ++t) {
      if (toks[t].kind == EDG_TOK_LT) same = false;
      if (k == EDG_TOK_LT && toks[t].kind == EDG_TOK_COLON_COLON) same = false;
    }
    if (k == EDG_TOK_LT && rhs_end + 1 < n && toks[rhs_end + 1].kind == EDG_TOK_LT) same = false;
    if (!same || effect) continue;
    /* `x != x` asks whether a floating number is one. */
    if (len == 1 && toks[lhs_start].kind == EDG_TOK_IDENTIFIER && (k == EDG_TOK_EQ_EQ || k == EDG_TOK_EXCLAIM_EQ)) {
      size_t d = lhs_start;
      while (d-- > 1) {
        if (toks[d].text != toks[lhs_start].text) continue;
        size_t w = d - 1;
        while (w > 0 && (toks[w].kind == EDG_TOK_AMP || toks[w].is_id("const"))) --w;
        /* a declaration, not a use */
        if (toks[w].is_id("double") || toks[w].is_id("float")) break;
      }
      if (d > 0 && d < lhs_start) continue;
    }
    out.push_back({buf.path, toks[i].line, toks[i].col, "misc-redundant-expression",
                   ternary ? "'true' and 'false' expressions are equivalent" : "both sides of operator are equivalent",
                   {}, false});
  }
}

/* ========================================================================= */
/* Additional Tier 1 Checks (20 new checks for broad clang-tidy coverage)    */
/* ========================================================================= */

static bool inside_extern_c(const std::string &text, size_t at) {
  for (size_t p = text.rfind("extern \"C\"", at); p != std::string::npos; p = p ? text.rfind("extern \"C\"", p - 1) : std::string::npos) {
    size_t k = text.find_first_not_of(" \t\r\n", p + 10);
    if (k == std::string::npos || text[k] != '{') continue;
    int depth = 0;
    for (; k < at; ++k) {
      if (text[k] == '{') ++depth;
      else if (text[k] == '}' && --depth == 0) break;
    }
    if (depth > 0) return true;
  }
  return false;
}

void check_deprecated_headers(const SourceBuffer &buf,
                              const std::vector<IncludeDir> &includes,
                              std::vector<Diagnostic> &out) {
  static const std::unordered_map<std::string, std::string> kMap = {
      {"<assert.h>", "<cassert>"},   {"<ctype.h>", "<cctype>"},
      {"<errno.h>", "<cerrno>"},     {"<float.h>", "<cfloat>"},
      {"<inttypes.h>", "<cinttypes>"},{"<limits.h>", "<climits>"},
      {"<locale.h>", "<clocale>"},   {"<math.h>", "<cmath>"},
      {"<setjmp.h>", "<csetjmp>"},   {"<signal.h>", "<csignal>"},
      {"<stdarg.h>", "<cstdarg>"},   {"<stddef.h>", "<cstddef>"},
      {"<stdint.h>", "<cstdint>"},   {"<stdio.h>", "<cstdio>"},
      {"<stdlib.h>", "<cstdlib>"},   {"<string.h>", "<cstring>"},
      {"<time.h>", "<ctime>"},       {"<wchar.h>", "<cwchar>"},
      {"<wctype.h>", "<cwctype>"},     {"<complex.h>", "<complex>"},
      {"<tgmath.h>", "<ctgmath>"},   {"<uchar.h>", "<cuchar>"},
      {"<fenv.h>", "<cfenv>"},       {"<iso646.h>", ""},
      {"<stdalign.h>", ""},          {"<stdbool.h>", ""},
  };
  for (const auto &inc : includes) {
    /* `"stdio.h"` names the same header; an include in `extern "C"` is meant. */
    std::string spelled = inc.header;
    if (spelled.size() > 2 && spelled.front() == '"') spelled = "<" + spelled.substr(1, spelled.size() - 2) + ">";
    auto it = kMap.find(spelled);
    if (it != kMap.end() && !inside_extern_c(buf.text, inc.offset)) {
      const std::string plain = spelled.substr(1, spelled.size() - 2);
      const std::string instead = it->second.empty() ? "" : it->second.substr(1, it->second.size() - 2);
      Diagnostic d;
      d.file = buf.path;
      d.line = inc.line;
      d.col = inc.col;
      d.check = "modernize-deprecated-headers";
      d.message = it->second.empty()
                      ? "including '" + plain + "' has no effect in C++; consider removing it"
                      : "inclusion of deprecated C++ header '" + plain + "'; consider using '" + instead + "' instead";
      if (!it->second.empty()) d.fixes.push_back({inc.offset, inc.len, it->second});
      out.push_back(std::move(d));
    }
  }
}

void check_duplicate_include(const SourceBuffer &buf,
                             const std::vector<IncludeDir> &includes,
                             std::vector<Diagnostic> &out) {
  std::unordered_set<std::string> seen_top;
  const std::vector<std::string> ignored_files =
      option_list("readability-duplicate-include", "IgnoredFilesList", "");
  size_t checked = 0;
  for (const auto &inc : includes) {
    for (size_t p = buf.text.find('#', checked); p != std::string::npos && p < inc.offset; p = buf.text.find('#', p + 1)) {
      const size_t k = buf.text.find_first_not_of(" \t", p + 1);
      if (k != std::string::npos && (buf.text.compare(k, 6, "define") == 0 || buf.text.compare(k, 5, "undef") == 0)) {
        seen_top.clear();
      }
    }
    checked = inc.offset;
    if (inc.if_depth != 0) continue;
    bool ignored_file = false;
    for (const std::string &p : ignored_files) ignored_file |= edg_tidy_regex_found(p.c_str(), inc.header.c_str());
    if (!seen_top.insert(inc.header).second && !ignored_file) {
      Diagnostic d;
      d.file = buf.path;
      d.line = inc.line;
      d.col = 1;
      d.check = "readability-duplicate-include";
      d.message = "duplicate include";
      out.push_back(std::move(d));
    }
  }
}

void check_macro_usage(const SourceBuffer &buf,
                       const std::vector<RawDefine> &defines,
                       std::vector<Diagnostic> &out) {
  const char *check = "cppcoreguidelines-macro-usage";
  const std::string allowed = option_string(check, "AllowedRegexp", "^DEBUG_*");
  const bool caps = option_bool(check, "CheckCapsOnly", false);
  std::regex skip;
  try {
    skip = std::regex(allowed);
  } catch (const std::regex_error &) {
  }
  for (const auto &rd : defines) {
    /* A constant is a macro of literals alone. */
    if (!allowed.empty() && std::regex_search(rd.name, skip)) continue;
    if (caps) {
      if (std::any_of(rd.name.begin(), rd.name.end(), [](unsigned char c) { return std::islower(c); })) {
        out.push_back({buf.path, rd.line, rd.col, check,
                       "macro definition does not define the macro name '" + rd.name + "' using all uppercase characters",
                       {}, false});
      }
      continue;
    }
    if (rd.empty_body) continue;
    if (!rd.literal_body && (!rd.is_func_like || rd.uses_hash)) continue;
    Diagnostic d;
    d.file = buf.path;
    d.line = rd.line;
    d.col = rd.col;
    d.check = "cppcoreguidelines-macro-usage";
    if (rd.literal_body) {
      d.message = "macro '" + rd.name + "' used to declare a constant; consider using a 'constexpr' constant";
    } else if (rd.variadic) {
      d.message = "variadic macro '" + rd.name + "' used; consider using a 'constexpr' variadic template function";
    } else {
      d.message = "function-like macro '" + rd.name + "' used; consider a 'constexpr' template function";
    }
    out.push_back(std::move(d));
  }
}

/* clang-tidy takes the `#define`s between blank lines as one group, and leaves
   a group that runs straight into an #include or a conditional. */
void check_macro_to_enum(const SourceBuffer &buf,
                         const std::vector<RawDefine> &defines,
                         std::vector<Diagnostic> &out) {
  /* What each line starts: blank, comment, or the directive's name. */
  std::vector<std::string> lines(1);
  std::unordered_set<std::string> undefined;
  for (size_t pos = 0; pos <= buf.text.size();) {
    size_t end = buf.text.find('\n', pos);
    if (end == std::string::npos) end = buf.text.size();
    const std::string l = buf.text.substr(pos, end - pos);
    pos = end + 1;
    size_t i = l.find_first_not_of(" \t\r");
    if (i == std::string::npos) {
      lines.push_back("");
    } else if (pos - l.size() > 2 && buf.text[pos - l.size() - 3] == '\\') {
      lines.push_back("//"); /* a continued line */
    } else if (l.compare(i, 2, "//") == 0 || l.compare(i, 2, "/*") == 0) {
      lines.push_back("//");
    } else if (l[i] != '#') {
      lines.push_back("code");
    } else {
      i = l.find_first_not_of(" \t", i + 1);
      size_t j = i;
      while (j < l.size() && std::isalpha((unsigned char)l[j])) ++j;
      lines.push_back(i == std::string::npos ? "#" : l.substr(i, j - i));
      if (lines.back() == "undef") {
        std::istringstream rest(l.substr(j));
        std::string name;
        rest >> name;
        undefined.insert(name);
      }
    }
  }
  auto blank_between = [&](uint32_t a, uint32_t b) {
    for (uint32_t l = a + 1; l < b && l < lines.size(); ++l) {
      if (lines[l].empty() || lines[l] == "include" || lines[l].compare(0, 2, "if") == 0 || lines[l] == "endif" || lines[l] == "code" ||
          lines[l] == "define") return true;
    }
    return false;
  };
  /* A macro that is no integer constant ends the group before it. */
  std::vector<const RawDefine *> constants;
  for (const auto &rd : defines) {
    if (rd.enumerable) constants.push_back(&rd);
  }
  for (size_t i = 0; i < constants.size();) {
    size_t end = i + 1;
    while (end < constants.size() && !blank_between(constants[end - 1]->line, constants[end]->line)) ++end;
    size_t next = constants[end - 1]->line + 1;
    while (next < lines.size() && lines[next] == "//") ++next;
    const std::string after = next < lines.size() ? lines[next] : std::string();
    if (after != "include" && after != "if" && after != "ifdef" && after != "ifndef") {
      bool first = true;
      for (size_t k = i; k < end; ++k) {
        const RawDefine &rd = *constants[k];
        if (undefined.count(rd.name)) continue;
        if (first) {
          out.push_back({buf.path, rd.line, 1, "modernize-macro-to-enum", "replace macro with enum", {}, false});
          first = false;
        }
        out.push_back({buf.path, rd.line, rd.col, "modernize-macro-to-enum",
                       "macro '" + rd.name + "' defines an integral constant; prefer an enum instead", {}, false});
      }
    }
    i = end;
  }
}

/* The first token of the qualified name that ends at `i`. */
static size_t qualified_start(const std::vector<Tok> &toks, size_t i) {
  while (i >= 1 && toks[i - 1].kind == EDG_TOK_COLON_COLON) {
    if (i >= 2 && toks[i - 2].kind == EDG_TOK_IDENTIFIER && !toks[i - 2].is_id("return")) i -= 2;
    else return i - 1;
  }
  return i;
}

/* The number of arguments between the parentheses at `open`. */
static int shuffle_args(const std::vector<Tok> &toks, size_t open) {
  int depth = 0, commas = 0;
  for (size_t k = open; k < toks.size(); ++k) {
    const int kind = toks[k].kind;
    if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LBRACE || kind == EDG_TOK_LBRACKET) ++depth;
    else if (kind == EDG_TOK_RPAREN || kind == EDG_TOK_RBRACE || kind == EDG_TOK_RBRACKET) --depth;
    else if (kind == EDG_TOK_COMMA && depth == 1) ++commas;
    if (depth == 0) break;
  }
  return commas + 1;
}

/* The number of elements of the braced list around `i`. */
static size_t list_elements(const std::vector<Tok> &toks, size_t i) {
  size_t open = i;
  for (int depth = 0; open > 0; --open) {
    const int k = toks[open - 1].kind;
    if (k == EDG_TOK_RBRACE) ++depth;
    else if (k == EDG_TOK_LBRACE && depth-- == 0) break;
  }
  size_t elements = 1;
  for (int depth = 0; open < toks.size(); ++open) {
    const int k = toks[open].kind;
    if (k == EDG_TOK_LBRACE || k == EDG_TOK_LPAREN) ++depth;
    else if ((k == EDG_TOK_RBRACE || k == EDG_TOK_RPAREN) && depth-- == 0) break;
    else if (k == EDG_TOK_COMMA && depth == 0) ++elements;
  }
  return elements;
}

/* Whether the last declaration of `name` before `at` is associative. */
static bool nearest_is_assoc(const std::unordered_map<std::string, std::vector<std::pair<size_t, bool>>> &decls,
                             const std::string &name, size_t at) {
  const auto it = decls.find(name);
  if (it == decls.end()) return false;
  bool assoc = it->second.front().second; /* a member declared below its use */
  for (const auto &d : it->second) {
    if (d.first < at) assoc = d.second;
  }
  return assoc;
}

static size_t statement_start(const std::vector<Tok> &toks, size_t i) {
  while (i > 0 && toks[i - 1].kind != EDG_TOK_SEMI && toks[i - 1].kind != EDG_TOK_LBRACE &&
         toks[i - 1].kind != EDG_TOK_RBRACE) {
    --i;
  }
  return i;
}

/* The name declared between `from` and `to`: what precedes the first `(`. */
/* Whether the `}` at `close` ends the body of a function or a lambda: only
   there is a last `return;` redundant. */
static bool ends_function_body(const std::vector<Tok> &toks, size_t close) {
  size_t open = close;
  for (int depth = 0; open-- > 0;) {
    if (toks[open].kind == EDG_TOK_RBRACE) ++depth;
    else if (toks[open].kind == EDG_TOK_LBRACE && depth-- == 0) break;
  }
  if (open == static_cast<size_t>(-1)) return false;
  size_t p = open;
  while (p > 0 && (toks[p - 1].is_id("const") || toks[p - 1].is_id("noexcept") || toks[p - 1].is_id("override") ||
                   toks[p - 1].is_id("final") || toks[p - 1].is_id("mutable") || toks[p - 1].is_id("volatile"))) {
    --p;
  }
  if (p > 2 && toks[p - 1].is_id("void") && toks[p - 2].kind == EDG_TOK_ARROW) p -= 2;
  if (p > 0 && toks[p - 1].kind == EDG_TOK_RBRACKET) return true; /* `[] {` */
  if (p == 0 || toks[p - 1].kind != EDG_TOK_RPAREN) return false;
  --p;
  for (int depth = 0; p-- > 0;) {
    if (toks[p].kind == EDG_TOK_RPAREN) ++depth;
    else if (toks[p].kind == EDG_TOK_LPAREN && depth-- == 0) break;
  }
  if (p == static_cast<size_t>(-1) || p == 0) return false;
  const Tok &before = toks[p - 1];
  return !(before.is_id("if") || before.is_id("for") || before.is_id("while") || before.is_id("switch") ||
           before.is_id("catch") || before.is_id("constexpr"));
}

static std::string declared_name(const std::vector<Tok> &toks, size_t from, size_t to) {
  for (size_t k = from + 1; k < to; ++k) {
    if (toks[k].kind == EDG_TOK_LPAREN) return toks[k - 1].text;
  }
  return "";
}

void check_extra_token_rules(const SourceBuffer &buf,
                             const std::vector<Tok> &toks,
                             bool is_cpp,
                             const CheckFilter &filter,
                             std::vector<Diagnostic> &out) {
  const bool do_using = is_cpp && filter.is_enabled("modernize-use-using");
  const bool do_bool_lit = is_cpp && filter.is_enabled("modernize-use-bool-literals");
  const bool do_simp_bool = filter.is_enabled("readability-simplify-boolean-expr");
  const bool do_red_cf = filter.is_enabled("readability-redundant-control-flow");
  const bool do_red_acc = is_cpp && filter.is_enabled("readability-redundant-access-specifiers");
  const bool do_upper_lit = filter.is_enabled("readability-uppercase-literal-suffix");
  const bool do_mislead = filter.is_enabled("readability-misleading-indentation");
  const bool do_empty_catch = is_cpp && filter.is_enabled("bugprone-empty-catch");
  const std::vector<std::string> catch_keywords =
      option_list("bugprone-empty-catch", "IgnoreCatchWithKeywords", "@TODO;@FIXME");
  const std::vector<std::string> catch_types =
      option_list("bugprone-empty-catch", "AllowEmptyCatchForExceptions", "");
  const bool do_assign_if = by_token(filter, "bugprone-assignment-in-if-condition");
  const bool do_miss_comma = filter.is_enabled("bugprone-suspicious-missing-comma");
  const size_t comma_size = static_cast<size_t>(option_int("bugprone-suspicious-missing-comma", "SizeThreshold", 5));
  const size_t comma_tokens =
      static_cast<size_t>(option_int("bugprone-suspicious-missing-comma", "MaxConcatenatedTokens", 5));
  const double comma_ratio =
      std::atof(option_string("bugprone-suspicious-missing-comma", "RatioThreshold", "0.2").c_str());
  const bool do_using_ns = is_cpp && filter.is_enabled("google-build-using-namespace");
  const bool do_goto = filter.is_enabled("cppcoreguidelines-avoid-goto");

  const size_t n = toks.size();
  int brace_depth = 0;
  std::vector<std::string> last_access_at_depth(32);


  size_t c_linkage_end = 0; /* the last token under `extern "C"` */
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (t.kind == EDG_TOK_LBRACE) {
      ++brace_depth;
      if (static_cast<size_t>(brace_depth) >= last_access_at_depth.size()) {
        last_access_at_depth.resize(static_cast<size_t>(brace_depth) + 8);
      }
      last_access_at_depth[static_cast<size_t>(brace_depth)].clear();
    } else if (t.kind == EDG_TOK_RBRACE) {
      if (brace_depth > 0) --brace_depth;
    }

    /* 1. cppcoreguidelines-avoid-goto */
    if (do_goto && t.is_id("goto")) {
      Diagnostic d{buf.path, t.line, t.col, "cppcoreguidelines-avoid-goto",
                   "avoid using 'goto' for flow control", {}, false};
      out.push_back(std::move(d));
    }

    /* 2. google-build-using-namespace */
    if (do_using_ns && t.is_id("using") && i + 1 < n && toks[i + 1].is_id("namespace")) {
      Diagnostic d{buf.path, t.line, t.col, "google-build-using-namespace",
                   "do not use namespace using-directives; use using-declarations instead",
                   {}, false};
      out.push_back(std::move(d));
    }

    /* 3. modernize-use-using */
    /* IgnoreExternC: a `typedef` that C must read too stays. */
    if (do_using && t.is_id("extern") && i + 2 < n && toks[i + 1].text == "\"C\"" &&
        option_bool("modernize-use-using", "IgnoreExternC", true)) {
      size_t end = toks[i + 2].kind == EDG_TOK_LBRACE ? find_matching(toks, i + 2) : i + 2;
      while (end < n && toks[i + 2].kind != EDG_TOK_LBRACE && toks[end].kind != EDG_TOK_SEMI) ++end;
      c_linkage_end = end == std::string::npos ? n : end;
    }
    if (do_using && t.is_id("typedef") && (c_linkage_end == 0 || i > c_linkage_end)) {
      Diagnostic d{buf.path, t.line, t.col, "modernize-use-using",
                   "use 'using' instead of 'typedef'", {}, false};
      out.push_back(std::move(d));
    }

    /* 4. modernize-use-bool-literals: `bool x = 0;` / `bool x = 1;` */
    if (do_bool_lit && t.is_id("bool") && i + 3 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 2].kind == EDG_TOK_ASSIGN &&
        toks[i + 3].kind == EDG_TOK_NUMBER &&
        (toks[i + 3].text == "0" || toks[i + 3].text == "1") &&
        (i + 4 >= n || toks[i + 4].kind == EDG_TOK_SEMI || toks[i + 4].kind == EDG_TOK_COMMA)) {
      Diagnostic d{buf.path, toks[i + 3].line, toks[i + 3].col,
                   "modernize-use-bool-literals",
                   "converting integer literal to bool, use bool literal instead",
                   {}, false};
      out.push_back(std::move(d));
    }

    /* 7. readability-simplify-boolean-expr: `== true`, `== false`, `!= true`, `!= false`, `!true`, `!false` */
    if (do_simp_bool) {
      if (t.kind == EDG_TOK_EXCLAIM && i + 1 < n &&
                 (toks[i + 1].is_id("true") || toks[i + 1].is_id("false"))) {
        Diagnostic d{buf.path, t.line, t.col, "readability-simplify-boolean-expr",
                     "redundant boolean literal in logical negation", {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 8. readability-redundant-control-flow: `return;` right before `}` of a void function */
    if (do_red_cf && t.is_id("return") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_SEMI && toks[i + 2].kind == EDG_TOK_RBRACE &&
        ends_function_body(toks, i + 2)) {
      Diagnostic d{buf.path, t.line, t.col, "readability-redundant-control-flow",
                   "redundant return statement at the end of a function with a void return type",
                   {}, false};
      out.push_back(std::move(d));
    }

    /* 9. readability-redundant-access-specifiers */
    if (do_red_acc &&
        (t.is_id("public") || t.is_id("private") || t.is_id("protected")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_COLON && brace_depth > 0) {
      auto &prev = last_access_at_depth[static_cast<size_t>(brace_depth)];
      if (prev == t.text) {
        Diagnostic d{buf.path, t.line, t.col, "readability-redundant-access-specifiers",
                     "redundant access specifier has the same accessibility as the previous access specifier",
                     {}, false};
        out.push_back(std::move(d));
      }
      prev = t.text;
    }

    /* 10. readability-uppercase-literal-suffix */
    if (do_upper_lit && t.kind == EDG_TOK_NUMBER && t.text.size() >= 2) {
      const std::string &s = t.text;
      bool is_hex = (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'));
      size_t suf = s.size();
      while (suf > 0) {
        char c = s[suf - 1];
        bool ok = (c == 'u' || c == 'U' || c == 'l' || c == 'L' ||
                   (!is_hex && (c == 'f' || c == 'F')));
        if (!ok) break;
        --suf;
      }
      if (suf < s.size() && suf > 0) {
        std::string orig_suf = s.substr(suf);
        std::string upper_suf = orig_suf;
        bool has_lower = false;
        for (char &c : upper_suf) {
          if (c >= 'a' && c <= 'z') {
            has_lower = true;
            c = static_cast<char>(c - 'a' + 'A');
          }
        }
        const std::vector<std::string> wanted =
            option_list("readability-uppercase-literal-suffix", "NewSuffixes", "");
        if (!wanted.empty()) { /* only these spellings, in this case */
          has_lower = false;
          for (const std::string &w : wanted) {
            std::string up = w;
            for (char &c : up) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            if (up == upper_suf) {
              has_lower = w != orig_suf;
              upper_suf = w;
              break;
            }
          }
        }
        if (has_lower) {
          Diagnostic d{buf.path, t.line, t.col, "readability-uppercase-literal-suffix",
                       std::string(t.text.find_first_of(".pP") != std::string::npos ||
                               (!is_hex && t.text.find_first_of("eEfF") != std::string::npos)
                           ? "floating point" : "integer") +
                           " literal has suffix '" + orig_suf + "', which is not uppercase",
                       {{t.offset + suf, orig_suf.size(), upper_suf}}, false};
          std::string up = orig_suf;
          for (char &c : up) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
          if (up != "L" && up != "LL" && up != "LU" && up != "LLU") d.not_alias = "cert-dcl16-c";
          out.push_back(std::move(d));
        }
      }
    }

    /* 11. readability-misleading-indentation */
    if (do_mislead && (t.is_id("if") || t.is_id("for") || t.is_id("while")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 1 < n &&
          toks[rp + 1].kind != EDG_TOK_LBRACE && toks[rp + 1].kind != EDG_TOK_SEMI) {
        size_t s1_start = rp + 1;
        size_t s1_end = s1_start;
        while (s1_end < n && toks[s1_end].kind != EDG_TOK_SEMI &&
               toks[s1_end].kind != EDG_TOK_LBRACE && toks[s1_end].kind != EDG_TOK_RBRACE) {
          ++s1_end;
        }
        if (s1_end < n && toks[s1_end].kind == EDG_TOK_SEMI && s1_end + 1 < n) {
          const Tok &s1 = toks[s1_start];
          const Tok &s2 = toks[s1_end + 1];
          if (s1.line > t.line && s2.line > s1.line &&
              s1.col > t.col && s2.col == s1.col &&
              !s2.is_id("else") && s2.kind != EDG_TOK_RBRACE) {
            Diagnostic d{buf.path, s2.line, s2.col, "readability-misleading-indentation",
                         "different indentation for '" + t.text + "' and corresponding statement",
                         {}, false};
            out.push_back(std::move(d));
          }
        }
      }
    }

    /* 13. bugprone-empty-catch: `catch (...) {}` */
    if (do_empty_catch && t.is_id("catch") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      bool excused = false;
      if (rp != std::string::npos && rp + 2 < n &&
          toks[rp + 1].kind == EDG_TOK_LBRACE && toks[rp + 2].kind == EDG_TOK_RBRACE) {
        const size_t from = toks[rp + 1].offset, to = toks[rp + 2].offset;
        const std::string body = buf.text.substr(from, to - from);
        for (const std::string &word : catch_keywords) excused |= body.find(word) != std::string::npos;
        /* The type the handler names, without its declarator. */
        std::string type;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].is_id("const") || toks[k].kind == EDG_TOK_AMP || toks[k].kind == EDG_TOK_STAR) continue;
          if (!type.empty() && toks[k].kind == EDG_TOK_IDENTIFIER && toks[k - 1].kind != EDG_TOK_COLON_COLON) break;
          type += toks[k].text;
        }
        /* Only a named type is matched, not a built-in one. */
        for (const std::string &p : catch_types) {
          excused |= !builtin_type_word(type) && edg_tidy_regex_found(p.c_str(), type.c_str());
        }
      }
      if (!excused && rp != std::string::npos && rp + 2 < n &&
          toks[rp + 1].kind == EDG_TOK_LBRACE && toks[rp + 2].kind == EDG_TOK_RBRACE) {
        Diagnostic d{buf.path, t.line, t.col, "bugprone-empty-catch",
                     "empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether",
                     {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 14. bugprone-assignment-in-if-condition: `if (a = b)` without extra parens */
    if (do_assign_if && t.is_id("if") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        int inner_p = 0;
        bool has_semi = false;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_SEMI) has_semi = true;
        }
        if (!has_semi) {
          for (size_t k = i + 2; k < rp; ++k) {
            if (toks[k].kind == EDG_TOK_LPAREN) ++inner_p;
            else if (toks[k].kind == EDG_TOK_RPAREN && inner_p > 0) --inner_p;
            else if (inner_p == 0 && toks[k].kind == EDG_TOK_ASSIGN) {
              /* Exclude C++17 `if (int x = f())` declarations */
              bool is_decl = (i + 2 < k && is_builtin_type_kw(toks[i + 2])) ||
                             (i + 2 < k && (toks[i + 2].is_id("auto") || toks[i + 2].is_id("const")));
              /* `T x =`, `T *x =`: two words and the `=`. */
              is_decl |= k >= i + 4 && toks[k - 1].kind == EDG_TOK_IDENTIFIER &&
                         toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
                         (toks[k - 2].kind == EDG_TOK_IDENTIFIER || toks[k - 2].kind == EDG_TOK_STAR ||
                          toks[k - 2].kind == EDG_TOK_GT || toks[k - 2].text == "&");
              if (!is_decl) {
                Diagnostic d{buf.path, toks[k].line, toks[k].col,
                             "bugprone-assignment-in-if-condition",
                             "an assignment within an 'if' condition is bug-prone", {}, false};
                out.push_back(std::move(d));
              }
              break;
            }
          }
        }
      }
    }

    /* 15. bugprone-suspicious-missing-comma: in a long list of strings, the few
       elements that are several literals. */
    if (do_miss_comma && t.kind == EDG_TOK_LBRACE) {
      const size_t close = find_matching(toks, i);
      std::vector<std::pair<size_t, size_t>> parts; /* first token, token count */
      bool strings = close != std::string::npos;
      for (size_t k = i + 1; strings && k < close;) {
        const size_t from = k;
        while (k < close && toks[k].kind == EDG_TOK_STRING) ++k;
        strings = k > from && (k == close || toks[k].kind == EDG_TOK_COMMA);
        parts.push_back({from, k - from});
        ++k;
      }
      size_t joined = 0;
      for (const auto &p : parts) joined += p.second > 1;
      if (strings && parts.size() >= comma_size && joined != 0 && joined != parts.size() &&
          static_cast<double>(joined) / parts.size() <= comma_ratio) {
        for (const auto &p : parts) {
          if (p.second <= 1 || p.second >= comma_tokens) continue;
          out.push_back({buf.path, toks[p.first].line, toks[p.first].col, "bugprone-suspicious-missing-comma",
                         "suspicious string literal, probably missing a comma", {}, false});
        }
      }
    }

  }
}

}  // namespace

bool is_header_path(const std::string &path) {
  auto ew = [&](const char *suf) {
    size_t sl = std::strlen(suf);
    return path.size() >= sl && path.compare(path.size() - sl, sl, suf) == 0;
  };
  return ew(".h") || ew(".hpp") || ew(".hh") || ew(".hxx") || ew(".h++");
}

namespace {

void check_wave2_token_rules(const SourceBuffer &buf,
                             const std::vector<Tok> &toks,
                             bool is_cpp,
                             const CheckFilter &filter,
                             std::vector<Diagnostic> &out) {
  const bool do_assert_se = filter.is_enabled("bugprone-assert-side-effect");
  const bool do_memset = filter.is_enabled("bugprone-suspicious-memset-usage");
  const bool do_sizeof = filter.is_enabled("bugprone-sizeof-expression");
  const bool do_arr39 = filter.is_enabled("cert-arr39-c");
  const bool do_dangling = is_cpp && by_token(filter, "bugprone-dangling-handle");
  const bool do_str_ctor = is_cpp && by_token(filter, "bugprone-string-constructor");
  const bool do_inc_cond = by_token(filter, "bugprone-inc-dec-in-conditions");
  const bool do_use_auto = is_cpp && filter.is_enabled("modernize-use-auto");
  const std::vector<Scope> auto_scopes = do_use_auto ? token_scopes(toks) : std::vector<Scope>();
  const long long auto_min = option_int("modernize-use-auto", "MinTypeNameLength", 5);
  const bool do_const_param_decl = filter.is_enabled("readability-avoid-const-params-in-decls");
  const bool do_isolate = filter.is_enabled("readability-isolate-declaration");
  /* Only the declaration statements of functions, not members or globals. */
  const std::vector<Scope> decl_scopes = do_isolate ? token_scopes(toks) : std::vector<Scope>();
  const bool do_red_inline = is_cpp && filter.is_enabled("readability-redundant-inline-specifier");
  const bool do_hdr_def = is_header_path(buf.path) && filter.is_enabled("misc-definitions-in-headers");
  const bool do_hdr_global = is_cpp && is_header_path(buf.path) && filter.is_enabled("google-global-names-in-headers");
  const bool do_str_concat = is_cpp && by_token(filter, "performance-inefficient-string-concatenation");
  const bool strict_concat = do_str_concat && option_bool("performance-inefficient-string-concatenation", "StrictMode", false);
  const bool do_const_cast = is_cpp && filter.is_enabled("cppcoreguidelines-pro-type-const-cast");
  const bool const_cast_strict = option_bool("cppcoreguidelines-pro-type-const-cast", "StrictMode", false);
  const std::vector<std::string> assert_macros =
      option_list("bugprone-assert-side-effect", "AssertMacros", "assert,NSAssert,NSCAssert");
  const std::vector<std::string> assert_ignored =
      option_list("bugprone-assert-side-effect", "IgnoredFunctions", "__builtin_expect");
  const bool assert_calls = option_bool("bugprone-assert-side-effect", "CheckFunctionCalls", false);
  /* `#define mine(x) assert(x)`: a use is reported as the assert it expands to. */
  std::unordered_map<std::string, std::string> assert_wrappers;
  if (do_assert_se) {
    const std::string &text = buf.text;
    for (size_t at = 0; (at = text.find("define ", at)) != std::string::npos; ++at) {
      const size_t open = text.find_first_of("(\n", at + 7);
      const size_t close = open == std::string::npos ? open : text.find(')', open);
      if (close == std::string::npos || text[open] != '(') continue;
      const std::string name = text.substr(at + 7, open - at - 7);
      const size_t from = text.find_first_not_of(" \t\\\n", close + 1);
      const size_t to = from == std::string::npos ? from : text.find_first_of("( \t\n", from);
      if (to != std::string::npos && name.find(' ') == std::string::npos &&
          names_any(assert_macros, text.substr(from, to - from))) {
        assert_wrappers[name] = text.substr(from, to - from);
      }
    }
  }
  std::unordered_set<std::string> const_members;
  if (do_assert_se && assert_calls) {
    /* `name(...) const` */
    for (size_t i = 0; i + 2 < toks.size(); ++i) {
      if (toks[i].kind != EDG_TOK_IDENTIFIER || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
      int depth = 0;
      size_t j = i + 1;
      for (; j < toks.size() && toks[j].kind != EDG_TOK_SEMI && toks[j].kind != EDG_TOK_LBRACE; ++j) {
        if (toks[j].kind == EDG_TOK_LPAREN) ++depth;
        else if (toks[j].kind == EDG_TOK_RPAREN && --depth == 0) break;
      }
      if (j + 1 < toks.size() && depth == 0 && toks[j + 1].is_id("const")) const_members.insert(toks[i].text);
    }
  }
  const bool do_reinterp = is_cpp && filter.is_enabled("cppcoreguidelines-pro-type-reinterpret-cast");
  const bool do_no_malloc = is_cpp && filter.is_enabled("cppcoreguidelines-no-malloc");
  std::vector<std::string> allocations, reallocations, deallocations;
  if (do_no_malloc) {
    allocations = option_list("cppcoreguidelines-no-malloc", "Allocations", "::malloc;::calloc");
    reallocations = option_list("cppcoreguidelines-no-malloc", "Reallocations", "::realloc");
    deallocations = option_list("cppcoreguidelines-no-malloc", "Deallocations", "::free");
  }

  const size_t n = toks.size();
  int brace_depth = 0;
  int loop_depth = 0;
  int class_depth = 0;
  std::vector<int> brace_kind_stack; /* 0=other, 1=loop, 2=class/struct */

  auto is_scalar_type_kw = [](const Tok &t) {
    return t.is_id("int") || t.is_id("char") || t.is_id("short") || t.is_id("long") ||
           t.is_id("float") || t.is_id("double") || t.is_id("bool") ||
           t.is_id("unsigned") || t.is_id("signed") || t.is_id("size_t") ||
           t.is_id("uint32_t") || t.is_id("int32_t") || t.is_id("uint64_t") || t.is_id("int64_t");
  };

  /* Names declared as one of the standard strings: `string a, &b`. */
  std::unordered_set<std::string> strings;
  for (size_t i = 0; do_str_concat && i + 1 < n; ++i) {
    if (!(toks[i].is_id("string") || toks[i].is_id("wstring") || toks[i].is_id("u16string") ||
          toks[i].is_id("u32string") || toks[i].is_id("u8string"))) {
      continue;
    }
    for (size_t j = i + 1; j < n; ++j) {
      while (j < n && (toks[j].kind == EDG_TOK_AMP || toks[j].kind == EDG_TOK_STAR || toks[j].is_id("const"))) ++j;
      if (j >= n || toks[j].kind != EDG_TOK_IDENTIFIER) break;
      strings.insert(toks[j].text);
      while (j + 1 < n && toks[j + 1].kind != EDG_TOK_COMMA && toks[j + 1].kind != EDG_TOK_SEMI &&
             toks[j + 1].kind != EDG_TOK_RPAREN && toks[j + 1].kind != EDG_TOK_LPAREN &&
             toks[j + 1].kind != EDG_TOK_LBRACE) {
        ++j;
      }
      /* Another declarator only when no new type follows the comma. */
      if (j + 3 >= n || toks[j + 1].kind != EDG_TOK_COMMA || toks[j + 3].kind == EDG_TOK_IDENTIFIER) break;
      ++j;
    }
  }
  int pending_brace_kind = 0;
  int paren_depth_w2 = 0;
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (t.kind == EDG_TOK_LPAREN) ++paren_depth_w2;
    else if (t.kind == EDG_TOK_RPAREN && paren_depth_w2 > 0) --paren_depth_w2;

    if (paren_depth_w2 == 0) {
      if ((t.is_id("for") || t.is_id("while") || t.is_id("do")) && i + 1 < n) {
        pending_brace_kind = 1;
      } else if ((t.is_id("class") || t.is_id("struct")) && i + 1 < n &&
                 toks[i + 1].kind == EDG_TOK_IDENTIFIER) {
        pending_brace_kind = 2;
      } else if (t.kind == EDG_TOK_SEMI) {
        pending_brace_kind = 0;
      }
    }

    if (t.kind == EDG_TOK_LBRACE) {
      ++brace_depth;
      brace_kind_stack.push_back(pending_brace_kind);
      if (pending_brace_kind == 1) ++loop_depth;
      if (pending_brace_kind == 2) ++class_depth;
      pending_brace_kind = 0;
    } else if (t.kind == EDG_TOK_RBRACE) {
      if (brace_depth > 0) --brace_depth;
      if (!brace_kind_stack.empty()) {
        int bk = brace_kind_stack.back();
        brace_kind_stack.pop_back();
        if (bk == 1 && loop_depth > 0) --loop_depth;
        if (bk == 2 && class_depth > 0) --class_depth;
      }
    }

    /* 1. cppcoreguidelines-pro-type-const-cast */
    /* Without StrictMode, only a cast away from const: one whose target says
       `const` adds it. */
    bool adds_const = false;
    if (do_const_cast && !const_cast_strict && t.is_id("const_cast")) {
      for (size_t k = i + 1; k < n && toks[k].kind != EDG_TOK_LPAREN; ++k) adds_const |= toks[k].is_id("const");
    }
    if (do_const_cast && t.is_id("const_cast") && !adds_const) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-pro-type-const-cast",
                     const_cast_strict ? "do not use const_cast" : "do not use const_cast to remove const qualifier",
                     {}, false});
    }

    /* 2. cppcoreguidelines-pro-type-reinterpret-cast */
    if (do_reinterp && t.is_id("reinterpret_cast")) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-pro-type-reinterpret-cast",
                     "do not use reinterpret_cast", {}, false});
    }

    /* 4. cppcoreguidelines-no-malloc: a call, not a declaration. */
    if (do_no_malloc && t.kind == EDG_TOK_IDENTIFIER && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t start = i;
      std::string qualified = t.text;
      while (start >= 2 && toks[start - 1].kind == EDG_TOK_COLON_COLON &&
             toks[start - 2].kind == EDG_TOK_IDENTIFIER) {
        start -= 2;
        qualified = toks[start].text + "::" + qualified;
      }
      if (start >= 1 && toks[start - 1].kind == EDG_TOK_COLON_COLON) --start;
      /* `std::free` is a using-declaration of `::free`. */
      if (qualified.compare(0, 5, "std::") == 0) qualified.erase(0, 5);
      const int before = start > 0 ? toks[start - 1].kind : static_cast<int>(EDG_TOK_SEMI);
      if (before != EDG_TOK_DOT && before != EDG_TOK_ARROW && before != EDG_TOK_STAR && before != EDG_TOK_AMP &&
          (before != EDG_TOK_IDENTIFIER || toks[start - 1].is_id("return"))) {
        const char *advice = names_any(allocations, qualified) ? "consider a container or a smart pointer"
                             : names_any(reallocations, qualified) ? "consider std::vector or std::string"
                             : names_any(deallocations, qualified) ? "use RAII" : nullptr;
        if (advice != nullptr) {
          out.push_back({buf.path, toks[start].line, toks[start].col, "cppcoreguidelines-no-malloc",
                         std::string("do not manage memory manually; ") + advice, {}, false});
        }
      }
    }

    /* 5. bugprone-assert-side-effect: an assert whose condition writes, or
       calls what may with CheckFunctionCalls. */
    if (do_assert_se && t.kind == EDG_TOK_IDENTIFIER && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (names_any(assert_macros, t.text) || assert_wrappers.count(t.text)) && !(i > 0 && toks[i - 1].is_id("define"))) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        for (size_t k = i + 2; k < rp; ++k) {
          bool effect = toks[k].kind == EDG_TOK_PLUS_PLUS || toks[k].kind == EDG_TOK_MINUS_MINUS ||
                        toks[k].kind == EDG_TOK_ASSIGN || toks[k].kind == EDG_TOK_ASSIGN_OP ||
                        toks[k].is_id("new") || toks[k].is_id("delete") || toks[k].is_id("throw");
          if (!effect && assert_calls && toks[k].kind == EDG_TOK_IDENTIFIER && k + 1 < rp &&
              toks[k + 1].kind == EDG_TOK_LPAREN && !toks[k].is_id("sizeof") &&
              !names_any(assert_ignored, toks[k].text)) {
            /* A member function declared `const` changes nothing. */
            const bool member = toks[k - 1].kind == EDG_TOK_DOT || toks[k - 1].kind == EDG_TOK_ARROW;
            effect = !member || !const_members.count(toks[k].text);
          }
          if (effect) {
            out.push_back({buf.path, t.line, t.col, "bugprone-assert-side-effect",
                           "side effect in " + (assert_wrappers.count(t.text) ? assert_wrappers[t.text] : t.text) +
                               "() condition discarded in release builds", {}, false});
            break;
          }
        }
      }
    }

    /* 6. bugprone-suspicious-memset-usage: `memset(dst, val, 0)` (3rd arg is literal 0) */
    if (do_memset && t.is_id("memset") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        int pd = 0;
        std::vector<size_t> commas;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_LPAREN) ++pd;
          else if (toks[k].kind == EDG_TOK_RPAREN && pd > 0) --pd;
          else if (pd == 0 && toks[k].kind == EDG_TOK_COMMA) commas.push_back(k);
        }
        const bool zero_fill = commas.size() == 2 && commas[0] + 2 == commas[1] && toks[commas[0] + 1].text == "0";
        if (commas.size() == 2 && commas[1] + 2 == rp && !zero_fill &&
            toks[commas[1] + 1].kind == EDG_TOK_NUMBER && toks[commas[1] + 1].text == "0") {
          out.push_back({buf.path, t.line, t.col, "bugprone-suspicious-memset-usage",
                         "memset of size zero, potentially swapped arguments", {}, false});
        }
        if (commas.size() == 2 && commas[0] + 2 == commas[1] && toks[commas[0] + 1].kind == EDG_TOK_NUMBER &&
            strtoull(toks[commas[0] + 1].text.c_str(), nullptr, 0) > 255) {
          const Tok &fill = toks[commas[0] + 1];
          out.push_back({buf.path, fill.line, fill.col, "bugprone-suspicious-memset-usage",
                         "memset fill value is out of unsigned character range, gets truncated", {}, false});
        }
      }
    }

    /* 7. `sizeof(sizeof(...))`: the inner one leaves nothing in the IL. */
    if ((do_sizeof || do_arr39) && t.is_id("sizeof") && i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].is_id("sizeof")) {
      const char *const message = "suspicious usage of 'sizeof(sizeof(...))'";
      if (do_sizeof) out.push_back({buf.path, t.line, t.col, "bugprone-sizeof-expression", message, {}, false});
      if (do_arr39) out.push_back({buf.path, t.line, t.col, "cert-arr39-c", message, {}, false});
    }

    /* 8. bugprone-dangling-handle: `string_view sv = std::string(...)` */
    if (do_dangling && t.is_id("string_view") && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER && toks[i + 2].kind == EDG_TOK_ASSIGN) {
      size_t j = i + 3;
      if (j + 2 < n && toks[j].is_id("std") && toks[j + 1].kind == EDG_TOK_COLON_COLON) j += 2;
      if (j + 1 < n && toks[j].is_id("string") && toks[j + 1].kind == EDG_TOK_LPAREN) {
        out.push_back({buf.path, toks[i + 1].line, toks[i + 1].col, "bugprone-dangling-handle",
                       "std::string_view outlives temporary std::string", {}, false});
      }
    }

    /* 9. bugprone-string-constructor: `std::string(str, 0)` / `std::string s('c', n)` */
    if (do_str_ctor && t.is_id("string") && i + 1 < n) {
      size_t lp = i + 1;
      if (toks[lp].kind == EDG_TOK_IDENTIFIER && lp + 1 < n) ++lp;
      if (toks[lp].kind == EDG_TOK_LPAREN) {
        size_t rp = find_matching(toks, lp);
        if (rp != std::string::npos) {
          int pd = 0;
          size_t comma = std::string::npos;
          int ccount = 0;
          for (size_t k = lp + 1; k < rp; ++k) {
            if (toks[k].kind == EDG_TOK_LPAREN) ++pd;
            else if (toks[k].kind == EDG_TOK_RPAREN && pd > 0) --pd;
            else if (pd == 0 && toks[k].kind == EDG_TOK_COMMA) {
              comma = k;
              ++ccount;
            }
          }
          if (ccount == 1 && comma != std::string::npos) {
            if (toks[lp + 1].kind == EDG_TOK_CHAR && comma == lp + 2) {
              out.push_back({buf.path, t.line, t.col, "bugprone-string-constructor",
                             "string constructor parameters are probably swapped; expected (count, char)",
                             {}, false});
            } else if (comma + 2 == rp && toks[comma + 1].kind == EDG_TOK_NUMBER &&
                       toks[comma + 1].text == "0") {
              out.push_back({buf.path, t.line, t.col, "bugprone-string-constructor",
                             "constructor creating an empty string with zero length", {}, false});
            }
          }
        }
      }
    }

    /* 10. bugprone-inc-dec-in-conditions: `if (... x++ ... x ...)` */
    if (do_inc_cond && (t.is_id("if") || t.is_id("while")) && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        std::unordered_set<std::string> inc_vars;
        std::unordered_map<std::string, int> var_refs;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_IDENTIFIER) var_refs[toks[k].text]++;
          if ((toks[k].kind == EDG_TOK_PLUS_PLUS || toks[k].kind == EDG_TOK_MINUS_MINUS)) {
            if (k > i + 2 && toks[k - 1].kind == EDG_TOK_IDENTIFIER) inc_vars.insert(toks[k - 1].text);
            else if (k + 1 < rp && toks[k + 1].kind == EDG_TOK_IDENTIFIER) inc_vars.insert(toks[k + 1].text);
          }
        }
        for (const auto &v : inc_vars) {
          if (var_refs[v] >= 2) {
            out.push_back({buf.path, t.line, t.col, "bugprone-inc-dec-in-conditions",
                           "modification of '" + v + "' in condition is also read in the same condition",
                           {}, false});
            break;
          }
        }
      }
    }

    /* 14. modernize-use-auto, in declaration statements. */
    if (do_use_auto && t.kind == EDG_TOK_IDENTIFIER && auto_scopes[i].code) use_auto(buf, toks, i, auto_min, out);

    /* 23. readability-avoid-const-params-in-decls: `void f(const int x);` */
    if (do_const_param_decl && t.kind == EDG_TOK_LPAREN && i > 0 &&
        toks[i - 1].kind == EDG_TOK_IDENTIFIER && brace_depth == 0) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_SEMI) {
        for (size_t k = i + 1; k + 1 < rp; ++k) {
          if (toks[k].is_id("const") && is_scalar_type_kw(toks[k + 1]) &&
              (toks[k - 1].kind == EDG_TOK_LPAREN || toks[k - 1].kind == EDG_TOK_COMMA) &&
              (k + 2 == rp || toks[k + 2].kind == EDG_TOK_COMMA)) {
            size_t number = 1;
            for (size_t j = i + 1; j < k; ++j) number += toks[j].kind == EDG_TOK_COMMA;
            out.push_back({buf.path, toks[k].line, toks[k].col, "readability-avoid-const-params-in-decls",
                           "parameter " + std::to_string(number) + " is const-qualified in the function declaration; const-qualification of parameters only has an effect in function definitions",
                           {}, false});
          } else if (toks[k].is_id("const") && is_scalar_type_kw(toks[k + 1]) &&
              toks[k + 2].kind == EDG_TOK_IDENTIFIER &&
              (k + 3 == rp || toks[k + 3].kind == EDG_TOK_COMMA)) {
            out.push_back({buf.path, toks[k].line, toks[k].col,
                           "readability-avoid-const-params-in-decls",
                           "parameter '" + toks[k + 2].text + "' is const-qualified in the function declaration; const-qualification of parameters only has an effect in function definitions",
                           {}, false});
          }
        }
      }
    }

    /* 24. readability-isolate-declaration: `int a = 1, b = 2;` */
    if (do_isolate && is_scalar_type_kw(t) &&
        (i == 0 || toks[i - 1].kind == EDG_TOK_SEMI || toks[i - 1].kind == EDG_TOK_LBRACE ||
         toks[i - 1].kind == EDG_TOK_RBRACE) &&
        decl_scopes[i].code) {
      int pd = 0;
      size_t k = i + 1;
      bool saw_comma = false;
      while (k < n && toks[k].kind != EDG_TOK_SEMI && toks[k].kind != EDG_TOK_LBRACE &&
             toks[k].kind != EDG_TOK_RBRACE) {
        if (toks[k].kind == EDG_TOK_LPAREN || toks[k].kind == EDG_TOK_LBRACKET) ++pd;
        else if ((toks[k].kind == EDG_TOK_RPAREN || toks[k].kind == EDG_TOK_RBRACKET) && pd > 0) --pd;
        else if (pd == 0 && toks[k].kind == EDG_TOK_COMMA) {
          saw_comma = true;
        }
        ++k;
      }
      if (saw_comma && k < n && toks[k].kind == EDG_TOK_SEMI) {
        out.push_back({buf.path, t.line, t.col, "readability-isolate-declaration",
                       "multiple declarations in a single statement reduces readability",
                       {}, false});
      }
    }

    /* 25. readability-redundant-inline-specifier: `inline` on in-class member definition */
    if (do_red_inline && class_depth > 0 && t.is_id("inline")) {
      size_t k = i + 1;
      bool saw_paren = false;
      while (k < n && toks[k].kind != EDG_TOK_SEMI && toks[k].kind != EDG_TOK_LBRACE &&
             toks[k].kind != EDG_TOK_RBRACE) {
        if (toks[k].kind == EDG_TOK_LPAREN) saw_paren = true;
        ++k;
      }
      if (saw_paren && k < n && toks[k].kind == EDG_TOK_LBRACE) {
        out.push_back({buf.path, t.line, t.col, "readability-redundant-inline-specifier",
                       "function '" + declared_name(toks, i + 1, k) + "' has inline specifier but is implicitly inlined",
                       {}, false});
      }
    }

    /* 27. performance-inefficient-string-concatenation: `s = s + ...` inside a loop */
    if (do_str_concat && (loop_depth > 0 || strict_concat) && t.kind == EDG_TOK_IDENTIFIER && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_ASSIGN && strings.count(t.text)) {
      /* The operands of the `+` chain on the right. */
      bool itself = false;
      size_t pluses = 0, last = 0, k = i + 2;
      for (; k + 1 < n && (toks[k].kind == EDG_TOK_IDENTIFIER || toks[k].kind == EDG_TOK_STRING); k += 2) {
        itself = itself || toks[k].text == t.text;
        if (toks[k + 1].kind != EDG_TOK_PLUS) { ++k; break; }
        ++pluses, last = k + 1;
      }
      if (itself && pluses > 0 && k < n && toks[k].kind == EDG_TOK_SEMI) {
        const char *const message =
            "string concatenation results in allocation of unnecessary temporary strings; consider using "
            "'operator+=' or 'string::append()' instead";
        out.push_back({buf.path, t.line, t.col, "performance-inefficient-string-concatenation", message, {}, false});
        if (pluses > 1) {
          out.push_back(
              {buf.path, toks[last].line, toks[last].col, "performance-inefficient-string-concatenation", message, {}, false});
        }
      }
    }

    /* 29. google-global-names-in-headers: `using namespace` or `using std::` at file scope in header */
    if (do_hdr_global && brace_depth == 0 && t.is_id("using") && i + 1 < n &&
        (toks[i + 1].is_id("namespace") ||
         (i + 2 < n && toks[i + 1].kind == EDG_TOK_IDENTIFIER &&
          toks[i + 2].kind == EDG_TOK_COLON_COLON))) {
      out.push_back({buf.path, t.line, t.col, "google-global-names-in-headers",
                     "using declarations in the global namespace in headers are prohibited",
                     {}, false});
    }

    /* 30. misc-definitions-in-headers: non-inline/static/constexpr/template function def at file scope in header */
    if (do_hdr_def && brace_depth == 0 && t.kind == EDG_TOK_LPAREN && i >= 2 &&
        toks[i - 1].kind == EDG_TOK_IDENTIFIER && is_scalar_type_kw(toks[i - 2])) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_LBRACE) {
        bool ok_qual = false;
        for (size_t back = i - 2; back > 0 && back + 5 > i - 2; --back) {
          const Tok &bt = toks[back - 1];
          if (bt.kind == EDG_TOK_SEMI || bt.kind == EDG_TOK_RBRACE) break;
          if (bt.is_id("inline") || bt.is_id("static") || bt.is_id("constexpr") ||
              bt.is_id("consteval") || bt.is_id("template")) {
            ok_qual = true;
            break;
          }
        }
        if (!ok_qual) {
          out.push_back({buf.path, toks[i - 1].line, toks[i - 1].col,
                         "misc-definitions-in-headers",
                         "function '" + toks[i - 1].text + "' defined in a header file; function definitions in header files can lead to ODR violations",
                         {}, false});
        }
      }
    }
  }
}

void check_wave3_rules(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       const std::vector<MacroDef> &macros,
                       const std::vector<IncludeDir> &includes,
                       bool is_cpp,
                       const CheckFilter &filter,
                       std::vector<Diagnostic> &out) {

  const bool do_cast_void = is_cpp && by_token(filter, "bugprone-casting-through-void");
  const bool do_chained = by_token(filter, "bugprone-chained-comparison");
  const bool do_dyn_stat = is_header_path(buf.path) && by_token(filter, "bugprone-dynamic-static-initializers");
  const bool do_inacc_erase = is_cpp && by_token(filter, "bugprone-inaccurate-erase");
  const bool do_inc_round = by_token(filter, "bugprone-incorrect-roundings");
  const bool do_not_null = filter.is_enabled("bugprone-not-null-terminated-result");
  const bool do_posix_ret = by_token(filter, "bugprone-posix-return");
  const bool do_reserved = filter.is_enabled("bugprone-reserved-identifier");
  /* Invert: the names that are not reserved are the findings. */
  const bool invert_reserved = do_reserved && option_bool("bugprone-reserved-identifier", "Invert", false);
  const bool do_stand_empty = is_cpp && by_token(filter, "bugprone-standalone-empty");
  const bool do_susp_strcmp = filter.is_enabled("bugprone-suspicious-string-compare");
  const bool compare_implicit = option_bool("bugprone-suspicious-string-compare", "WarnOnImplicitComparison", true);
  const bool compare_not = option_bool("bugprone-suspicious-string-compare", "WarnOnLogicalNotComparison", false);
  const std::vector<std::string> compare_like =
      option_list("bugprone-suspicious-string-compare", "StringCompareLikeFunctions", "");
  const bool do_term_cont = filter.is_enabled("bugprone-terminating-continue");
  const bool do_throw_miss = is_cpp && by_token(filter, "bugprone-throw-keyword-missing");
  const bool do_avoid_bind = is_cpp && filter.is_enabled("modernize-avoid-bind");
  const bool do_auto_ptr = is_cpp && filter.is_enabled("modernize-replace-auto-ptr");
  const bool do_disallow = is_cpp && filter.is_enabled("modernize-replace-disallow-copy-and-assign-macro");
  const bool do_rand_shuf = is_cpp && filter.is_enabled("modernize-replace-random-shuffle");
  const bool do_data_ptr = is_cpp && filter.is_enabled("readability-container-data-pointer");
  const std::vector<std::string> ignored_containers =
      do_data_ptr ? option_list("readability-container-data-pointer", "IgnoredContainers", "")
                  : std::vector<std::string>();
  const bool do_red_str_init = is_cpp && filter.is_enabled("readability-redundant-string-init");
  const std::vector<std::string> string_names =
      do_red_str_init ? option_list("readability-redundant-string-init", "StringNames", "") : std::vector<std::string>();
  const bool do_std_minmax = is_cpp && filter.is_enabled("readability-use-std-min-max");
  const bool do_avoid_endl = is_cpp && filter.is_enabled("performance-avoid-endl");

  const size_t n = toks.size();
  int brace_depth = 0;
  std::unordered_set<std::string> reported_reserved;

  auto is_rel_op = [](int k) {
    return k == EDG_TOK_LT || k == EDG_TOK_GT || k == EDG_TOK_LE || k == EDG_TOK_GE;
  };

  const std::string disallow_macro = option_string("modernize-replace-disallow-copy-and-assign-macro", "MacroName",
                                                   "DISALLOW_COPY_AND_ASSIGN");
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (t.kind == EDG_TOK_LBRACE) {
      ++brace_depth;
    } else if (t.kind == EDG_TOK_RBRACE) {
      if (brace_depth > 0) --brace_depth;
    }

    /* 4. bugprone-casting-through-void: `static_cast<T*>(static_cast<void*>(...))` */
    if (do_cast_void && t.is_id("static_cast") && i + 3 < n && toks[i + 1].kind == EDG_TOK_LT) {
      size_t j = i + 2;
      int ad = 1;
      while (j < n && ad > 0) {
        if (toks[j].kind == EDG_TOK_LT) ++ad;
        else if (toks[j].kind == EDG_TOK_GT) --ad;
        ++j;
      }
      if (j + 5 < n && toks[j].kind == EDG_TOK_LPAREN && toks[j + 1].is_id("static_cast") &&
          toks[j + 2].kind == EDG_TOK_LT && toks[j + 3].is_id("void") &&
          toks[j + 4].kind == EDG_TOK_STAR) {
        out.push_back({buf.path, t.line, t.col, "bugprone-casting-through-void",
                       "do not cast to 'void *' and then back to a pointer type; use 'reinterpret_cast' instead",
                       {}, false});
      }
    }

    /* 5. bugprone-chained-comparison: `a < b < c` */
    if (do_chained && is_rel_op(t.kind) && i > 0 && i + 3 < n &&
        (toks[i - 1].kind == EDG_TOK_IDENTIFIER || toks[i - 1].kind == EDG_TOK_NUMBER) &&
        (toks[i + 1].kind == EDG_TOK_IDENTIFIER || toks[i + 1].kind == EDG_TOK_NUMBER) &&
        is_rel_op(toks[i + 2].kind) &&
        !(toks[i].kind == EDG_TOK_LT && (toks[i + 2].kind == EDG_TOK_GT || toks[i + 2].kind == EDG_TOK_GT_GT)) &&
        (toks[i + 3].kind == EDG_TOK_IDENTIFIER || toks[i + 3].kind == EDG_TOK_NUMBER) &&
        !template_opens(toks, i)) {
      /* Reported where the whole comparison starts. */
      out.push_back({buf.path, toks[i - 1].line, toks[i - 1].col, "bugprone-chained-comparison",
                     "chained comparison may generate unintended results; use '&&' to combine comparisons",
                     {}, false});
    }

    /* 6. bugprone-dynamic-static-initializers: `static` local var in header */
    if (do_dyn_stat && brace_depth > 0 && t.is_id("static") && i + 2 < n &&
        !toks[i + 1].is_id("constexpr") && !toks[i + 1].is_id("assert")) {
      out.push_back({buf.path, t.line, t.col, "bugprone-dynamic-static-initializers",
                     "static variable in header file may cause thread-safety or ODR issues",
                     {}, false});
    }

    /* 7. bugprone-inaccurate-erase: `.erase(std::remove(...))` with 1 arg */
    if (do_inacc_erase && t.is_id("erase") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        int pd = 0;
        bool has_top_comma = false;
        bool has_remove = false;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_LPAREN) ++pd;
          else if (toks[k].kind == EDG_TOK_RPAREN && pd > 0) --pd;
          else if (pd == 0 && toks[k].kind == EDG_TOK_COMMA) has_top_comma = true;
          if (pd == 0 && (toks[k].is_id("remove") || toks[k].is_id("remove_if") || toks[k].is_id("unique"))) {
            has_remove = true;
          }
        }
        if (has_remove && !has_top_comma) {
          out.push_back({buf.path, t.line, t.col, "bugprone-inaccurate-erase",
                         "this call will remove at most one item even when multiple items should be removed",
                         {}, false});
        }
      }
    }

    /* 8. bugprone-incorrect-roundings: `static_cast<int>(x + 0.5)` or `(int)(x + 0.5)` */
    if (do_inc_round && t.kind == EDG_TOK_PLUS && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_NUMBER &&
        (toks[i + 1].text == "0.5" || toks[i + 1].text == "0.5f" || toks[i + 1].text == "0.5F") &&
        i >= 4) {
      bool in_int_cast = false;
      for (size_t back = i; back > 0 && back + 8 > i; --back) {
        if (toks[back - 1].is_id("int") || toks[back - 1].is_id("long")) {
          in_int_cast = true;
          break;
        }
      }
      if (in_int_cast) {
        out.push_back({buf.path, t.line, t.col, "bugprone-incorrect-roundings",
                       "casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead",
                       {}, false});
      }
    }

    /* 10. bugprone-not-null-terminated-result: `memcpy(dst, src, strlen(src))`,
       and the lengths of `memchr` and `strncmp` off by the terminator. */
    if (do_not_null && (t.is_id("memcpy") || t.is_id("memmove") || t.is_id("memchr") || t.is_id("strncmp")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      /* The third argument. */
      size_t third = 0;
      for (size_t k = i + 2, commas = 0; rp != std::string::npos && k < rp; ++k) {
        if (toks[k].kind == EDG_TOK_LPAREN) {
          k = find_matching(toks, k);
          if (k == std::string::npos) break;
        } else if (toks[k].kind == EDG_TOK_COMMA && ++commas == 2) {
          third = k + 1;
          break;
        }
      }
      if (third != 0 && third + 1 < rp && toks[third].is_id("strlen") && toks[third + 1].kind == EDG_TOK_LPAREN) {
        const size_t srp = find_matching(toks, third + 1);
        const bool whole = srp != std::string::npos && srp + 1 == rp;
        const bool plus_one = srp != std::string::npos && srp + 3 == rp && toks[srp + 1].kind == EDG_TOK_PLUS &&
                              toks[srp + 2].text == "1";
        const bool minus_one = srp != std::string::npos && srp + 3 == rp && toks[srp + 1].text == "-" &&
                               toks[srp + 2].text == "1";
        const Tok *at = nullptr;
        std::string message;
        if ((t.is_id("memcpy") || t.is_id("memmove")) && (whole || minus_one)) {
          at = &t;
          message = "the result from calling '" + t.text + "' is not null-terminated";
        } else if (t.is_id("memchr") && whole) {
          at = &toks[third];
          message = "the length is too short to include the null terminator";
        } else if (t.is_id("strncmp") && plus_one) {
          at = &toks[third];
          message = "comparison length is too long and might lead to a buffer overflow";
        }
        if (at != nullptr) {
          out.push_back({buf.path, at->line, at->col, "bugprone-not-null-terminated-result", message, {}, false});
        }
      }
    }

    /* 11. bugprone-posix-return: `pthread_*(...) < 0` */
    if (do_posix_ret && t.kind == EDG_TOK_IDENTIFIER &&
        t.text.rfind("pthread_", 0) == 0 && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n &&
          (toks[rp + 1].kind == EDG_TOK_LT || toks[rp + 1].kind == EDG_TOK_GE) &&
          toks[rp + 2].kind == EDG_TOK_NUMBER && toks[rp + 2].text == "0") {
        out.push_back({buf.path, t.line, t.col, "bugprone-posix-return",
                       "the comparison always evaluates to false/true because POSIX functions return positive error codes, not negative values",
                       {}, false});
      }
    }

    /* 12. bugprone-reserved-identifier: a declared `_Upper` or `a__b` name, or `_lower` at global scope */
    if (do_reserved && t.kind == EDG_TOK_IDENTIFIER && (invert_reserved || is_reserved_spelling(t.text)) &&
        declares_name(toks, i)) {
      const bool everywhere = is_reserved_spelling(t.text) &&
                              (t.text.find("__") != std::string::npos ||
                               (t.text.size() > 1 && t.text[0] == '_' && t.text[1] >= 'A' && t.text[1] <= 'Z'));
      const bool global_only = !everywhere && t.text[0] == '_' && brace_depth == 0 && i + 1 < n &&
                               (toks[i + 1].kind == EDG_TOK_SEMI || toks[i + 1].kind == EDG_TOK_ASSIGN ||
                                toks[i + 1].kind == EDG_TOK_LPAREN || toks[i + 1].kind == EDG_TOK_LBRACKET);
      if ((everywhere || global_only) != invert_reserved && t.text != "main" && reported_reserved.insert(t.text).second) {
        out.push_back({buf.path, t.line, t.col, "bugprone-reserved-identifier",
                       "declaration uses identifier '" + t.text +
                           (invert_reserved ? "', which is not a reserved identifier"
                            : everywhere    ? "', which is a reserved identifier"
                                            : "', which is reserved in the global namespace"),
                       {}, false});
      }
    }

    /* 13. bugprone-standalone-empty: `v.empty();` as a standalone statement */
    if (do_stand_empty && t.is_id("empty") && i >= 2 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        toks[i + 3].kind == EDG_TOK_SEMI &&
        (i < 3 || toks[i - 3].kind == EDG_TOK_SEMI || toks[i - 3].kind == EDG_TOK_LBRACE ||
         toks[i - 3].kind == EDG_TOK_RBRACE)) {
      out.push_back({buf.path, t.line, t.col, "bugprone-standalone-empty",
                     "ignoring the result of 'empty()', did you mean 'clear()'?", {}, false});
    }

    /* 14. bugprone-suspicious-string-compare: a comparison function's result
       tested as a truth value, or compared to what it need not return. */
    if (do_susp_strcmp && t.kind == EDG_TOK_IDENTIFIER && i > 0 && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (t.text == "strcmp" || t.text == "strncmp" || t.text == "strcasecmp" || t.text == "strncasecmp" ||
         t.text == "memcmp" || t.text == "wcscmp" || names_any(compare_like, t.text))) {
      const size_t rp = find_matching(toks, i + 1);
      size_t s = i;
      if (s > 1 && toks[s - 1].kind == EDG_TOK_COLON_COLON) s -= toks[s - 2].is_id("std") ? 2 : 1;
      if (rp != std::string::npos && rp + 2 < n && s > 1) {
        const auto say = [&](const Tok &at, const char *how) {
          out.push_back({buf.path, at.line, at.col, "bugprone-suspicious-string-compare",
                         "function '" + t.text + "' " + how, {}, false});
        };
        const auto nonzero = [&](size_t k) {
          if (toks[k].text == "-") ++k;
          const std::string &v = toks[k].text;
          return !v.empty() && isdigit(static_cast<unsigned char>(v[0])) && v.find_first_of("123456789") != std::string::npos;
        };
        const auto comparison = [&](size_t k) {
          const std::string &v = toks[k].text;
          return v == "==" || v == "!=" || v == "<" || v == ">" || v == "<=" || v == ">=";
        };
        const auto joins = [&](size_t k) {
          return toks[k].text == "&&" || toks[k].text == "||" || toks[k].text == "?";
        };
        const Tok &before = toks[s - 1];
        const bool negated = before.text == "!";
        if (comparison(rp + 1) && nonzero(rp + 2)) {
          say(toks[s], "is compared to a suspicious constant");
        } else if (negated) {
          if (compare_not) say(toks[s], "is compared using logical not operator");
        } else if (compare_implicit && (toks[rp + 1].kind == EDG_TOK_RPAREN || joins(rp + 1)) &&
                   (joins(s - 1) || (before.kind == EDG_TOK_LPAREN &&
                                     (toks[s - 2].is_id("if") || toks[s - 2].is_id("while"))))) {
          say(toks[s], "is called without explicitly comparing result");
        }
      }
    }

    /* 15. bugprone-terminating-continue: `do { ... continue; ... } while (0)` */
    if (do_term_cont && t.is_id("do") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LBRACE) {
      size_t rb = find_matching(toks, i + 1);
      if (rb != std::string::npos && rb + 4 < n && toks[rb + 1].is_id("while") &&
          toks[rb + 2].kind == EDG_TOK_LPAREN &&
          (toks[rb + 3].text == "0" || toks[rb + 3].is_id("false") || toks[rb + 3].is_id("nullptr")) &&
          toks[rb + 4].kind == EDG_TOK_RPAREN) {
        for (size_t k = i + 2; k < rb; ++k) {
          /* A `continue` in a nested loop or switch leaves that one. */
          if (toks[k].is_id("for") || toks[k].is_id("while") || toks[k].is_id("switch") || toks[k].is_id("do")) {
            size_t b = k + 1;
            if (b < rb && toks[b].kind == EDG_TOK_LPAREN) {
              b = find_matching(toks, b);
              if (b == std::string::npos) break;
              ++b;
            }
            if (b >= rb) break;
            if (toks[b].kind == EDG_TOK_LBRACE) {
              b = find_matching(toks, b);
            } else {
              while (b < rb && toks[b].kind != EDG_TOK_SEMI) ++b;
            }
            if (b == std::string::npos) break;
            k = b;
            continue;
          }
          if (toks[k].is_id("continue")) {
            out.push_back({buf.path, toks[k].line, toks[k].col, "bugprone-terminating-continue",
                           "'continue' in loop with false condition is equivalent to 'break'",
                           {}, false});
            break;
          }
        }
      }
    }

    /* 16. bugprone-throw-keyword-missing: `std::runtime_error("...");` without `throw` */
    if (do_throw_miss &&
        (t.is_id("runtime_error") || t.is_id("logic_error") || t.is_id("invalid_argument") ||
         t.is_id("out_of_range") || t.is_id("domain_error") || t.is_id("overflow_error")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t start = i;
      if (start >= 2 && toks[start - 1].kind == EDG_TOK_COLON_COLON && toks[start - 2].is_id("std")) {
        start -= 2;
      }
      if (start == 0 || toks[start - 1].kind == EDG_TOK_SEMI ||
          toks[start - 1].kind == EDG_TOK_LBRACE || toks[start - 1].kind == EDG_TOK_RBRACE) {
        out.push_back({buf.path, t.line, t.col, "bugprone-throw-keyword-missing",
                       "suspicious exception object created but not thrown; did you mean 'throw " + t.text + "(...)'?",
                       {}, false});
      }
    }

    /* 17. modernize-avoid-bind: `std::bind(...)` */
    if (do_avoid_bind && t.is_id("bind") && i >= 2 &&
        ((toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std")) ||
         (buf.text.find("using namespace std;") != std::string::npos &&
          (toks[i - 1].kind == EDG_TOK_ASSIGN || toks[i - 1].is_id("return")))) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, toks[qualified_start(toks, i)].line, toks[qualified_start(toks, i)].col, "modernize-avoid-bind",
                     "prefer a lambda to std::bind", {}, false});
    }

    /* 18. modernize-replace-auto-ptr: `std::auto_ptr` -> `std::unique_ptr` */
    if (do_auto_ptr && t.is_id("auto_ptr")) {
      out.push_back({buf.path, t.line, t.col, "modernize-replace-auto-ptr",
                     "auto_ptr is deprecated, use unique_ptr instead",
                     {{t.offset, t.len, "unique_ptr"}}, false});
    }

    /* 19. modernize-replace-disallow-copy-and-assign-macro */
    if (do_disallow && t.is_id(disallow_macro.c_str())) {
      out.push_back({buf.path, t.line, t.col, "modernize-replace-disallow-copy-and-assign-macro",
                     "prefer deleting copy constructor and assignment operator over using macro '" + disallow_macro + "'",
                     {}, false});
    }

    /* 20. modernize-replace-random-shuffle: `std::random_shuffle(...)` */
    if (do_rand_shuf && t.is_id("random_shuffle") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, toks[qualified_start(toks, i)].line, toks[qualified_start(toks, i)].col, "modernize-replace-random-shuffle",
                     shuffle_args(toks, i + 1) == 3
                         ? "'std::random_shuffle' has been removed in C++17; use 'std::shuffle' and an alternative "
                           "random mechanism instead"
                         : "'std::random_shuffle' has been removed in C++17; use 'std::shuffle' instead",
                     {}, false});
    }

    /* 22. readability-container-data-pointer: `&v[0]` -> `v.data()` */
    /* `&v[0]` and `&(v[0])`: an `&` after no operand takes an address. */
    const size_t wrap = do_data_ptr && t.kind == EDG_TOK_AMP && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN;
    if (do_data_ptr && t.kind == EDG_TOK_AMP && i + 4 + 2 * wrap < n &&
        toks[i + 1 + wrap].kind == EDG_TOK_IDENTIFIER && toks[i + 2 + wrap].kind == EDG_TOK_LBRACKET &&
        toks[i + 3 + wrap].kind == EDG_TOK_NUMBER && toks[i + 3 + wrap].text == "0" &&
        toks[i + 4 + wrap].kind == EDG_TOK_RBRACKET && (!wrap || toks[i + 6].kind == EDG_TOK_RPAREN) &&
        (i == 0 || toks[i - 1].is_id("return") ||
         (toks[i - 1].kind != EDG_TOK_IDENTIFIER && toks[i - 1].kind != EDG_TOK_NUMBER &&
          toks[i - 1].kind != EDG_TOK_RPAREN && toks[i - 1].kind != EDG_TOK_RBRACKET &&
          toks[i - 1].kind != EDG_TOK_GT && toks[i - 1].kind != EDG_TOK_GT_GT &&
          !builtin_type_word(toks[i - 1].text)))) {
      /* A built-in array has no `data()`. */
      bool array = false;
      for (size_t k = 1; k + 1 < i && !array; ++k) {
        array = toks[k].text == toks[i + 1 + wrap].text && toks[k + 1].kind == EDG_TOK_LBRACKET &&
                (toks[k - 1].kind == EDG_TOK_IDENTIFIER || toks[k - 1].kind == EDG_TOK_STAR) &&
                !toks[k - 1].is_id("return");
      }
      if (array) continue;
      if (!ignored_containers.empty()) {
        /* The type its declaration names, as `std::vector` or `Name`. */
        std::string type;
        for (size_t k = 0; k + 1 < i && type.empty(); ++k) {
          size_t j = k + 1;
          if (toks[k].kind != EDG_TOK_IDENTIFIER) continue;
          if (toks[j].kind == EDG_TOK_LT) {
            for (int depth = 0; j < i && toks[j].kind != EDG_TOK_SEMI; ++j) {
              if (toks[j].kind == EDG_TOK_LT) ++depth;
              else if (toks[j].kind == EDG_TOK_GT) --depth;
              else if (toks[j].kind == EDG_TOK_GT_GT) depth -= 2;
              if (depth <= 0) break;
            }
            ++j;
          }
          while (toks[j].kind == EDG_TOK_AMP || toks[j].kind == EDG_TOK_STAR) ++j;
          if (j < i && toks[j].text == toks[i + 1 + wrap].text && toks[j - 1].kind != EDG_TOK_DOT && toks[k].text != "return") {
            size_t from = k;
            type = toks[k].text;
            while (from >= 2 && toks[from - 1].kind == EDG_TOK_COLON_COLON) {
              from -= 2;
              type = toks[from].text + "::" + type;
            }
          }
        }
        if (type.compare(0, 5, "std::") == 0 && type == "std::string") type = "std::basic_string";
        if (!type.empty() && matches_any(ignored_containers, "::" + type)) continue;
      }
      size_t end_off = toks[i + 4 + 2 * wrap].offset + toks[i + 4 + 2 * wrap].len;
      Diagnostic d{buf.path, t.line, t.col, "readability-container-data-pointer",
                   "'data' should be used for accessing the data pointer instead of taking the address of the 0-th element",
                   {}, false};
      if (end_off > t.offset) {
        d.fixes.push_back({t.offset, end_off - t.offset, toks[i + 1 + wrap].text + ".data()"});
      }
      out.push_back(std::move(d));
    }

    /* 24. readability-redundant-string-init: `std::string s = "";` or `std::string s("");` */
    if (do_red_str_init && (string_names.empty() ? t.is_id("string")
                                                 : t.kind == EDG_TOK_IDENTIFIER && names_class(string_names, t.text)) &&
        i + 3 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER) {
      /* `= ""`, `{""}` and `= {""}` */
      const size_t v = toks[i + 2].kind == EDG_TOK_ASSIGN ? i + 3 : i + 2;
      const bool braced = i + 6 < n && toks[v].kind == EDG_TOK_LBRACE && toks[v + 1].text == "\"\"" &&
                          toks[v + 2].kind == EDG_TOK_RBRACE;
      if (braced || (toks[i + 2].kind == EDG_TOK_ASSIGN && toks[i + 3].kind == EDG_TOK_STRING &&
                     toks[i + 3].text == "\"\"")) {
        out.push_back({buf.path, toks[i + 1].line, toks[i + 1].col,
                       "readability-redundant-string-init",
                       "redundant string initialization", {}, false});
      } else if (i + 4 < n && toks[i + 2].kind == EDG_TOK_LPAREN &&
                 toks[i + 3].kind == EDG_TOK_STRING && toks[i + 3].text == "\"\"" &&
                 toks[i + 4].kind == EDG_TOK_RPAREN) {
        out.push_back({buf.path, toks[i + 1].line, toks[i + 1].col,
                       "readability-redundant-string-init",
                       "redundant string initialization", {}, false});
      }
    }

    /* 25. readability-use-std-min-max: `if (a < b) a = b;`, either operand
       assigned the other. */
    if (do_std_minmax && t.is_id("if") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (i == 0 || !toks[i - 1].is_id("else"))) {
      const size_t close = find_matching(toks, i + 1);
      size_t op = 0;
      bool single = close != std::string::npos;
      for (size_t k = i + 2; single && k < close; ++k) {
        const int kk = toks[k].kind;
        if (kk == EDG_TOK_LPAREN) {
          k = find_matching(toks, k);
          single = k != std::string::npos && k < close;
        } else if (kk == EDG_TOK_AMP_AMP || kk == EDG_TOK_PIPE_PIPE || kk == EDG_TOK_QUESTION) {
          single = false;
        } else if ((toks[k].text == "<" || toks[k].text == ">" || toks[k].text == "<=" || toks[k].text == ">=") &&
                   !template_opens(toks, k)) {
          if (op != 0 && toks[k].text == "<") single = false;
          if (op == 0) op = k;
        }
      }
      if (single && op > i + 2 && op + 1 < close && close + 1 < n) {
        size_t body = close + 1;
        const bool braced = toks[body].kind == EDG_TOK_LBRACE;
        if (braced) ++body;
        /* Whether the tokens at `at` spell the condition's [from, to). */
        const auto spells = [&](size_t at, size_t from, size_t to) {
          if (at + (to - from) >= n) return false;
          for (size_t k = 0; k < to - from; ++k) {
            if (toks[at + k].text != toks[from + k].text) return false;
          }
          return true;
        };
        int assigned = 0; /* 1: the left operand, 2: the right one */
        size_t end = 0;
        for (int side = 1; side <= 2 && assigned == 0; ++side) {
          const size_t lf = side == 1 ? i + 2 : op + 1, lt = side == 1 ? op : close;
          const size_t rf = side == 1 ? op + 1 : i + 2, rt = side == 1 ? close : op;
          const size_t eq = body + (lt - lf), semi = eq + 1 + (rt - rf);
          if (spells(body, lf, lt) && eq < n && toks[eq].kind == EDG_TOK_ASSIGN && spells(eq + 1, rf, rt) &&
              semi < n && toks[semi].kind == EDG_TOK_SEMI) {
            assigned = side;
            end = semi;
          }
        }
        if (braced && assigned != 0 && (end + 1 >= n || toks[end + 1].kind != EDG_TOK_RBRACE)) assigned = 0;
        if (braced) ++end;
        if (assigned != 0 && (end + 1 >= n || !toks[end + 1].is_id("else"))) {
          const bool less = toks[op].text[0] == '<';
          out.push_back({buf.path, t.line, t.col, "readability-use-std-min-max",
                         std::string("use `std::") + (less == (assigned == 1) ? "max" : "min") + "` instead of `" +
                             toks[op].text + "`",
                         {}, false});
        }
      }
    }

    /* 27. performance-avoid-endl: `<< std::endl` -> `<< '\n'` */
    if (do_avoid_endl && t.is_id("endl") && i >= 3 &&
        toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        toks[i - 3].kind == EDG_TOK_LT_LT) {
      size_t start_off = toks[i - 2].offset;
      size_t end_off = t.offset + t.len;
      out.push_back({buf.path, toks[i - 2].line, toks[i - 2].col, "performance-avoid-endl",
                     "do not use 'std::endl' with streams; use '\\n' instead",
                     {{start_off, end_off - start_off, "'\\n'"}}, false});
    }

  }
}

/* google-runtime-int leaves a type written in the arguments of a function with
   a format attribute: the C library's. */
static bool in_format_call(const std::vector<Tok> &toks, size_t i) {
  static const std::unordered_set<std::string> format = {
      "printf", "fprintf", "sprintf", "snprintf", "asprintf", "dprintf", "vprintf", "vfprintf",
      "vsnprintf", "scanf", "fscanf", "sscanf", "syslog", "strftime"};
  int depth = 0;
  for (size_t k = i; k > 0; --k) {
    const Tok &t = toks[k - 1];
    if (t.kind == EDG_TOK_SEMI || t.kind == EDG_TOK_LBRACE || t.kind == EDG_TOK_RBRACE) break;
    if (t.kind == EDG_TOK_RPAREN) {
      ++depth;
    } else if (t.kind == EDG_TOK_LPAREN) {
      if (depth == 0) {
        if (k > 1 && format.count(toks[k - 2].text) != 0) return true;
      } else {
        --depth;
      }
    }
  }
  return false;
}

/* ... and the type of a range-based for statement's variable. */
static bool is_range_for_type(const std::vector<Tok> &toks, size_t i) {
  size_t b = i;
  while (b > 0 && (toks[b - 1].is_id("unsigned") || toks[b - 1].is_id("signed") || toks[b - 1].is_id("const"))) --b;
  if (b < 2 || toks[b - 1].kind != EDG_TOK_LPAREN || !toks[b - 2].is_id("for")) return false;
  size_t e = i + 1;
  while (e < toks.size() && (toks[e].is_id("long") || toks[e].is_id("int") || toks[e].is_id("const") ||
                             toks[e].text == "&" || toks[e].text == "&&" || toks[e].text == "*")) {
    ++e;
  }
  return e + 1 < toks.size() && toks[e + 1].text == ":";
}

void check_wave4_rules(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       const std::vector<RawDefine> &defines,
                       bool is_cpp,
                       const CheckFilter &filter,
                       std::vector<Diagnostic> &out) {
  bool do_ineff_algo = is_cpp && filter.is_enabled("performance-inefficient-algorithm");
  bool do_math_promo = filter.is_enabled("performance-type-promotion-in-math-fn");
  bool do_ios_alias = is_cpp && filter.is_enabled("modernize-deprecated-ios-base-aliases");
  bool do_macro_enum = is_cpp && filter.is_enabled("modernize-macro-to-enum");
  bool do_minmax_il = is_cpp && filter.is_enabled("modernize-min-max-use-initializer-list");
  bool do_raw_str = is_cpp && filter.is_enabled("modernize-raw-string-literal");
  const bool shorter_raw = do_raw_str && option_bool("modernize-raw-string-literal", "ReplaceShorterLiterals", false);
  bool do_shrink = is_cpp && filter.is_enabled("modernize-shrink-to-fit");
  bool do_unary_sa = is_cpp && filter.is_enabled("modernize-unary-static-assert");
  bool do_use_noexc = is_cpp && filter.is_enabled("modernize-use-noexcept");
  const std::string noexcept_macro =
      do_use_noexc ? option_string("modernize-use-noexcept", "ReplacementString", "") : std::string();
  const bool noexcept_false = option_bool("modernize-use-noexcept", "UseNoexceptFalse", true);
  bool do_scoped_lk = is_cpp && filter.is_enabled("modernize-use-scoped-lock");
  bool do_uncaught = is_cpp && filter.is_enabled("modernize-use-uncaught-exceptions");
  bool do_build_ns = is_cpp && filter.is_enabled("google-build-namespaces");
  bool do_rt_int = is_cpp && filter.is_enabled("google-runtime-int");
  bool do_uptr_rr = is_cpp && filter.is_enabled("misc-uniqueptr-reset-release");
  bool do_anon_ns = is_cpp && filter.is_enabled("misc-use-anonymous-namespace");
  bool do_fn_size = filter.is_enabled("readability-function-size");
  bool do_red_pp = filter.is_enabled("readability-redundant-preprocessor");
  bool do_contains = is_cpp && filter.is_enabled("readability-container-contains");
  bool do_imp_bool = is_cpp && filter.is_enabled("readability-implicit-bool-conversion");
  bool do_red_br = by_token(filter, "bugprone-redundant-branch-condition");
  bool do_sig_hdl = (!is_cpp || !edg_tidy_semantic_run) && filter.is_enabled("bugprone-signal-handler");
  bool do_sw_def = filter.is_enabled("bugprone-switch-missing-default-case");
  bool do_self_asgn = is_cpp && filter.is_enabled("bugprone-unhandled-self-assignment");
  bool do_do_while = filter.is_enabled("cppcoreguidelines-avoid-do-while");
  bool do_no_asm = filter.is_enabled("hicpp-no-assembler");
  /* A front-end run tells the variables apart: these tokens are for --fast. */
  bool do_flp30 = !edg_tidy_semantic_run && filter.is_enabled("cert-flp30-c");
  bool do_msc50 = is_cpp && filter.is_enabled("cert-msc50-cpp");
  bool do_msc51 = is_cpp && by_token(filter, "cert-msc51-cpp");
  bool do_err34 = filter.is_enabled("cert-err34-c");

  const size_t n = toks.size();
  bool is_header = is_header_path(buf.path);

  /* Collect associative container variable names for performance-inefficient-algorithm */
  /* Each declaration of a container: where, and whether it is associative. */
  std::unordered_map<std::string, std::vector<std::pair<size_t, bool>>> assoc_vars;
  if (do_ineff_algo) {
    for (size_t i = 0; i + 3 < n; ++i) {
      if (toks[i].is_id("set") || toks[i].is_id("multiset") || toks[i].is_id("map") ||
          toks[i].is_id("multimap") || toks[i].is_id("unordered_set") ||
          toks[i].is_id("unordered_map") || toks[i].is_id("vector") || toks[i].is_id("deque") ||
          toks[i].is_id("list") || toks[i].is_id("array")) {
        const bool assoc = !(toks[i].is_id("vector") || toks[i].is_id("deque") || toks[i].is_id("list") ||
                             toks[i].is_id("array"));
        size_t j = i + 1;
        if (j < n && toks[j].kind == EDG_TOK_LT) {
          int depth = 0;
          while (j < n) {
            if (toks[j].kind == EDG_TOK_LT) ++depth;
            else if (toks[j].kind == EDG_TOK_GT) {
              if (--depth <= 0) { ++j; break; }
            } else if (toks[j].kind == EDG_TOK_GT_GT) {
              if ((depth -= 2) <= 0) { ++j; break; }
            }
            ++j;
          }
          while (j < n && (toks[j].kind == EDG_TOK_AMP || toks[j].kind == EDG_TOK_STAR ||
                           toks[j].is_id("const"))) {
            ++j;
          }
          if (j < n && toks[j].kind == EDG_TOK_IDENTIFIER) {
            assoc_vars[toks[j].text].push_back({j, assoc});
          }
        }
      }
    }
  }

  if (do_macro_enum) check_macro_to_enum(buf, defines, out);

  /* Line-based checks: readability-redundant-preprocessor */
  if (do_red_pp) {
    std::vector<std::string> ifdef_stack;
    const std::string &src = buf.text;
    size_t pos = 0;
    uint32_t lineno = 1;
    while (pos <= src.size()) {
      size_t nl = src.find('\n', pos);
      size_t end = (nl == std::string::npos) ? src.size() : nl;
      std::string line = src.substr(pos, end - pos);

      if (do_red_pp) {
        size_t p = 0;
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
        if (p < line.size() && line[p] == '#') {
          ++p;
          while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
          size_t ds = p;
          while (p < line.size() && std::isalpha(static_cast<unsigned char>(line[p]))) ++p;
          std::string dir = line.substr(ds, p - ds);
          if (dir == "ifdef" || dir == "ifndef" || dir == "if") {
            while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
            size_t ms = p;
            while (p < line.size() && (std::isalnum(static_cast<unsigned char>(line[p])) || line[p] == '_')) ++p;
            std::string cond = (dir == "ifdef" || dir == "ifndef") ? (dir + ":" + line.substr(ms, p - ms)) : "";
            if (!cond.empty()) {
              for (const auto &prev : ifdef_stack) {
                if (prev == cond) {
                  out.push_back({buf.path, lineno, static_cast<uint32_t>(line.find(dir, line.find('#')) + 1), "readability-redundant-preprocessor",
                                 "nested redundant #" + dir + "; consider removing it", {}, false});
                  break;
                }
              }
            }
            ifdef_stack.push_back(cond);
          } else if (dir == "endif" && !ifdef_stack.empty()) {
            ifdef_stack.pop_back();
          }
        }
      }

      if (nl == std::string::npos) break;
      pos = nl + 1;
      ++lineno;
    }
  }


  /* Brace depth for top-level checks */
  int brace_depth = 0;

  size_t literal_params_end = 0;
  std::vector<bool> scopes; /* per open brace: is it a namespace */
  std::unordered_set<std::string> floating, floating_types = {"float", "double"};
  /* The floating variables, before any use of them is looked at. */
  for (size_t i = 0; do_flp30 && i + 1 < n; ++i) {
    if (!floating_types.count(toks[i].text)) continue;
      /* `float a, b` or `typedef float F` */
      const bool alias = i > 0 && toks[i - 1].is_id("typedef");
      for (size_t j = i + 1; j < n && toks[j].kind == EDG_TOK_IDENTIFIER; ++j) {
        (alias ? floating_types : floating).insert(toks[j].text);
        for (int depth = 0; j + 1 < n; ++j) {
          const int k = toks[j + 1].kind;
          if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE || k == EDG_TOK_LBRACKET) ++depth;
          else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACE || k == EDG_TOK_RBRACKET) --depth;
          if (depth < 0 || (depth == 0 && (k == EDG_TOK_COMMA || k == EDG_TOK_SEMI))) break;
        }
        if (j + 1 >= n || toks[j + 1].kind != EDG_TOK_COMMA) break;
        ++j;
      }
  }

  size_t locks_reported_to = 0;
  std::unordered_set<std::string> lock_aliases;
  const std::string raw_stem = option_string("modernize-raw-string-literal", "DelimiterStem", "lit");
  const bool single_locks = option_bool("modernize-use-scoped-lock", "WarnOnSingleLocks", true);
  const bool lock_usings = option_bool("modernize-use-scoped-lock", "WarnOnUsingAndTypedef", true);
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    /* Track brace depth before/after */
    if (t.kind == EDG_TOK_LBRACE) {
      ++brace_depth;
    } else if (t.kind == EDG_TOK_RBRACE) {
      if (brace_depth > 0) --brace_depth;
    }

    /* 1. performance-inefficient-algorithm: std::find(s.begin(), s.end(), x) on set/map */
    if (do_ineff_algo &&
        (t.is_id("find") || t.is_id("count") || t.is_id("lower_bound") || t.is_id("upper_bound") ||
         t.is_id("equal_range")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 4 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
        (toks[i + 3].kind == EDG_TOK_DOT || toks[i + 3].kind == EDG_TOK_ARROW) &&
        toks[i + 4].is_id("begin") &&
        nearest_is_assoc(assoc_vars, toks[i + 2].text, i)) {
      out.push_back({buf.path, toks[qualified_start(toks, i)].line, toks[qualified_start(toks, i)].col, "performance-inefficient-algorithm",
                     "this STL algorithm call should be replaced with a container method",
                     {}, false});
    }

    /* 2. performance-type-promotion-in-math-fn: sin(1.0f), sqrt(x_f) */
    if (do_math_promo && !edg_tidy_semantic_run &&
        (t.is_id("sin") || t.is_id("cos") || t.is_id("tan") || t.is_id("sqrt") ||
         t.is_id("fabs") || t.is_id("floor") || t.is_id("ceil") || t.is_id("exp") ||
         t.is_id("log") || t.is_id("pow")) &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW &&
                    toks[i - 1].kind != EDG_TOK_COLON_COLON)) &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_NUMBER &&
        !toks[i + 2].text.empty() &&
        (toks[i + 2].text.back() == 'f' || toks[i + 2].text.back() == 'F')) {
      out.push_back({buf.path, t.line, t.col, "performance-type-promotion-in-math-fn",
                     "call to '" + t.text + "' promotes float to double", {}, false});
    }

    /* 3. modernize-deprecated-ios-base-aliases */
    if (do_ios_alias &&
        (t.is_id("io_state") || t.is_id("open_mode") || t.is_id("seek_dir") ||
         t.is_id("streampos") || t.is_id("streamoff")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON &&
        (toks[i - 2].is_id("ios_base") || toks[i - 2].is_id("ios"))) {
      out.push_back({buf.path, t.line, t.col, "modernize-deprecated-ios-base-aliases",
                     "'std::ios_base::" + t.text + "' is deprecated", {}, false});
    }

    /* 5. modernize-min-max-use-initializer-list: std::min(a, std::min(b, c)) */
    if (do_minmax_il && (t.is_id("min") || t.is_id("max")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") && i + 1 < n) {
      const auto after_args = [&](size_t j) {
        for (int depth = 0; j < n && (toks[j].kind == EDG_TOK_LT || depth > 0); ++j) {
          if (toks[j].kind == EDG_TOK_LT) ++depth;
          else if (toks[j].kind == EDG_TOK_GT) --depth;
          else if (toks[j].kind == EDG_TOK_GT_GT) depth -= 2;
        }
        return j;
      };
      const size_t lp = after_args(i + 1);
      size_t rp = lp < n && toks[lp].kind == EDG_TOK_LPAREN ? find_matching(toks, lp) : std::string::npos;
      if (rp != std::string::npos) {
        for (size_t k = lp + 1; k + 3 < rp; ++k) {
          if (toks[k].is_id("std") && toks[k + 1].kind == EDG_TOK_COLON_COLON && toks[k + 2].text == t.text) {
            /* One with a comparator of its own does not merge. */
            const size_t inner = after_args(k + 3);
            if (inner < rp && toks[inner].kind == EDG_TOK_LPAREN && shuffle_args(toks, inner) == 3) continue;
            out.push_back({buf.path, toks[qualified_start(toks, i)].line, toks[qualified_start(toks, i)].col, "modernize-min-max-use-initializer-list",
                           "do not use nested 'std::" + t.text + "' calls, use an initializer list instead",
                           {}, false});
            break;
          }
        }
      }
    }

    /* 6. modernize-raw-string-literal: a literal whose raw form is no longer */
    if (do_raw_str && t.kind == EDG_TOK_STRING && t.text.size() >= 2 && t.text[0] == '"' && t.text.back() == '"' &&
        !(i > 0 && toks[i - 1].kind == EDG_TOK_STRING) && !(i + 1 < n && toks[i + 1].kind == EDG_TOK_STRING)) {
      std::string value;
      bool escaped = false, other = false;
      for (size_t k = 1; k + 1 < t.text.size() && !other; ++k) {
        char c = t.text[k];
        if (c == '\\') {
          c = t.text[++k];
          escaped = true;
          if (c == 'x') {
            unsigned v = 0;
            while (k + 2 < t.text.size() && isxdigit((unsigned char)t.text[k + 1])) {
              const char h = t.text[++k];
              v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a') + 10);
            }
            c = (char)v;
            other = v < 0x20 || v > 0x7e;
          } else {
            other = c != '\\' && c != '"' && c != '\'' && c != '?';
          }
        }
        value += c;
      }
      /* R"(...)", or R"lit(...)lit" when the text closes the former. */
      const size_t delimiters = value.find(")\"") == std::string::npos ? 0 : 2 * raw_stem.size();
      if (escaped && !other && (shorter_raw || value.size() + 5 + delimiters <= t.text.size())) {
        const std::string mark = delimiters ? raw_stem : "";
        out.push_back({buf.path, t.line, t.col, "modernize-raw-string-literal",
                       "escaped string literal can be written as a raw string literal",
                       {{t.offset, t.len, "R\"" + mark + "(" + value + ")" + mark + "\""}}, false});
      }
    }

    if (do_shrink && t.is_id("swap") && i >= 5 && toks[i - 1].kind == EDG_TOK_DOT &&
        toks[i - 2].kind == EDG_TOK_RPAREN && toks[i - 3].kind == EDG_TOK_IDENTIFIER &&
        toks[i - 4].kind == EDG_TOK_STAR && i + 4 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_STAR && toks[i + 3].text == toks[i - 3].text &&
        toks[i + 4].kind == EDG_TOK_RPAREN) {
      const Tok &start = toks[statement_start(toks, i)];
      out.push_back({buf.path, start.line, start.col, "modernize-shrink-to-fit",
                     "the shrink_to_fit method should be used to reduce the capacity of a shrinkable container",
                     {}, false});
    }

    /* 7. modernize-shrink-to-fit: vector<T>(v).swap(v) */
    if (do_shrink && t.is_id("swap") && i >= 4 &&
        toks[i - 1].kind == EDG_TOK_DOT && toks[i - 2].kind == EDG_TOK_RPAREN &&
        toks[i - 3].kind == EDG_TOK_IDENTIFIER &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].text == toks[i - 3].text && toks[i + 3].kind == EDG_TOK_RPAREN) {
      const Tok &start = toks[statement_start(toks, i)];
      out.push_back({buf.path, start.line, start.col, "modernize-shrink-to-fit",
                     "the shrink_to_fit method should be used to reduce the capacity of a shrinkable container",
                     {}, false});
    }

    /* 8. modernize-unary-static-assert: static_assert(cond, "") */
    if (do_unary_sa && t.is_id("static_assert") && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp >= i + 4 &&
          toks[rp - 1].kind == EDG_TOK_STRING &&
          (toks[rp - 1].text == "\"\"" || toks[rp - 1].text == "L\"\"") &&
          toks[rp - 2].kind == EDG_TOK_COMMA) {
        size_t del_start = toks[rp - 2].offset;
        size_t del_end = toks[rp - 1].offset + toks[rp - 1].len;
        out.push_back({buf.path, t.line, t.col, "modernize-unary-static-assert",
                       "use unary 'static_assert' when the string literal is an empty string",
                       {{del_start, del_end - del_start, ""}}, false});
      }
    }

    /* 9. modernize-use-noexcept: `throw()` and `throw(T)` as a specification. */
    if (do_use_noexc && t.is_id("throw") && i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_RPAREN || toks[i - 1].is_id("const") ||
         toks[i - 1].is_id("volatile") || toks[i - 1].is_id("override"))) {
      const size_t rp = find_matching(toks, i + 1);
      /* A throw expression is followed by no body, `;`, `=` or `override`. */
      const bool spec = rp != std::string::npos && rp + 1 < n &&
                        (rp == i + 2 || toks[rp + 1].kind == EDG_TOK_LBRACE || toks[rp + 1].kind == EDG_TOK_SEMI ||
                         toks[rp + 1].kind == EDG_TOK_ASSIGN);
      /* `if (c) throw (e);` is no specification. */
      bool expression = false;
      if (spec && rp != i + 2 && toks[i - 1].kind == EDG_TOK_RPAREN) {
        int depth = 0;
        for (size_t k = i; k-- > 0;) {
          if (toks[k].kind == EDG_TOK_RPAREN) ++depth;
          else if (toks[k].kind == EDG_TOK_LPAREN && --depth == 0) {
            expression = k > 0 && (toks[k - 1].is_id("if") || toks[k - 1].is_id("while") ||
                                   toks[k - 1].is_id("for") || toks[k - 1].is_id("switch"));
            break;
          }
        }
      }
      if (spec && !expression) {
        const size_t end_off = toks[rp].offset + toks[rp].len;
        const std::string written = buf.text.substr(t.offset, end_off - t.offset);
        /* A destructor or `operator delete` is noexcept unless it says not. */
        bool releases = false;
        for (size_t k = i; k-- > 0 && toks[k].kind != EDG_TOK_SEMI && toks[k].kind != EDG_TOK_LBRACE &&
                           toks[k].kind != EDG_TOK_RBRACE;) {
          releases |= toks[k].text == "~" || toks[k].is_id("delete");
        }
        std::string instead, fix;
        if (rp == i + 2) {
          fix = noexcept_macro.empty() ? "noexcept" : noexcept_macro;
          instead = "using '" + fix + "'";
        } else if (noexcept_macro.empty() && (releases || noexcept_false)) {
          fix = "noexcept(false)";
          instead = "using '" + fix + "'";
        } else {
          instead = "removing it";
        }
        Diagnostic d{buf.path, t.line, t.col, "modernize-use-noexcept",
                     "dynamic exception specification '" + written + "' is deprecated; consider " + instead +
                         " instead",
                     {}, false};
        d.fixes.push_back({t.offset, end_off - t.offset, fix});
        out.push_back(std::move(d));
      }
    }

    /* 10. modernize-use-scoped-lock: a lock_guard variable, or an alias of the
       class. Several declared in a row are one finding. */
    if (do_scoped_lk && t.is_id("lock_guard") && i >= 2 &&
        toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") && i + 1 < n) {
      size_t e = i + 1;
      for (int depth = 0; e < n && (toks[e].kind == EDG_TOK_LT || depth > 0); ++e) {
        if (toks[e].kind == EDG_TOK_LT) ++depth;
        else if (toks[e].kind == EDG_TOK_GT) --depth;
        else if (toks[e].kind == EDG_TOK_GT_GT) depth -= 2;
      }
      const bool alias = (i >= 4 && toks[i - 3].kind == EDG_TOK_ASSIGN) || (i >= 3 && toks[i - 3].is_id("typedef"));
      const bool variable = e + 1 < n && toks[e].kind == EDG_TOK_IDENTIFIER &&
                            (toks[e + 1].kind == EDG_TOK_LPAREN || toks[e + 1].kind == EDG_TOK_LBRACE);
      if (alias && !lock_usings) {
      } else if (alias) {
        lock_aliases.insert(toks[i - 3].is_id("typedef") ? toks[e].text : toks[i - 4].text);
        out.push_back({buf.path, toks[i - 2].line, toks[i - 2].col, "modernize-use-scoped-lock",
                       "use 'std::scoped_lock' instead of 'std::lock_guard'", {}, false});
      } else if (variable && i - 2 >= locks_reported_to) {
        size_t count = 0, at = i - 2;
        while (at + 2 < n && toks[at].is_id("std") && toks[at + 2].is_id("lock_guard")) {
          while (at < n && toks[at].kind != EDG_TOK_SEMI) ++at;
          ++count, ++at;
        }
        locks_reported_to = at;
        if (count > 1 || single_locks) out.push_back({buf.path, toks[i - 2].line, toks[i - 2].col, "modernize-use-scoped-lock",
                       count > 1 ? "use single 'std::scoped_lock' instead of multiple locks"
                                 : "use 'std::scoped_lock' instead of 'std::lock_guard'",
                       {}, false});
      }
    }

    /* ...and variables of such an alias. */
    if (do_scoped_lk && !lock_aliases.empty() && i >= locks_reported_to && lock_aliases.count(t.text)) {
      size_t count = 0, at = i;
      while (at + 2 < n && lock_aliases.count(toks[at].text) && toks[at + 1].kind == EDG_TOK_IDENTIFIER &&
             (toks[at + 2].kind == EDG_TOK_LPAREN || toks[at + 2].kind == EDG_TOK_LBRACE)) {
        while (at < n && toks[at].kind != EDG_TOK_SEMI) ++at;
        ++count, ++at;
      }
      if (count != 0) {
        locks_reported_to = at;
        if (count > 1 || single_locks) out.push_back({buf.path, t.line, t.col, "modernize-use-scoped-lock",
                       count > 1 ? "use single 'std::scoped_lock' instead of multiple locks"
                                 : "use 'std::scoped_lock' instead of 'std::lock_guard'",
                       {}, false});
      }
    }

    /* 13. modernize-use-uncaught-exceptions */
    const bool std_qualified = i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std");
    if (do_uncaught && t.is_id("uncaught_exception") &&
        (std_qualified || (i >= 1 && toks[i - 1].kind != EDG_TOK_COLON_COLON && toks[i - 1].kind != EDG_TOK_IDENTIFIER &&
                           i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN))) {
      /* A using-declaration is reported at the name. */
      const size_t at = i >= 3 && toks[i - 3].is_id("using") ? i : qualified_start(toks, i);
      out.push_back({buf.path, toks[at].line, toks[at].col, "modernize-use-uncaught-exceptions",
                     "'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead",
                     {{t.offset, t.len, "uncaught_exceptions"}}, false});
    }

    /* 15. google-build-namespaces: anonymous namespace in header */
    if (do_build_ns && is_header && t.is_id("namespace") && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LBRACE) {
      out.push_back({buf.path, t.line, t.col, "google-build-namespaces",
                     "do not use unnamed namespaces in header files", {}, false});
    }

    /* 16. google-runtime-int: short / long in C++ */
    /* The parameters of a literal operator have the types they must have. */
    if (do_rt_int && t.is_id("operator") && i + 1 < n && toks[i + 1].text.compare(0, 1, "\"") == 0) {
      for (size_t k = i + 2; k < n && toks[k].kind != EDG_TOK_LBRACE && toks[k].kind != EDG_TOK_SEMI; ++k) {
        if (toks[k].kind == EDG_TOK_RPAREN) {
          literal_params_end = k;
          break;
        }
      }
    }
    if (do_rt_int && i > literal_params_end && (t.is_id("short") || t.is_id("long"))) {
      const bool prev_long = i > 0 && toks[i - 1].is_id("long");
      const bool long_double = i + 1 < n && toks[i + 1].is_id("double");
      if (!prev_long && !long_double && !in_format_call(toks, i) && !is_range_for_type(toks, i)) {
        /* Reported where the type's specifiers start. */
        size_t b = i;
        while (b > 0 && (toks[b - 1].is_id("unsigned") || toks[b - 1].is_id("signed"))) --b;
        const bool is_unsigned = b < i && toks[b].is_id("unsigned");
        std::string written;
        for (size_t k = b; k <= i; ++k) written += (k > b ? " " : "") + toks[k].text;
        if (i + 1 < n && toks[i + 1].is_id("long")) written += " long";
        out.push_back({buf.path, toks[b].line, toks[b].col, "google-runtime-int",
                       "consider replacing '" + written + "' with '" +
                           option_string("google-runtime-int", is_unsigned ? "UnsignedTypePrefix" : "SignedTypePrefix",
                                         is_unsigned ? "uint" : "int") +
                           (t.is_id("short") ? "16" : "64") + option_string("google-runtime-int", "TypeSuffix", "") + "'",
                       {}, false});
      }
    }

    /* 17. misc-uniqueptr-reset-release: a.reset(b.release()) */
    if (do_uptr_rr && t.is_id("reset") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 6 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp >= i + 5 && toks[rp - 1].kind == EDG_TOK_RPAREN &&
          toks[rp - 2].kind == EDG_TOK_LPAREN && toks[rp - 3].is_id("release") &&
          (toks[rp - 4].kind == EDG_TOK_DOT || toks[rp - 4].kind == EDG_TOK_ARROW)) {
        out.push_back({buf.path, t.line, t.col, "misc-uniqueptr-reset-release",
                       "prefer 'unique_ptr<>' assignment over 'release' and 'reset'", {}, false});
      }
    }

    /* 19. misc-use-anonymous-namespace: static free function in .cc/.cpp */
    if (t.kind == EDG_TOK_LBRACE) { /* `namespace a::b {` keeps file scope */
      size_t p = i;
      while (p > 0 && (toks[p - 1].kind == EDG_TOK_COLON_COLON ||
                       (toks[p - 1].kind == EDG_TOK_IDENTIFIER && !toks[p - 1].is_id("namespace")))) {
        --p;
      }
      /* An anonymous namespace is where the check wants them. */
      scopes.push_back(p > 0 && p < i && toks[p - 1].is_id("namespace"));
    } else if (t.kind == EDG_TOK_RBRACE && !scopes.empty()) {
      scopes.pop_back();
    }
    if (do_anon_ns && !is_header && t.is_id("static") && i + 3 < n &&
        std::find(scopes.begin(), scopes.end(), false) == scopes.end()) {
      size_t j = i + 1;
      while (j < n && (toks[j].kind == EDG_TOK_LT || toks[j].kind == EDG_TOK_GT ||
                       toks[j].kind == EDG_TOK_GT_GT || toks[j].kind == EDG_TOK_COMMA ||
                       toks[j].is_id("inline") || toks[j].is_id("constexpr") ||
                       toks[j].is_id("const") || toks[j].kind == EDG_TOK_IDENTIFIER ||
                       toks[j].kind == EDG_TOK_STAR || toks[j].kind == EDG_TOK_AMP ||
                       toks[j].kind == EDG_TOK_COLON_COLON)) {
        ++j;
      }
      if (j < n && toks[j].kind == EDG_TOK_LPAREN && toks[j - 1].kind == EDG_TOK_IDENTIFIER) {
        size_t rp = find_matching(toks, j);
        if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_LBRACE) {
          out.push_back({buf.path, toks[j - 1].line, toks[j - 1].col, "misc-use-anonymous-namespace",
                         "function '" + toks[j - 1].text +
                             "' declared 'static', move to anonymous namespace instead",
                         {}, false});
        }
      }
    }

    /* 24. readability-container-contains: `c.find(x) != c.end()` or `c.count(x) > 0` */
    if (do_contains && (edg_tidy_cxx_year == 0 || edg_tidy_cxx_year >= 2020) && (t.is_id("find") || t.is_id("count")) && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n) {
        if (t.is_id("find") &&
            (toks[rp + 1].kind == EDG_TOK_EXCLAIM_EQ || toks[rp + 1].kind == EDG_TOK_EQ_EQ) &&
            rp + 4 < n && toks[rp + 4].is_id("end")) {
          out.push_back({buf.path, t.line, t.col, "readability-container-contains",
                         "use 'contains' to check for membership", {}, false});
        } else if (t.is_id("count") &&
                   (toks[rp + 1].kind == EDG_TOK_GT || toks[rp + 1].kind == EDG_TOK_EXCLAIM_EQ ||
                    toks[rp + 1].kind == EDG_TOK_EQ_EQ) &&
                   toks[rp + 2].text == "0") {
          out.push_back({buf.path, t.line, t.col, "readability-container-contains",
                         "use 'contains' to check for membership", {}, false});
        }
      }
    }

    /* 25. readability-implicit-bool-conversion: `bool b = 0;` / `bool b = 1;` / `int i = true;` */
    if (do_imp_bool && i + 3 < n && toks[i + 1].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 2].kind == EDG_TOK_ASSIGN) {
      if (t.is_id("bool") && (toks[i + 3].text == "0" || toks[i + 3].text == "1") &&
          (i + 4 >= n || toks[i + 4].kind == EDG_TOK_SEMI)) {
        out.push_back({buf.path, toks[i + 3].line, toks[i + 3].col,
                       "readability-implicit-bool-conversion",
                       "implicit conversion 'int' -> 'bool'", {}, false});
      } else if ((t.is_id("int") || t.is_id("long") || t.is_id("short")) &&
                 (toks[i + 3].is_id("true") || toks[i + 3].is_id("false")) &&
                 (i + 4 >= n || toks[i + 4].kind == EDG_TOK_SEMI)) {
        out.push_back({buf.path, toks[i + 3].line, toks[i + 3].col,
                       "readability-implicit-bool-conversion",
                       "implicit conversion 'bool' -> '" + t.text + "'", {}, false});
      }
    }

    /* 26. bugprone-redundant-branch-condition: `if (cond) { if (cond) ... }` */
    if (do_red_br && t.is_id("if") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n) {
        std::string cond1;
        for (size_t k = i + 2; k < rp; ++k) cond1 += toks[k].text + " ";
        size_t b = rp + 1;
        if (toks[b].kind == EDG_TOK_LBRACE && b + 1 < n) ++b;
        if (b + 1 < n && toks[b].is_id("if") && toks[b + 1].kind == EDG_TOK_LPAREN) {
          size_t rp2 = find_matching(toks, b + 1);
          if (rp2 != std::string::npos) {
            std::string cond2;
            for (size_t k = b + 2; k < rp2; ++k) cond2 += toks[k].text + " ";
            if (!cond1.empty() && cond1 == cond2) {
              out.push_back({buf.path, toks[b].line, toks[b].col,
                             "bugprone-redundant-branch-condition",
                             "redundant condition; already checked in outer 'if'", {}, false});
            }
          }
        }
      }
    }

    /* 27. bugprone-signal-handler: signal(SIG..., handler) */
    if (do_sig_hdl && t.is_id("signal") && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_IDENTIFIER && toks[i + 2].text.rfind("SIG", 0) == 0 &&
        toks[i + 3].kind == EDG_TOK_COMMA && toks[i + 4].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 4].text != "SIG_DFL" && toks[i + 4].text != "SIG_IGN") {
      const std::string &hname = toks[i + 4].text;
      /* Check if handler body calls non-async-signal-safe functions */
      for (size_t k = 0; k + 3 < n; ++k) {
        if (toks[k].text == hname && toks[k + 1].kind == EDG_TOK_LPAREN) {
          size_t hrp = find_matching(toks, k + 1);
          if (hrp != std::string::npos && hrp + 1 < n && toks[hrp + 1].kind == EDG_TOK_LBRACE) {
            size_t hrb = find_matching(toks, hrp + 1);
            if (hrb == std::string::npos) continue;
            for (size_t m = hrp + 2; m < hrb; ++m) {
              if ((toks[m].is_id("printf") || toks[m].is_id("fprintf") ||
                   toks[m].is_id("malloc") || toks[m].is_id("free") ||
                   toks[m].is_id("exit")) &&
                  m + 1 < hrb && toks[m + 1].kind == EDG_TOK_LPAREN) {
                out.push_back({buf.path, toks[m].line, toks[m].col, "bugprone-signal-handler",
                               "standard function '" + toks[m].text + "' may not be asynchronous-safe; calling it from a signal handler may be dangerous",
                               {}, false});
                break;
              }
            }
          }
        }
      }
    }

    /* 28. bugprone-suspicious-memory-comparison, for a file that does not
       compile: the types are not known, so any `memcmp(&a, ...)`. */
    if (by_token(filter, "bugprone-suspicious-memory-comparison") && t.is_id("memcmp") && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_AMP) {
      out.push_back({buf.path, t.line, t.col, "bugprone-suspicious-memory-comparison",
                     "comparing object representation of struct/object with memcmp may compare uninitialized padding bytes",
                     {}, false});
    }

    /* 29. bugprone-switch-missing-default-case */
    if (do_sw_def && t.is_id("switch") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_LBRACE) {
        size_t rb = find_matching(toks, rp + 1);
        if (rb != std::string::npos) {
          bool has_default = false;
          int nested_sw = 0;
          for (size_t k = rp + 2; k < rb; ++k) {
            if (toks[k].kind == EDG_TOK_LBRACE) ++nested_sw;
            else if (toks[k].kind == EDG_TOK_RBRACE && nested_sw > 0) --nested_sw;
            else if (nested_sw == 0 && toks[k].is_id("default") &&
                     k + 1 < rb && toks[k + 1].kind == EDG_TOK_COLON) {
              has_default = true;
              break;
            }
          }
          if (!has_default) {
            out.push_back({buf.path, t.line, t.col, "bugprone-switch-missing-default-case",
                           "switching on non-enum/unhandled value without default case may not cover all cases",
                           {}, false});
          }
        }
      }
    }

    /* 30. bugprone-unhandled-self-assignment: operator=(const T &rhs) { ... } without `this` guard */
    if (do_self_asgn && t.is_id("operator") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_ASSIGN && toks[i + 2].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 2);
      if (rp != std::string::npos && rp + 1 < n) {
        size_t lb = rp + 1;
        while (lb < n && (toks[lb].is_id("noexcept") || toks[lb].is_id("override"))) ++lb;
        if (lb < n && toks[lb].kind == EDG_TOK_LBRACE) {
          size_t rb = find_matching(toks, lb);
          if (rb != std::string::npos) {
            bool has_guard = false;
            bool has_delete_or_free = false;
            for (size_t k = lb + 1; k < rb; ++k) {
              if ((toks[k].is_id("this") && k + 1 < rb &&
                   (toks[k + 1].kind == EDG_TOK_EQ_EQ || toks[k + 1].kind == EDG_TOK_EXCLAIM_EQ)) ||
                  toks[k].is_id("swap")) {
                has_guard = true;
              }
              if (toks[k].is_id("delete") || toks[k].is_id("free") || toks[k].is_id("new")) {
                has_delete_or_free = true;
              }
            }
            /* Copy assignment only: a by-value parameter is already a copy. */
            bool reference = false;
            std::string type; /* the class, as the parameter names it */
            for (size_t k = i + 3; k < rp; ++k) {
              if (toks[k].kind == EDG_TOK_AMP && !reference && k > i + 3) type = toks[k - 1].text;
              reference = reference || toks[k].kind == EDG_TOK_AMP;
            }
            /* Copy-and-swap or copy-and-move: the body makes its own copy. */
            for (size_t k = lb + 1; k + 1 < rb; ++k) {
              if (toks[k].text == type && (toks[k + 1].kind == EDG_TOK_IDENTIFIER ||
                                           toks[k + 1].kind == EDG_TOK_LPAREN || toks[k + 1].kind == EDG_TOK_LBRACE)) {
                has_guard = true;
              }
            }
            if (!has_guard && reference) {
              auto reports = [&](const char *name, bool def) {
                return has_delete_or_free || !option_exact(name, "WarnOnlyIfThisHasSuspiciousField", def);
              };
              const bool mine = reports("bugprone-unhandled-self-assignment", true);
              const bool cert = reports("cert-oop54-cpp", false);
              if (mine || cert) {
                Diagnostic d{buf.path, t.line, t.col, "bugprone-unhandled-self-assignment",
                             "operator=() does not handle self-assignment properly", {}, false};
                if (!cert) d.not_alias = "cert-oop54-cpp";
                if (!mine) d.only_alias = "cert-oop54-cpp";
                out.push_back(std::move(d));
              }
            }
          }
        }
      }
    }

    /* 31. cppcoreguidelines-avoid-do-while */
    if (do_do_while && t.is_id("do") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LBRACE) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-avoid-do-while",
                     "avoid do-while loops", {}, false});
    }

    /* 32. hicpp-no-assembler */
    if (do_no_asm && (t.is_id("asm") || t.is_id("__asm__") || t.is_id("__asm"))) {
      const size_t at = asm_site(toks, i);
      if (at != std::string::npos) {
        out.push_back({buf.path, toks[at].line, toks[at].col, "hicpp-no-assembler",
                       "do not use inline assembler in safety-critical code", {}, false});
      }
    }

    /* 33. cert-msc50-cpp: std::rand() / rand() */
    if (do_msc50 && t.is_id("rand") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW))) {
      out.push_back({buf.path, t.line, t.col, "cert-msc50-cpp",
                     "rand() has limited randomness; use C++11 random library instead", {}, false});
    }

    /* 34. cert-msc51-cpp: srand(const) or mt19937 rng(const) */
    if (do_msc51) {
      if (t.is_id("srand") && i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
          toks[i + 2].kind == EDG_TOK_NUMBER && toks[i + 3].kind == EDG_TOK_RPAREN) {
        const size_t from = i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].text == "std" ? i - 2 : i;
        out.push_back({buf.path, toks[from].line, toks[from].col, "cert-msc51-cpp",
                       "random number generator seeded with a constant value will generate a predictable sequence of values",
                       {}, false});
      } else if ((t.is_id("mt19937") || t.is_id("mt19937_64") || t.is_id("default_random_engine")) &&
                 i + 4 < n && toks[i + 1].kind == EDG_TOK_IDENTIFIER &&
                 toks[i + 2].kind == EDG_TOK_LPAREN && toks[i + 3].kind == EDG_TOK_NUMBER &&
                 toks[i + 4].kind == EDG_TOK_RPAREN) {
        out.push_back({buf.path, toks[i + 1].line, toks[i + 1].col, "cert-msc51-cpp",
                       "random number generator seeded with a constant value will generate a predictable sequence of values",
                       {}, false});
      }
    }

    /* 36. cert-err34-c: atoi and friends, and `scanf` reading a number */
    if (do_err34 && t.kind == EDG_TOK_IDENTIFIER && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW))) {
      std::string what, instead;
      if (t.text == "atoi" || t.text == "atol") {
        what = "an integer value", instead = "strtol";
      } else if (t.text == "atoll") {
        what = "an integer value", instead = "strtoll";
      } else if (t.text == "atof") {
        what = "a floating-point value", instead = "strtod";
      } else if (t.text == "scanf" || t.text == "sscanf" || t.text == "fscanf" || t.text == "vscanf" ||
                 t.text == "vsscanf" || t.text == "vfscanf") {
        /* The format is the first string literal of the call that has a `%`. */
        const size_t close = find_matching(toks, i + 1);
        std::string format;
        for (size_t k = i + 2; close != std::string::npos && k < close && format.empty(); ++k) {
          if (toks[k].kind == EDG_TOK_STRING && toks[k].text.find('%') != std::string::npos) format = toks[k].text;
        }
        for (size_t p = format.find('%'); p != std::string::npos && what.empty(); p = format.find('%', p + 1)) {
          size_t q = p + 1;
          if (q < format.size() && format[q] == '%') { p = q; continue; }
          const bool skipped = q < format.size() && format[q] == '*';
          while (q < format.size() && (format[q] == '*' || isdigit((unsigned char)format[q]))) ++q;
          std::string size;
          while (q < format.size() && strchr("hljztL", format[q]) != nullptr) size += format[q++];
          if (skipped || q >= format.size()) continue;
          const bool wide = size == "ll" || size == "j";
          if (strchr("di", format[q]) != nullptr) {
            what = "an integer value", instead = wide ? "strtoll" : "strtol";
          } else if (strchr("uoxX", format[q]) != nullptr) {
            what = "an unsigned integer value", instead = wide ? "strtoull" : "strtoul";
          } else if (strchr("aAeEfFgG", format[q]) != nullptr) {
            what = "a floating-point value", instead = size == "L" ? "strtold" : size == "l" ? "strtod" : "strtof";
          }
        }
      }
      if (!what.empty()) {
        size_t from = i;
        if (from > 0 && toks[from - 1].kind == EDG_TOK_COLON_COLON) {
          from -= from > 1 && toks[from - 2].is_id("std") ? 2 : 1;
        }
        out.push_back({buf.path, toks[from].line, toks[from].col, "cert-err34-c",
                       "'" + t.text + "' used to convert a string to " + what +
                           ", but function will not report conversion errors; consider using '" + instead +
                           "' instead",
                       {}, false});
      }
    }

    /* 37. cert-flp30-c: a floating-point induction variable, in a `for` whose
       increment names a variable declared with a floating type. */
    if (do_flp30 && t.is_id("for") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      const size_t close = find_matching(toks, i + 1);
      int semis = 0;
      for (size_t j = i + 2; close != std::string::npos && j < close; ++j) {
        if (toks[j].kind == EDG_TOK_LPAREN) {
          j = find_matching(toks, j);
          if (j == std::string::npos) break;
        } else if (toks[j].kind == EDG_TOK_SEMI && ++semis == 2) {
          for (size_t k = j + 1; k < close; ++k) {
            if (toks[k].kind != EDG_TOK_IDENTIFIER || !floating.count(toks[k].text)) continue;
            /* Reported where the increment starts. */
            out.push_back({buf.path, toks[j + 1].line, toks[j + 1].col, "cert-flp30-c",
                           "loop induction expression should not have floating-point type", {}, false});
            break;
          }
          break;
        }
      }
    }
  }

  /* readability-function-size */
  for (const FunctionSpan &f : do_fn_size ? function_definitions(toks) : std::vector<FunctionSpan>()) {
    const size_t i = f.open, rp = f.close, lb = f.body, rb = f.end;
    const Tok &name = toks[f.name];
    int commas = 0;
    int angle = 0;
    for (size_t k = i + 1; k < rp; ++k) {
      if (toks[k].kind == EDG_TOK_LT) ++angle;
      else if (toks[k].kind == EDG_TOK_GT && angle > 0) --angle;
      else if (toks[k].kind == EDG_TOK_COMMA && angle == 0) ++commas;
    }
    int stmts = 0;
    for (size_t k = lb + 1; k < rb; ++k) {
      if (toks[k].kind == EDG_TOK_SEMI) ++stmts;
    }
    const char *fs = "readability-function-size";
    /* A constructor's initializers are statements too, as clang counts. */
    if (option_bool(fs, "CountMemberInitAsStmt", true)) stmts += member_initializers(toks, rp, lb);
    /* As clang-tidy: parameters and lines have no limit unless an option sets one. */
    const long long params = rp == i + 1 || (rp == i + 2 && toks[i + 1].is_id("void")) ? 0 : commas + 1;
    auto over = [&](const char *option, long long def, long long value) {
      const long long limit = option_int(fs, option, def);
      return limit >= 0 && value > limit;
    };
    const BodyCounts counts = body_counts(toks, lb, rb);
    if (over("BranchThreshold", -1, counts.branches) || over("VariableThreshold", -1, counts.variables) ||
        over("NestingThreshold", -1, counts.nesting) || over("ParameterThreshold", -1, params) ||
        over("StatementThreshold", 800, stmts) || over("LineThreshold", -1, toks[rb].line - toks[lb].line)) {
      out.push_back({buf.path, name.line, name.col, "readability-function-size",
                     "function '" + name.text + "' exceeds recommended size/complexity thresholds", {}, false});
    }
  }
}

/* ---- Wave 5 ---- */

/* True if a string literal has a `\0` / `\x00` escape, which truncates a
   std::string built from it. */
bool has_embedded_nul(const std::string &lit) {
  if (lit.find('R') < lit.find('"')) return false; /* raw string */
  for (size_t i = 0; i + 1 < lit.size(); ++i) {
    if (lit[i] != '\\') continue;
    size_t j = i + 1;
    if (lit[j] == 'x') {
      size_t k = ++j;
      while (k < lit.size() && lit[k] == '0') ++k;
      if (k > j && !std::isxdigit(static_cast<unsigned char>(lit[k]))) return true;
    } else if (lit[j] >= '0' && lit[j] <= '7') {
      int value = 0;
      for (size_t k = j; k < j + 3 && k < lit.size() && lit[k] >= '0' && lit[k] <= '7'; ++k) {
        value = value * 8 + (lit[k] - '0');
      }
      if (value == 0) return true;
    }
    i = j; /* skip the escaped character */
  }
  return false;
}

/* Does the line hold unterminated bidirectional embeddings or isolates? */
bool has_unbalanced_bidi(const std::string &line) {
  int embed = 0, isolate = 0;
  for (size_t i = 0; i + 2 < line.size(); ++i) {
    if (static_cast<unsigned char>(line[i]) != 0xE2) continue;
    unsigned char b = line[i + 1], c = line[i + 2];
    if (b == 0x80 && (c == 0xAA || c == 0xAB || c == 0xAD || c == 0xAE)) ++embed;
    else if (b == 0x80 && c == 0xAC && embed > 0) --embed;
    else if (b == 0x81 && c >= 0xA6 && c <= 0xA8) ++isolate;
    else if (b == 0x81 && c == 0xA9 && isolate > 0) --isolate;
  }
  return embed > 0 || isolate > 0;
}

/* The functions clang-tidy's concurrency-mt-unsafe knows, by FunctionSet. */
static std::unordered_set<std::string> thread_unsafe_functions(const std::string &set) {
  static const char *const kPosix =
      "asctime basename catgets ctime dirname dlerror drand48 endgrent endpwent endutxent ftw getc_unlocked "
      "getchar_unlocked getdate getenv getgrent getgrgid getgrnam gethostent getlogin getnetbyaddr "
      "getnetbyname getnetent getopt getprotobyname getprotobynumber getprotoent getpwent getpwnam getpwuid "
      "getservbyname getservbyport getservent getutxent getutxid getutxline gmtime hcreate hdestroy hsearch "
      "inet_ntoa l64a localeconv localtime lrand48 mrand48 nftw nl_langinfo ptsname putc_unlocked "
      "putchar_unlocked putenv pututxline rand readdir setenv setgrent setpwent setutxent strerror "
      "strsignal strtok system ttyname unsetenv wcstombs wctomb ";
  static const char *const kGlibc =
      "exit "
      "argp_error argp_help argp_parse argp_state_help argp_usage asctime clearenv ctime cuserid drand48 "
      "ecvt endfsent endgrent endhostent endnetent endnetgrent endprotoent endpwent endservent endutent "
      "endutxent erand48 error_at_line fcloseall fcvt fgetgrent fgetpwent getchar_unlocked getdate getfsent "
      "getfsfile getfsspec getgrent getgrent_r getgrgid getgrnam gethostbyaddr gethostbyname gethostbyname2 "
      "gethostent getlogin getmntent getnetbyaddr getnetbyname getnetent getnetgrent getnetgrent_r getopt "
      "getopt_long getopt_long_only getpass getprotobyname getprotobynumber getprotoent getpwent getpwent_r "
      "getpwnam getpwuid getservbyname getservbyport getservent getutent getutent_r getutid getutid_r "
      "getutline getutline_r getutxent getutxid getutxline getwchar_unlocked glob glob64 gmtime hcreate "
      "hdestroy hsearch innetgr jrand48 l64a lcong48 localeconv localtime login login_tty logout logwtmp "
      "lrand48 mallinfo mallopt mblen mbrlen mbrtowc mbsnrtowcs mbsrtowcs mbtowc mcheck mprobe mrand48 "
      "mtrace muntrace nrand48 ptsname putchar_unlocked putenv pututline pututxline putwchar_unlocked qecvt "
      "qfcvt register_printf_function seed48 setenv setfsent setgrent sethostent sethostid setlocale "
      "setlogmask setnetent setnetgrent setprotoent setpwent setservent setutent setutxent siginterrupt "
      "sigpause sigprocmask sigsuspend sleep srand48 strsignal strtok tcflow tcsendbreak tmpnam ttyname "
      "unsetenv updwtmp utmpname utmpxname valloc vlimit wcrtomb wcsnrtombs wcsrtombs wctomb wordexp ";
  std::unordered_set<std::string> out;
  auto add = [&](const char *list) {
    std::istringstream in(list);
    for (std::string name; in >> name;) out.insert(name);
  };
  if (set != "glibc") add(kPosix);
  if (set != "posix") add(kGlibc);
  return out;
}

void check_wave5_rules(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       bool is_cpp,
                       const CheckFilter &filter,
                       std::vector<Diagnostic> &out) {
  const bool do_nested = filter.is_enabled("readability-avoid-nested-conditional-operator");
  const bool do_uncond_pp = filter.is_enabled("readability-avoid-unconditional-preprocessor-if");
  const bool do_void_ret = filter.is_enabled("readability-avoid-return-with-void-value");
  const bool void_ret_strict = option_bool("readability-avoid-return-with-void-value", "StrictMode", true);
  const bool do_index = filter.is_enabled("readability-misplaced-array-index");
  const bool do_subscript = is_cpp && filter.is_enabled("readability-simplify-subscript-expr");
  const bool do_del_rel = is_cpp && filter.is_enabled("readability-uniqueptr-delete-release");
  const bool do_alias = is_cpp && filter.is_enabled("misc-unused-alias-decls");
  const bool do_noncopy = filter.is_enabled("misc-non-copyable-objects");
  const bool do_bidi = filter.is_enabled("misc-misleading-bidirectional");
  const bool do_realloc = filter.is_enabled("bugprone-suspicious-realloc-usage");
  const bool do_nul = is_cpp && filter.is_enabled("bugprone-string-literal-with-embedded-nul");
  const bool do_uptr_arr = is_cpp && filter.is_enabled("bugprone-unique-ptr-array-mismatch");
  const bool do_sptr_arr = is_cpp && filter.is_enabled("bugprone-shared-ptr-array-mismatch");
  const bool do_strlen = filter.is_enabled("bugprone-misplaced-operator-in-strlen-in-alloc");
  const bool do_alloc_arith = filter.is_enabled("bugprone-misplaced-pointer-arithmetic-in-alloc");
  const bool do_unsafe = filter.is_enabled("bugprone-unsafe-functions");
  const bool do_setjmp = is_cpp && filter.is_enabled("cert-err52-cpp");
  const bool do_std_ns = is_cpp && filter.is_enabled("cert-dcl58-cpp");
  const bool do_coro = is_cpp && filter.is_enabled("cppcoreguidelines-avoid-capturing-lambda-coroutines");
  const bool explicit_object_ok =
      option_bool("cppcoreguidelines-avoid-capturing-lambda-coroutines", "AllowExplicitObjectParameters", false);
  const bool do_ns_comment = is_cpp && filter.is_enabled("google-readability-namespace-comments");
  const bool do_gtest = is_cpp && filter.is_enabled("google-readability-avoid-underscore-in-googletest-name");

  const bool do_alloc_const = is_cpp && filter.is_enabled("portability-std-allocator-const");
  const bool do_mt = filter.is_enabled("concurrency-mt-unsafe");
  const bool do_cancel = filter.is_enabled("concurrency-thread-canceltype-asynchronous");
  const bool do_anon_static = is_cpp && filter.is_enabled("readability-static-definition-in-anonymous-namespace");
  const std::unordered_set<std::string> thread_unsafe =
      do_mt ? thread_unsafe_functions(option_string("concurrency-mt-unsafe", "FunctionSet", "any"))
            : std::unordered_set<std::string>();

  const size_t n = toks.size();
  const bool default_unsafe = !do_unsafe || option_bool("bugprone-unsafe-functions", "ReportDefaultFunctions", true);
  const bool more_unsafe = !do_unsafe || option_bool("bugprone-unsafe-functions", "ReportMoreUnsafeFunctions", true);
  std::vector<std::vector<std::string>> custom_unsafe;
  if (do_unsafe) {
    custom_unsafe = option_records("bugprone-unsafe-functions", "CustomFunctions");
  }
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto id = [&](size_t i, const char *s) { return i < n && toks[i].is_id(s); };
  const auto report = [&](const Tok &t, const char *check, std::string msg) {
    out.push_back({buf.path, t.line, t.col, check, std::move(msg), {}, false});
  };
  const auto is_open = [](int k) {
    return k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE || k == EDG_TOK_LBRACKET;
  };
  const auto is_close = [](int k) {
    return k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACE || k == EDG_TOK_RBRACKET;
  };
  /* A `[` that starts a lambda, as opposed to a subscript or an attribute. */
  const auto is_lambda_intro = [&](size_t i) {
    if (!is_cpp || kind(i) != EDG_TOK_LBRACKET || kind(i + 1) == EDG_TOK_LBRACKET) return false;
    if (i == 0) return true;
    const Tok &p = toks[i - 1];
    if (p.kind == EDG_TOK_IDENTIFIER) return p.text == "return" || p.text == "co_return";
    return p.kind != EDG_TOK_RPAREN && p.kind != EDG_TOK_RBRACKET &&
           p.kind != EDG_TOK_LBRACKET && p.kind != EDG_TOK_STRING;
  };
  /* Body `{` of the lambda whose intro is at `i`, or npos. */
  const auto lambda_body = [&](size_t i) -> size_t {
    size_t j = find_matching(toks, i);
    if (j == std::string::npos) return j;
    for (++j; j < n; ++j) {
      if (kind(j) == EDG_TOK_LBRACE) return j;
      if (kind(j) == EDG_TOK_LPAREN) {
        j = find_matching(toks, j);
        if (j == std::string::npos) return j;
      } else if (kind(j) == EDG_TOK_SEMI || is_close(kind(j))) {
        break;
      }
    }
    return std::string::npos;
  };

  /* Names of variables declared with one of the given standard class templates
     or plain types: `name<...> [*&] var` and `name [*&] var`. */
  std::unordered_set<std::string> containers, unique_ptrs, files, subscriptable;
  const std::vector<std::string> subscript_types =
      do_subscript ? option_list("readability-simplify-subscript-expr", "Types", "") : std::vector<std::string>();
  for (size_t i = 0; i + 1 < n; ++i) {
    if (kind(i) != EDG_TOK_IDENTIFIER) continue;
    const std::string &s = toks[i].text;
    std::unordered_set<std::string> *set = nullptr;
    if (!subscript_types.empty() && names_class(subscript_types, s)) set = &subscriptable;
    else if (s == "string" || s == "wstring" || s == "string_view" || s == "vector" ||
        s == "array" || s == "span") set = &containers;
    else if (s == "unique_ptr") set = &unique_ptrs;
    else if (s == "FILE") set = &files;
    if (!set) continue;
    size_t j = i + 1;
    if (kind(j) == EDG_TOK_LT) {
      int depth = 0;
      for (; j < n && kind(j) != EDG_TOK_SEMI; ++j) {
        if (kind(j) == EDG_TOK_LT) ++depth;
        else if (kind(j) == EDG_TOK_GT) --depth;
        else if (kind(j) == EDG_TOK_GT_GT) depth -= 2;
        if (depth <= 0) break;
      }
      ++j;
    }
    bool pointer = false;
    while (kind(j) == EDG_TOK_STAR || kind(j) == EDG_TOK_AMP || id(j, "const")) {
      pointer = pointer || kind(j) == EDG_TOK_STAR;
      ++j;
    }
    if (kind(j) != EDG_TOK_IDENTIFIER) continue;
    if (set == &files && !pointer) {
      if (do_noncopy && !id(i ? i - 1 : n, "typedef")) {
        report(toks[j], "misc-non-copyable-objects",
               "'" + toks[j].text + "' declared as type 'FILE', which is unsafe to copy; did you mean 'FILE *'?");
      }
    } else {
      set->insert(toks[j].text);
    }
  }

  const bool libc_alloca = buf.text.find("<alloca.h>") != std::string::npos ||
                           buf.text.find("<stdlib.h>") != std::string::npos ||
                           buf.text.find("<cstdlib>") != std::string::npos;
  /* `open` `new T[...]` `close`, with no deleter after it. */
  std::unordered_set<std::string> scalar_uptrs, scalar_sptrs;
  const auto array_new = [&](size_t open, bool unique) {
    if (!(unique ? do_uptr_arr : do_sptr_arr) || !id(open + 1, "new")) return;
    const size_t close = find_matching(toks, open);
    size_t k = open + 2;
    while (kind(k) == EDG_TOK_IDENTIFIER || kind(k) == EDG_TOK_COLON_COLON) ++k;
    if (close == std::string::npos || kind(k) != EDG_TOK_LBRACKET) return;
    for (size_t c = open + 1; c < close; ++c) {
      if (is_open(kind(c))) {
        c = find_matching(toks, c);
        if (c == std::string::npos) return;
      } else if (kind(c) == EDG_TOK_COMMA) {
        return;
      }
    }
    report(toks[open + 1], unique ? "bugprone-unique-ptr-array-mismatch" : "bugprone-shared-ptr-array-mismatch",
           std::string(unique ? "unique" : "shared") + " pointer to non-array is initialized with array");
  };
  std::unordered_set<size_t> nested_reported;
  /* The namespaces and classes around each token, and what they declare. */
  std::vector<std::string> scopes;
  std::unordered_set<std::string> own_functions;
  const auto own = [&](const std::string &name) {
    for (const std::string &scope : scopes) {
      if (!scope.empty() && own_functions.count(scope + "::" + name)) return true;
    }
    return false;
  };
  std::string opening;
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (do_mt) {
      if ((t.text == "namespace" || t.text == "class" || t.text == "struct") && kind(i + 1) == EDG_TOK_IDENTIFIER &&
          (kind(i + 2) == EDG_TOK_LBRACE || kind(i + 2) == EDG_TOK_COLON)) {
        opening = toks[i + 1].text;
      } else if (t.kind == EDG_TOK_LBRACE) {
        scopes.push_back(opening);
        opening.clear();
      } else if (t.kind == EDG_TOK_RBRACE && !scopes.empty()) {
        scopes.pop_back();
      } else if (t.kind == EDG_TOK_SEMI) {
        opening.clear();
      }
      /* `type name(` directly in such a block declares it. */
      if (t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN && i > 0 && !scopes.empty() &&
          !scopes.back().empty() && !id(i - 1, "return") &&
          (kind(i - 1) == EDG_TOK_IDENTIFIER || kind(i - 1) == EDG_TOK_STAR || kind(i - 1) == EDG_TOK_AMP)) {
        own_functions.insert(scopes.back() + "::" + t.text);
      }
    }

    if (do_alloc_const && (t.is_id("vector") || t.is_id("deque") || t.is_id("list") || t.is_id("set") || t.is_id("multiset") ||
                           t.is_id("unordered_set")) &&
        kind(i + 1) == EDG_TOK_LT && id(i + 2, "const")) {
      /* `const T *` is a pointer to const, which an allocator takes. */
      size_t j = i + 3;
      bool pointer = false;
      for (int depth = 1; j < n && depth > 0 && kind(j) != EDG_TOK_SEMI; ++j) {
        if (kind(j) == EDG_TOK_LT) ++depth;
        else if (kind(j) == EDG_TOK_GT) --depth;
        else if (kind(j) == EDG_TOK_GT_GT) depth -= 2;
        else if (depth == 1 && kind(j) == EDG_TOK_STAR) pointer = !id(j + 1, "const");
      }
      if (!pointer) {
        report(toks[qualified_start(toks, i)], "portability-std-allocator-const",
               "container using std::allocator<const T> is a deprecated libc++ extension; remove const for compatibility with other standard libraries");
      }
    }

    if (do_mt && t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN) {
      size_t s = i;
      if (s >= 1 && kind(s - 1) == EDG_TOK_COLON_COLON) s -= (s >= 2 && id(s - 2, "std")) ? 2 : 1;
      const bool member_or_decl =
          s > 0 && (kind(s - 1) == EDG_TOK_DOT || kind(s - 1) == EDG_TOK_ARROW ||
                    kind(s - 1) == EDG_TOK_STAR ||
                    (kind(s - 1) == EDG_TOK_IDENTIFIER && !id(s - 1, "return")));
      if (!member_or_decl && thread_unsafe.count(t.text) && !(s == i && own(t.text))) {
        report(toks[s], "concurrency-mt-unsafe", "function is not thread safe");
      }
    }

    size_t first_arg = i + 2;
    while (kind(first_arg) == EDG_TOK_LPAREN) ++first_arg;
    if (do_cancel && t.is_id("pthread_setcanceltype") && kind(i + 1) == EDG_TOK_LPAREN &&
        id(first_arg, "PTHREAD_CANCEL_ASYNCHRONOUS")) {
      report(i > 0 && kind(i - 1) == EDG_TOK_COLON_COLON ? toks[i - 1] : t, "concurrency-thread-canceltype-asynchronous",
             "the cancel type for a pthread should not be 'PTHREAD_CANCEL_ASYNCHRONOUS'");
    }

    /* `static` directly inside an anonymous namespace. */
    if (do_anon_static && t.is_id("namespace") && kind(i + 1) == EDG_TOK_LBRACE) {
      size_t end = find_matching(toks, i + 1);
      for (size_t j = i + 2; end != std::string::npos && j < end; ++j) {
        if (kind(j) == EDG_TOK_LBRACE) {
          j = find_matching(toks, j);
          if (j == std::string::npos) break;
          continue;
        }
        if (!id(j, "static")) continue;
        size_t e = j + 1;
        while (e < end && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LPAREN &&
               kind(e) != EDG_TOK_ASSIGN && kind(e) != EDG_TOK_LBRACE &&
               kind(e) != EDG_TOK_LBRACKET) ++e;
        if (e > j + 1 && kind(e - 1) == EDG_TOK_IDENTIFIER) {
          report(toks[e - 1], "readability-static-definition-in-anonymous-namespace",
                 "'" + toks[e - 1].text + "' is a static definition in anonymous namespace; static is redundant here");
        }
      }
    }

    if (do_nested && t.kind == EDG_TOK_QUESTION) {
      /* clang-tidy reports one nested conditional of each parent: the first of
         its condition and branches.  Here, the condition in parentheses. */
      bool found = false;
      if (kind(i - 1) == EDG_TOK_RPAREN) {
        size_t open = i - 1;
        for (int d = 0; open > 0; --open) {
          if (is_close(kind(open))) ++d;
          if (is_open(kind(open)) && --d == 0) break;
        }
        const bool whole = open > 0 && (kind(open - 1) == EDG_TOK_ASSIGN || kind(open - 1) == EDG_TOK_LPAREN ||
                                        kind(open - 1) == EDG_TOK_COMMA || kind(open - 1) == EDG_TOK_QUESTION ||
                                        kind(open - 1) == EDG_TOK_COLON || kind(open - 1) == EDG_TOK_SEMI ||
                                        kind(open - 1) == EDG_TOK_LBRACE || id(open - 1, "return"));
        while (kind(open + 1) == EDG_TOK_LPAREN) ++open;
        for (size_t j = open + 1, d = 0; whole && j + 1 < i; ++j) {
          if (is_open(kind(j))) ++d;
          else if (is_close(kind(j))) {
            if (d-- == 0) break;
          } else if (d == 0 && kind(j) == EDG_TOK_QUESTION) {
            found = true;
            nested_reported.insert(j);
            report(toks[open + 1], "readability-avoid-nested-conditional-operator",
                   "conditional operator is used as sub-expression of parent conditional operator, refrain from using nested conditional operators");
            break;
          }
        }
      }
      /* Look through the branches of this `?` for a directly nested one. */
      int depth = 0, skip_at = 0, colons = 1; /* the `:`s its own `?`s still expect */
      for (size_t j = i + 1; !found && j < n; ++j) {
        const int k = kind(j);
        if (depth == 0 && k == EDG_TOK_QUESTION) ++colons;
        if (depth == 0 && k == EDG_TOK_COLON && colons-- == 0) break; /* a parent's */
        if (is_open(k)) {
          ++depth;
          const bool call = k != EDG_TOK_LPAREN ||
                            (kind(j - 1) == EDG_TOK_IDENTIFIER && !id(j - 1, "return"));
          if (call && !skip_at) skip_at = depth;
        } else if (is_close(k)) {
          if (skip_at == depth) skip_at = 0;
          if (--depth < 0) break;
        } else if (depth == 0 && (k == EDG_TOK_SEMI || k == EDG_TOK_COMMA)) {
          break;
        } else if (k == EDG_TOK_QUESTION && !skip_at) {
          const size_t s = direct_operand_start(toks, j);
          /* The condition of another: that one is the parent's child. */
          bool condition = false;
          if (s != std::string::npos) {
            size_t e = j + 1;
            for (int d = 0; e < n; ++e) {
              if (is_open(kind(e))) ++d;
              else if (is_close(kind(e)) && d-- == 0) break;
            }
            while (kind(e + 1) == EDG_TOK_RPAREN) ++e;
            condition = e < n && s > 0 && kind(s - 1) == EDG_TOK_LPAREN && kind(e + 1) == EDG_TOK_QUESTION;
          }
          if (s != std::string::npos && !condition) {
            if (nested_reported.insert(j).second) {
              report(toks[s], "readability-avoid-nested-conditional-operator",
                     "conditional operator is used as sub-expression of parent conditional operator, refrain from using nested conditional operators");
            }
            break;
          }
        }
      }
    }

    /* A function definition returning plain `void`. */
    if (do_void_ret && t.is_id("void") && kind(i + 1) == EDG_TOK_IDENTIFIER) {
      size_t j = i + 1;
      while (kind(j + 1) == EDG_TOK_COLON_COLON && kind(j + 2) == EDG_TOK_IDENTIFIER) j += 2;
      if (kind(j + 1) == EDG_TOK_LPAREN) {
        size_t rp = find_matching(toks, j + 1);
        size_t b = rp == std::string::npos ? n : rp + 1;
        while (id(b, "const") || id(b, "noexcept") || id(b, "override") || id(b, "final")) ++b;
        size_t end = kind(b) == EDG_TOK_LBRACE ? find_matching(toks, b) : std::string::npos;
        for (size_t k = b + 1; end != std::string::npos && k < end; ++k) {
          size_t body = std::string::npos;
          if (is_lambda_intro(k)) {
            body = lambda_body(k);
          } else if (id(k, "class") || id(k, "struct")) {
            for (size_t m = k + 1; m < end && kind(m) != EDG_TOK_SEMI; ++m) {
              if (kind(m) == EDG_TOK_LBRACE) { body = m; break; }
              if (kind(m) == EDG_TOK_ASSIGN || kind(m) == EDG_TOK_RPAREN) break;
            }
          }
          if (body != std::string::npos) {
            size_t close = find_matching(toks, body);
            if (close == std::string::npos) break;
            k = close;
          } else if (id(k, "return") && kind(k + 1) != EDG_TOK_SEMI &&
                     (void_ret_strict || kind(k - 1) == EDG_TOK_LBRACE || kind(k - 1) == EDG_TOK_RBRACE ||
                      kind(k - 1) == EDG_TOK_SEMI)) {
            report(toks[k], "readability-avoid-return-with-void-value",
                   "return statement within a void function should not have a specified return value");
          }
        }
      }
    }

    /* `"abc"[i]` indexes the literal, as it should. */
    if (do_index && t.kind == EDG_TOK_NUMBER &&
        kind(i + 1) == EDG_TOK_LBRACKET && !id(i ? i - 1 : n, "operator")) {
      report(t, "readability-misplaced-array-index",
             "confusing array subscript expression, usually the index is inside the []");
    }

    if (do_subscript && t.kind == EDG_TOK_IDENTIFIER &&
        (subscript_types.empty() ? containers : subscriptable).count(t.text) &&
        kind(i + 1) == EDG_TOK_DOT && id(i + 2, "data") && kind(i + 3) == EDG_TOK_LPAREN &&
        kind(i + 4) == EDG_TOK_RPAREN && kind(i + 5) == EDG_TOK_LBRACKET) {
      report(toks[i + 2], "readability-simplify-subscript-expr",
             "accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'?");
    }

    if (do_del_rel && t.is_id("delete") && kind(i + 1) == EDG_TOK_IDENTIFIER &&
        unique_ptrs.count(toks[i + 1].text) && kind(i + 2) == EDG_TOK_DOT && id(i + 3, "release")) {
      report(t, "readability-uniqueptr-delete-release",
             option_bool("readability-uniqueptr-delete-release", "PreferResetCall", false)
                 ? "prefer 'reset()' to reset 'unique_ptr<>' objects"
                 : "prefer '= nullptr' to reset 'unique_ptr<>' objects");
    }

    if (do_alias && t.is_id("namespace") && kind(i + 1) == EDG_TOK_IDENTIFIER &&
        kind(i + 2) == EDG_TOK_ASSIGN && !is_header_path(buf.path)) {
      const std::string &name = toks[i + 1].text;
      bool used = false;
      for (size_t j = 0; j < n && !used; ++j) {
        used = j != i + 1 && toks[j].is_id(name.c_str());
      }
      if (!used) {
        report(toks[i + 1], "misc-unused-alias-decls",
               "namespace alias decl '" + name + "' is unused");
      }
    }

    if (do_noncopy && t.kind == EDG_TOK_STAR && i > 0 && kind(i + 1) == EDG_TOK_IDENTIFIER &&
        files.count(toks[i + 1].text) && kind(i + 2) != EDG_TOK_DOT && kind(i + 2) != EDG_TOK_ARROW &&
        kind(i + 2) != EDG_TOK_LPAREN && kind(i + 2) != EDG_TOK_LBRACKET) {
      const Tok &p = toks[i - 1];
      if (p.kind == EDG_TOK_ASSIGN || p.kind == EDG_TOK_LPAREN || p.kind == EDG_TOK_COMMA ||
          p.is_id("return")) {
        report(t, "misc-non-copyable-objects",
               "expression has opaque data structure type 'FILE'; type should only be used as a pointer and not dereferenced");
      }
    }

    /* p = realloc(p, n), unless p was saved in another variable first. */
    if (do_realloc && t.kind == EDG_TOK_ASSIGN && i > 0 && kind(i - 1) == EDG_TOK_IDENTIFIER) {
      size_t c = i + 1;
      while (id(c, "std") || kind(c) == EDG_TOK_COLON_COLON) ++c;
      /* Skip a C cast in front of the call. */
      if (kind(c) == EDG_TOK_LPAREN) {
        size_t rp = find_matching(toks, c);
        if (rp != std::string::npos) c = rp + 1;
      }
      if (id(c, "realloc") && kind(c + 1) == EDG_TOK_LPAREN &&
          id(c + 2, toks[i - 1].text.c_str()) && kind(c + 3) == EDG_TOK_COMMA) {
        bool saved = false;
        for (size_t j = 1; j + 1 < i && !saved; ++j) {
          saved = kind(j - 1) == EDG_TOK_ASSIGN && toks[j].is_id(toks[i - 1].text.c_str()) &&
                  kind(j + 1) == EDG_TOK_SEMI;
        }
        if (!saved) {
          report(toks[i + 1], "bugprone-suspicious-realloc-usage",
                 "'" + toks[i - 1].text + "' may be set to null if 'realloc' fails, which may result in a leak of the original buffer");
        }
      }
    }

    if (do_nul && (t.is_id("string") || t.is_id("string_view")) && kind(i + 1) == EDG_TOK_IDENTIFIER) {
      size_t v = i + 2;
      if (kind(v) == EDG_TOK_ASSIGN || kind(v) == EDG_TOK_LPAREN || kind(v) == EDG_TOK_LBRACE) ++v;
      if (kind(v) == EDG_TOK_STRING && has_embedded_nul(toks[v].text) &&
          (kind(v + 1) == EDG_TOK_SEMI || kind(v + 1) == EDG_TOK_RPAREN ||
           kind(v + 1) == EDG_TOK_RBRACE)) {
        report(toks[v], "bugprone-string-literal-with-embedded-nul",
               "truncated string literal with embedded NUL character");
      }
    }

    /* unique_ptr<T> p(new T[n]) without [] in the template argument. */
    const bool is_uptr = do_uptr_arr && t.is_id("unique_ptr");
    const bool is_sptr = do_sptr_arr && t.is_id("shared_ptr");
    if ((is_uptr || is_sptr) && kind(i + 1) == EDG_TOK_LT) {
      int depth = 0;
      bool array = false;
      size_t j = i + 1;
      for (; j < n && kind(j) != EDG_TOK_SEMI; ++j) {
        if (kind(j) == EDG_TOK_LT) ++depth;
        else if (kind(j) == EDG_TOK_GT) --depth;
        else if (kind(j) == EDG_TOK_GT_GT) depth -= 2;
        else if (kind(j) == EDG_TOK_LBRACKET) array = true;
        if (depth <= 0) break;
      }
      ++j;
      const bool member = kind(j) == EDG_TOK_IDENTIFIER && kind(j + 1) == EDG_TOK_SEMI;
      if (member && !array) (is_uptr ? scalar_uptrs : scalar_sptrs).insert(toks[j].text);
      while (!array) {
        if (kind(j) == EDG_TOK_IDENTIFIER) ++j;
        if (kind(j) == EDG_TOK_LPAREN || kind(j) == EDG_TOK_LBRACE) {
          array_new(j, is_uptr);
          j = find_matching(toks, j);
          if (j == std::string::npos) break;
          ++j;
        }
        if (kind(j) != EDG_TOK_COMMA || kind(j + 1) != EDG_TOK_IDENTIFIER) break;
        ++j;
      }
    }
    /* A constructor's initializer for such a member. */
    if (t.kind == EDG_TOK_IDENTIFIER && i > 0 && (toks[i - 1].text == ":" || kind(i - 1) == EDG_TOK_COMMA) &&
        kind(i + 1) == EDG_TOK_LPAREN) {
      if (scalar_uptrs.count(t.text)) array_new(i + 1, true);
      if (scalar_sptrs.count(t.text)) array_new(i + 1, false);
    }

    /* glibc's <stdlib.h> makes `alloca` a macro for a builtin, which neither
       check names. */
    const bool is_alloc_call =
        (t.is_id("malloc") || t.is_id("calloc") || (t.is_id("alloca") && !libc_alloca) || t.is_id("realloc")) &&
        kind(i + 1) == EDG_TOK_LPAREN;
    if (do_strlen && (is_alloc_call || t.is_id("new"))) {
      size_t open = i + 1;
      if (t.is_id("new")) {
        while (kind(open) == EDG_TOK_IDENTIFIER || kind(open) == EDG_TOK_COLON_COLON) ++open;
        if (kind(open) != EDG_TOK_LBRACKET) open = n;
      }
      size_t close = open < n ? find_matching(toks, open) : std::string::npos;
      for (size_t j = open + 1; close != std::string::npos && j < close; ++j) {
        if (!(id(j, "strlen") || id(j, "wcslen") || id(j, "strnlen")) || kind(j + 1) != EDG_TOK_LPAREN) continue;
        size_t rp = find_matching(toks, j + 1);
        /* strnlen's string is the first of two arguments. */
        size_t last = rp;
        if (rp != std::string::npos && id(j, "strnlen")) {
          for (size_t c = j + 2; c < rp; ++c) {
            if (is_open(kind(c))) {
              c = find_matching(toks, c);
              if (c == std::string::npos) break;
            } else if (kind(c) == EDG_TOK_COMMA) {
              last = c;
              break;
            }
          }
        }
        if (rp != std::string::npos && last >= j + 4 && kind(last - 2) == EDG_TOK_PLUS &&
            kind(last - 1) == EDG_TOK_NUMBER && toks[last - 1].text == "1") {
          report(t, "bugprone-misplaced-operator-in-strlen-in-alloc",
                 "addition operator is applied to the argument of " + toks[j].text + " instead of its result");
        }
      }
    }
    if (do_alloc_arith && (is_alloc_call || (t.is_id("new") && !(i > 0 && toks[i - 1].is_id("operator"))))) {
      size_t close = std::string::npos;
      size_t s = i;
      if (is_alloc_call) {
        close = find_matching(toks, i + 1);
        if (s >= 2 && kind(s - 1) == EDG_TOK_COLON_COLON && toks[s - 2].is_id("std")) s -= 2;
      } else {
        /* `new T[n]`, not inside parentheses of its own. */
        size_t j = i + 1;
        while (kind(j) == EDG_TOK_IDENTIFIER || kind(j) == EDG_TOK_COLON_COLON || kind(j) == EDG_TOK_STAR) ++j;
        if (kind(j) == EDG_TOK_LBRACKET) close = find_matching(toks, j);
      }
      if (close != std::string::npos) {
        /* The diagnostic starts at the cast in front of the call, if any. */
        if (s >= 2 && kind(s - 1) == EDG_TOK_RPAREN && kind(s - 2) == EDG_TOK_STAR) {
          while (s > 0 && kind(s) != EDG_TOK_LPAREN) --s;
        } else if (s >= 4 && kind(s - 1) == EDG_TOK_LPAREN && kind(s - 2) == EDG_TOK_GT) {
          size_t c = s - 2;
          while (c > 0 && kind(c) != EDG_TOK_LT) --c;
          if (c > 0 && (toks[c - 1].is_id("static_cast") || toks[c - 1].is_id("reinterpret_cast"))) {
            s = c - 1;
            ++close; /* the cast's own parenthesis */
          }
        }
        if (kind(close + 1) == EDG_TOK_PLUS || kind(close + 1) == EDG_TOK_MINUS) {
          report(toks[s], "bugprone-misplaced-pointer-arithmetic-in-alloc",
                 "arithmetic operation is applied to the result of " + (is_alloc_call ? t.text : "operator new[]") +
                     "() instead of its size-like argument");
        }
      }
    }

    /* A call of a free function (not a member and not a declaration of one),
       or its address. */
    if ((do_unsafe || do_setjmp) && t.kind == EDG_TOK_IDENTIFIER) {
      size_t p = i;
      std::string qualified = t.text;
      while (p >= 2 && kind(p - 1) == EDG_TOK_COLON_COLON && kind(p - 2) == EDG_TOK_IDENTIFIER) {
        p -= 2;
        qualified = toks[p].text + "::" + qualified;
      }
      if (p >= 1 && kind(p - 1) == EDG_TOK_COLON_COLON) --p;
      const bool called = kind(i + 1) == EDG_TOK_LPAREN &&
          (p == 0 || (kind(p - 1) != EDG_TOK_DOT && kind(p - 1) != EDG_TOK_ARROW &&
                      kind(p - 1) != EDG_TOK_STAR && kind(p - 1) != EDG_TOK_AMP &&
                      (kind(p - 1) != EDG_TOK_IDENTIFIER || id(p - 1, "return"))));
      const bool taken = p >= 1 && (kind(p - 1) == EDG_TOK_ASSIGN || kind(p - 1) == EDG_TOK_AMP) &&
                         (kind(i + 1) == EDG_TOK_SEMI || kind(i + 1) == EDG_TOK_COMMA ||
                          kind(i + 1) == EDG_TOK_RPAREN);
      if (do_unsafe && (called || taken)) {
        const bool in_std = qualified == t.text || qualified == "std::" + t.text;
        static const struct { const char *name, *why, *instead; bool more; } kUnsafe[] = {
            {"gets", "is insecure, was deprecated and removed in C11 and C++14", "fgets", false},
            {"asctime", "is not bounds-checking and non-reentrant", "strftime", false},
            {"asctime_r", "is not bounds-checking and non-reentrant", "strftime", false},
            {"rewind", "has no error detection", "fseek", false},
            {"setbuf", "has no error detection", "setvbuf", false},
            {"bcmp", "is deprecated", "memcmp", true},
            {"bcopy", "is deprecated", "memmove", true},
            {"bzero", "is deprecated", "memset", true},
            {"getpw", "is dangerous as it may overflow the provided buffer", "getpwuid", true},
            {"vfork", "is insecure as it can lead to denial of service situations in the parent process", "posix_spawn", true},
        };
        for (const auto &u : kUnsafe) {
          if (in_std && t.text == u.name && default_unsafe && (more_unsafe || !u.more)) {
            report(toks[p], "bugprone-unsafe-functions",
                   "function '" + t.text + "' " + u.why + "; '" + u.instead + "' should be used instead");
          }
        }
        /* CustomFunctions: `name[,replacement[,reason]]`, the name a regex. */
        for (const std::vector<std::string> &c : custom_unsafe) {
          const bool whole = c[0].find(':') != std::string::npos;
          if (!edg_tidy_regex_found(c[0].c_str(), (!whole ? t.text : c[0].compare(0, 2, "::") == 0 ? "::" + qualified : qualified).c_str())) continue;
          const std::string why = c.size() > 2 && !c[2].empty() ? c[2] : "is marked as unsafe";
          report(toks[p], "bugprone-unsafe-functions",
                 "function '" + t.text + "' " + why + "; " +
                     (c.size() > 1 && !c[1].empty() ? "'" + c[1] + "' should be used instead"
                                                    : "it should not be used"));
          break;
        }
      }
      if (called && do_setjmp && (t.text == "setjmp" || t.text == "longjmp")) {
        report(t, "cert-err52-cpp",
               "do not call '" + t.text + "'; consider using exception handling instead");
      }
    }

    /* Anything but an explicit specialization declared in namespace std or
       posix: each declaration directly in it, at its name. */
    if (do_std_ns && t.is_id("namespace") && (id(i + 1, "std") || id(i + 1, "posix"))) {
      size_t open = i + 2;
      if (kind(open) == EDG_TOK_COLON_COLON) {
        /* `namespace std::x` declares x in std. */
        report(toks[open + 1], "cert-dcl58-cpp", "modification of 'std' namespace can result in undefined behavior");
        continue;
      }
      while (open < n && (id(open, "__attribute__") || kind(open) == EDG_TOK_LBRACKET)) {
        const size_t group = kind(open) == EDG_TOK_LBRACKET ? open : open + 1;
        const size_t close = find_matching(toks, group);
        open = close == std::string::npos ? n : close + 1;
      }
      const size_t end = kind(open) == EDG_TOK_LBRACE ? find_matching(toks, open) : std::string::npos;
      for (size_t s = open + 1; end != std::string::npos && s < end;) {
        bool specialization = false;
        size_t e = s;
        while (id(e, "template") && kind(e + 1) == EDG_TOK_LT) {
          specialization = specialization || kind(e + 2) == EDG_TOK_GT;
          int depth = 0;
          for (++e; e < end; ++e) {
            if (kind(e) == EDG_TOK_LT) ++depth;
            else if (kind(e) == EDG_TOK_GT) --depth;
            else if (kind(e) == EDG_TOK_LPAREN) e = std::min(end, find_matching(toks, e));
            if (depth == 0) break;
          }
          ++e;
        }
        size_t name = std::string::npos, last = e;
        for (; e < end && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LBRACE; ++e) {
          if (kind(e) == EDG_TOK_IDENTIFIER && !id(e, "final")) last = e;
          const bool stops = kind(e) == EDG_TOK_LPAREN || kind(e) == EDG_TOK_ASSIGN ||
                             kind(e) == EDG_TOK_LBRACKET || kind(e) == EDG_TOK_COLON;
          if (stops && name == std::string::npos && !id(e - 1, "__attribute__")) name = last;
          if (kind(e) == EDG_TOK_LPAREN || kind(e) == EDG_TOK_LBRACKET) {
            const size_t close = find_matching(toks, e);
            if (close == std::string::npos) break;
            e = close;
          }
        }
        if (name == std::string::npos) name = id(s, "static_assert") ? s : last;
        if (!specialization && e > s && name < end) {
          report(toks[name], "cert-dcl58-cpp", "modification of 'std' namespace can result in undefined behavior");
        }
        if (kind(e) == EDG_TOK_LBRACE) e = find_matching(toks, e);
        if (e == std::string::npos) break;
        s = e + 1;
        while (s < end && kind(s) == EDG_TOK_SEMI) ++s;
      }
    }

    if (do_coro && is_lambda_intro(i) && kind(i + 1) != EDG_TOK_RBRACKET) {
      size_t body = lambda_body(i);
      /* `(this auto self, ...)` keeps the closure alive. */
      if (explicit_object_ok) {
        for (size_t j = i + 1; body != std::string::npos && j < body; ++j) {
          if (id(j, "this") && kind(j - 1) == EDG_TOK_LPAREN) body = std::string::npos;
        }
      }
      size_t end = body == std::string::npos ? body : find_matching(toks, body);
      for (size_t j = body + 1; end != std::string::npos && j < end; ++j) {
        if (is_lambda_intro(j)) {
          size_t inner = lambda_body(j);
          if (inner != std::string::npos) {
            size_t close = find_matching(toks, inner);
            if (close == std::string::npos) break;
            j = close;
            continue;
          }
        }
        if (id(j, "co_await") || id(j, "co_return") || id(j, "co_yield")) {
          report(t, "cppcoreguidelines-avoid-capturing-lambda-coroutines",
                 "coroutine lambda may cause use-after-free, avoid captures or ensure lambda closure object has guaranteed lifetime");
          break;
        }
      }
    }

    if (do_ns_comment && t.is_id("namespace") && !id(i ? i - 1 : n, "using")) {
      std::string name;
      size_t j = i + 1;
      while (kind(j) == EDG_TOK_IDENTIFIER || kind(j) == EDG_TOK_COLON_COLON) name += toks[j++].text;
      size_t end = kind(j) == EDG_TOK_LBRACE ? find_matching(toks, j) : std::string::npos;
      /* Upstream's defaults: ShortNamespaceLines is 10 for google, 1 for llvm. */
      const uint32_t short_lines = static_cast<uint32_t>(option_int(
          "google-readability-namespace-comments", "ShortNamespaceLines",
          filter.reported_name("google-readability-namespace-comments") == "llvm-namespace-comment" ? 1 : 10));
      if (end != std::string::npos && toks[end].line - t.line + 1 > short_lines) {
        const Tok &close = toks[end];
        std::string rest(buf.line_text(close.line).substr(close.col));
        size_t p = rest.find_first_not_of(" \t");
        rest = p == std::string::npos ? "" : rest.substr(p);
        static const std::regex comment_re(
            "^/[/*] *(end +(of +)?)?(anonymous +|unnamed +)?namespace( +([A-Za-z0-9_:]+))?\\.? *(\\*/)?[ \\t\\r]*$",
            std::regex::icase);
        std::smatch m;
        const bool matched = std::regex_match(rest, m, comment_re);
        const std::string what = name.empty() ? "anonymous namespace" : "namespace '" + name + "'";
        Diagnostic d{buf.path, close.line, close.col, "google-readability-namespace-comments", "", {}, false};
        if (!matched && option_bool("google-readability-namespace-comments", "AllowOmittingNamespaceComments", false)) {
          /* only a comment that names another namespace is said */
        } else if (!matched) {
          d.message = what + " not terminated with a closing comment";
          if (rest.empty()) {
            const std::string gap(static_cast<size_t>(option_int("google-readability-namespace-comments",
                                                                  "SpacesBeforeComments", 2)), ' ');
              d.fixes.push_back({close.offset + 1, 0,
                               name.empty() ? gap + "// namespace" : gap + "// namespace " + name});
          }
          out.push_back(std::move(d));
        } else if (m[5].str() != name) {
          d.col = close.col + 1;
          d.message = what + " ends with a comment that refers to a wrong namespace '" + m[5].str() + "'";
          out.push_back(std::move(d));
        }
      }
    }

    if (do_gtest && (t.is_id("TEST") || t.is_id("TEST_F") || t.is_id("TEST_P") ||
                     t.is_id("TYPED_TEST") || t.is_id("TYPED_TEST_P")) &&
        kind(i + 1) == EDG_TOK_LPAREN && kind(i + 2) == EDG_TOK_IDENTIFIER &&
        kind(i + 3) == EDG_TOK_COMMA && kind(i + 4) == EDG_TOK_IDENTIFIER) {
      for (size_t a : {i + 2, i + 4}) {
        std::string name = toks[a].text;
        if (name.rfind("DISABLED_", 0) == 0) name.erase(0, 9);
        if (name.find('_') != std::string::npos) {
          report(toks[a], "google-readability-avoid-underscore-in-googletest-name",
                 std::string("avoid using \"_\" in test ") + (a == i + 2 ? "suite " : "") + "name \"" +
                     name + "\" according to Googletest FAQ");
        }
      }
    }
  }

  /* Line-based checks on the source text. */
  if (do_uncond_pp || do_bidi) {
    for (uint32_t ln = 1; ln <= buf.line_count(); ++ln) {
      const std::string line(buf.line_text(ln));
      if (do_uncond_pp) {
        static const std::regex if_re(
            "^[ \\t]*#[ \\t]*if[ \\t]+\\(?[ \\t]*(0|1|true|false)[ \\t]*\\)?[ \\t]*(//.*|/\\*.*)?$");
        std::smatch m;
        if (std::regex_match(line, m, if_re)) {
          const bool always = m[1] == "1" || m[1] == "true";
          const uint32_t col = static_cast<uint32_t>(line.find('#') + 2);
          out.push_back({buf.path, ln, col, "readability-avoid-unconditional-preprocessor-if",
                         always ? "preprocessor condition is always 'true', consider removing condition but leaving its contents"
                                : "preprocessor condition is always 'false', consider removing both the condition and its contents",
                         {}, false});
        }
      }
      if (do_bidi && has_unbalanced_bidi(line)) {
        size_t c = std::min(line.find("//"), line.find("/*"));
        if (c != std::string::npos) {
          out.push_back({buf.path, ln, static_cast<uint32_t>(c + 1), "misc-misleading-bidirectional",
                         "comment contains misleading bidirectional Unicode characters", {}, false});
        }
      }
    }
  }
}

}  // namespace

/* ---- Wave 7: checks that need only the tokens ---- */

static bool builtin_type_word(const std::string &w);

static bool is_one_of(const std::string &s, std::initializer_list<const char *> set) {
  return std::any_of(set.begin(), set.end(), [&](const char *w) { return s == w; });
}

void check_wave7_rules(const SourceBuffer &buf, const std::vector<Tok> &toks, bool is_cpp,
                       const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_pragma = filter.is_enabled("portability-avoid-pragma-once");
  const bool do_asm = filter.is_enabled("portability-no-assembler");
  const bool do_variadic = is_cpp && filter.is_enabled("modernize-avoid-variadic-functions");
  const bool do_enum_class = is_cpp && filter.is_enabled("cppcoreguidelines-use-enum-class");
  const bool do_enum_init = filter.is_enabled("readability-enum-initial-value");
  const bool do_comma = filter.is_enabled("readability-trailing-comma");
  const std::string single_line = option_string("readability-trailing-comma", "SingleLineCommaPolicy", "Remove");
  const std::string multi_line = option_string("readability-trailing-comma", "MultiLineCommaPolicy", "Append");
  const bool do_concise = filter.is_enabled("readability-use-concise-preprocessor-directives");
  const bool do_lambda = is_cpp && filter.is_enabled("readability-redundant-lambda-parameter-list");
  const bool do_parens = filter.is_enabled("readability-redundant-parentheses");
  const std::vector<std::string> parens_allowed =
      option_list("readability-redundant-parentheses", "AllowedDecls", "std::max;std::min");
  const bool do_nested = filter.is_enabled("readability-redundant-nested-if");
  const bool do_ifelse = filter.is_enabled("readability-inconsistent-ifelse-braces");
  const bool do_redecl = filter.is_enabled("readability-redundant-declaration");
  const bool do_const = filter.is_enabled("misc-misplaced-const");

  const size_t n = toks.size();
  const size_t npos = std::string::npos;
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto id = [&](size_t i, const char *s) { return i < n && toks[i].text == s; };
  const auto report_at = [&](uint32_t line, uint32_t col, const char *check, const std::string &msg) {
    out.push_back({buf.path, line, col, check, msg, {}, false});
  };
  const auto report = [&](const Tok &t, const char *check, const std::string &msg) {
    report_at(t.line, t.col, check, msg);
  };
  /* Just past a token: where clang says something is missing. */
  const auto report_after = [&](const Tok &t, const char *check, const std::string &msg) {
    report_at(t.line, t.col + static_cast<uint32_t>(t.len), check, msg);
  };
  /* The list that `open` and `close` bracket, by the policy for its layout. */
  const auto comma_policy = [&](size_t open, size_t close, const char *what) {
    const std::string &policy = toks[open].line == toks[close].line ? single_line : multi_line;
    const bool has = toks[close - 1].kind == EDG_TOK_COMMA;
    if (policy == "Append" && !has) {
      report_after(toks[close - 1], "readability-trailing-comma", std::string(what) + " should have a trailing comma");
    } else if (policy == "Remove" && has) {
      report_at(toks[close - 1].line, toks[close - 1].col, "readability-trailing-comma",
                std::string(what) + " should not have a trailing comma");
    }
  };
  const auto directive = [&](size_t i) {
    const std::string l(buf.line_text(toks[i].line));
    const size_t p = l.find_first_not_of(" \t");
    return p != npos && l[p] == '#';
  };
  const auto is_word = [&](size_t i) {
    return kind(i) == EDG_TOK_IDENTIFIER || kind(i) == EDG_TOK_NUMBER;
  };

  if (do_pragma || do_concise) {
    static const std::regex kOnce("^[ \\t]*#[ \\t]*pragma[ \\t]+once\\b");
    static const std::regex kDefined(
        "^([ \\t]*#[ \\t]*)if[ \\t]+(!?)[ \\t]*defined[ \\t]*(\\([ \\t]*\\w+[ \\t]*\\)|[ \\t]\\w+)[ \\t]*(//.*|/\\*.*)?$");
    uint32_t line = 1;
    for (size_t at = 0; at < buf.text.size(); ++line) {
      size_t end = buf.text.find('\n', at);
      if (end == std::string::npos) end = buf.text.size();
      std::string text = buf.text.substr(at, end - at);
      if (!text.empty() && text.back() == '\r') text.pop_back();
      std::smatch m;
      if (do_pragma && std::regex_search(text, m, kOnce)) {
        report_at(line, static_cast<uint32_t>(text.find('#') + 1), "portability-avoid-pragma-once",
                  "avoid 'pragma once' directive; use include guards instead");
      }
      if (do_concise && std::regex_match(text, m, kDefined)) {
        report_at(line, static_cast<uint32_t>(m.length(1) + 1),
                  "readability-use-concise-preprocessor-directives",
                  std::string("preprocessor condition can be written more concisely using '#") +
                      (m.length(2) ? "ifndef" : "ifdef") + "'");
      }
      at = end + 1;
    }
  }

  /* `T x{a, b}` or `T{a, b}`: a list after a name, not the body of something. */
  const auto constructs = [&](size_t open) {
    if (kind(open - 1) != EDG_TOK_IDENTIFIER || id(open - 1, "else") || id(open - 1, "do") ||
        id(open - 1, "try") || id(open - 1, "const") || id(open - 1, "noexcept") ||
        id(open - 1, "override") || id(open - 1, "final") || id(open - 1, "mutable")) {
      return false;
    }
    for (size_t k = open; k-- > 0;) {
      const int kk = kind(k);
      if (kk == EDG_TOK_SEMI || kk == EDG_TOK_LBRACE || kk == EDG_TOK_RBRACE) break;
      if (id(k, "class") || id(k, "struct") || id(k, "enum") || id(k, "union") || id(k, "namespace") ||
          id(k, "->")) {
        return false;
      }
    }
    bool comma = false;
    for (size_t k = open + 1, depth = 0; k < n; ++k) {
      const int kk = kind(k);
      if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE || kk == EDG_TOK_LBRACKET) ++depth;
      else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RBRACKET) {
        if (depth-- == 0) break;
      } else if (depth == 0 && kk == EDG_TOK_SEMI) {
        return false;
      } else if (depth == 0 && kk == EDG_TOK_COMMA) {
        comma = true;
      }
    }
    return comma;
  };

  std::unordered_set<size_t> merged; /* inner `if`s of a reported pair */
  std::unordered_set<std::string> declarations;
  std::unordered_set<size_t> commas; /* reported positions */
  std::unordered_map<std::string, std::string> pointer_aliases; /* name -> pointee */
  std::vector<bool> braces;                                     /* true: namespace */

  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (t.kind == EDG_TOK_LBRACE) {
      braces.push_back(i > 0 && (id(i - 1, "namespace") || (i > 1 && id(i - 2, "namespace")) ||
                                 (i > 1 && id(i - 2, "extern"))));
    } else if (t.kind == EDG_TOK_RBRACE && !braces.empty()) {
      braces.pop_back();
    }

    if (do_asm && (t.text == "asm" || t.text == "__asm__" || t.text == "__asm")) {
      const size_t at = asm_site(toks, i);
      if (at != npos) {
        report(toks[at], "portability-no-assembler", "do not use inline assembler in safety-critical code");
      }
    }


    if (do_variadic && t.kind == EDG_TOK_ELLIPSIS && kind(i + 1) == EDG_TOK_RPAREN && i > 0 &&
        (kind(i - 1) == EDG_TOK_COMMA || kind(i - 1) == EDG_TOK_LPAREN)) {
      int depth = 0;
      size_t j = i;
      while (j-- > 0) {
        if (kind(j) == EDG_TOK_RPAREN) ++depth;
        else if (kind(j) == EDG_TOK_LPAREN && depth-- == 0) break;
      }
      /* Only a definition: a body follows the parameters and what qualifies them. */
      bool defined = false;
      for (size_t k = i + 2, parens = 0; k < n; ++k) {
        if (kind(k) == EDG_TOK_LPAREN) ++parens;
        else if (kind(k) == EDG_TOK_RPAREN) {
          if (parens == 0) break;
          --parens;
        } else if (parens == 0 && (kind(k) == EDG_TOK_SEMI || kind(k) == EDG_TOK_ASSIGN)) {
          break;
        } else if (parens == 0 && (kind(k) == EDG_TOK_LBRACE || kind(k) == EDG_TOK_COLON || id(k, "try"))) {
          defined = true;
          break;
        }
      }
      /* Nor one with C linkage, which `static` takes away. */
      bool c_linkage = false, internal = false;
      size_t start = j;
      for (; start > 0; --start) {
        const int kk = kind(start - 1);
        if (kk == EDG_TOK_SEMI || kk == EDG_TOK_LBRACE || kk == EDG_TOK_RBRACE) break;
        internal |= id(start - 1, "static");
        c_linkage |= id(start - 1, "extern") && kind(start) == EDG_TOK_STRING && toks[start].text == "\"C\"";
      }
      for (size_t k = start, depth = 0; k-- > 0 && !c_linkage;) {
        if (kind(k) == EDG_TOK_RBRACE) ++depth;
        else if (kind(k) == EDG_TOK_LBRACE) {
          if (depth > 0) --depth;
          else c_linkage = k > 1 && id(k - 2, "extern") && toks[k - 1].text == "\"C\"";
        }
      }
      if (j != npos && j > 0 && kind(j - 1) == EDG_TOK_IDENTIFIER && !id(j - 1, "catch") && defined &&
          (internal || !c_linkage)) {
        report(toks[j - 1], "modernize-avoid-variadic-functions",
               "do not define a C-style variadic function; consider using a function parameter pack or currying instead");
      }
    }

    if (t.text == "enum" && !directive(i)) {
      size_t j = i + 1;
      const bool scoped = id(j, "class") || id(j, "struct");
      if (scoped) ++j;
      const size_t name = kind(j) == EDG_TOK_IDENTIFIER ? j++ : npos;
      while (j < n && kind(j) != EDG_TOK_LBRACE && kind(j) != EDG_TOK_SEMI &&
             kind(j) != EDG_TOK_RPAREN && kind(j) != EDG_TOK_ASSIGN) ++j;
      if (kind(j) != EDG_TOK_LBRACE) continue;
      const size_t end = find_matching(toks, j);
      if (end == npos) continue;
      bool in_class = false;
      if (do_enum_class && !scoped && name != npos &&
          option_bool("cppcoreguidelines-use-enum-class", "IgnoreUnscopedEnumsInClasses", false)) {
        /* The head of the braces around: a class's, not a function's. */
        int depth = 0;
        for (size_t k = i; k-- > 0;) {
          if (kind(k) == EDG_TOK_RBRACE) ++depth;
          if (kind(k) != EDG_TOK_LBRACE || depth-- > 0) continue;
          for (size_t h = k; h-- > 0 && !in_class;) {
            const int kk = kind(h);
            if (kk == EDG_TOK_SEMI || kk == EDG_TOK_LBRACE || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RPAREN) break;
            in_class = id(h, "class") || id(h, "struct") || id(h, "union");
          }
          break;
        }
      }
      if (do_enum_class && !scoped && !in_class) {
        /* An unnamed one is at its keyword, and goes by its typedef's name. */
        std::string shown = "(unnamed)";
        const size_t close = find_matching(toks, j);
        if (name == npos && i > 0 && id(i - 1, "typedef") && close != npos &&
            kind(close + 1) == EDG_TOK_IDENTIFIER) {
          shown = toks[close + 1].text;
        }
        report(toks[name != npos ? name : i], "cppcoreguidelines-use-enum-class",
               "enum '" + (name != npos ? toks[name].text : shown) + "' is unscoped, use 'enum class' instead");
      }
      size_t count = 0, initialized = 0;
      bool first_initialized = false, sequential = true;
      size_t first_value = 0;
      long long previous = 0;
      for (size_t k = j + 1; k < end;) {
        bool init = false;
        int depth = 0;
        for (; k < end && !(depth == 0 && kind(k) == EDG_TOK_COMMA); ++k) {
          if (kind(k) == EDG_TOK_LPAREN) ++depth;
          else if (kind(k) == EDG_TOK_RPAREN) --depth;
          else if (depth == 0 && kind(k) == EDG_TOK_ASSIGN) {
            init = true;
            if (count == 0) first_value = k + 1;
            const bool literal = kind(k + 1) == EDG_TOK_NUMBER && (k + 2 == end || kind(k + 2) == EDG_TOK_COMMA);
            const long long value = literal ? std::strtoll(toks[k + 1].text.c_str(), nullptr, 0) : 0;
            sequential = sequential && literal && (count == 0 || value == previous + 1);
            previous = value;
          }
        }
        if (count == 0) first_initialized = init;
        initialized += init;
        ++count;
        ++k;
      }
      if (do_enum_init && name != npos && initialized == 1 && first_initialized &&
          kind(first_value) == EDG_TOK_NUMBER && toks[first_value].text == "0" &&
          !option_bool("readability-enum-initial-value", "AllowExplicitZeroFirstInitialValue", true)) {
        report(toks[first_value - 2], "readability-enum-initial-value",
               "zero initial value for the first enumerator in '" + toks[name].text + "' can be disregarded");
      }
      if (do_enum_init && name != npos && count > 1 && initialized == count && sequential &&
          !option_bool("readability-enum-initial-value", "AllowExplicitSequentialInitialValues", true)) {
        report(t, "readability-enum-initial-value",
               "sequential initial value in '" + toks[name].text + "' can be ignored");
      }
      if (do_enum_init && name != npos && initialized > 0 && initialized < count &&
          !(initialized == 1 && first_initialized)) {
        report(t, "readability-enum-initial-value",
               "initial values in enum '" + toks[name].text +
                   "' are not consistent, consider explicit initialization of all, none or only the first enumerator");
      }
      if (do_comma && end > j + 1) comma_policy(j, end, "enum");
    }

    /* A braced list spread over lines, and the lists nested in it */
    if (do_comma && t.kind == EDG_TOK_LBRACE && i > 0 && !directive(i) &&
        (kind(i - 1) == EDG_TOK_ASSIGN || kind(i - 1) == EDG_TOK_LPAREN ||
         kind(i - 1) == EDG_TOK_COMMA || id(i - 1, "return") || constructs(i))) {
      const size_t end = find_matching(toks, i);
      std::vector<size_t> open;
      for (size_t k = i; end != npos && k <= end; ++k) {
        if (kind(k) == EDG_TOK_LBRACE) {
          open.push_back(k);
        } else if (kind(k) == EDG_TOK_RBRACE && !open.empty()) {
          if (kind(k - 1) != EDG_TOK_LBRACE && kind(k - 1) != EDG_TOK_SEMI && commas.insert(toks[k - 1].offset).second) {
            comma_policy(open.back(), k, "initializer list");
          }
          open.pop_back();
        }
      }
    }

    if (do_lambda && t.kind == EDG_TOK_RBRACKET && kind(i + 1) == EDG_TOK_LPAREN &&
        kind(i + 2) == EDG_TOK_RPAREN && kind(i + 3) == EDG_TOK_LBRACE &&
        !(i >= 2 && kind(i - 1) == EDG_TOK_LBRACKET && id(i - 2, "operator"))) {
      report(toks[i + 1], "readability-redundant-lambda-parameter-list",
             "redundant empty parameter list in lambda expression");
    }

    /* `= (x)`, `return (x)`, `((x))` */
    if (do_parens && t.kind == EDG_TOK_LPAREN && i > 0 && !directive(i)) {
      const bool opens = kind(i - 1) == EDG_TOK_ASSIGN || id(i - 1, "return") ||
                         kind(i - 1) == EDG_TOK_COMMA ||
                         (kind(i - 1) == EDG_TOK_LPAREN && !(i >= 2 && id(i - 2, "decltype")) &&
                          !(i >= 2 && id(i - 2, "__attribute__")));
      size_t j = i;
      while (kind(j) == EDG_TOK_LPAREN) ++j;
      const size_t depth = j - i;
      bool closed = opens && is_word(j);
      for (size_t k = 1; closed && k <= depth; ++k) closed = kind(j + k) == EDG_TOK_RPAREN;
      const size_t after = j + depth + 1;
      /* `(uint8_t)-5` and `(long)::getpid()` are casts. */
      const bool cast = closed && builtin_type_word(toks[j].text) && after < n &&
                        (is_one_of(toks[after].text, {"-", "+", "!", "~", "*", "&", "::"}));
      if (closed && !cast && !is_word(after) && kind(after) != EDG_TOK_LPAREN &&
          kind(after) != EDG_TOK_LBRACE && !names_any(parens_allowed, toks[j].text)) {
        report(t, "readability-redundant-parentheses", "redundant parentheses around expression");
      }
    }

    if ((do_nested || do_ifelse) && t.text == "if" && !directive(i)) {
      size_t j = i + 1;
      if (id(j, "constexpr")) ++j;
      if (kind(j) != EDG_TOK_LPAREN) continue;
      const size_t cond_end = find_matching(toks, j);
      if (cond_end == npos) continue;
      const size_t body = cond_end + 1;
      const bool braced = kind(body) == EDG_TOK_LBRACE;
      const size_t body_end = braced ? find_matching(toks, body) : find_statement_end(toks, body);
      if (body_end == npos || body_end >= n) continue;
      const bool has_else = id(body_end + 1, "else");

      /* `if (a) { if (b) x; }` and `if (a) if (b) x;` */
      const size_t inner = braced ? body + 1 : body;
      if (do_nested && !merged.count(i) && !has_else && id(inner, "if") && kind(inner + 1) == EDG_TOK_LPAREN &&
          !(i > 1 && id(i - 1, ")"))) {
        const size_t c2 = find_matching(toks, inner + 1);
        if (c2 != npos) {
          const size_t b2 = c2 + 1;
          const size_t e2 = kind(b2) == EDG_TOK_LBRACE ? find_matching(toks, b2)
                                                       : find_statement_end(toks, b2);
          bool declares = false;
          for (size_t k = inner + 2; k < c2; ++k) {
            declares |= kind(k) == EDG_TOK_SEMI ||
                        (kind(k) == EDG_TOK_IDENTIFIER && kind(k + 1) == EDG_TOK_IDENTIFIER);
          }
          if (e2 != npos && e2 == (braced ? body_end - 1 : body_end) && !declares) {
            report(t, "readability-redundant-nested-if", "nested 'if' statements can be merged together");
            merged.insert(inner);
          }
        }
      }

      /* The head of a chain: every branch braced, or none. */
      if (do_ifelse && has_else && !(i > 0 && id(i - 1, "else"))) {
        struct Branch { size_t before; bool braced; };
        std::vector<Branch> branches{{cond_end, braced}};
        size_t e = body_end + 1;
        while (e < n && id(e, "else")) {
          size_t s = e + 1;
          const size_t paren = id(s, "if") && id(s + 1, "constexpr") ? s + 2 : s + 1;
          if (id(s, "if") && kind(paren) == EDG_TOK_LPAREN) {
            const size_t c = find_matching(toks, paren);
            if (c == npos) break;
            const bool b = kind(c + 1) == EDG_TOK_LBRACE;
            const size_t end = b ? find_matching(toks, c + 1) : find_statement_end(toks, c + 1);
            if (end == npos) break;
            branches.push_back({c, b});
            e = end + 1;
          } else {
            branches.push_back({e, kind(s) == EDG_TOK_LBRACE});
            break;
          }
        }
        bool any_braced = false;
        for (const Branch &b : branches) any_braced |= b.braced;
        for (const Branch &b : branches) {
          if (any_braced && !b.braced) {
            report_after(toks[b.before], "readability-inconsistent-ifelse-braces",
                         "statement should have braces");
          }
        }
      }
    }

    if (do_const && !directive(i)) {
      if (t.text == "typedef") {
        size_t e = i + 1;
        while (e < n && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LPAREN) ++e;
        if (kind(e) == EDG_TOK_SEMI && e > i + 3 && kind(e - 2) == EDG_TOK_STAR &&
            !id(i + 1, "const")) {
          std::string pointee;
          for (size_t k = i + 1; k < e - 2; ++k) pointee += (pointee.empty() ? "" : " ") + toks[k].text;
          pointer_aliases[toks[e - 1].text] = pointee;
        }
      } else if (t.text == "const" && pointer_aliases.count(toks[i + 1 < n ? i + 1 : i].text) &&
                 kind(i + 2) == EDG_TOK_IDENTIFIER) {
        const std::string &pointee = pointer_aliases[toks[i + 1].text];
        report(toks[i + 2], "misc-misplaced-const",
               "'" + toks[i + 2].text + "' declared with a const-qualified typedef; results in the type being '" +
                   pointee + " *const' instead of 'const " + pointee + " *'");
      }
    }

    /* The same function declaration twice at namespace scope. */
    bool at_namespace_scope = true;
    for (bool b : braces) at_namespace_scope &= b;
    if (do_redecl && at_namespace_scope && t.text == "extern" && !directive(i) && kind(i + 1) != EDG_TOK_STRING) {
      /* `extern int q;` a second time. */
      std::string key;
      size_t e = i + 1;
      while (e < n && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LPAREN && kind(e) != EDG_TOK_LBRACE &&
             kind(e) != EDG_TOK_ASSIGN && kind(e) != EDG_TOK_COMMA) {
        key += toks[e++].text + " ";
      }
      if (e < n && kind(e) == EDG_TOK_SEMI && kind(e - 1) == EDG_TOK_IDENTIFIER) {
        for (size_t b = 0; b < braces.size(); ++b) key += "{";
        if (!declarations.insert("extern " + key).second) {
          report(toks[e - 1], "readability-redundant-declaration", "redundant '" + toks[e - 1].text + "' declaration");
        }
      }
    }
    if (do_redecl && at_namespace_scope && t.kind == EDG_TOK_LPAREN && i >= 2 &&
        kind(i - 1) == EDG_TOK_IDENTIFIER && !directive(i)) {
      const size_t close = find_matching(toks, i);
      if (close == npos || kind(close + 1) != EDG_TOK_SEMI) continue;
      size_t s = i - 1;
      while (s > 0 && kind(s - 1) != EDG_TOK_SEMI && kind(s - 1) != EDG_TOK_RBRACE &&
             kind(s - 1) != EDG_TOK_LBRACE && !directive(s - 1)) --s;
      if (s == i - 1) continue; /* a macro invocation, not a declaration */
      std::string key;
      for (size_t k = s; k <= close; ++k) {
        /* Parameter names do not tell declarations apart. */
        if (k > i && kind(k) == EDG_TOK_IDENTIFIER &&
            (kind(k + 1) == EDG_TOK_COMMA || k + 1 == close) && kind(k - 1) != EDG_TOK_LPAREN &&
            kind(k - 1) != EDG_TOK_COMMA) continue;
        key += toks[k].text + " ";
      }
      for (size_t b = 0; b < braces.size(); ++b) key += "{";
      if (!declarations.insert(key).second) {
        report(toks[i - 1], "readability-redundant-declaration",
               "redundant '" + toks[i - 1].text + "' declaration");
      }
    }
  }
}

/* ---- Wave 8: Android, Fuchsia and function-body checks, from the tokens ---- */

/* readability-named-parameter: the first parameter without a name of each
   function that has a body, where the name would be. */
static bool builtin_type_word(const std::string &w);
static void check_named_parameters(const SourceBuffer &buf, const std::vector<Tok> &toks,
                                   const CheckFilter &filter, std::vector<Diagnostic> &out) {
  if (!filter.is_enabled("readability-named-parameter")) return;
  static const std::unordered_set<std::string> kNot = {
      "if", "constexpr", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "noexcept",
      "alignof", "static_assert", "defined", "__attribute__", "alignas", "__declspec", "asm"};
  static const std::unordered_set<std::string> kQualifier = {
      "const", "volatile", "struct", "class", "enum", "union", "typename", "restrict", "__restrict",
      "__restrict__", "register"};
  const size_t n = toks.size(), npos = std::string::npos;
  std::unordered_set<std::string> classes;
  for (size_t i = 0; i + 1 < n; ++i) {
    if ((toks[i].text == "struct" || toks[i].text == "class") && toks[i + 1].kind == EDG_TOK_IDENTIFIER) {
      classes.insert(toks[i + 1].text);
    }
  }

  /* Whether the parameter in [from, to) lacks a name, and the token there. */
  const auto unnamed = [&](size_t from, size_t to, size_t &at) {
    size_t end = from;
    while (end < to && toks[end].kind != EDG_TOK_ASSIGN) ++end;
    if (end == from || toks[end - 1].text == "..." ) {
      at = end;
      return end > from + 1;
    }
    /* `int (*name)(int)`, `int (&name)[3]` and `int (C::*name)()`, outside any template argument list */
    int angles = 0;
    for (size_t k = from; k + 2 < end; ++k) {
      if (toks[k].text == "<") ++angles;
      else if (toks[k].text == ">") --angles;
      else if (toks[k].text == ">>") angles -= 2;
      if (angles > 0 || toks[k].kind != EDG_TOK_LPAREN) continue;
      size_t q = k + 1;
      while (q + 2 < end && toks[q].kind == EDG_TOK_IDENTIFIER && toks[q + 1].text == "::") q += 2;
      if (toks[q].text != "*" && !(q == k + 1 && toks[q].text == "&")) continue;
      size_t m = q + 1;
      while (m < end && (toks[m].text == "*" || toks[m].text == "const")) ++m;
      at = m;
      return m < end && toks[m].kind == EDG_TOK_RPAREN;
    }
    while (end > from && toks[end - 1].kind == EDG_TOK_RBRACKET) {
      size_t k = end - 1;
      while (k > from && toks[k].kind != EDG_TOK_LBRACKET) --k;
      end = k;
    }
    at = end;
    if (end == from) return false;
    const Tok &last = toks[end - 1];
    if (end - from == 1 && (last.text == "void" || last.text == "nullptr_t")) return false;
    if (last.kind == EDG_TOK_RPAREN && end - from >= 2 && toks[end - 2].text == "nullptr") return false;
    if (last.kind != EDG_TOK_IDENTIFIER || builtin_type_word(last.text) || kQualifier.count(last.text)) return true;
    size_t k = end - 1;
    while (k > from && kQualifier.count(toks[k - 1].text)) --k;
    return k == from || toks[k - 1].text == "::";
  };

  for (size_t i = 1; i < n; ++i) {
    if (toks[i].kind != EDG_TOK_LPAREN) continue;
    /* The name: `f(`, `f<int>(`, or `operator` and its symbol. */
    size_t name = i - 1;
    bool is_operator = false;
    for (size_t back = 1; back <= 4 && back <= i; ++back) {
      if (toks[i - back].text == "operator") {
        is_operator = true;
        name = i - back;
      }
    }
    if (!is_operator && (toks[name].kind != EDG_TOK_IDENTIFIER || kNot.count(toks[name].text))) continue;
    size_t open = i;
    if (is_operator && i == name + 1) { /* `operator()(` */
      if (i + 2 >= n || toks[i + 1].kind != EDG_TOK_RPAREN) continue;
      open = i + 2;
    }
    const size_t close = find_matching(toks, open);
    if (close == npos || close == open + 1) continue;
    /* A postfix `operator++(int)`'s parameter only tells it apart. */
    if (is_operator && name + 1 < n && (toks[name + 1].text == "++" || toks[name + 1].text == "--")) continue;
    /* A macro's invocation has no return type before it. */
    size_t before = name;
    while (before >= 2 && toks[before - 1].text == "::") before -= 2;
    if (!is_operator) {
      const std::string t = before == 0 ? std::string() : toks[before - 1].text;
      /* A member initializer, an attribute or a macro's argument. */
      if (t == ":" && before >= 2 && toks[before - 2].text != "public" && toks[before - 2].text != "private" &&
          toks[before - 2].text != "protected") {
        continue;
      }
      if (t == "," || t == "(" || t == "=" || t == "[") continue;
      if (before == name && !classes.count(toks[name].text) &&
          (t.empty() || t == ";" || t == "{" || t == "}" || t == ")")) {
        continue;
      }
    }
    size_t j = close + 1;
    if (j + 1 < n && toks[j].kind == EDG_TOK_RPAREN && toks[j + 1].kind == EDG_TOK_LPAREN) {
      j = find_matching(toks, j + 1); /* `void (*f(int))(int) {` */
      if (j == npos) continue;
      ++j;
    }
    bool inits = false, body = false;
    for (; j < n; ++j) {
      const int k = toks[j].kind;
      if (k == EDG_TOK_LBRACE) {
        if (inits && toks[j - 1].kind == EDG_TOK_IDENTIFIER) {
          j = find_matching(toks, j);
          if (j == npos) break;
          continue;
        }
        body = true;
        break;
      }
      if (k == EDG_TOK_LPAREN) {
        j = find_matching(toks, j);
        if (j == npos) break;
        continue;
      }
      if (toks[j].text == "?") break; /* a call in a conditional expression */
      if (toks[j].text == ":") inits = true;
      else if (k == EDG_TOK_SEMI || k == EDG_TOK_RBRACE || k == EDG_TOK_ASSIGN || k == EDG_TOK_RPAREN ||
               (!inits && k == EDG_TOK_COMMA)) {
        break;
      }
    }
    if (!body) continue;
    int depth = 0;
    size_t from = open + 1;
    Diagnostic found{buf.path, 0, 0, "readability-named-parameter", "all parameters should be named in a function", {}, false};
    for (size_t k = open + 1; k <= close; ++k) {
      const std::string &t = toks[k].text;
      if (k < close && (t == "(" || t == "<" || t == "[" || t == "{")) ++depth;
      else if (k < close && (t == ")" || t == ">" || t == "]" || t == "}")) --depth;
      else if (k < close && t == ">>") depth -= 2;
      if (k != close && (depth != 0 || t != ",")) continue;
      size_t at = k;
      if (unnamed(from, k, at)) {
        /* A comment in the name's place counts as one. */
        const size_t lo = toks[at - 1].offset + toks[at - 1].text.size(), hi = toks[at].offset;
        if (hi <= lo || buf.text.substr(lo, hi - lo).find("/*") == std::string::npos) {
          if (found.line == 0) {
            found.line = toks[at].line;
            found.col = toks[at].col;
          }
          found.fixes.push_back({toks[at].offset, 0, " /*unused*/"});
        }
      }
      from = k + 1;
    }
    if (found.line != 0) out.push_back(std::move(found));
  }
}

/* A function definition: its name, parameter list and body. */
static std::vector<FunctionSpan> function_definitions(const std::vector<Tok> &toks) {
  static const std::unordered_set<std::string> kNot = {
      "if", "constexpr", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "noexcept",
      "alignof", "static_assert", "defined", "__attribute__", "alignas"};
  std::vector<FunctionSpan> found;
  const size_t n = toks.size(), npos = std::string::npos;
  for (size_t i = 1; i < n; ++i) {
    if (toks[i].kind != EDG_TOK_LPAREN || toks[i - 1].kind != EDG_TOK_IDENTIFIER ||
        kNot.count(toks[i - 1].text)) {
      continue;
    }
    const size_t close = find_matching(toks, i);
    if (close == npos) continue;
    /* Qualifiers, a trailing return type and member initializers. */
    size_t j = close + 1;
    bool inits = false;
    for (; j < n; ++j) {
      const std::string &t = toks[j].text;
      if (toks[j].kind == EDG_TOK_LBRACE) {
        /* `: member{x}` is not the body */
        if (inits && toks[j - 1].kind == EDG_TOK_IDENTIFIER) {
          j = find_matching(toks, j);
          if (j == npos) break;
          continue;
        }
        break;
      }
      if (toks[j].kind == EDG_TOK_LPAREN) {
        j = find_matching(toks, j);
        if (j == npos) break;
        continue;
      }
      if (t == ":") inits = true;
      else if (toks[j].kind == EDG_TOK_SEMI || toks[j].kind == EDG_TOK_RBRACE ||
               toks[j].kind == EDG_TOK_ASSIGN || toks[j].kind == EDG_TOK_RPAREN ||
               (!inits && toks[j].kind == EDG_TOK_COMMA)) {
        j = npos;
        break;
      }
    }
    if (j == npos || j >= n) continue;
    const size_t end = find_matching(toks, j);
    if (end == npos) continue;
    found.push_back({i - 1, i, close, j, end});
    i = end; /* lambdas and local classes belong to this one */
  }
  return found;
}

/* The name at `at` with the namespaces and classes around it, as clang-tidy
   gives a function. */
static std::string qualified_at(const std::vector<Tok> &toks, size_t at) {
  std::vector<std::string> open; /* one per `{`; empty for one that names nothing */
  for (size_t i = 0; i < at; ++i) {
    if (toks[i].kind == EDG_TOK_RBRACE && !open.empty()) open.pop_back();
    if (toks[i].kind != EDG_TOK_LBRACE) continue;
    size_t p = i;
    while (p > 0 && !toks[p - 1].is_id("namespace") && !toks[p - 1].is_id("class") && !toks[p - 1].is_id("struct") &&
           toks[p - 1].kind != EDG_TOK_LBRACE && toks[p - 1].kind != EDG_TOK_RBRACE &&
           toks[p - 1].kind != EDG_TOK_SEMI && toks[p - 1].kind != EDG_TOK_RPAREN) {
      --p;
    }
    std::string name;
    if (p > 0 && toks[p - 1].is_id("namespace")) {
      for (size_t k = p; k < i; ++k) name += toks[k].text;
      if (name.empty()) name = "(anonymous namespace)";
    } else if (p > 0 && (toks[p - 1].is_id("class") || toks[p - 1].is_id("struct")) && p < i) {
      name = toks[p].text;
    }
    open.push_back(name);
  }
  size_t first = at;
  while (first > 1 && toks[first - 1].kind == EDG_TOK_COLON_COLON && toks[first - 2].kind == EDG_TOK_IDENTIFIER) {
    first -= 2;
  }
  std::string name;
  for (const std::string &part : open) {
    if (!part.empty()) name += part + "::";
  }
  for (size_t k = first; k <= at; ++k) name += toks[k].text;
  return name;
}

static bool word_char(char c) { return c == '_' || isalnum(static_cast<unsigned char>(c)); }

/* One `#define` in a file's text: std::regex over a whole file costs too much. */

struct Define {
  std::string name, params, body; /* the body keeps its continuations */
  bool function_like = false;
};

/* The next `#define` at or after `at`, which moves past it. */
static bool next_define(const std::string &text, size_t &at, Define &d) {
  const size_t n = text.size();
  auto blanks = [&](size_t p) {
    while (p < n && (text[p] == ' ' || text[p] == '\t')) ++p;
    return p;
  };
  for (size_t hash = text.find('#', at); hash != std::string::npos; hash = text.find('#', hash + 1)) {
    size_t p = blanks(hash + 1);
    if (text.compare(p, 6, "define") != 0) continue;
    const size_t name = blanks(p + 6);
    if (name == p + 6 || name >= n || !word_char(text[name]) || isdigit(static_cast<unsigned char>(text[name]))) {
      continue;
    }
    for (p = name; p < n && word_char(text[p]);) ++p;
    d.name = text.substr(name, p - name);
    d.params.clear();
    d.function_like = false;
    if (p < n && text[p] == '(') {
      const size_t close = text.find_first_of(")\n", p + 1);
      if (close != std::string::npos && text[close] == ')') {
        d.params = text.substr(p + 1, close - p - 1);
        d.function_like = true;
        p = close + 1;
      }
    }
    size_t end = p;
    for (;;) {
      size_t eol = text.find('\n', end);
      if (eol == std::string::npos) {
        end = n;
        break;
      }
      size_t last = eol;
      if (last > p && text[last - 1] == '\r') --last;
      if (last > p && text[last - 1] == '\\') {
        end = eol + 1;
        continue;
      }
      end = last;
      break;
    }
    d.body = text.substr(p, end - p);
    at = end;
    return true;
  }
  at = n;
  return false;
}

/* Whether `body` calls `name`: the word, blanks, `(`. */
static bool calls_word(const std::string &body, const std::string &name) {
  for (size_t p = body.find(name); p != std::string::npos; p = body.find(name, p + 1)) {
    if (p > 0 && word_char(body[p - 1])) continue;
    size_t q = p + name.size();
    while (q < body.size() && (body[q] == ' ' || body[q] == '\t')) ++q;
    if (q < body.size() && body[q] == '(') return true;
  }
  return false;
}

/* The token a definition written through a macro of this file, `FN(name)`, is
   named by: the argument for the parameter the macro's text calls.  `name`
   where it is no such macro. */
static size_t macro_named(const std::string &text, const std::vector<Tok> &toks, const FunctionSpan &f) {
  Define d;
  size_t at = 0;
  for (;;) {
    if (!next_define(text, at, d)) return f.name;
    if (d.function_like && d.name == toks[f.name].text) break;
  }
  const std::string &params = d.params, &body = d.body;
  size_t arg = f.open + 1;
  for (size_t b = 0; b <= params.size() && arg < f.close;) {
    size_t e = params.find(',', b);
    if (e == std::string::npos) e = params.size();
    std::string param = params.substr(b, e - b);
    param.erase(std::remove(param.begin(), param.end(), ' '), param.end());
    if (!param.empty() && calls_word(body, param)) return arg;
    while (arg < f.close && toks[arg].kind != EDG_TOK_COMMA) ++arg;
    ++arg;
    b = e + 1;
  }
  return f.name;
}

struct Macro {
  bool function_like = false;
  std::vector<Tok> body; /* what the complexity reads of it */
};
typedef std::unordered_map<std::string, Macro> Macros;

/* The words and punctuation of a macro's text that the complexity reads. */
static void body_tokens(const std::string &body, std::vector<Tok> &out) {
  const size_t n = body.size();
  for (size_t p = 0; p < n;) {
    const char c = body[p];
    size_t q = p + 1;
    if (c == '/' && q < n && body[q] == '/') {
      q = body.find('\n', q);
      p = q == std::string::npos ? n : q;
      continue;
    }
    if (c == '/' && q < n && body[q] == '*') {
      q = body.find("*/", q + 1);
      p = q == std::string::npos ? p + 1 : q + 2;
      continue;
    }
    if (c == '"' || c == '\'') {
      while (q < n && body[q] != c && body[q] != '\n') q += body[q] == '\\' ? 2 : 1;
      p = q < n && body[q] == c ? q + 1 : p + 1;
      continue;
    }
    if (word_char(c) && !isdigit(static_cast<unsigned char>(c))) {
      while (q < n && word_char(body[q])) ++q;
    } else if ((c == '&' || c == '|') && q < n && body[q] == c) {
      ++q;
    } else if (c == '\0' || !strchr("{}()[];?,=", c)) {
      p = q;
      continue;
    }
    Tok tok;
    tok.text = body.substr(p, q - p);
    tok.kind = c == '{' ? EDG_TOK_LBRACE : c == '}' ? EDG_TOK_RBRACE : c == '(' ? EDG_TOK_LPAREN
               : c == ')' ? EDG_TOK_RPAREN : c == '[' ? EDG_TOK_LBRACKET : c == ';' ? EDG_TOK_SEMI
               : c == ',' ? EDG_TOK_COMMA : c == '=' ? EDG_TOK_ASSIGN : EDG_TOK_IDENTIFIER;
    out.push_back(tok);
    p = q;
  }
}

/* The macros `text` defines: clang-tidy counts what they expand to. */
static Macros defined_macros(const std::string &text) {
  Macros macros;
  Define d;
  for (size_t at = 0; next_define(text, at, d);) {
    Macro &m = macros[d.name];
    m.function_like = d.function_like;
    m.body.assign(1, Tok());
    body_tokens(d.body, m.body);
    Tok end;
    end.kind = EDG_TOK_SEMI; /* `do {} while (0)` wants one */
    end.text = ";";
    m.body.push_back(end);
    m.body.push_back(Tok());
  }
  return macros;
}

/* clang-tidy's cognitive complexity, read from a definition's tokens: what
   each statement adds, and how deep the ones inside it then are. */
struct Complexity {
  const Macros &macros;
  int total = 0;
  int expansions = 0;

  static size_t past(const std::vector<Tok> &toks, size_t open, size_t end) {
    const size_t close = find_matching(toks, open);
    return close == std::string::npos || close >= end ? end : close + 1;
  }

  /* The body of the macro `toks[i]` expands to, or null. */
  const Macro *macro_at(const std::vector<Tok> &toks, size_t i, size_t end) const {
    if (toks[i].kind != EDG_TOK_IDENTIFIER || expansions >= 4) return nullptr;
    const auto m = macros.find(toks[i].text);
    if (m == macros.end() ||
        (m->second.function_like && !(i + 1 < end && toks[i + 1].kind == EDG_TOK_LPAREN))) {
      return nullptr;
    }
    return &m->second;
  }

  /* The statements of a macro's text, between its two sentinels. */
  void expand(const Macro &m, int nesting, bool unbraced) {
    ++expansions;
    const size_t end = m.body.size() - 1;
    size_t i = 1;
    if (i < end) i = statement(m.body, i, end, nesting, unbraced);
    /* The `while (0)` of a `do` that added nothing. */
    if (unbraced && m.body[1].text == "do" && i + 1 < end && m.body[i].text == "while") i = past(m.body, i + 1, end);
    while (i < end) i = statement(m.body, i, end, nesting);
    --expansions;
  }

  /* A lambda's `[`, rather than a subscript's or an attribute's. */
  static bool lambda_at(const std::vector<Tok> &toks, size_t i) {
    if (toks[i].kind != EDG_TOK_LBRACKET || i == 0) return false;
    const Tok &p = toks[i - 1];
    return (p.kind == EDG_TOK_LPAREN || p.kind == EDG_TOK_COMMA || p.kind == EDG_TOK_ASSIGN ||
            p.kind == EDG_TOK_LBRACE || p.kind == EDG_TOK_SEMI || p.text == "return" || p.text == "&&") &&
           i + 1 < toks.size() && toks[i + 1].kind != EDG_TOK_LBRACKET;
  }

  /* Conditional and logical operators, lambdas and macros in [from, to). */
  void expression(const std::vector<Tok> &toks, size_t from, size_t to, int nesting) {
    std::vector<int> conditionals; /* the depth each one's `?` is at */
    std::string last_logical;
    int depth = 0;
    for (size_t i = from; i < to && i < toks.size(); ++i) {
      const std::string &t = toks[i].text;
      const int inner = nesting + static_cast<int>(conditionals.size());
      if (lambda_at(toks, i)) {
        size_t j = past(toks, i, to);
        if (j < to && toks[j].kind == EDG_TOK_LPAREN) j = past(toks, j, to);
        while (j < to && toks[j].kind != EDG_TOK_LBRACE && toks[j].kind != EDG_TOK_SEMI) ++j;
        if (j < to && toks[j].kind == EDG_TOK_LBRACE) i = statement(toks, j, to, inner + 1) - 1;
        continue;
      }
      if (const Macro *m = macro_at(toks, i, to)) {
        expand(*m, inner, false);
        continue;
      }
      if (t == "(" || t == "[" || t == "{") {
        ++depth;
      } else if (t == ")" || t == "]" || t == "}") {
        --depth;
        while (!conditionals.empty() && conditionals.back() > depth) conditionals.pop_back();
      } else if (t == "," || t == ";") {
        while (!conditionals.empty() && conditionals.back() >= depth) conditionals.pop_back();
        last_logical.clear();
      } else if (t == "?") {
        total += 1 + inner;
        conditionals.push_back(depth);
      } else if (t == "&&" || t == "||" || t == "and" || t == "or") {
        /* `T &&name` declares; it does not join two conditions. */
        if (i + 1 < to && (toks[i + 1].text == "," || toks[i + 1].text == ")")) continue;
        if (t != last_logical) total += 1;
        last_logical = t;
      }
    }
  }

  /* The statement at `i`; returns what follows it. */
  size_t statement(const std::vector<Tok> &toks, size_t i, size_t end, int nesting, bool unbraced = false) {
    if (i >= end) return end;
    const std::string &t = toks[i].text;
    if (toks[i].kind == EDG_TOK_LBRACE) {
      const size_t after = past(toks, i, end);
      for (size_t j = i + 1; j + 1 < after;) j = statement(toks, j, after - 1, nesting);
      return after;
    }
    /* As the unbraced body of an `if` or `else`, a loop, switch or goto adds
       nothing and nests nothing; clang-tidy walks only what is inside it. */
    if (t == "if" || t == "for" || t == "while" || t == "switch" || t == "catch") {
      const bool adds = !unbraced || t == "if";
      if (adds) total += 1 + nesting;
      return controlled(toks, i, end, nesting, adds);
    }
    if (t == "do") {
      if (!unbraced) total += 1 + nesting;
      size_t j = statement(toks, i + 1, end, nesting + !unbraced);
      if (j < end && toks[j].text == "while" && j + 1 < end) {
        const size_t after = past(toks, j + 1, end);
        expression(toks, j + 2, after - 1, nesting + !unbraced);
        j = after < end && toks[after].kind == EDG_TOK_SEMI ? after + 1 : after;
      }
      return j;
    }
    if (t == "else" || t == "try" || toks[i].kind == EDG_TOK_SEMI || toks[i].kind == EDG_TOK_RBRACE) return i + 1;
    if (t == "goto" && !unbraced) total += 1;
    if (const Macro *m = macro_at(toks, i, end)) {
      expand(*m, nesting, unbraced);
      size_t j = i + 1;
      if (m->function_like) {
        j = past(toks, i + 1, end);
        expression(toks, i + 2, j - 1, nesting);
      }
      return j < end && toks[j].kind == EDG_TOK_SEMI ? j + 1 : j;
    }
    /* A declaration or expression: up to its `;`, or the `:` of a label. */
    size_t j = i;
    int depth = 0, asked = 0;
    for (; j < end; ++j) {
      const std::string &u = toks[j].text;
      if (u == "(" || u == "[" || u == "{") ++depth;
      else if (u == ")" || u == "]" || u == "}") --depth;
      else if (u == "?") ++asked;
      else if (u == ":" && depth == 0 && asked-- == 0) break;
      else if (u == ";" && depth == 0) break;
    }
    expression(toks, i, j, nesting);
    return j + 1;
  }

  /* The condition and body of the `if`, loop, switch or handler at `i`. */
  size_t controlled(const std::vector<Tok> &toks, size_t i, size_t end, int nesting, bool adds) {
    const bool is_if = toks[i].text == "if";
    size_t j = i + 1;
    if (j < end && toks[j].text == "constexpr") ++j;
    if (j < end && toks[j].kind == EDG_TOK_LPAREN) {
      const size_t after = past(toks, j, end);
      expression(toks, j + 1, after - 1, nesting);
      j = after;
    }
    const bool braced = j < end && toks[j].kind == EDG_TOK_LBRACE;
    j = statement(toks, j, end, nesting + adds, is_if && !braced);
    if (!is_if || j >= end || toks[j].text != "else") return j;
    total += 1;
    ++j;
    if (j < end && toks[j].text == "if") return controlled(toks, j, end, nesting, true);
    return statement(toks, j, end, nesting + 1, j < end && toks[j].kind != EDG_TOK_LBRACE);
  }
};

/* The complexity of the function or lambda whose body opens at `body`, after
   whatever its initializers from `head` add. */
static int cognitive_complexity(const std::vector<Tok> &toks, size_t head, size_t body, size_t end,
                                const Macros &macros) {
  Complexity c{macros};
  if (head < body) c.expression(toks, head, body, 0);
  c.statement(toks, body, end + 1, 0);
  return c.total;
}

/* `alpha, int beta` -> {"alpha", "beta"}; empty where a parameter has no name. */
static std::vector<std::string> parameter_names(const std::vector<Tok> &toks, size_t open,
                                                size_t close) {
  std::vector<std::string> names;
  int depth = 0;
  size_t start = open + 1;
  for (size_t i = open + 1; i <= close; ++i) {
    const std::string &t = toks[i].text;
    if (t == "(" || t == "<" || t == "[" || t == "{") ++depth;
    else if (i != close && (t == ")" || t == ">" || t == "]" || t == "}")) --depth;
    if (i == close || (depth == 0 && t == ",")) {
      size_t e = i;
      for (size_t k = start; k < i; ++k) {
        if (toks[k].text == "=") { e = k; break; }
      }
      const bool named = e >= start + 2 && toks[e - 1].kind == EDG_TOK_IDENTIFIER &&
                         toks[e - 2].text != "::";
      names.push_back(named ? toks[e - 1].text : std::string());
      start = i + 1;
    }
  }
  return names;
}

/* ---- Checks that look up how a name was declared ---- */

/* Names with a type written before them: `T x`, `T<U> &x`. */
class Declarations {
 public:
  struct Decl {
    size_t at = 0;   /* the name */
    size_t type = 0; /* the last name of its type: `vector` in `std::vector<T>` */
    bool pointer = false;
  };

  explicit Declarations(const std::vector<Tok> &toks) : toks_(toks) {
    static const std::unordered_set<std::string> kNot = {
        "return", "throw", "delete", "new", "else", "case", "goto", "typename", "class", "struct",
        "enum", "union", "namespace", "using", "operator", "co_return", "co_await", "co_yield", "do"};
    std::vector<size_t> opens; /* unmatched `<` */
    std::unordered_map<size_t, size_t> open_of;
    for (size_t i = 0; i < toks.size(); ++i) {
      const int k = toks[i].kind;
      if (k == EDG_TOK_LT) {
        opens.push_back(i);
      } else if ((k == EDG_TOK_GT || k == EDG_TOK_GT_GT) && !opens.empty()) {
        for (int n = k == EDG_TOK_GT ? 1 : 2; n > 0 && !opens.empty(); --n) {
          open_of[i] = opens.back(); /* the outermost one of a `>>` */
          opens.pop_back();
        }
      } else if (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE) {
        opens.clear();
      }
      if (k != EDG_TOK_IDENTIFIER || i == 0 || i + 1 >= toks.size() || kNot.count(toks[i].text)) continue;
      const std::string &next = toks[i + 1].text;
      if (next != ";" && next != "=" && next != "," && next != ")" && next != "{" && next != "[" &&
          next != "(" && next != ":") {
        continue;
      }
      Decl d;
      d.at = i;
      size_t j = i - 1;
      while (j > 0 && (toks[j].text == "&" || toks[j].text == "*" || toks[j].text == "&&" ||
                       toks[j].text == "const")) {
        d.pointer |= toks[j].text == "*";
        --j;
      }
      /* `T (&a)[n]` */
      if (j > 0 && j + 1 < i && toks[j].text == "(" && next == ")" && i + 2 < toks.size() && toks[i + 2].text == "[") --j;
      if (toks[j].kind == EDG_TOK_GT || toks[j].kind == EDG_TOK_GT_GT) {
        const auto open = open_of.find(j);
        if (open == open_of.end() || open->second == 0) continue;
        j = open->second - 1;
      }
      if (toks[j].kind != EDG_TOK_IDENTIFIER || kNot.count(toks[j].text)) continue;
      d.type = j;
      decls_[toks[i].text].push_back(d);
    }
  }

  /* The declaration of `name` seen last before `at`, else the first. */
  const Decl *find(const std::string &name, size_t at) const {
    const auto it = decls_.find(name);
    if (it == decls_.end()) return nullptr;
    const auto later = std::lower_bound(it->second.begin(), it->second.end(), at,
                                        [](const Decl &d, size_t pos) { return d.at < pos; });
    return later == it->second.begin() ? &*later : &*(later - 1);
  }

  const std::string &type_name(const Decl &d) const { return toks_[d.type].text; }

 private:
  const std::vector<Tok> &toks_;
  std::unordered_map<std::string, std::vector<Decl>> decls_;
};

static bool builtin_type_word(const std::string &w) {
  static const std::unordered_set<std::string> kWords = {
      "void", "bool", "char", "short", "int", "long", "float", "double", "unsigned", "signed",
      "wchar_t", "char8_t", "char16_t", "char32_t", "size_t", "ssize_t", "ptrdiff_t", "intptr_t",
      "uintptr_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t",
      "uint64_t", "__int128", "__float128", "_Float16", "_Float128", "__int64"};
  return kWords.count(w) > 0;
}

/* A built-in arithmetic type, or a standard alias of one. */
static bool is_arithmetic_word(const std::string &w) {
  static const std::unordered_set<std::string> words = {
      "int",      "char",     "short",    "long",      "float",     "double",    "bool",      "unsigned",
      "signed",   "wchar_t",  "char8_t",  "char16_t",  "char32_t",  "size_t",    "ssize_t",   "ptrdiff_t",
      "int8_t",   "int16_t",  "int32_t",  "int64_t",   "uint8_t",   "uint16_t",  "uint32_t",  "uint64_t",
      "intptr_t", "uintptr_t", "intmax_t", "uintmax_t", "__int128"};
  return words.count(w) > 0;
}

/* Whether `(` at `i` opens `(long)x` or `(std::size_t)x`, which no template
   argument list is followed by. */
static bool cast_to_arithmetic_at(const std::vector<Tok> &toks, size_t i) {
  size_t j = i + 1;
  if (j + 2 < toks.size() && toks[j].is_id("std") && toks[j + 1].kind == EDG_TOK_COLON_COLON) j += 2;
  const size_t type = j;
  while (j < toks.size() && is_arithmetic_word(toks[j].text)) ++j;
  if (j == type || j + 1 >= toks.size() || toks[j].kind != EDG_TOK_RPAREN) return false;
  const Tok &next = toks[j + 1];
  return next.kind == EDG_TOK_NUMBER || next.kind == EDG_TOK_LPAREN || (next.kind == EDG_TOK_IDENTIFIER && !next.is_id("const") &&
                                         !next.is_id("noexcept") && !next.is_id("override") && !next.is_id("final"));
}

/* The value of a numeric literal is one clang-tidy does not call magic. */
void check_declared_type_rules(const SourceBuffer &buf, const std::vector<Tok> &toks,
                               const std::vector<MacroDef> &macros,
                               const std::unordered_set<std::string> &header_macros, bool is_cpp,
                               const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_magic = filter.is_enabled("readability-magic-numbers");
  const bool do_float = filter.is_enabled("google-runtime-float");
  const bool do_cast = is_cpp && filter.is_enabled("google-readability-casting");
  const bool do_emplace = is_cpp && by_token(filter, "modernize-use-emplace");
  const bool do_vector = is_cpp && filter.is_enabled("performance-inefficient-vector-operation");
  const bool do_find = is_cpp && filter.is_enabled("performance-faster-string-find");
  const std::vector<std::string> string_classes =
      do_find ? option_list("performance-faster-string-find", "StringLikeClasses", "") : std::vector<std::string>();
  const bool do_loop = is_cpp && filter.is_enabled("modernize-loop-convert");
  if (!(do_magic || do_float || do_cast || do_emplace || do_vector || do_find || do_loop)) return;

  const size_t n = toks.size(), npos = std::string::npos;
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto is = [&](size_t i, std::string_view s) { return i < n && toks[i].text == s; };
  const auto ident = [&](size_t i) { return kind(i) == EDG_TOK_IDENTIFIER; };
  const auto report = [&](const Tok &t, const char *check, const std::string &msg) {
    out.push_back({buf.path, t.line, t.col, check, msg, {}, false});
  };
  const Declarations decls(toks);
  const auto string_named = [&](size_t i) {
    const Declarations::Decl *d = ident(i) ? decls.find(toks[i].text, i) : nullptr;
    if (d == nullptr) return false;
    const std::string &t = decls.type_name(*d);
    return t == "string" || t == "wstring" || t == "u16string" || t == "u32string" || t == "u8string";
  };

  /* Names that are types here: enums, aliases, classes; and template parameters. */
  std::unordered_set<std::string> types, type_params, constructed;
  for (size_t i = 0; i < n; ++i) { /* `typedef ... X;`, `typedef R (*X)(A);` */
    if (!is(i, "typedef")) continue;
    int depth = 0;
    size_t name = npos;
    for (size_t j = i + 1; j < n; ++j) {
      const int k = kind(j);
      if (k == EDG_TOK_LPAREN && is(j + 1, "*") && ident(j + 2) && depth == 0) {
        name = j + 2;
        break;
      }
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE || k == EDG_TOK_LBRACKET) ++depth;
      else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACE || k == EDG_TOK_RBRACKET) --depth;
      else if (depth == 0 && k == EDG_TOK_SEMI) break;
      else if (depth == 0 && k == EDG_TOK_IDENTIFIER) name = j;
    }
    if (name != npos && ident(name)) types.insert(toks[name].text);
  }
  for (size_t i = 1; i < n; ++i) {
    if (!ident(i)) continue;
    if (types.count(toks[i].text) && is(i + 1, "(") &&
        (is(i - 1, "{") || is(i - 1, ";") || is(i - 1, "}") || is(i - 1, ":") || is(i - 1, "explicit") ||
         is(i - 1, "constexpr"))) {
      constructed.insert(toks[i].text); /* a class with a constructor */
    }
    if (is(i - 1, "typename") || (is(i - 1, "class") && i > 1 && (is(i - 2, "<") || is(i - 2, ",")))) {
      type_params.insert(toks[i].text);
    } else if (is(i - 1, "enum") || is(i - 1, "class") || is(i - 1, "struct") || is(i - 1, "union") ||
               (is(i - 1, "using") && is(i + 1, "="))) {
      types.insert(toks[i].text);
    }
  }

  /* clang-tidy says nothing of an integer written in a function-like macro's
     arguments (a floating literal it does report), or of any number in the
     range of a range-based `for`. */
  std::vector<bool> unnamed(n, false), in_macro(n, false);
  if (do_magic || do_float) {
    std::unordered_set<std::string> fn_macros = header_macros;
    for (const MacroDef &m : macros) fn_macros.insert(m.name);
    fn_macros.insert("va_arg");
    size_t macro_end = 0; /* one past the last token already marked */
    for (size_t i = 0; i + 1 < n; ++i) {
      if (ident(i) && kind(i + 1) == EDG_TOK_LPAREN && i >= macro_end && fn_macros.count(toks[i].text)) {
        const size_t close = find_matching(toks, i + 1);
        if (close == npos) continue;
        for (size_t k = i + 2; k < close; ++k) {
          in_macro[k] = true;
          if (kind(k) == EDG_TOK_NUMBER && !is_floating_literal(toks[k].text)) unnamed[k] = true;
        }
        macro_end = close;
      } else if (is(i, "for") && kind(i + 1) == EDG_TOK_LPAREN) {
        const size_t close = find_matching(toks, i + 1);
        if (close == npos) continue;
        int depth = 0;
        size_t colon = npos;
        for (size_t k = i + 2; k < close; ++k) {
          const int kk = kind(k);
          if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE || kk == EDG_TOK_LBRACKET) ++depth;
          else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RBRACKET) --depth;
          else if (depth == 0 && is(k, "?")) break;
          else if (depth == 0 && kk == EDG_TOK_COLON) { colon = k; break; }
        }
        for (size_t k = colon; colon != npos && k < close; ++k) unnamed[k] = true;
      }
    }
  }

  /* Nor of a C-style cast inside a linkage specification. */
  std::vector<bool> c_linkage(n, false);
  for (size_t i = 0; do_cast && i + 2 < n; ++i) {
    if (c_linkage[i] || !is(i, "extern") || kind(i + 1) != EDG_TOK_STRING) continue;
    size_t end = i + 2;
    for (int depth = 0; end < n; ++end) {
      const int k = kind(end);
      if (k == EDG_TOK_LBRACE || k == EDG_TOK_LPAREN) ++depth;
      else if (k == EDG_TOK_RPAREN) --depth;
      else if (k == EDG_TOK_RBRACE && --depth == 0 && !is(end + 1, ";")) break; /* a block or a body */
      else if (k == EDG_TOK_SEMI && depth == 0) break;
    }
    for (size_t k = i; k <= end && k < n; ++k) c_linkage[k] = true;
  }

  std::unordered_set<std::string> arithmetic_aliases;
  for (size_t i = 0; do_cast && i + 2 < n; ++i) { /* `typedef long X;`, `using X = long;` */
    size_t from = 0, to = 0, name = 0;
    if (is(i, "typedef")) {
      for (to = i + 1; to < n && kind(to) != EDG_TOK_SEMI && kind(to) != EDG_TOK_LBRACE; ++to) {
      }
      if (to >= n || kind(to) != EDG_TOK_SEMI || to < i + 3) continue;
      from = i + 1;
      name = --to;
    } else if (is(i, "using") && ident(i + 1) && is(i + 2, "=")) {
      name = i + 1;
      from = i + 3;
      for (to = from; to < n && kind(to) != EDG_TOK_SEMI; ++to) {
      }
    } else {
      continue;
    }
    bool arithmetic = ident(name) && from < to;
    for (size_t k = from; arithmetic && k < to; ++k) {
      arithmetic = is(k, "std") || is(k, "::") || is_arithmetic_word(toks[k].text) ||
                   arithmetic_aliases.count(toks[k].text);
    }
    if (arithmetic) arithmetic_aliases.insert(toks[name].text);
  }

  std::vector<bool> enum_brace;
  size_t const_until = 0;

  /* A loop that only fills a vector declared just before it. */
  const std::vector<std::string> vector_like =
      do_vector ? option_list("performance-inefficient-vector-operation", "VectorLikeClasses", "::std::vector")
                : std::vector<std::string>();
  const auto filled_vector = [&](size_t i) {
      const size_t close = find_matching(toks, i + 1);
      if (close == npos) return;
      size_t semi1 = npos, semi2 = npos, colon = npos;
      int depth = 0;
      for (size_t k = i + 2; k < close; ++k) {
        const int kk = kind(k);
        if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE) ++depth;
        else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE) --depth;
        else if (depth == 0 && kk == EDG_TOK_SEMI) (semi1 == npos ? semi1 : semi2) = k;
        else if (depth == 0 && kk == EDG_TOK_COLON) colon = k;
      }
      bool counting = false;
      if (semi2 != npos && semi1 > i + 4 && is(semi1 - 1, "0") && is(semi1 - 2, "=") && ident(semi1 - 3)) {
        const std::string &v = toks[semi1 - 3].text;
        counting = toks[semi1 + 1].text == v && is(semi1 + 2, "<") && close == semi2 + 3 &&
                   ((is(semi2 + 1, "++") && toks[semi2 + 2].text == v) ||
                    (toks[semi2 + 1].text == v && is(semi2 + 2, "++")));
      }
      /* The bound is the whole right side of the `<`, and holds no temporary
         of the kind `std::min(n, 3)` or `std::min({a, b})` makes. */
      if (counting) {
        int inner = 0;
        for (size_t k = semi1 + 3; k < semi2; ++k) {
          const int kk = kind(k);
          if (kk == EDG_TOK_LPAREN) ++inner;
          else if (kk == EDG_TOK_RPAREN) --inner;
          if (inner == 0 && (is(k, "&&") || is(k, "||") || is(k, "?"))) return;
          if ((is(k, "min") || is(k, "max")) && is(k - 1, "::")) {
            size_t open = k + 1;
            while (open < semi2 && kind(open) != EDG_TOK_LPAREN) ++open;
            const size_t end = open < semi2 ? find_matching(toks, open) : npos;
            for (size_t a = open; end != npos && a < end; ++a) {
              if (kind(a) == EDG_TOK_NUMBER || kind(a) == EDG_TOK_LBRACE) return;
            }
          }
        }
      }
      /* A range-based `for` counts when its range names a container: `v`,
         `a.v`, `p->v`, but not a call or an element. */
      bool ranged = semi1 == npos && colon != npos && ident(colon + 1);
      for (size_t k = colon + 2; ranged && k < close; k += 2) {
        ranged = (is(k, ".") || is(k, "->")) && ident(k + 1) && k + 1 < close;
      }
      /* A member's type is often declared elsewhere, so only a name of its own
         is held to the containers. */
      if (ranged && colon + 2 == close) {
        static const std::unordered_set<std::string> kSized = {
            "vector", "set", "unordered_set", "map", "unordered_map", "array", "deque", "auto"};
        const Declarations::Decl *d = decls.find(toks[close - 1].text, colon);
        ranged = d == nullptr || kSized.count(decls.type_name(*d)) != 0;
      } else if (ranged && is(colon + 2, "->")) {
        /* Not through a smart pointer's operator->. */
        const Declarations::Decl *d = decls.find(toks[colon + 1].text, colon);
        ranged = d == nullptr || d->pointer || decls.type_name(*d).find("_ptr") == std::string::npos;
      }
      if (!counting && !ranged) return;
      const bool braced = kind(close + 1) == EDG_TOK_LBRACE;
      const size_t s = close + (braced ? 2 : 1);
      if (!(ident(s) && kind(s + 1) == EDG_TOK_DOT && (is(s + 2, "push_back") || is(s + 2, "emplace_back")) &&
            kind(s + 3) == EDG_TOK_LPAREN)) {
        return;
      }
      const size_t call_end = find_matching(toks, s + 3);
      if (call_end == npos || !is(call_end + 1, ";") || (braced && kind(call_end + 2) != EDG_TOK_RBRACE)) return;
      const std::string &name = toks[s].text;
      int up = 0;
      for (size_t k = i; k-- > 0;) {
        if (kind(k) == EDG_TOK_RBRACE) ++up;
        else if (kind(k) == EDG_TOK_LBRACE && up-- == 0) break;
        if (toks[k].text != name) continue;
        const Declarations::Decl *d = decls.find(name, k + 1);
        const bool bare = is(k + 1, ";") || (is(k + 1, "{") && is(k + 2, "}") && is(k + 3, ";"));
        if (up == 0 && bare && d != nullptr && d->at == k && names_class(vector_like, decls.type_name(*d))) {
          report(toks[s], "performance-inefficient-vector-operation",
                 "'" + toks[s + 2].text +
                     "' is called inside a loop; consider pre-allocating the container capacity before the loop");
        }
        break;
      }
  };

  const bool ignore_widths = !do_magic || option_bool("readability-magic-numbers", "IgnoreBitFieldsWidths", true);
  const bool ignore_aliases = do_magic && option_bool("readability-magic-numbers", "IgnoreTypeAliases", false);
  bool in_alias = false; /* inside `using X = ...;` or `typedef ...;` */
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (do_magic) {
      if (ignore_aliases) {
        if (is(i, "typedef") || (is(i, "using") && i + 2 < n && kind(i + 2) == EDG_TOK_ASSIGN)) in_alias = true;
        else if (t.kind == EDG_TOK_SEMI) in_alias = false;
      }
      if (t.kind == EDG_TOK_LBRACE) {
        size_t j = i;
        while (j > 0 && (ident(j - 1) || kind(j - 1) == EDG_TOK_COLON || is(j - 1, "::"))) --j;
        bool in_enum = false;
        for (size_t k = j; k < i; ++k) in_enum |= is(k, "enum");
        enum_brace.push_back(in_enum);
      } else if (t.kind == EDG_TOK_RBRACE && !enum_brace.empty()) {
        enum_brace.pop_back();
      }
      /* `const T x = ...;`: what follows the name is a constant's value. */
      if (i > const_until && (t.kind == EDG_TOK_ASSIGN || t.kind == EDG_TOK_LBRACE ||
                              t.kind == EDG_TOK_LPAREN) &&
          i > 1 && (ident(i - 1) || kind(i - 1) == EDG_TOK_RBRACKET) &&
          /* `f() const override {` opens a body, not an initializer. */
          !is(i - 1, "override") && !is(i - 1, "final") && !is(i - 1, "noexcept")) {
        size_t j = i - 1;
        int depth = kind(j) == EDG_TOK_RBRACKET ? 1 : 0;
        bool is_const = false, pointer = false, reference = false, typed = false;
        while (j > 0) {
          const int k = kind(j - 1);
          if (k == EDG_TOK_RBRACKET || k == EDG_TOK_GT) ++depth;
          else if (k == EDG_TOK_LBRACKET || k == EDG_TOK_LT) --depth;
          else if (depth <= 0 && (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE ||
                                  k == EDG_TOK_LPAREN || k == EDG_TOK_RPAREN || k == EDG_TOK_COMMA ||
                                  k == EDG_TOK_ASSIGN)) {
            break;
          }
          --j;
          if (depth > 0) continue;
          typed |= kind(j) == EDG_TOK_IDENTIFIER;
          if (is(j, "constexpr") || (is(j, "const") && !pointer)) is_const = true;
          else if (is(j, "*")) pointer = true;
          else if (is(j, "&")) reference = true;
        }
        if (is_const && typed && !reference) {
          /* The bounds in `const T x[16] = ...` are part of the constant too. */
          while (!out.empty() && out.back().check == "readability-magic-numbers" &&
                 (out.back().line > toks[j].line ||
                  (out.back().line == toks[j].line && out.back().col >= toks[j].col))) {
            out.pop_back();
          }
          int nest = 0;
          size_t k = i;
          for (; k < n; ++k) {
            const int kk = kind(k);
            if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE || kk == EDG_TOK_LBRACKET) ++nest;
            else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RBRACKET) {
              if (--nest < 0) break;
            } else if (nest == 0 && (kk == EDG_TOK_SEMI || kk == EDG_TOK_COMMA)) {
              break;
            }
          }
          /* `const int a = 5, b[] = {6};`: the later declarators too. */
          while (kind(k) == EDG_TOK_COMMA && ident(k + 1)) {
            size_t e = k + 2;
            while (e < n && kind(e) == EDG_TOK_LBRACKET && find_matching(toks, e) != npos) {
              e = find_matching(toks, e) + 1;
            }
            if (!(kind(e) == EDG_TOK_ASSIGN || kind(e) == EDG_TOK_LBRACE)) break;
            for (k = e, nest = 0; k < n; ++k) {
              const int kk = kind(k);
              if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE || kk == EDG_TOK_LBRACKET) ++nest;
              else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RBRACKET) {
                if (--nest < 0) break;
              } else if (nest == 0 && (kk == EDG_TOK_SEMI || kk == EDG_TOK_COMMA)) {
                break;
              }
            }
          }
          const_until = k;
        }
      }
      if (t.kind == EDG_TOK_NUMBER && !in_alias && i >= const_until && !unnamed[i] && !is_ignored_number(t.text) &&
          !(!enum_brace.empty() && enum_brace.back())) {
        /* `int a : 5;` */
        const bool bit_field = i > 2 && kind(i - 1) == EDG_TOK_COLON && ident(i - 2) &&
                               (ident(i - 3) || is(i - 3, ",")) && !is(i - 3, "case") &&
                               (is(i + 1, ";") || is(i + 1, "=") || is(i + 1, ","));
        if (!bit_field || !ignore_widths) {
          report(t, "readability-magic-numbers",
                 t.text + " is a magic number; consider replacing it with a named constant");
        }
      }
    }

    /* Nothing a function-like macro was given is reported. */
    if (do_float && !in_macro[i]) {
      if (t.text == "long" && i + 1 < n && is(i + 1, "double")) {
        report(t, "google-runtime-float", "'long double' type is not portable and should not be used");
      } else if (t.kind == EDG_TOK_NUMBER && (t.text.back() == 'L' || t.text.back() == 'l') &&
                 is_floating_literal(t.text)) {
        report(t, "google-runtime-float",
               "'long double' type from literal suffix 'L' is not portable and should not be used");
      }
    }

    /* `(T)x` */
    if (do_cast && !c_linkage[i] && t.kind == EDG_TOK_LPAREN && i > 0) {
      const Tok &prev = toks[i - 1];
      const bool after_operator =
          prev.kind == EDG_TOK_IDENTIFIER ? (prev.text == "return" || prev.text == "throw" ||
                                             prev.text == "case" || prev.text == "co_return")
                                          : (prev.kind != EDG_TOK_RBRACKET &&
                                             /* `a > (int)b`, not `f<T>(x)` */
                                             (prev.kind != EDG_TOK_GT ||
                                              cast_to_arithmetic_at(toks, i)));
      size_t j = i + 1;
      bool builtin = false, known = false, pointer = false;
      size_t names = 0;
      std::string name;
      while (is(j, "const") || is(j, "volatile") || is(j, "struct") || is(j, "class") || is(j, "enum")) {
        known |= !is(j, "const") && !is(j, "volatile");
        ++j;
      }
      while (ident(j) || is(j, "::")) {
        if (ident(j)) {
          const std::string &w = toks[j].text;
          if (is(j, "const") || is(j, "volatile")) {
            ++j;
            continue;
          }
          if (is(j + 1, "::")) { /* a qualifier: the name after it is the type */
            j += 2;
            continue;
          }
          if (builtin_type_word(w)) builtin = true;
          else ++names, name = w;
        }
        ++j;
      }
      if (is(j, "<")) {
        int depth = 0;
        for (; j < n; ++j) {
          if (is(j, "<")) ++depth;
          else if (is(j, ">")) --depth;
          else if (is(j, ">>")) depth -= 2;
          else if (is(j, ";") || is(j, "{")) break;
          if (depth <= 0) break;
        }
        ++j;
      }
      while (is(j, "*") || is(j, "&") || is(j, "&&") || is(j, "const")) {
        pointer |= !is(j, "const");
        ++j;
      }
      known |= builtin || types.count(name) || type_params.count(name);
      const bool shaped = (builtin && names == 0) || (!builtin && names == 1);
      const size_t after = j + 1;
      const int k = kind(after);
      const bool operand = k == EDG_TOK_IDENTIFIER ? !is(after, "const") && !is(after, "noexcept") &&
                                                         !is(after, "override") && !is(after, "final")
                                                   : (k == EDG_TOK_NUMBER || k == EDG_TOK_STRING ||
                                                      is(after, "'"));
      const bool more = (known || pointer) && (k == EDG_TOK_LPAREN || k == EDG_TOK_AMP || k == EDG_TOK_STAR ||
                                               k == EDG_TOK_MINUS || k == EDG_TOK_EXCLAIM || is(after, "~"));
      const bool literal = k == EDG_TOK_IDENTIFIER || k == EDG_TOK_NUMBER || k == EDG_TOK_STRING ||
                           (!toks.empty() && after < n && !toks[after].text.empty() &&
                            toks[after].text[0] == '\'');
      if (after_operator && shaped && kind(j) == EDG_TOK_RPAREN && (operand || more || literal) &&
          !(builtin && !pointer && is(j - 1, "void"))) {
        const Declarations::Decl *from = ident(after) && !is(after + 1, "->") && !is(after + 1, "[") &&
                                                 !is(after + 1, ".") && !is(after + 1, "(")
                                             ? decls.find(toks[after].text, after)
                                             : nullptr;
        const bool vague = pointer || type_params.count(name) || (from != nullptr && from->pointer);
        report(t, "google-readability-casting",
               vague ? "C-style casts are discouraged; use static_cast/const_cast/reinterpret_cast"
                     : "C-style casts are discouraged; use static_cast");
      }
    }

    /* `T(x)` of an arithmetic type is the same cast. */
    if (do_cast && !c_linkage[i] && i > 1 && kind(i + 1) == EDG_TOK_LPAREN && ident(i) &&
        (is_arithmetic_word(t.text) || arithmetic_aliases.count(t.text))) {
      const size_t first = is(i - 1, "::") && is(i - 2, "std") ? i - 2 : i;
      const Tok &prev = toks[first > 0 ? first - 1 : 0];
      const bool in_expression =
          prev.kind == EDG_TOK_IDENTIFIER
              ? prev.text == "return" || prev.text == "throw" || prev.text == "case" || prev.text == "co_return"
              : first > 0 && prev.kind != EDG_TOK_SEMI && prev.kind != EDG_TOK_LBRACE &&
                    prev.kind != EDG_TOK_RBRACE && prev.kind != EDG_TOK_DOT && prev.kind != EDG_TOK_ARROW &&
                    prev.kind != EDG_TOK_COLON_COLON && prev.kind != EDG_TOK_RBRACKET;
      const size_t close = find_matching(toks, i + 1);
      if (in_expression && close != npos && close > i + 2) {
        /* one argument, and not a parameter list */
        bool one = !is(i + 2, "*") || kind(i + 3) != EDG_TOK_RPAREN;
        int depth = 0;
        for (size_t k = i + 2; k < close; ++k) {
          const int kk = kind(k);
          if (kk == EDG_TOK_LPAREN || kk == EDG_TOK_LBRACE || kk == EDG_TOK_LBRACKET) ++depth;
          else if (kk == EDG_TOK_RPAREN || kk == EDG_TOK_RBRACE || kk == EDG_TOK_RBRACKET) --depth;
          else if (depth == 0 && kk == EDG_TOK_COMMA) one = false;
        }
        const bool parameter_types = is_arithmetic_word(toks[i + 2].text) && !is(i + 3, "(");
        /* `int (&a)[4]` and `int (*f[2])(int)` declare. */
        one = one && !((is(i + 2, "&") || is(i + 2, "*") || is(i + 2, "&&")) && (is(close + 1, "[") || is(close + 1, "(")));
        const bool in_template = (is(first - 1, "<") || is(first - 1, ",")) &&
                                 (is(close + 1, ">") || is(close + 1, ">>"));
        if (one && !parameter_types && !is(i + 2, "const") && !is(i + 2, "*") && !in_template) {
          report(toks[first], "google-readability-casting", "C-style casts are discouraged; use static_cast");
        }
      }
    }

    /* `v.push_back(T(...))` -> `v.emplace_back(...)` */
    if (do_emplace && i > 1 && (t.text == "push_back" || t.text == "push_front" || t.text == "push") &&
        (kind(i - 1) == EDG_TOK_DOT || kind(i - 1) == EDG_TOK_ARROW) && kind(i + 1) == EDG_TOK_LPAREN &&
        ident(i - 2)) {
      const Declarations::Decl *c = decls.find(toks[i - 2].text, i - 2);
      const std::string container = c ? decls.type_name(*c) : "";
      const bool has = t.text == "push_back"
                           ? container == "vector" || container == "list" || container == "deque"
                       : t.text == "push_front"
                           ? container == "list" || container == "deque" || container == "forward_list"
                           : container == "stack" || container == "queue" || container == "priority_queue";
      const size_t close = find_matching(toks, i + 1);
      size_t e = has ? c->type + 2 : n; /* the element type: `<std::pair<a, b>` */
      if (is(e, "std") && is(e + 1, "::")) e += 2;
      const std::string element = e < n ? toks[e].text : "";
      const size_t a = i + 2;
      if (has && close != npos && a < close && element != "" && !builtin_type_word(element)) {
        bool pointer_element = false;
        for (size_t k = e; k < c->at; ++k) pointer_element |= is(k, "*") || is(k, "unique_ptr") ||
                                                              is(k, "shared_ptr") || is(k, "function");
        size_t b = a;
        if (is(b, "std") && is(b + 1, "::")) b += 2;
        const bool call = (ident(b) && (kind(b + 1) == EDG_TOK_LPAREN || kind(b + 1) == EDG_TOK_LBRACE) &&
                           find_matching(toks, b + 1) == close - 1) ||
                          (ident(b) && is(b + 1, "<"));
        const bool temporary = call && (toks[b].text == element ||
                                        ((toks[b].text == "make_pair" || toks[b].text == "pair") &&
                                         element == "pair"));
        /* converted to the element type: a literal or a value of another type */
        bool converted = false;
        if (close == a + 1) {
          const bool text = kind(a) == EDG_TOK_STRING;
          const Declarations::Decl *v = ident(a) ? decls.find(toks[a].text, a) : nullptr;
          if (element == "string") {
            converted = text || (v && decls.type_name(*v) == "char" && v->pointer);
          } else {
            converted = (text || kind(a) == EDG_TOK_NUMBER) && types.count(element) > 0;
          }
        }
        if (!pointer_element && (temporary || converted || (kind(a) == EDG_TOK_LBRACE && find_matching(toks, a) == close - 1 &&
                                                            (element == "pair" || constructed.count(element))))) {
          report(t, "modernize-use-emplace",
                 t.text == "push" ? "use emplace instead of push"
                                  : "use emplace" + t.text.substr(4) + " instead of " + t.text);
        }
      }
    }

    /* A loop that only fills a vector declared just before it */
    if (do_vector && t.is_id("for") && i > 0 && kind(i + 1) == EDG_TOK_LPAREN &&
        (kind(i - 1) == EDG_TOK_SEMI || kind(i - 1) == EDG_TOK_LBRACE || kind(i - 1) == EDG_TOK_RBRACE)) {
      filled_vector(i);
    }

    /* `s.find("x")`, `s += "x"` */
    if (do_find && i + 1 < n) {
      size_t literal = npos;
      std::string function;
      if ((t.is_id("find") || t.is_id("rfind") || t.is_id("find_first_of") || t.is_id("find_last_of") ||
           t.is_id("find_first_not_of") || t.is_id("find_last_not_of") || t.is_id("starts_with") ||
           t.is_id("ends_with") || t.is_id("contains")) &&
          i > 0 && kind(i - 1) == EDG_TOK_DOT && kind(i + 1) == EDG_TOK_LPAREN && kind(i + 2) == EDG_TOK_STRING) {
        /* the overload with a count takes no character */
        const size_t close = find_matching(toks, i + 1);
        int commas = 0;
        for (size_t k = i + 3; close != npos && k < close; ++k) commas += kind(k) == EDG_TOK_COMMA;
        /* A receiver declared with another type has a `find` of its own. */
        const Declarations::Decl *receiver = i >= 2 && ident(i - 2) ? decls.find(toks[i - 2].text, i - 2) : nullptr;
        const std::string receiver_type = receiver != nullptr ? decls.type_name(*receiver) : std::string();
        bool other_class = false;
        for (size_t c = 0; !receiver_type.empty() && !other_class && c + 2 < n; ++c) {
          other_class = (is(c, "struct") || is(c, "class")) && is(c + 1, receiver_type.c_str()) &&
                        (kind(c + 2) == EDG_TOK_LBRACE || is(c + 2, ":"));
        }
        if (!string_classes.empty()) { /* StringLikeClasses: those and no others */
          other_class = !receiver_type.empty() && !names_class(string_classes, receiver_type);
        }
        if (!other_class && close != npos && commas < 2 && (is(i + 3, ",") || is(i + 3, ")"))) {
          literal = i + 2;
          function = t.text;
        }
      } else if (t.text == "+=" && i > 0 && kind(i + 1) == EDG_TOK_STRING && (is(i + 2, ";") || is(i + 2, ")"))) {
        size_t j = i - 1;
        while (j > 0 && kind(j) == EDG_TOK_RBRACKET) {
          while (j > 0 && kind(j) != EDG_TOK_LBRACKET) --j;
          if (j > 0) --j;
        }
        if (string_named(j)) {
          literal = i + 1;
          function = "operator+=";
        }
      }
      if (literal != npos) {
        std::string s = toks[literal].text;
        const size_t quote = s.find('"');
        const std::string prefix = quote == std::string::npos ? "" : s.substr(0, quote);
        if (prefix == "L" || prefix == "u" || prefix == "U" || prefix == "u8") s = s.substr(quote);
        std::string c;
        if (s.size() == 3 && s[0] == '"' && s[2] == '"') c = s[1] == '\'' ? "\\'" : std::string(1, s[1]);
        else if (s.size() == 4 && s[0] == '"' && s[3] == '"' && s[1] == '\\') c = s[2] == '"' ? "\"" : s.substr(1, 2);
        if (!c.empty()) {
          out.push_back({buf.path, toks[literal].line, toks[literal].col, "performance-faster-string-find",
                         "'" + function + "' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character",
                         {{toks[literal].offset, toks[literal].len, prefix + "'" + c + "'"}}, false});
        }
      }
    }

    /* `for (i = 0; i < v.size(); ++i) v[i]` -> range-for */
    if (do_loop && t.is_id("for") && kind(i + 1) == EDG_TOK_LPAREN) {
      const size_t close = find_matching(toks, i + 1);
      if (close == npos) continue;
      size_t semi1 = npos, semi2 = npos;
      for (size_t k = i + 2; k < close; ++k) {
        if (kind(k) == EDG_TOK_SEMI) (semi1 == npos ? semi1 : semi2) = k;
      }
      if (semi2 == npos) continue;
      size_t eq = i + 2;
      while (eq < semi1 && kind(eq) != EDG_TOK_ASSIGN) ++eq;
      if (eq >= semi1 || !ident(eq - 1)) continue;
      const std::string var = toks[eq - 1].text;
      if (!(toks[semi1 + 1].text == var && close == semi2 + 3 &&
            ((is(semi2 + 1, "++") && toks[semi2 + 2].text == var) ||
             (toks[semi2 + 1].text == var && is(semi2 + 2, "++"))))) {
        continue;
      }
      const auto text = [&](size_t b, size_t e) {
        std::string s;
        for (size_t k = b; k < e; ++k) s += toks[k].text;
        return s;
      };
      std::string container;
      bool iterator = false;
      /* `it = v.begin(), e = v.end(); it != e` */
      size_t comma = eq + 1;
      while (comma < semi1 && !(is(comma, ",") && is(comma + 2, "=") && ident(comma + 1))) ++comma;
      if (comma < semi1 && semi2 == semi1 + 4 && is(semi1 + 2, "!=") && toks[comma + 1].text == toks[semi1 + 3].text &&
          (is(semi1 - 3, "end") || is(semi1 - 3, "cend")) && is(semi1 - 2, "(") && is(semi1 - 1, ")") &&
          (is(semi1 - 4, ".") || is(semi1 - 4, "->"))) {
        container = text(comma + 3, semi1 - 4);
        const std::string begin = text(eq + 1, comma);
        iterator = begin == container + toks[semi1 - 4].text + "begin()" ||
                   begin == container + toks[semi1 - 4].text + "cbegin()";
        if (!iterator) continue;
      } else if (is(semi1 + 2, "!=") && (is(semi2 - 3, "end") || is(semi2 - 3, "cend")) && is(semi2 - 2, "(") &&
          is(semi2 - 1, ")") && (is(semi2 - 4, ".") || is(semi2 - 4, "->"))) {
        container = text(semi1 + 3, semi2 - 4);
        const std::string begin = text(eq + 1, semi1);
        iterator = begin == container + toks[semi2 - 4].text + "begin()" ||
                   begin == container + toks[semi2 - 4].text + "cbegin()";
        if (!iterator) continue;
      } else if ((is(semi1 + 2, "<") || is(semi1 + 2, "!=")) &&
                 (is(eq + 1, "0") || is(eq + 1, "0u") || is(eq + 1, "0U") || is(eq + 1, "0uz") || is(eq + 1, "0UL") ||
                  is(eq + 1, "0ul"))) {
        if (is(semi2 - 3, "size") && is(semi2 - 2, "(") && is(semi2 - 1, ")") && is(semi2 - 4, ".")) {
          container = text(semi1 + 3, semi2 - 4);
        } else if (semi2 == semi1 + 4) {
          if (kind(semi1 + 3) == EDG_TOK_NUMBER) {
            container = "[" + toks[semi1 + 3].text; /* an array of that size */
          } else if (eq + 7 < semi1 && is(eq + 2, ",") && toks[eq + 3].text == toks[semi1 + 3].text &&
                     is(semi1 - 3, "size") && is(semi1 - 4, ".")) {
            container = text(eq + 5, semi1 - 4);
          }
        }
      }
      if (container.empty()) continue;
      const bool braced = kind(close + 1) == EDG_TOK_LBRACE;
      const size_t end = braced ? find_matching(toks, close + 1) : find_statement_end(toks, close + 1);
      if (end == npos) continue;
      size_t uses = 0;
      bool only_elements = true;
      for (size_t k = close + 1; only_elements && k <= end && k < n; ++k) {
        if (toks[k].text != var || is(k - 1, ".") || is(k - 1, "->")) continue;
        ++uses;
        if (iterator) {
          only_elements = is(k + 1, "->") || (is(k - 1, "*") && !ident(k - 2) && (!is(k - 2, ")") || k - 2 == close));
          continue;
        }
        only_elements = false;
        /* `v.at(i)` of a standard container; another class's `at` says nothing. */
        bool at = is(k - 1, "(") && is(k - 2, "at") && is(k - 3, ".") && is(k + 1, ")") && ident(k - 4);
        if (at) {
          const Declarations::Decl *d = decls.find(toks[k - 4].text, k - 4);
          const std::string type = d != nullptr ? decls.type_name(*d) : std::string();
          at = type == "vector" || type == "array" || type == "deque" || type == "string" || type == "span";
        }
        if (!at && (!is(k - 1, "[") || !is(k + 1, "]"))) continue;
        /* the chain before `[` or `.at(` */
        const size_t last = at ? k - 4 : k - 2;
        size_t b = last;
        while (b >= 2 && (is(b - 1, ".") || is(b - 1, "->") || is(b - 1, "::"))) b -= 2;
        if (container[0] == '[') {
          const Declarations::Decl *d = decls.find(toks[last].text, last);
          /* `a[4]` and `(&a)[4]` */
          const size_t bracket = d == nullptr ? 0 : d->at + (is(d->at + 1, ")") ? 2 : 1);
          only_elements = d != nullptr && is(bracket, "[") && toks[bracket + 1].text == container.substr(1);
        } else {
          only_elements = text(b, last + 1) == container;
        }
      }
      if (only_elements && uses > 0) {
        bool grows = false;
        for (size_t k = close + 1; k + 2 <= end; ++k) {
          grows |= (is(k + 1, "push_back") || is(k + 1, "emplace_back") || is(k + 1, "erase") ||
                    is(k + 1, "insert") || is(k + 1, "clear") || is(k + 1, "resize")) &&
                   is(k, ".") && toks[k - 1].text == container;
        }
        /* MinConfidence safe: not one that asks the container again each time round. */
        const bool asks_again = semi2 >= semi1 + 4 && is(semi2 - 2, "(") && is(semi2 - 1, ")") &&
                                (is(semi2 - 3, "end") || is(semi2 - 3, "cend") || is(semi2 - 3, "size"));
        if (!grows && !(asks_again && option_string("modernize-loop-convert", "MinConfidence", "reasonable") == "safe")) {
          report(t, "modernize-loop-convert", "use range-based for loop instead");
        }
      }
    }
  }
}

/* ---- bugprone-use-after-move: a walk over each function's statements ----

   The state is the set of variables that may hold a moved-from value, merged
   where control flow joins; loops are walked twice to follow the back edge. */

class UseAfterMove {
 public:
  UseAfterMove(const SourceBuffer &buf, const std::vector<Tok> &toks,
               const std::vector<FunctionSpan> &functions, std::vector<Diagnostic> &out)
      : buf_(buf), toks_(toks), out_(out) {
    for (const FunctionSpan &f : functions) note_reference_params(f.name, f.open, f.close);
    /* and functions only declared: `void take(A &);` */
    for (size_t i = 2; i < toks.size(); ++i) {
      if (kind(i) != EDG_TOK_LPAREN || !ident(i - 1) || !(ident(i - 2) || is(i - 2, "*") || is(i - 2, "&"))) {
        continue;
      }
      const size_t close = find_matching(toks, i);
      if (close != std::string::npos && (is(close + 1, ";") || is(close + 1, "noexcept"))) {
        note_reference_params(i - 1, i, close);
      }
    }
    for (const FunctionSpan &f : functions) function(f);
  }

 private:
  struct State {
    bool live = true;
    std::map<std::string, std::set<size_t>> moved; /* name -> the moves reaching here */
  };
  struct Jumps {
    std::vector<State> *breaks = nullptr, *continues = nullptr;
    const State *cases = nullptr; /* the state at the enclosing switch */
  };
  struct Use { size_t at; std::string name; };

  const SourceBuffer &buf_;
  const std::vector<Tok> &toks_;
  std::vector<Diagnostic> &out_;
  std::unordered_map<std::string, std::string> types_; /* locals and parameters */
  std::unordered_map<std::string, std::set<size_t>> mutable_params_; /* function -> positions */
  /* InvalidationFunctions and ReinitializationFunctions, and where the former were called. */
  const std::vector<std::string> invalidators_ = option_list("bugprone-use-after-move", "InvalidationFunctions", "");
  const std::vector<std::string> reviving_ = option_list("bugprone-use-after-move", "ReinitializationFunctions", "");
  std::unordered_map<size_t, std::string> invalidated_by_;

  /* Whether an entry of `names` is the function written at `at`: its last part,
     with what qualifies it as written, or the object's class, a part of it. */
  bool listed(const std::vector<std::string> &names, size_t at, const std::string &object_type) const {
    for (const std::string &entry : names) {
      const size_t colons = entry.rfind("::");
      if (entry.compare(colons == std::string::npos ? 0 : colons + 2, std::string::npos, toks_[at].text) != 0) continue;
      const std::string scope = "::" + (colons == std::string::npos ? "" : entry.substr(entry.find_first_not_of(':'),
                                        colons - std::min(colons, entry.find_first_not_of(':'))) + "::");
      if (!object_type.empty()) {
        const size_t end = scope.size() < 4 ? 0 : scope.size() - 2;
        const std::string cls = end == 0 ? "" : scope.substr(scope.rfind("::", end - 1) + 2, end - scope.rfind("::", end - 1) - 2);
        if (cls.empty() || (" " + object_type + " ").find(" " + cls + " ") != std::string::npos) return true;
        continue;
      }
      std::string written = "::";
      for (size_t i = at; i >= 2 && is(i - 1, "::") && ident(i - 2); i -= 2) written = "::" + toks_[i - 2].text + written;
      if (scope.size() >= written.size() && scope.compare(scope.size() - written.size(), std::string::npos, written) == 0) {
        return true;
      }
    }
    return false;
  }
  std::unordered_set<size_t> reported_moves_, reported_uses_;
  std::vector<std::vector<std::string>> scopes_;
  std::vector<Use> *uses_ = nullptr;

  int kind(size_t i) const { return i < toks_.size() ? toks_[i].kind : (int)EDG_TOK_EOF; }
  bool is(size_t i, const char *s) const { return i < toks_.size() && toks_[i].text == s; }
  bool ident(size_t i) const { return kind(i) == EDG_TOK_IDENTIFIER; }

  static void merge(State &into, const State &from) {
    if (!from.live) return;
    if (!into.live) {
      into = from;
      return;
    }
    for (const auto &m : from.moved) into.moved[m.first].insert(m.second.begin(), m.second.end());
  }

  /* One past the bracket closing the one at `i`, not beyond `e`. */
  size_t skip_group(size_t i, size_t e) const {
    int depth = 0;
    for (; i < e; ++i) {
      const int k = kind(i);
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) ++depth;
      else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_RBRACE) {
        if (--depth <= 0) return i + 1;
      }
    }
    return e;
  }

  /* The first `what` outside brackets in [b, e), or e. */
  size_t top_level(size_t b, size_t e, const char *what) const {
    for (size_t i = b; i < e;) {
      if (is(i, what)) return i;
      const int k = kind(i);
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) i = skip_group(i, e);
      else ++i;
    }
    return e;
  }

  /* Parameter lists: split at commas outside brackets and template arguments. */
  std::vector<std::pair<size_t, size_t>> split_params(size_t open, size_t close) const {
    std::vector<std::pair<size_t, size_t>> parts;
    int angle = 0;
    size_t start = open + 1;
    for (size_t i = open + 1; i < close;) {
      const int k = kind(i);
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) {
        i = skip_group(i, close);
        continue;
      }
      if (k == EDG_TOK_LT) ++angle;
      else if (k == EDG_TOK_GT && angle > 0) --angle;
      else if (k == EDG_TOK_GT_GT) angle = angle > 2 ? angle - 2 : 0;
      else if (k == EDG_TOK_COMMA && angle == 0) {
        parts.emplace_back(start, i);
        start = i + 1;
      }
      ++i;
    }
    if (start < close) parts.emplace_back(start, close);
    return parts;
  }

  std::string join(size_t b, size_t e) const {
    std::string s;
    for (size_t i = b; i < e; ++i) s += toks_[i].text + " ";
    return s;
  }

  void note_reference_params(size_t at, size_t open, size_t close) {
    const std::string &name = toks_[at].text;
    const auto parts = split_params(open, close);
    for (size_t p = 0; p < parts.size(); ++p) {
      const std::string type = " " + join(parts[p].first, parts[p].second);
      if (type.find(" const ") == std::string::npos &&
          (type.find(" & ") != std::string::npos || type.find(" * ") != std::string::npos)) {
        mutable_params_[name].insert(p);
      }
    }
  }

  void declare(const std::string &name, const std::string &type, State &s) {
    types_[name] = type;
    s.moved.erase(name);
    if (!scopes_.empty()) scopes_.back().push_back(name);
  }

  /* The further declarators of `T a, b = x, *c;` after the first, at `name`. */
  void declare_rest(size_t name, size_t e, const std::string &type, State &s) {
    for (size_t j = name + 1, depth = 0; j < e; ++j) {
      if (is(j, "(") || is(j, "[") || is(j, "{")) ++depth;
      else if (is(j, ")") || is(j, "]") || is(j, "}")) --depth;
      if (depth != 0 || !is(j, ",")) continue;
      size_t k = j + 1;
      while (is(k, "*") || is(k, "&") || is(k, "const")) ++k;
      if (k < e && ident(k) && (k + 1 == e || is(k + 1, ",") || is(k + 1, "=") || is(k + 1, "(") ||
                                is(k + 1, "{") || is(k + 1, "["))) {
        declare(toks_[k].text, type, s);
      }
    }
  }

  void params(size_t open, size_t close, State &s) {
    for (const auto &part : split_params(open, close)) {
      size_t end = top_level(part.first, part.second, "=");
      if (end > part.first + 1 && ident(end - 1)) {
        declare(toks_[end - 1].text, join(part.first, end - 1), s);
      }
    }
  }

  void function(const FunctionSpan &f) {
    bool moves = false;
    for (size_t i = f.close; !moves && i < f.end; ++i) {
      moves = is(i, "std") && is(i + 1, "::") && (is(i + 2, "move") || is(i + 2, "forward"));
      if (is(i, "goto")) return;
    }
    if (!moves) return;
    types_.clear();
    scopes_.clear();
    State s;
    params(f.open, f.close, s);
    /* `: a(std::move(x)), b(x)` */
    for (size_t i = f.close + 1; i < f.body; ++i) {
      if (kind(i) == EDG_TOK_LPAREN || kind(i) == EDG_TOK_LBRACE) {
        const size_t end = skip_group(i, f.body);
        group(i, end, s);
        i = end - 1;
      }
    }
    size_t i = f.body;
    statement(i, f.end + 1, s, Jumps{});
  }

  /* Walks the statement at `i`, leaving `i` past it and `s` as it is after it. */
  void statement(size_t &i, size_t e, State &s, const Jumps &jumps) {
    if (i >= e) return;
    if (kind(i) == EDG_TOK_LBRACE) {
      const size_t end = skip_group(i, e);
      const State before = s;
      scopes_.emplace_back();
      for (++i; i + 1 < end;) statement(i, end - 1, s, jumps);
      leave_scope(before, s);
      i = end;
      return;
    }
    if (kind(i) == EDG_TOK_SEMI) {
      ++i;
      return;
    }
    if (is(i, "if")) {
      size_t j = i + 1;
      if (is(j, "constexpr")) ++j;
      if (kind(j) == EDG_TOK_LPAREN) {
        const size_t close = skip_group(j, e);
        const State before = s;
        scopes_.emplace_back();
        clauses(j + 1, close - 1, s);
        State then_state = s;
        i = close;
        statement(i, e, then_state, jumps);
        if (is(i, "else")) {
          ++i;
          State else_state = s;
          statement(i, e, else_state, jumps);
          merge(then_state, else_state);
        } else {
          merge(then_state, s);
        }
        s = then_state;
        leave_scope(before, s);
        return;
      }
    }
    if (is(i, "while") || is(i, "for") || is(i, "switch")) {
      const size_t j = i + 1;
      if (kind(j) == EDG_TOK_LPAREN) {
        const size_t close = skip_group(j, e);
        const State before = s;
        scopes_.emplace_back();
        if (is(i, "switch")) switch_statement(i, j, close, e, s, jumps);
        else loop(i, j, close, e, s);
        leave_scope(before, s);
        return;
      }
    }
    if (is(i, "do")) {
      do_statement(i, e, s);
      return;
    }
    if (is(i, "try")) {
      ++i;
      const State before = s;
      statement(i, e, s, jumps);
      while (is(i, "catch") && kind(i + 1) == EDG_TOK_LPAREN) {
        State handler = before;
        i = skip_group(i + 1, e);
        statement(i, e, handler, jumps);
        merge(s, handler);
      }
      return;
    }
    if (is(i, "case") || is(i, "default")) {
      while (i < e && kind(i) != EDG_TOK_COLON) ++i;
      ++i;
      if (jumps.cases != nullptr) merge(s, *jumps.cases);
      return;
    }
    /* An expression or declaration, up to its `;`. */
    size_t end = i;
    while (end < e && kind(end) != EDG_TOK_SEMI) {
      const int k = kind(end);
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) end = skip_group(end, e);
      else ++end;
    }
    if (is(i, "break") || is(i, "continue")) {
      std::vector<State> *to = is(i, "break") ? jumps.breaks : jumps.continues;
      if (to != nullptr && s.live) to->push_back(s);
      s.live = false;
      s.moved.clear();
    } else if (is(i, "return") || is(i, "throw") || is(i, "co_return")) {
      expr(i + 1, end, s);
      s.live = false;
      s.moved.clear();
    } else {
      expr(i, end, s);
    }
    i = end + 1;
  }

  /* Names declared in a scope that ends go back to what they held before it. */
  void leave_scope(const State &before, State &s) {
    for (const std::string &name : scopes_.back()) {
      const auto was = before.moved.find(name);
      if (was == before.moved.end()) s.moved.erase(name);
      else if (s.live) s.moved[name] = was->second;
    }
    scopes_.pop_back();
  }

  /* `init; condition` */
  void clauses(size_t b, size_t e, State &s) {
    while (b < e) {
      const size_t semi = top_level(b, e, ";");
      expr(b, semi, s);
      b = semi + 1;
    }
  }

  void loop(size_t &i, size_t open, size_t close, size_t e, State &s) {
    size_t cond_b = open + 1, cond_e = close - 1, step_b = 0, step_e = 0;
    std::string range_var;
    if (is(i, "for")) {
      const size_t semi = top_level(open + 1, close - 1, ";");
      if (semi == close - 1) { /* range-for */
        const size_t colon = top_level(open + 1, close - 1, ":");
        if (colon < close - 1) {
          expr(colon + 1, close - 1, s);
          if (ident(colon - 1)) range_var = toks_[colon - 1].text;
        }
        cond_b = cond_e = close - 1;
      } else {
        expr(open + 1, semi, s);
        cond_b = semi + 1;
        cond_e = top_level(cond_b, close - 1, ";");
        step_b = cond_e + 1;
        step_e = close - 1;
      }
    }
    const bool forever = is(i, "for") && range_var.empty() && cond_b == cond_e;
    State head = s, out;
    out.live = false;
    std::vector<State> breaks;
    size_t end = close;
    for (int round = 0; round < 2; ++round) {
      State at = head;
      if (!range_var.empty()) declare(range_var, "", at);
      expr(cond_b, cond_e, at);
      if (!forever) merge(out, at);
      std::vector<State> continues;
      State body = at;
      end = close;
      statement(end, e, body, Jumps{&breaks, &continues, nullptr});
      for (const State &c : continues) merge(body, c);
      if (body.live && step_b < step_e) expr(step_b, step_e, body);
      merge(head, body);
    }
    for (const State &b : breaks) merge(out, b);
    s = out;
    i = end;
  }

  void do_statement(size_t &i, size_t e, State &s) {
    const size_t body_at = i + 1;
    State head = s, out;
    out.live = false;
    std::vector<State> breaks;
    size_t end = body_at;
    for (int round = 0; round < 2; ++round) {
      std::vector<State> continues;
      State body = head;
      end = body_at;
      statement(end, e, body, Jumps{&breaks, &continues, nullptr});
      for (const State &c : continues) merge(body, c);
      if (!is(end, "while") || kind(end + 1) != EDG_TOK_LPAREN) {
        out = body;
        break;
      }
      const size_t close = skip_group(end + 1, e);
      expr(end + 2, close - 1, body);
      merge(out, body);
      const bool once = close == end + 4 && (is(end + 2, "false") || is(end + 2, "0"));
      end = close; /* the `;` is left as an empty statement */
      if (once) break;
      merge(head, body);
    }
    for (const State &b : breaks) merge(out, b);
    s = out;
    i = end;
  }

  void switch_statement(size_t &i, size_t open, size_t close, size_t e, State &s, const Jumps &outer) {
    clauses(open + 1, close - 1, s);
    std::vector<State> breaks;
    const State entry = s;
    State body;
    body.live = false;
    i = close;
    statement(i, e, body, Jumps{&breaks, outer.continues, &entry});
    bool has_default = false;
    for (size_t j = close; j < i; ++j) has_default |= is(j, "default") && is(j + 1, ":");
    if (!has_default) merge(body, entry);
    for (const State &b : breaks) merge(body, b);
    s = body;
  }

  void report(size_t use, const std::string &name, const std::set<size_t> &moves) {
    size_t move = std::string::npos;
    for (size_t m : moves) {
      if (!reported_moves_.count(m)) {
        move = m;
        break;
      }
    }
    if (move == std::string::npos || !reported_uses_.insert(use).second) return;
    reported_moves_.insert(moves.begin(), moves.end());
    const auto call = invalidated_by_.find(move);
    const std::string how = call != invalidated_by_.end() ? "invalidated by '" + call->second + "'"
                            : is(move, "forward")          ? "forwarded"
                                                           : "moved";
    out_.push_back({buf_.path, toks_[use].line, toks_[use].col, "bugprone-use-after-move",
                    "'" + name + "' used after it was " + how, {}, false});
  }

  void check_use(size_t i, const std::string &name, const State &s) {
    const auto found = s.moved.find(name);
    if (s.live && found != s.moved.end()) report(i, name, found->second);
  }

  bool smart_pointer(const std::string &name) const {
    const auto t = types_.find(name);
    return t != types_.end() && (t->second.find("unique_ptr ") != std::string::npos ||
                                 t->second.find("shared_ptr ") != std::string::npos ||
                                 t->second.find("weak_ptr ") != std::string::npos);
  }

  /* `T x`, `T x = e`, `T x(e)`, `T x{e}`: the index of `x`, or e. */
  size_t declared_name(size_t b, size_t e) const {
    static const std::unordered_set<std::string> kNot = {"return", "throw", "delete", "new",
                                                         "co_return", "co_await", "co_yield"};
    if (!ident(b) || kNot.count(toks_[b].text)) return e;
    int angle = 0;
    for (size_t i = b; i < e; ++i) {
      const int k = kind(i);
      if (k == EDG_TOK_LT) ++angle;
      else if (k == EDG_TOK_GT) --angle;
      else if (k == EDG_TOK_GT_GT) angle -= 2;
      else if (angle > 0) continue;
      if (i > b && ident(i) && angle == 0 &&
          (ident(i - 1) || is(i - 1, ">") || is(i - 1, ">>") || is(i - 1, "*") || is(i - 1, "&") ||
           is(i - 1, "&&")) &&
          (i + 1 == e || is(i + 1, "=") || is(i + 1, "{") || is(i + 1, "(") || is(i + 1, "[") ||
           is(i + 1, ",") || is(i + 1, ":"))) {
        return i;
      }
      if (!(ident(i) || k == EDG_TOK_COLON_COLON || k == EDG_TOK_LT || k == EDG_TOK_GT ||
            k == EDG_TOK_GT_GT || k == EDG_TOK_STAR || k == EDG_TOK_AMP || is(i, "&&"))) {
        return e;
      }
    }
    return e;
  }

  void expr(size_t b, size_t e, State &s) {
    if (b >= e) return;
    const size_t question = top_level(b, e, "?");
    const size_t assign = top_level(b, e, "=");
    if (assign < question && assign < e) {
      const size_t name = declared_name(b, e);
      if (name < assign) {
        expr(assign + 1, e, s);
        std::string type = join(b, name);
        if (is(b, "auto") && (top_level(assign, e, "make_unique") < e || is(assign + 3, "make_unique"))) {
          type = "unique_ptr ";
        } else if (is(assign + 3, "make_shared")) {
          type = "shared_ptr ";
        }
        declare(toks_[name].text, type, s);
        declare_rest(name, e, type, s);
      } else if (assign == b + 1 && ident(b)) {
        expr(assign + 1, e, s);
        s.moved.erase(toks_[b].text);
      } else {
        walk(b, assign, s);
        expr(assign + 1, e, s);
      }
      return;
    }
    if (question < e) {
      walk(b, question, s);
      size_t colon = question + 1;
      for (int depth = 0; colon < e; ++colon) {
        if (is(colon, "?")) ++depth;
        else if (kind(colon) == EDG_TOK_COLON && depth-- == 0) break;
      }
      State other = s;
      expr(question + 1, colon, s);
      expr(colon + 1, e, other);
      merge(s, other);
      return;
    }
    const size_t name = declared_name(b, e);
    if (name < e) {
      walk(name + 1, e, s);
      declare(toks_[name].text, join(b, name), s);
      declare_rest(name, e, join(b, name), s);
      return;
    }
    if (is(b, "auto")) { /* structured binding */
      size_t j = b + 1;
      while (is(j, "&") || is(j, "&&")) ++j;
      if (kind(j) == EDG_TOK_LBRACKET) {
        for (++j; j < e && kind(j) != EDG_TOK_RBRACKET; ++j) {
          if (ident(j)) declare(toks_[j].text, "", s);
        }
        walk(j + 1, e, s);
        return;
      }
    }
    walk(b, e, s);
  }

  void walk(size_t b, size_t e, State &s) {
    for (size_t i = b; i < e;) {
      const int k = kind(i);
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE) {
        const size_t end = skip_group(i, e);
        group(i, end, s);
        i = end;
        continue;
      }
      if (k == EDG_TOK_LBRACKET) {
        if (kind(i + 1) == EDG_TOK_LBRACKET) { /* attribute */
          i = skip_group(i, e);
          continue;
        }
        if (i == 0 || !(ident(i - 1) || kind(i - 1) == EDG_TOK_RPAREN || kind(i - 1) == EDG_TOK_RBRACKET) ||
            is(i - 1, "return")) {
          i = lambda(i, e, s);
          continue;
        }
        ++i;
        continue;
      }
      if (!ident(i)) {
        ++i;
        continue;
      }
      const std::string &word = toks_[i].text;
      if ((word == "sizeof" || word == "decltype" || word == "noexcept" || word == "alignof" ||
           word == "typeid") && kind(i + 1) == EDG_TOK_LPAREN) {
        i = skip_group(i + 1, e);
        continue;
      }
      if (word == "std" && is(i + 1, "::") && (is(i + 2, "move") || is(i + 2, "forward"))) {
        size_t open = i + 3;
        if (is(open, "<")) {
          while (open < e && kind(open) != EDG_TOK_LPAREN) ++open;
        }
        if (kind(open) == EDG_TOK_LPAREN && ident(open + 1) && kind(open + 2) == EDG_TOK_RPAREN &&
            types_.count(toks_[open + 1].text)) {
          const std::string &var = toks_[open + 1].text;
          check_use(open + 1, var, s);
          if (uses_ != nullptr) uses_->push_back({open + 1, var});
          if (s.live) s.moved[var] = {i + 2};
          i = open + 3;
          continue;
        }
        i += 3;
        continue;
      }
      if (!(invalidators_.empty() && reviving_.empty()) && custom_call(i, s)) continue;
      if (types_.count(word) && !(i > 0 && (is(i - 1, ".") || is(i - 1, "->") || is(i - 1, "::"))) &&
          !is(i + 1, "::")) {
        const bool address = i > 1 && is(i - 1, "&") &&
                             (is(i - 2, "(") || is(i - 2, ",") || is(i - 2, "=") || is(i - 2, "return") ||
                              is(i - 2, "{"));
        const bool std_type = types_[word].empty() || types_[word].find("std ") != std::string::npos ||
                              types_[word].find("auto") != std::string::npos || smart_pointer(word);
        if (address || (i > 0 && is(i - 1, ">>")) ||
            (std_type && is(i + 1, ".") && (is(i + 2, "clear") || is(i + 2, "reset") || is(i + 2, "assign")) &&
             is(i + 3, "("))) {
          s.moved.erase(word);
          i += 1;
          continue;
        }
        const bool dereference = is(i + 1, "->") || is(i + 1, "[") ||
                                 (i > 0 && is(i - 1, "*") && (i < 2 || !(ident(i - 2) || is(i - 2, ")"))));
        if (!smart_pointer(word) || dereference) check_use(i, word, s);
        if (uses_ != nullptr) uses_->push_back({i, word});
      }
      ++i;
    }
  }

  /* `f(x, ...)` or `x.f(...)` of a listed function: `x` is what it changes. */
  bool custom_call(size_t &i, State &s) {
    size_t object = i, name = i;
    std::string type;
    if (types_.count(toks_[i].text) && (is(i + 1, ".") || is(i + 1, "->")) && ident(i + 2) && is(i + 3, "(")) {
      name = i + 2;
      type = types_[toks_[i].text] + " ";
    } else if (is(i + 1, "(") && ident(i + 2) && types_.count(toks_[i + 2].text) &&
               (is(i + 3, ",") || is(i + 3, ")")) && !(i > 0 && (is(i - 1, ".") || is(i - 1, "->")))) {
      object = i + 2;
    } else {
      return false;
    }
    const std::string &var = toks_[object].text;
    if (listed(reviving_, name, type)) {
      s.moved.erase(var);
    } else if (listed(invalidators_, name, type)) {
      check_use(object, var, s);
      if (s.live) s.moved[var] = {name};
      invalidated_by_[name] = toks_[name].text;
    } else {
      return false;
    }
    i = std::max(object, name) + 1;
    return true;
  }

  /* A parenthesized or braced group [open, end). Arguments of a call are
     unsequenced: a move in one reaches the uses in those before it. */
  void group(size_t open, size_t end, State &s) {
    if (end < open + 2) return;
    const size_t close = end - 1;
    const bool paren = kind(open) == EDG_TOK_LPAREN;
    const bool call = paren && open > 0 && (ident(open - 1) || is(open - 1, ">") || is(open - 1, ")") ||
                                            is(open - 1, "]")) &&
                      !is(open - 1, "return");
    const std::string callee = call && ident(open - 1) ? toks_[open - 1].text : "";
    std::vector<std::vector<Use>> earlier;
    std::vector<Use> *const outer = uses_;
    size_t position = 0;
    for (size_t b = open + 1; b < close; ++position) {
      const size_t comma = top_level(b, close, ",");
      std::vector<Use> uses;
      const State before = s;
      const bool by_reference = comma == b + 1 && ident(b) && call &&
                                (callee == "swap" || callee == "getline" || mutable_params_count(callee, position));
      if (by_reference) {
        s.moved.erase(toks_[b].text);
      } else {
        uses_ = &uses;
        if (paren) expr(b, comma, s);
        else walk(b, comma, s);
      }
      /* try_emplace only moves when it inserts. */
      if (callee == "try_emplace") s = before;
      if (call) {
        for (const auto &m : s.moved) {
          if (before.moved.count(m.first)) continue;
          for (const auto &arg : earlier) {
            for (const Use &u : arg) {
              if (u.name == m.first) report(u.at, u.name, m.second);
            }
          }
        }
      }
      if (outer != nullptr) outer->insert(outer->end(), uses.begin(), uses.end());
      earlier.push_back(std::move(uses));
      b = comma + 1;
    }
    uses_ = outer;
  }

  bool mutable_params_count(const std::string &callee, size_t position) const {
    const auto it = mutable_params_.find(callee);
    return it != mutable_params_.end() && it->second.count(position);
  }

  /* The lambda whose `[` is at `i`: captures use, the body is its own function. */
  size_t lambda(size_t i, size_t e, State &s) {
    const size_t intro = skip_group(i, e);
    bool by_default = false;
    for (size_t b = i + 1; b + 1 < intro;) {
      const size_t comma = top_level(b, intro - 1, ",");
      const size_t eq = top_level(b, comma, "=");
      if (comma == b + 1 && (is(b, "=") || is(b, "&"))) {
        by_default = true;
      } else if (eq < comma) {
        expr(eq + 1, comma, s);
      } else if (ident(comma - 1) && types_.count(toks_[comma - 1].text)) {
        check_use(comma - 1, toks_[comma - 1].text, s);
      }
      b = comma + 1;
    }
    size_t j = intro;
    State inner;
    scopes_.emplace_back();
    const auto saved = types_;
    if (kind(j) == EDG_TOK_LPAREN) {
      const size_t end = skip_group(j, e);
      params(j, end - 1, inner);
      j = end;
    }
    while (j < e && kind(j) != EDG_TOK_LBRACE) {
      if (kind(j) == EDG_TOK_LPAREN) j = skip_group(j, e);
      else ++j;
    }
    const size_t end = skip_group(j, e);
    if (by_default) {
      for (size_t k = j + 1; k < end; ++k) {
        if (ident(k) && !(is(k - 1, ".") || is(k - 1, "->") || is(k - 1, "::")) && !is(k + 1, "=")) {
          check_use(k, toks_[k].text, s);
        }
      }
    }
    std::vector<Use> *const outer = uses_;
    uses_ = nullptr;
    size_t at = j;
    statement(at, end, inner, Jumps{});
    uses_ = outer;
    scopes_.pop_back();
    for (const auto &t : saved) types_[t.first] = t.second;
    return end;
  }
};

void check_wave8_rules(const SourceBuffer &buf, const std::vector<Tok> &toks, const std::vector<MacroDef> &file_macros, bool is_cpp,
                       const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_vinherit = is_cpp && filter.is_enabled("fuchsia-virtual-inheritance");
  const bool do_overload = is_cpp && filter.is_enabled("fuchsia-overloaded-operator");
  const bool do_defaults = is_cpp && filter.is_enabled("fuchsia-default-arguments-declarations");
  const bool do_moved = is_cpp && filter.is_enabled("bugprone-use-after-move");
  const bool do_switch = filter.is_enabled("readability-trivial-switch");
  const bool do_szcontainer = is_cpp && filter.is_enabled("bugprone-sizeof-container");
  const bool do_names = filter.is_enabled("readability-inconsistent-declaration-parameter-name");
  const bool do_complex = filter.is_enabled("readability-function-cognitive-complexity");
  const bool do_enable_if = is_cpp && filter.is_enabled("bugprone-incorrect-enable-if");
  const bool do_suspend = is_cpp && filter.is_enabled("cppcoreguidelines-no-suspend-with-lock");
  const bool do_coref = is_cpp && filter.is_enabled("cppcoreguidelines-avoid-reference-coroutine-parameters");
  const bool do_ranges = is_cpp && filter.is_enabled("modernize-use-ranges") &&
                         (edg_tidy_cxx_year == 0 || edg_tidy_cxx_year >= 2020);
  const bool do_trivial = is_cpp && filter.is_enabled("performance-trivially-destructible");
  const bool do_anon = is_cpp && filter.is_enabled("misc-anonymous-namespace-in-header");
  const bool do_bidi = filter.is_enabled("misc-misleading-identifier");
  const bool do_mutates = is_cpp && filter.is_enabled("bugprone-copy-constructor-mutates-argument");

  const size_t n = toks.size(), npos = std::string::npos;
  /* Members a `const T &` can still be written through. */
  std::unordered_set<std::string> mutables;
  for (size_t i = 0; do_mutates && i < n; ++i) {
    if (toks[i].text != "mutable") continue;
    size_t j = i + 1;
    while (j < n && toks[j].kind != EDG_TOK_SEMI && toks[j].kind != EDG_TOK_ASSIGN &&
           toks[j].kind != EDG_TOK_LBRACE && toks[j].kind != EDG_TOK_LBRACKET && toks[j].kind != EDG_TOK_RPAREN) {
      ++j;
    }
    if (j < n && toks[j].kind != EDG_TOK_RPAREN && toks[j - 1].kind == EDG_TOK_IDENTIFIER) mutables.insert(toks[j - 1].text);
  }
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto id = [&](size_t i, const char *s) { return i < n && toks[i].text == s; };
  const auto report = [&](const Tok &t, const char *check, const std::string &msg) {
    out.push_back({buf.path, t.line, t.col, check, msg, {}, false});
  };

  struct Cloexec { const char *fn, *check, *flag, *instead; };
  static const Cloexec kCloexec[] = {
      {"open", "open", "O_CLOEXEC", nullptr}, {"open64", "open", "O_CLOEXEC", nullptr},
      {"openat", "open", "O_CLOEXEC", nullptr}, {"epoll_create1", "epoll-create1", "EPOLL_CLOEXEC", nullptr},
      {"memfd_create", "memfd-create", "MFD_CLOEXEC", nullptr}, {"pipe2", "pipe2", "O_CLOEXEC", nullptr},
      {"socket", "socket", "SOCK_CLOEXEC", nullptr}, {"accept4", "accept4", "SOCK_CLOEXEC", nullptr},
      {"inotify_init1", "inotify-init1", "IN_CLOEXEC", nullptr},
      {"fopen", "fopen", nullptr, "use 'fopen' mode 'e' to set O_CLOEXEC"},
      {"accept", "accept", nullptr, "prefer accept4() to accept() because accept4() allows SOCK_CLOEXEC"},
      {"creat", "creat", nullptr, "prefer open() to creat() because open() allows O_CLOEXEC"},
      {"dup", "dup", nullptr, "prefer fcntl() to dup() because fcntl() allows F_DUPFD_CLOEXEC"},
      {"epoll_create", "epoll-create", nullptr,
       "prefer epoll_create() to epoll_create1() because epoll_create1() allows EPOLL_CLOEXEC"},
      {"inotify_init", "inotify-init", nullptr,
       "prefer inotify_init() to inotify_init1() because inotify_init1() allows IN_CLOEXEC"},
      {"pipe", "pipe", nullptr,
       "prefer pipe2() with O_CLOEXEC to avoid leaking file descriptors to child processes"}};

  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    /* A call, not a declaration or a member. */
    /* `::fopen(` and `std::fopen(` are the same call. */
    size_t head = i;
    if (i >= 1 && id(i - 1, "::")) head = i >= 2 && id(i - 2, "std") ? i - 2 : (i >= 2 && kind(i - 2) == EDG_TOK_IDENTIFIER && !id(i - 2, "return") ? i : i - 1);
    if (t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN &&
        (head == 0 || kind(head - 1) == EDG_TOK_SEMI || kind(head - 1) == EDG_TOK_LBRACE ||
         kind(head - 1) == EDG_TOK_RBRACE || kind(head - 1) == EDG_TOK_ASSIGN ||
         kind(head - 1) == EDG_TOK_LPAREN || kind(head - 1) == EDG_TOK_RPAREN ||
         kind(head - 1) == EDG_TOK_COMMA || id(head - 1, "return") || id(head - 1, "!"))) {
      for (const Cloexec &c : kCloexec) {
        if (t.text != c.fn) continue;
        const std::string check = std::string("android-cloexec-") + c.check;
        const size_t close = find_matching(toks, i + 1);
        if (close == npos || !filter.is_enabled(check)) break;
        /* The semantic pass reads the flag arguments where it runs. */
        if (c.instead == nullptr && edg_tidy_semantic_run) break;
        if (c.instead != nullptr) {
          bool fine = false;
          if (t.text == "fopen") {
            fine = close < 1 || kind(close - 1) != EDG_TOK_STRING ||
                   toks[close - 1].text.find('e') != std::string::npos;
          }
          if (!fine) {
            /* fopen: at the mode; the others at the call. */
            const Tok &at = t.text == "fopen" ? toks[close - 1] : t;
            out.push_back({buf.path, at.line, at.col, check, c.instead, {}, false});
          }
        } else {
          bool has = false;
          for (size_t k = i + 2; k < close; ++k) has |= toks[k].text == c.flag;
          if (!has) {
            out.push_back({buf.path, toks[close].line, toks[close].col, check,
                           "'" + t.text + "' should use " + c.flag + " where possible", {}, false});
          }
        }
        break;
      }
    }

    if (do_vinherit && (t.text == "struct" || t.text == "class")) {
      for (size_t j = i + 1; j < n && kind(j) != EDG_TOK_LBRACE && kind(j) != EDG_TOK_SEMI; ++j) {
        if (id(j, "virtual")) {
          report(t, "fuchsia-virtual-inheritance", "direct virtual inheritance is disallowed");
          break;
        }
      }
    }

    if (do_overload && t.text == "operator" && i > 0 && !id(i - 1, "using")) {
      /* Declarations only, not explicit calls.  Conversions and literal operators are not overloads. */
      const bool allocation = id(i + 1, "new") || id(i + 1, "delete");
      if ((allocation || (kind(i + 1) != EDG_TOK_IDENTIFIER && kind(i + 1) != EDG_TOK_STRING && toks[i + 1].text.find('"') == std::string::npos &&
                          !id(i + 1, "bool") && !id(i + 1, "int"))) &&
          kind(i - 1) != EDG_TOK_DOT && kind(i - 1) != EDG_TOK_ARROW) {
        std::string name = "operator" + std::string(allocation ? " " : "") + toks[i + 1].text;
        size_t params = i + 2;
        if (kind(i + 1) == EDG_TOK_LPAREN || kind(i + 1) == EDG_TOK_LBRACKET ||
            (allocation && kind(i + 2) == EDG_TOK_LBRACKET)) {
          name += toks[i + 2].text;
          params = i + (allocation ? 4 : 3);
        }
        /* The copy and move assignments are allowed: `=` taking the class itself. */
        bool own_assignment = false;
        if (kind(i + 1) == EDG_TOK_ASSIGN && kind(i + 2) == EDG_TOK_LPAREN) {
          std::string cls;
          if (i >= 2 && kind(i - 1) == EDG_TOK_COLON_COLON) {
            cls = toks[i - 2].text;
          } else {
            int depth = 0;
            for (size_t k = i; k-- > 0;) {
              if (kind(k) == EDG_TOK_RBRACE) ++depth;
              if (kind(k) != EDG_TOK_LBRACE) continue;
              if (depth-- > 0) continue;
              size_t h = k;
              while (h > 0 && !id(h - 1, ";") && !id(h - 1, "{") && !id(h - 1, "}")) --h;
              for (; h < k; ++h) {
                if (!id(h, "class") && !id(h, "struct") && !id(h, "union")) continue;
                while (h + 1 < k && kind(h + 1) == EDG_TOK_LBRACKET) h = find_matching(toks, h + 1);
                if (h + 1 < k) cls = toks[h + 1].text;
                break;
              }
              break;
            }
          }
          const size_t close = find_matching(toks, i + 2);
          size_t k = i + 3;
          while (k < n && (id(k, "const") || id(k, "volatile"))) ++k;
          own_assignment = close != npos && !cls.empty() && id(k, cls.c_str());
        }
        if (!own_assignment && (params < n)) {
          size_t s = i; /* reported where the declaration starts, after any template header */
          while (s > 0 && !id(s - 1, ";") && !id(s - 1, "{") && !id(s - 1, "}") && !id(s - 1, ":")) --s;
          while (s + 1 < i && id(s, "template") && kind(s + 1) == EDG_TOK_LT) {
            int depth = 0;
            for (++s; s < i; ++s) {
              if (kind(s) == EDG_TOK_LT) ++depth;
              else if (kind(s) == EDG_TOK_GT && --depth == 0) break;
              else if (kind(s) == EDG_TOK_GT_GT && (depth -= 2) <= 0) break;
            }
            ++s;
          }
          report(toks[s], "fuchsia-overloaded-operator", "overloading '" + name + "' is disallowed");
        }
      }
    }

    if (do_enable_if && (t.text == "class" || t.text == "typename") && kind(i + 1) == EDG_TOK_ASSIGN) {
      size_t j = i + 2;
      if (id(j, "std") && kind(j + 1) == EDG_TOK_COLON_COLON) j += 2;
      if (id(j, "enable_if") && kind(j + 1) == EDG_TOK_LT) {
        int depth = 0;
        for (++j; j < n; ++j) {
          if (kind(j) == EDG_TOK_LT) ++depth;
          else if (kind(j) == EDG_TOK_GT) --depth;
          else if (kind(j) == EDG_TOK_GT_GT) depth -= 2;
          if (depth <= 0) break;
        }
        /* `>>` closes the template list too, so nothing may follow it. */
        if (j < n && kind(j + 1) != EDG_TOK_COLON_COLON) {
          report(t, "bugprone-incorrect-enable-if",
                 "incorrect std::enable_if usage detected; use 'typename std::enable_if<...>::type'");
        }
      }
    }

    /* sizeof(v), v a standard container declared earlier in the file. */
    if (do_szcontainer && t.text == "sizeof" && kind(i + 1) == EDG_TOK_LPAREN &&
        kind(i + 2) == EDG_TOK_IDENTIFIER && kind(i + 3) == EDG_TOK_RPAREN) {
      static const std::unordered_set<std::string> kContainers = {
          "vector", "string", "deque", "list", "map", "set", "unordered_map", "unordered_set"};
      for (size_t j = i; j-- > 1;) {
        if (toks[j].text != toks[i + 2].text) continue;
        size_t k = j - 1;
        while (k > 0 && (id(k, "&") || id(k, "const"))) --k;
        if (id(k, ">")) {
          int depth = 0;
          for (; k > 0; --k) {
            if (id(k, ">")) ++depth;
            else if (id(k, "<") && --depth == 0) { --k; break; }
          }
        }
        if (kContainers.count(toks[k].text)) {
          report(t, "bugprone-sizeof-container",
                 "sizeof() doesn't return the size of the container; did you mean .size()?");
        }
        break;
      }
    }

    if (do_switch && t.text == "switch" && kind(i + 1) == EDG_TOK_LPAREN) {
      const size_t cond = find_matching(toks, i + 1);
      if (cond != npos && cond + 1 < n) {
        size_t end = cond + 1;
        if (kind(end) == EDG_TOK_LBRACE) {
          end = find_matching(toks, end);
        } else {
          while (end < n && kind(end) != EDG_TOK_SEMI && kind(end) != EDG_TOK_LBRACE) ++end;
          if (end < n && kind(end) == EDG_TOK_LBRACE) end = npos;
        }
        int cases = 0, defaults = 0;
        for (size_t j = cond + 1; end != npos && j < end; ++j) {
          if (id(j, "switch")) { cases = 99; break; }
          cases += id(j, "case");
          defaults += id(j, "default") && kind(j - 1) != EDG_TOK_ASSIGN;
        }
        if (end != npos && cases == 0) {
          report(t, "readability-trivial-switch",
                 defaults ? "switch with default label only" : "switch statement without labels has no effect");
        } else if (cases == 1) {
          report(t, "readability-trivial-switch",
                 defaults ? "switch could be better written as an if-else statement"
                          : "switch with only one case; use an if statement");
        }
      }
    }

    if (do_ranges && t.text == "std" && kind(i + 1) == EDG_TOK_COLON_COLON &&
        kind(i + 3) == EDG_TOK_LPAREN && kind(i + 4) == EDG_TOK_IDENTIFIER) {
      static const std::unordered_set<std::string> kAlgorithms = {
          "adjacent_find", "all_of", "any_of", "binary_search", "copy", "copy_if", "count",
          "count_if", "equal_range", "fill", "find", "find_if", "find_if_not", "for_each",
          "is_sorted", "lower_bound", "max_element", "min_element", "none_of", "remove",
          "remove_if", "replace", "reverse", "sort", "stable_sort", "transform", "unique",
          "upper_bound"};
      const std::string &c = toks[i + 4].text;
      if (kAlgorithms.count(toks[i + 2].text) && id(i + 5, ".") && id(i + 6, "begin") &&
          id(i + 7, "(") && id(i + 8, ")") && id(i + 9, ",") && id(i + 10, c.c_str()) &&
          id(i + 11, ".") && id(i + 12, "end")) {
        report(t, "modernize-use-ranges", "use a ranges version of this algorithm");
      }
    }

    if (do_trivial && kind(i) == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_COLON_COLON &&
        id(i + 2, "~") && id(i + 3, t.text.c_str()) && id(i + 4, "(") && id(i + 5, ")") &&
        id(i + 6, "=") && id(i + 7, "default")) {
      for (size_t j = 0; j + 4 < i; ++j) {
        if (id(j, "~") && id(j + 1, t.text.c_str()) && id(j + 2, "(") && id(j + 3, ")") &&
            id(j + 4, ";") && !id(j - 1, "virtual")) {
          report(toks[j], "performance-trivially-destructible",
                 "class '" + t.text + "' can be made trivially destructible by defaulting the destructor on its first declaration");
          break;
        }
      }
    }

    if (do_anon && is_header_path(buf.path) && t.text == "namespace" && kind(i + 1) == EDG_TOK_LBRACE) {
      report(t, "misc-anonymous-namespace-in-header", "do not use unnamed namespaces in header files");
    }

    if (do_bidi && t.kind == EDG_TOK_IDENTIFIER) {
      for (size_t k = 0; k + 1 < t.text.size(); ++k) {
        const unsigned char c = t.text[k], d = t.text[k + 1];
        /* Hebrew and Arabic lead bytes */
        if ((c >= 0xD6 && c <= 0xDD) && d >= 0x80) {
          /* declarations only, where they start */
          size_t first = i;
          while (first > 0 && (toks[first - 1].kind == EDG_TOK_IDENTIFIER || toks[first - 1].kind == EDG_TOK_STAR ||
                               toks[first - 1].kind == EDG_TOK_AMP || toks[first - 1].kind == EDG_TOK_COLON_COLON)) {
            --first;
          }
          if (first < i && !toks[first].is_id("return")) {
            report(toks[first], "misc-misleading-identifier", "identifier has right-to-left codepoints");
          }
          break;
        }
      }
    }

    /* `T(T &o)` that writes to `o`, or `T(const T &o)` to a mutable member. */
    if (do_mutates && t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN) {
      const bool constant = id(i + 2, "const");
      const size_t type = i + (constant ? 3 : 2);
      if (id(type, t.text.c_str()) && id(type + 1, "&") && kind(type + 2) == EDG_TOK_IDENTIFIER &&
          kind(type + 3) == EDG_TOK_RPAREN) {
        size_t body = type + 4;
        while (body < n && kind(body) != EDG_TOK_LBRACE && kind(body) != EDG_TOK_SEMI) ++body;
        if (kind(body) == EDG_TOK_LBRACE) {
          const size_t end = find_matching(toks, body);
          for (size_t j = body + 1; end != npos && j + 3 < end; ++j) {
            if (id(j, toks[type + 2].text.c_str()) && id(j + 1, ".") && kind(j + 3) == EDG_TOK_ASSIGN &&
                (!constant || mutables.count(toks[j + 2].text))) {
              report(toks[j], "bugprone-copy-constructor-mutates-argument", "mutating copied object");
            }
          }
        }
      }
    }

    if (do_defaults && t.kind == EDG_TOK_LPAREN && i > 0 &&
        (kind(i - 1) == EDG_TOK_IDENTIFIER || kind(i - 1) == EDG_TOK_RBRACKET) &&
        !id(i - 1, "for") && !id(i - 1, "if") && !id(i - 1, "while") && !id(i - 1, "switch") &&
        /* `ID(int j = 0);` invokes. */
        !std::any_of(file_macros.begin(), file_macros.end(),
                     [&](const MacroDef &m) { return m.name == toks[i - 1].text; })) {
      const size_t close = find_matching(toks, i);
      if (close == npos || !(kind(close + 1) == EDG_TOK_SEMI || kind(close + 1) == EDG_TOK_LBRACE ||
                             id(close + 1, "const") || id(close + 1, ":") || id(close + 1, "->") ||
                             id(close + 1, "noexcept") || id(close + 1, "mutable"))) {
        continue;
      }
      int depth = 0;
      size_t start = i + 1;
      /* `T (*name)(...)` */
      const auto ident_type_then_pointer = [&](size_t b, size_t e) {
        return b + 3 < e && kind(b) == EDG_TOK_IDENTIFIER && kind(b + 1) == EDG_TOK_LPAREN &&
               kind(b + 2) == EDG_TOK_STAR;
      };
      for (size_t j = i + 1; j < close; ++j) {
        if (id(j, "(") || id(j, "<") || id(j, "{")) ++depth;
        else if (id(j, ")") || id(j, ">") || id(j, "}")) --depth;
        else if (depth == 0 && id(j, ",")) start = j + 1;
        else if (depth == 0 && kind(j) == EDG_TOK_ASSIGN && j >= start + 2 &&
                 (kind(j - 1) == EDG_TOK_IDENTIFIER ||
                  /* `int a[] = {0}` and `void (*f)(int) = 0` */
                  (kind(j - 1) == EDG_TOK_RBRACKET && kind(j + 1) == EDG_TOK_LBRACE) ||
                  (kind(j - 1) == EDG_TOK_RPAREN && ident_type_then_pointer(start, j)))) {
          report(toks[start], "fuchsia-default-arguments-declarations",
                 "declaring a parameter with a default argument is disallowed");
        }
      }
    }
  }

  if (!(do_moved || do_names || do_complex || do_suspend || do_coref)) return;
  const std::vector<FunctionSpan> functions = function_definitions(toks);
  if (do_moved) UseAfterMove(buf, toks, functions, out);

  /* Where each `name(...);` is, so a definition looks its declarations up. */
  std::unordered_map<std::string, std::vector<size_t>> declared;
  const std::vector<Scope> name_scopes = do_names ? token_scopes(toks) : std::vector<Scope>();
  for (size_t j = 1; do_names && j + 1 < n; ++j) {
    if (kind(j) != EDG_TOK_IDENTIFIER || kind(j + 1) != EDG_TOK_LPAREN || kind(j - 1) == EDG_TOK_DOT ||
        kind(j - 1) == EDG_TOK_ARROW) {
      continue;
    }
    /* A call statement looks alike: a declaration has a type before the name,
       or stands in a class or namespace. */
    size_t b = j;
    while (b >= 2 && kind(b - 1) == EDG_TOK_COLON_COLON) b -= 2;
    const Tok &p = toks[b > 0 ? b - 1 : 0];
    const bool typed = is_builtin_type_kw(p) || p.kind == EDG_TOK_STAR || p.text == "&" || p.text == "&&" ||
                       p.kind == EDG_TOK_GT || p.kind == EDG_TOK_GT_GT ||
                       (p.kind == EDG_TOK_IDENTIFIER && p.text != "return" && p.text != "co_return" &&
                        p.text != "throw" && p.text != "else" && p.text != "do" && p.text != "co_await" &&
                        p.text != "delete" && p.text != "goto");
    if (!typed && name_scopes[j].code) continue;
    const size_t close = find_matching(toks, j + 1);
    if (close != npos && kind(close + 1) == EDG_TOK_SEMI) declared[toks[j].text].push_back(j);
  }

  const long long limit = option_int("readability-function-cognitive-complexity", "Threshold", 25);
  const Macros macros = do_complex && !option_bool("readability-function-cognitive-complexity", "IgnoreMacros", false)
                            ? defined_macros(buf.text)
                            : Macros();
  const auto complexity = [&](const Tok &at, const std::string &what, size_t head, size_t body, size_t end) {
    const int score = cognitive_complexity(toks, head, body, end, macros);
    if (score > limit) {
      report(at, "readability-function-cognitive-complexity",
             what + " has cognitive complexity of " + std::to_string(score) + " (threshold " +
                 std::to_string(limit) + ")");
    }
  };
  /* A lambda is also measured by itself. */
  for (size_t i = 1; do_complex && i < n; ++i) {
    if (kind(i) != EDG_TOK_LBRACKET ||
        !(kind(i - 1) == EDG_TOK_LPAREN || kind(i - 1) == EDG_TOK_COMMA || kind(i - 1) == EDG_TOK_ASSIGN ||
          kind(i - 1) == EDG_TOK_LBRACE || id(i - 1, "return")) ||
        kind(i + 1) == EDG_TOK_LBRACKET) {
      continue;
    }
    size_t j = find_matching(toks, i);
    if (j == npos) continue;
    ++j;
    if (kind(j) == EDG_TOK_LPAREN) j = find_matching(toks, j);
    if (j == npos) continue;
    while (j < n && kind(j) != EDG_TOK_LBRACE && kind(j) != EDG_TOK_SEMI && kind(j) != EDG_TOK_RBRACE) ++j;
    if (kind(j) != EDG_TOK_LBRACE) continue;
    const size_t end = find_matching(toks, j);
    if (end != npos) complexity(toks[i], "lambda", j, j, end);
  }

  for (const FunctionSpan &f : functions) {
    if (do_complex) {
      const size_t name = macro_named(buf.text, toks, f);
      complexity(toks[name], "function '" + toks[name].text + "'", f.close + 1, f.body, f.end);
    }

    bool coroutine = false;
    for (size_t j = f.body; j < f.end; ++j) {
      coroutine |= id(j, "co_await") || id(j, "co_return") || id(j, "co_yield");
    }
    if (coroutine && do_coref) {
      size_t start = f.open + 1;
      for (size_t j = f.open + 1; j <= f.close; ++j) {
        if (j == f.close || id(j, ",")) {
          for (size_t k = start; k < j; ++k) {
            if (id(k, "&") || id(k, "&&")) {
              report(toks[start], "cppcoreguidelines-avoid-reference-coroutine-parameters",
                     "coroutine parameters should not be references");
              break;
            }
          }
          start = j + 1;
        }
      }
    }
    if (coroutine && do_suspend) {
      const std::vector<std::string> lock_guards =
          option_list("cppcoreguidelines-no-suspend-with-lock", "LockGuards",
                      "::std::unique_lock;::std::scoped_lock;::std::shared_lock;::std::lock_guard");
      std::vector<std::pair<std::string, int>> locks; /* name, block depth */
      int depth = 0;
      for (size_t j = f.body; j <= f.end; ++j) {
        if (kind(j) == EDG_TOK_LBRACE) ++depth;
        else if (kind(j) == EDG_TOK_RBRACE) {
          --depth;
          while (!locks.empty() && locks.back().second > depth) locks.pop_back();
        } else if (kind(j) == EDG_TOK_IDENTIFIER && names_class(lock_guards, toks[j].text) &&
                   /* one of the listed templates, not a variable of the name */
                   (kind(j + 1) == EDG_TOK_LT || kind(j + 1) == EDG_TOK_IDENTIFIER)) {
          size_t k = j + 1;
          if (kind(k) == EDG_TOK_LT) {
            while (k < f.end && kind(k) != EDG_TOK_GT && kind(k) != EDG_TOK_GT_GT) ++k;
            ++k;
          }
          if (kind(k) == EDG_TOK_IDENTIFIER) locks.push_back({toks[k].text, depth});
        } else if ((id(j, "co_await") || id(j, "co_yield")) && !locks.empty()) {
          report(toks[j], "cppcoreguidelines-no-suspend-with-lock",
                 "coroutine suspended with lock '" + locks.back().first + "' held");
        }
      }
    }


    /* A definition and an earlier declaration that name parameters differently. */
    if (do_names) {
      const std::vector<std::string> mine = parameter_names(toks, f.open, f.close);
      for (size_t j : declared[toks[f.name].text]) {
        if (j >= f.name) break;
        const size_t close = find_matching(toks, j + 1);
        const std::vector<std::string> theirs = parameter_names(toks, j + 1, close);
        bool differ = false;
        const bool strict = option_bool("readability-inconsistent-declaration-parameter-name", "Strict", false);
        /* Not Strict: a name may be another one's beginning or end. */
        auto ends = [](const std::string &a, const std::string &b) {
          return a.rfind(b, 0) == 0 || (a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0);
        };
        for (size_t p = 0; theirs.size() == mine.size() && p < mine.size(); ++p) {
          differ |= !mine[p].empty() && !theirs[p].empty() && mine[p] != theirs[p] &&
                    (strict || !(ends(mine[p], theirs[p]) || ends(theirs[p], mine[p])));
        }
        if (differ) {
          report(toks[j], "readability-inconsistent-declaration-parameter-name",
                 "function '" + qualified_at(toks, j) + "' has a definition with different parameter names");
          break;
        }
      }
    }
  }
}

/* ---- Names and lambdas the semantic pass does not see ----

   Parameters of declarations without a body, of lambdas and of function
   pointer types, range-for and `if` variables, bindings and globals. */
void check_unvisited_declarations(const SourceBuffer &buf, const std::vector<Tok> &toks, bool is_cpp,
                                  const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_length = filter.is_enabled("readability-identifier-length");
  /* all_except_auto needs the types: the semantic pass reports those itself. */
  const std::string lambdas = option_string("modernize-use-trailing-return-type", "TransformLambdas", "all");
  const bool do_trailing = is_cpp && filter.is_enabled("modernize-use-trailing-return-type") && lambdas != "none" &&
                           (lambdas != "all_except_auto" || !edg_tidy_semantic_run);
  if (!do_length && !do_trailing) return;

  const size_t n = toks.size(), npos = std::string::npos;
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto is = [&](size_t i, std::string_view s) { return i < n && toks[i].text == s; };
  const auto ident = [&](size_t i) { return kind(i) == EDG_TOK_IDENTIFIER; };
  const size_t binding_length = static_cast<size_t>(
      option_int("readability-identifier-length", "MinimumBindingNameLength", 2));
  const std::string ignored_bindings =
      option_string("readability-identifier-length", "IgnoredBindingNames", "^[_]$");
  const auto length_report = [&](size_t i, const char *what, size_t minimum) {
    const std::string &name = toks[i].text;
    if (!do_length || name.size() >= minimum || builtin_type_word(name)) return;
    if (name == "n" && std::strcmp(what, "parameter") == 0) return;
    out.push_back({buf.path, toks[i].line, toks[i].col, "readability-identifier-length",
                   std::string(what) + " name '" + name + "' is too short, expected at least " +
                       std::to_string(minimum) + " characters",
                   {}, false});
  };

  /* The names of a parameter list's parts: `T name`, `T &name = x`, `T name[]`. */
  const auto parameters = [&](size_t open, size_t close) {
    int depth = 0, angle = 0;
    size_t start = open + 1;
    for (size_t i = open + 1; i <= close; ++i) {
      const int k = kind(i);
      if (i < close) {
        if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACE || k == EDG_TOK_LBRACKET) ++depth;
        else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACE || k == EDG_TOK_RBRACKET) --depth;
        else if (k == EDG_TOK_LT) ++angle;
        else if (k == EDG_TOK_GT && angle > 0) --angle;
        else if (k == EDG_TOK_GT_GT) angle = angle > 2 ? angle - 2 : 0;
        if (k != EDG_TOK_COMMA || depth > 0 || angle > 0) continue;
      }
      size_t end = start;
      for (int nest = 0; end < i; ++end) {
        const int kk = kind(end);
        if (nest == 0 && (kk == EDG_TOK_ASSIGN || kk == EDG_TOK_LBRACKET)) break;
        if (kk == EDG_TOK_LPAREN) ++nest;
        else if (kk == EDG_TOK_RPAREN) --nest;
      }
      if (end > start + 1 && ident(end - 1) && !is(end - 2, "::") && !is(end - 2, "struct") &&
          !is(end - 2, "class") && !is(end - 2, "enum") && !is(end - 2, "const")) {
        length_report(end - 1, "parameter", 3);
      } else if (end > start + 2 && ident(end - 1) && is(end - 2, "const")) {
        length_report(end - 1, "parameter", 3);
      }
      start = i + 1;
    }
  };

  std::vector<bool> in_function(n, false);
  for (const FunctionSpan &f : function_definitions(toks)) {
    for (size_t i = f.body; i <= f.end && i < n; ++i) in_function[i] = true;
  }
  /* 'n'amespace, 'c'lass, 'e'num or 'o'ther */
  std::vector<char> braces;
  size_t head = 0; /* the start of the statement */
  size_t last_init = npos;

  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];
    if (t.kind == EDG_TOK_ASSIGN && !(i > 0 && is(i - 1, "operator"))) last_init = i;
    if (t.kind == EDG_TOK_LBRACE) {
      char what = 'o';
      for (size_t k = head; k < i; ++k) {
        if (is(k, "namespace") || (is(k, "extern") && kind(k + 1) == EDG_TOK_STRING)) what = 'n';
        else if (is(k, "enum")) what = 'e';
        else if ((is(k, "class") || is(k, "struct") || is(k, "union")) && what == 'o') what = 'c';
        else if (is(k, "(") || is(k, "=")) { what = 'o'; break; }
      }
      braces.push_back(what);
      head = i + 1;
      continue;
    }
    if (t.kind == EDG_TOK_RBRACE) {
      if (!braces.empty()) braces.pop_back();
      head = i + 1;
      continue;
    }
    if (t.kind == EDG_TOK_SEMI) {
      head = i + 1;
      continue;
    }
    const char scope = braces.empty() ? 'n' : braces.back();
    /* A block's `extern` declaration names its parameters too. */
    const bool declaring = (!in_function[i] && (scope == 'n' || scope == 'c')) ||
                           (is(head, "extern") && kind(head + 1) != EDG_TOK_STRING);

    /* A lambda (but not `auto &[a, b]`) */
    if (is_cpp && t.kind == EDG_TOK_LBRACKET && kind(i + 1) != EDG_TOK_LBRACKET &&
        !(i > 0 && (kind(i - 1) == EDG_TOK_LBRACKET || kind(i - 1) == EDG_TOK_RPAREN ||
                    kind(i - 1) == EDG_TOK_RBRACKET ||
                    (ident(i - 1) && !is(i - 1, "return") && !is(i - 1, "co_return")) ||
                    (i > 1 && (is(i - 1, "&") || is(i - 1, "&&")) && is(i - 2, "auto"))))) {
      const size_t intro = find_matching(toks, i);
      if (intro == npos) continue;
      size_t j = intro + 1;
      if (is(j, "<")) {
        while (j < n && !is(j, "(") && !is(j, "{")) ++j;
      }
      if (!(is(j, "(") || is(j, "{") || is(j, "mutable") || is(j, "noexcept"))) continue;
      for (size_t k = i + 1; k + 1 < intro; ++k) {
        if ((kind(k - 1) == EDG_TOK_LBRACKET || kind(k - 1) == EDG_TOK_COMMA) && ident(k) && is(k + 1, "=")) {
          length_report(k, "variable", 3);
        }
      }
      if (is(j, "(")) {
        const size_t close = find_matching(toks, j);
        if (close == npos) continue;
        parameters(j, close);
        j = close + 1;
      }
      bool trailing = false;
      while (j < n && !is(j, "{")) {
        if (is(j, "->")) trailing = true;
        if (is(j, "(")) {
          j = find_matching(toks, j);
          if (j == npos) break;
        }
        ++j;
      }
      if (do_trailing && !trailing && j != npos && j < n) {
        out.push_back({buf.path, t.line, t.col, "modernize-use-trailing-return-type",
                       "use a trailing return type for this lambda", {}, false});
      }
      continue;
    }
    if (!do_length) continue;

    if (t.kind == EDG_TOK_LPAREN && i > 0) {
      const size_t close = find_matching(toks, i);
      if (close == npos) continue;
      /* `void (*name)(T x)`: the pointer, and the parameters of its type */
      if (is(i + 1, "*") && kind(close + 1) == EDG_TOK_LPAREN) {
        const bool named = ident(i + 2) && close == i + 3;
        int open = 0;
        for (size_t k = head; k < i; ++k) open += is(k, "(") ? 1 : is(k, ")") ? -1 : 0;
        if (named && !in_function[i] && !is(head, "typedef") && !is(head, "using")) {
          length_report(i + 2, open > 0 ? "parameter" : "variable", 3);
        }
        if (close == i + 2 || named) {
          const size_t end = find_matching(toks, close + 1);
          if (end != npos) parameters(close + 1, end);
        }
        continue;
      }
      const size_t after = close + 1;
      const bool ends = is(after, ";") || is(after, "const") || is(after, "noexcept") || is(after, "->") ||
                        is(after, "override") || is(after, "final") ||
                        (is(after, "=") && (is(after + 1, "0") || is(after + 1, "default") ||
                                            is(after + 1, "delete")));
      /* a declaration, not a call or a variable's initializer */
      bool named = ident(i - 1) && !is(i - 1, "static_assert") && !is(i - 1, "decltype") &&
                   !is(i - 1, "sizeof") && !is(i - 1, "noexcept") && !is(i - 1, "__attribute__");
      for (size_t k = i > 3 ? i - 3 : 0; !named && k < i; ++k) named = is(k, "operator");
      const bool initializes = last_init != npos && last_init >= head;
      if (declaring && named && ends && !initializes) {
        /* a body after `const` or `noexcept` makes it a definition */
        size_t k = after;
        while (k < n && !is(k, ";") && !is(k, "{")) ++k;
        if (is(k, ";")) parameters(i, close);
      }
      /* `for (T x : range)`, `if (T x = e)` */
      if ((is(i - 1, "for") || is(i - 1, "if") || is(i - 1, "while") || is(i - 1, "switch"))) {
        int depth = 0;
        for (size_t k = i + 1; k < close; ++k) {
          if (kind(k) == EDG_TOK_LPAREN || kind(k) == EDG_TOK_LBRACE) ++depth;
          else if (kind(k) == EDG_TOK_RPAREN || kind(k) == EDG_TOK_RBRACE) --depth;
          if (depth > 0 || kind(k) == EDG_TOK_SEMI) break;
          const bool typed = k > i + 1 && (ident(k - 1) || is(k - 1, "&") || is(k - 1, "*") ||
                                           is(k - 1, "&&") || is(k - 1, ">"));
          const bool range = is(i - 1, "for") && kind(k + 1) == EDG_TOK_COLON;
          const bool condition = !is(i - 1, "for") && is(k + 1, "=");
          if (ident(k) && typed && (range || condition)) {
            length_report(k, "variable", 3);
            break;
          }
        }
      }
      continue;
    }

    /* `auto [a, b] = ...` */
    if (t.kind == EDG_TOK_LBRACKET && i > 0 &&
        (is(i - 1, "auto") || ((is(i - 1, "&") || is(i - 1, "&&")) && i > 1 && is(i - 2, "auto")))) {
      for (size_t k = i + 1; k < n && !is(k, "]"); ++k) {
        if (ident(k) && !(!ignored_bindings.empty() && edg_tidy_regex_found(ignored_bindings.c_str(), toks[k].text.c_str()))) {
          length_report(k, "binding variable", binding_length);
        }
      }
      continue;
    }

    /* Globals and static data members */
    const size_t typed = i >= 3 && is(i - 1, "::") ? i - 3 : i - 1; /* `int S::q = 0;` */
    /* A later declarator, `T a = 1, b = 2;`. */
    const bool later = is(typed, ",");
    if (ident(i) && i > head && typed >= head && declaring &&
        (ident(typed) || is(typed, "*") || is(typed, "&") || is(typed, ">") || later) &&
        (is(i + 1, ";") || is(i + 1, "=") || is(i + 1, "{") || is(i + 1, "[") || is(i + 1, ","))) {
      bool is_static = false, other = false;
      int depth = 0;
      for (size_t k = head; k < i; ++k) {
        if (is(k, "(") || is(k, "<") || is(k, "[") || is(k, "{")) ++depth;
        else if (is(k, ")") || is(k, ">") || is(k, "]") || is(k, "}")) --depth;
        is_static |= is(k, "static");
        other |= is(k, "class") || is(k, "struct") || is(k, "enum") || is(k, "union") || is(k, "using") ||
                 is(k, "typedef") || is(k, "namespace") || is(k, "operator") || (!later && is(k, "=")) ||
                 is(k, "return") ||
                 is(k, "friend") || is(k, "goto");
      }
      if (!other && depth == 0 && (scope == 'n' || is_static)) length_report(i, "variable", 3);
    }
  }
}

/* ---- Wave 9: exception escape and pointers to bool, from the tokens ---- */
void check_wave9_rules(const SourceBuffer &buf, const std::vector<Tok> &toks, bool is_cpp,
                       const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_escape = is_cpp && filter.is_enabled("bugprone-exception-escape");
  const bool do_bool_ptr = is_cpp && filter.is_enabled("cppcoreguidelines-avoid-const-bool-pointers");
  if (!do_escape && !do_bool_ptr) return;
  const size_t n = toks.size();
  const auto kind = [&](size_t i) { return i < n ? toks[i].kind : (int)EDG_TOK_EOF; };
  const auto id = [&](size_t i, const char *s) { return i < n && toks[i].text == s; };
  const auto report = [&](const Tok &t, const char *check, const std::string &msg) {
    out.push_back({buf.path, t.line, t.col, check, msg, {}, false});
  };

  if (do_bool_ptr) {
    for (size_t i = 0; i < n; ++i) {
      if (!id(i, "bool")) continue;
      size_t j = i + 1;
      while (j < n && (id(j, "const") || id(j, "volatile"))) ++j; /* bool const * */
      if (kind(j) == EDG_TOK_STAR) {
        report(toks[i], "cppcoreguidelines-avoid-const-bool-pointers",
               "pointers to bool are disallowed; use an integer or a wrapper type instead");
      }
    }
  }

  if (do_escape) {
    for (const FunctionSpan &f : function_definitions(toks)) {
      bool noexcept_fn = false;
      for (size_t j = f.close + 1; j < f.body; ++j) {
        if (id(j, "noexcept")) { noexcept_fn = true; break; }
        if (kind(j) == EDG_TOK_LBRACE) break; /* a member initializer, not a specifier */
      }
      if (!noexcept_fn) continue;
      int try_depth = 0;
      std::vector<bool> try_braces;
      for (size_t i = f.body + 1; i < f.end; ++i) {
        if (kind(i) == EDG_TOK_LBRACE) {
          const bool is_try = i > 0 && id(i - 1, "try");
          try_braces.push_back(is_try);
          if (is_try) ++try_depth;
        } else if (kind(i) == EDG_TOK_RBRACE) {
          if (!try_braces.empty()) {
            if (try_braces.back()) --try_depth;
            try_braces.pop_back();
          }
        } else if (try_depth == 0 && id(i, "throw")) {
          report(toks[i], "bugprone-exception-escape",
                 "throw inside a 'noexcept' function; the exception will call std::terminate");
        }
      }
    }
  }
}

bool token_fallback(const CheckFilter &filter) {
  if (edg_tidy_semantic_run) return false;
  for (const char *check : {"bugprone-casting-through-void", "bugprone-chained-comparison", "performance-type-promotion-in-math-fn",
                            "bugprone-suspicious-memory-comparison", "bugprone-incorrect-roundings", "bugprone-posix-return",
                            "bugprone-throw-keyword-missing", "bugprone-standalone-empty", "bugprone-inaccurate-erase",
                            "bugprone-inc-dec-in-conditions", "bugprone-dangling-handle", "bugprone-string-constructor",
                            "bugprone-dynamic-static-initializers", "bugprone-signal-handler", "bugprone-assignment-in-if-condition",
                            "bugprone-redundant-branch-condition", "cert-msc51-cpp", "android-cloexec-accept4",
                            "android-cloexec-epoll-create1", "android-cloexec-inotify-init1",
                            "android-cloexec-memfd-create", "android-cloexec-open", "android-cloexec-pipe2",
                            "android-cloexec-socket"}) {
    if (filter.is_enabled(check)) return true;
  }
  return false;
}

std::vector<Tok> code_tokens(const SourceBuffer &buf, bool is_cpp) {
  EdgRawToken *raw = nullptr;
  size_t count = 0;
  edg_tidy_lex_file(buf.path.c_str(), is_cpp ? 1 : 0, 0, &raw, &count);
  std::vector<Tok> code;
  std::vector<MacroDef> macros;
  std::vector<IncludeDir> includes;
  std::vector<RawDefine> defines;
  partition_tokens(buf, raw, count, code, macros, includes, defines);
  edg_tidy_free_tokens(raw, count);
  return code;
}

void run_tier1_checks(const SourceBuffer &buf,
                      const EdgRawToken *tokens,
                      size_t count,
                      bool is_cpp,
                      const CheckFilter &filter,
                      std::vector<Diagnostic> &out_diags,
                      const std::unordered_set<std::string> &header_macros) {
  bool do_braces = filter.is_enabled("readability-braces-around-statements");
  bool do_semi = filter.is_enabled("bugprone-suspicious-semicolon");
  bool do_macro = filter.is_enabled("bugprone-macro-parentheses");
  bool do_macro_use = is_cpp && filter.is_enabled("cppcoreguidelines-macro-usage");
  bool do_clone = filter.is_enabled("bugprone-branch-clone");
  bool do_nullptr = is_cpp && filter.is_enabled("modernize-use-nullptr");
  bool do_else_after_ret = filter.is_enabled("readability-else-after-return");
  bool do_redundant = filter.is_enabled("misc-redundant-expression");
  bool do_dep_hdr = is_cpp && filter.is_enabled("modernize-deprecated-headers");
  bool do_dup_inc = filter.is_enabled("readability-duplicate-include");

  bool any_tier1 = false;
  for (const auto &ci : all_checks()) {
    if (ci.tier == 1 && ci.alias_of == nullptr && filter.is_enabled(ci.name)) {
      any_tier1 = true;
      break;
    }
  }
  /* two semantic checks also have a token part, for what EDG does not visit */
  any_tier1 |= filter.is_enabled("readability-identifier-length") ||
               filter.is_enabled("modernize-use-trailing-return-type") ||
               filter.is_enabled("bugprone-switch-missing-default-case") || filter.is_enabled("bugprone-sizeof-expression") ||
               filter.is_enabled("cert-arr39-c");
  any_tier1 |= token_fallback(filter);
  if (!any_tier1) return;

  std::vector<Tok> code;
  std::vector<MacroDef> macros;
  std::vector<IncludeDir> includes;
  std::vector<RawDefine> defines;
  code.reserve(count);
  std::vector<MacroDef> every_define;
  partition_tokens(buf, tokens, count, code, macros, includes, defines, do_macro ? &every_define : nullptr);

  if (do_macro) check_macro_parentheses(buf, every_define, out_diags);
  if (do_macro_use) check_macro_usage(buf, defines, out_diags);
  if (filter.is_enabled("bugprone-reserved-identifier")) {
    for (const RawDefine &rd : defines) {
      const bool upper = rd.name.size() > 1 && rd.name[0] == '_' && rd.name[1] >= 'A' && rd.name[1] <= 'Z';
      /* A definition of a feature-test macro such as _GNU_SOURCE is meant. */
      const bool feature = rd.name.size() > 7 && rd.name.compare(rd.name.size() - 7, 7, "_SOURCE") == 0;
      /* Keywords too: defining one is what the rule is about. */
      if (!feature && (upper || rd.name.find("__") != std::string::npos)) {
        out_diags.push_back({buf.path, rd.line, rd.col, "bugprone-reserved-identifier",
                             "declaration uses identifier '" + rd.name + "', which is a reserved identifier",
                             {}, false});
      }
    }
  }
  if (do_dep_hdr) check_deprecated_headers(buf, includes, out_diags);
  if (do_dup_inc) check_duplicate_include(buf, includes, out_diags);
  if (do_braces || do_semi || do_clone || do_else_after_ret) {
    std::unordered_map<std::string, char> shapes;
    if (do_braces) {
      Define d;
      for (size_t at = 0; next_define(buf.text, at, d);) {
        if (const char shape = macro_statement_shape(d.body)) shapes[d.name] = shape;
      }
    }
    check_control_flow(buf, code, do_braces, do_semi, do_clone, do_else_after_ret, shapes, out_diags);
  }
  if (do_nullptr) check_use_nullptr(buf, code, out_diags);
  if (do_redundant) check_redundant_expression(buf, code, out_diags);
  check_extra_token_rules(buf, code, is_cpp, filter, out_diags);
  check_wave2_token_rules(buf, code, is_cpp, filter, out_diags);
  check_wave3_rules(buf, code, macros, includes, is_cpp, filter, out_diags);
  check_wave4_rules(buf, code, defines, is_cpp, filter, out_diags);
  check_wave5_rules(buf, code, is_cpp, filter, out_diags);
  check_wave7_rules(buf, code, is_cpp, filter, out_diags);
  check_wave8_rules(buf, code, macros, is_cpp, filter, out_diags);
  check_wave9_rules(buf, code, is_cpp, filter, out_diags);
  check_declared_type_rules(buf, code, macros, header_macros, is_cpp, filter, out_diags);
  check_named_parameters(buf, code, filter, out_diags);
  check_unvisited_declarations(buf, code, is_cpp, filter, out_diags);
  const TokenPass pass{buf, code, is_cpp, filter, out_diags};
  for (const Extension &e : extensions()) {
    if (e.tokens != nullptr) e.tokens(pass);
  }
}


}  // namespace edgtidy
