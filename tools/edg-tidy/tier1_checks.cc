#include "tier1_checks.h"
#include "ext.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edgtidy {

namespace {

/* readability-magic-numbers' IgnoredIntegerValues / IgnoredFloatingPointValues /
   IgnorePowersOf2IntegerValues; zero is always ignored. */
bool is_ignored_number(const std::string &text) {
  const char *check = "readability-magic-numbers";
  std::string digits;
  for (char c : text) {
    if (c != '\'') digits += c;
  }
  const bool hex = digits.size() > 1 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X');
  const bool binary = digits.size() > 1 && digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B');
  if (!binary && digits.find_first_of(hex ? ".pP" : ".eE") != std::string::npos) {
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
};

/* Split raw EDG token stream into:
   1. `code`: non-newline, non-preprocessor tokens
   2. `macros`: function-like `#define` macros for bugprone-macro-parentheses / repeated-side-effects
   3. `includes`: `#include` directives for deprecated-headers / duplicate-include
   4. `defines`: all `#define` directives for cppcoreguidelines-macro-usage */
void partition_tokens(const SourceBuffer &buf,
                      const EdgRawToken *raw,
                      size_t count,
                      std::vector<Tok> &code,
                      std::vector<MacroDef> &macros,
                      std::vector<IncludeDir> &includes,
                      std::vector<RawDefine> &defines) {
  size_t i = 0;
  bool at_line_start = true;
  int if_depth = 0;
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
        } else if (dn == "define" && dir.size() >= 3 && dir[2].kind == EDG_TOK_IDENTIFIER) {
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
          defines.push_back(std::move(rd));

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

namespace {

/* Find the end index (inclusive) of a single statement starting at `start`. */
}  // namespace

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

namespace {

bool is_binary_macro_op(int k) {
  switch (k) {
    case EDG_TOK_PLUS:
    case EDG_TOK_MINUS:
    case EDG_TOK_STAR:
    case EDG_TOK_SLASH:
    case EDG_TOK_PERCENT:
    case EDG_TOK_LT_LT:
    case EDG_TOK_GT_GT:
    case EDG_TOK_AMP:
    case EDG_TOK_PIPE:
    case EDG_TOK_CARET:
      return true;
    default:
      return false;
  }
}

void check_macro_parentheses(const SourceBuffer &buf,
                             const std::vector<MacroDef> &macros,
                             std::vector<Diagnostic> &out) {
  for (const auto &m : macros) {
    const auto &b = m.body;
    for (size_t i = 0; i < b.size(); ++i) {
      if (b[i].kind != EDG_TOK_IDENTIFIER) continue;
      if (m.params.find(b[i].text) == m.params.end()) continue;

      int prev_k = (i > 0) ? b[i - 1].kind : EDG_TOK_UNKNOWN;
      int next_k = (i + 1 < b.size()) ? b[i + 1].kind : EDG_TOK_UNKNOWN;

      /* Skip stringizing, token pasting, member access, function call, or decl */
      if (prev_k == EDG_TOK_SHARP || prev_k == EDG_TOK_PASTE || next_k == EDG_TOK_PASTE) continue;
      if (prev_k == EDG_TOK_DOT || prev_k == EDG_TOK_ARROW || prev_k == EDG_TOK_COLON_COLON) continue;
      if (next_k == EDG_TOK_LPAREN) continue;

      /* Properly parenthesized: (param) */
      if (prev_k == EDG_TOK_LPAREN && next_k == EDG_TOK_RPAREN) continue;

      /* Flag if directly participating in a binary arithmetic/bitwise/shift expression */
      if (is_binary_macro_op(prev_k) || is_binary_macro_op(next_k)) {
        Diagnostic d;
        d.file = buf.path;
        d.line = b[i].line;
        d.col = b[i].col;
        d.check = "bugprone-macro-parentheses";
        d.message = "macro argument should be enclosed in parentheses";
        out.push_back(std::move(d));
      }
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
  if (a_s > a_e || b_s > b_e) return false; /* skip empty branches */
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

void check_control_flow(const SourceBuffer &buf,
                        const std::vector<Tok> &toks,
                        bool do_braces,
                        bool do_semi,
                        bool do_clone,
                        bool do_else_after_ret,
                        std::vector<Diagnostic> &out) {
  const size_t n = toks.size();
  for (size_t i = 0; i < n; ++i) {
    bool is_if = toks[i].is_id("if");
    bool is_for = toks[i].is_id("for");
    bool is_while = toks[i].is_id("while") && !is_do_while(toks, i);
    bool is_else = toks[i].is_id("else");

    if (!is_if && !is_for && !is_while && !is_else) continue;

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
    } else {
      /* else */
      if (i + 1 >= n) continue;
      if (toks[i + 1].is_id("if")) continue; /* else if is standard */
      head_end = i;
      body_start = i + 1;
    }

    /* 1. bugprone-suspicious-semicolon */
    if ((is_if || is_for || is_while) && toks[body_start].kind == EDG_TOK_SEMI) {
      if (do_semi) {
        Diagnostic d;
        d.file = buf.path;
        d.line = toks[body_start].line;
        d.col = toks[body_start].col;
        d.check = "bugprone-suspicious-semicolon";
        d.message = "potentially unintended semicolon";
        out.push_back(std::move(d));
      }
      continue;
    }

    /* 2. readability-braces-around-statements */
    if (do_braces && toks[body_start].kind != EDG_TOK_LBRACE &&
        toks[body_start].kind != EDG_TOK_SEMI) {
      size_t body_end = find_statement_end(toks, body_start);
      Diagnostic d;
      d.file = buf.path;
      d.line = toks[head_end].line;
      d.col = toks[head_end].col + toks[head_end].len;
      d.check = "readability-braces-around-statements";
      d.message = "statement should be inside braces";
      if (body_end != std::string::npos &&
          static_cast<long long>(toks[body_end].line) - static_cast<long long>(toks[head_end].line) <
              option_int("readability-braces-around-statements", "ShortStatementLines", 0)) {
        continue;
      }
      if (body_end != std::string::npos) {
        size_t open_ins = toks[head_end].offset + toks[head_end].len;
        size_t close_ins = toks[body_end].offset + toks[body_end].len;
        d.fixes.push_back(FixIt{open_ins, 0, " {"});
        if (toks[body_end].line == toks[head_end].line) {
          d.fixes.push_back(FixIt{close_ins, 0, " }"});
        } else {
          std::string indent = buf.line_indent(toks[i].line);
          d.fixes.push_back(FixIt{close_ins, 0, "\n" + indent + "}"});
        }
      }
      out.push_back(std::move(d));
    }

    /* 3 & 4: branch-clone & else-after-return on `if` */
    if (is_if && (do_clone || do_else_after_ret)) {
      size_t then_end = find_statement_end(toks, body_start);
      if (then_end != std::string::npos && then_end + 1 < n &&
          toks[then_end + 1].is_id("else")) {
        size_t else_idx = then_end + 1;

        /* readability-else-after-return */
        if (do_else_after_ret) {
          if (const char *kw = branch_terminating_keyword(toks, body_start, then_end)) {
            Diagnostic d;
            d.file = buf.path;
            d.line = toks[else_idx].line;
            d.col = toks[else_idx].col;
            d.check = "readability-else-after-return";
            d.message = std::string("do not use 'else' after '") + kw + "'";
            out.push_back(std::move(d));
          }
        }

        /* bugprone-branch-clone (skip `else if`) */
        if (do_clone && else_idx + 1 < n && !toks[else_idx + 1].is_id("if")) {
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

void check_use_nullptr(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       std::vector<Diagnostic> &out) {
  /* Track pointer variable names declared via `T *name` */
  std::unordered_set<std::string> ptr_vars;
  const size_t n = toks.size();
  for (size_t i = 0; i + 1 < n; ++i) {
    if (toks[i].kind == EDG_TOK_STAR && toks[i + 1].kind == EDG_TOK_IDENTIFIER) {
      /* Likely pointer declaration if followed by `=`, `;`, `,`, `)` */
      if (i + 2 < n && (toks[i + 2].kind == EDG_TOK_ASSIGN ||
                        toks[i + 2].kind == EDG_TOK_SEMI ||
                        toks[i + 2].kind == EDG_TOK_COMMA ||
                        toks[i + 2].kind == EDG_TOK_RPAREN)) {
        ptr_vars.insert(toks[i + 1].text);
      }
    }
  }

  const std::vector<std::string> null_macros = option_list("modernize-use-nullptr", "NullMacros", "NULL");
  for (size_t i = 0; i < n; ++i) {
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

    if (toks[i].kind == EDG_TOK_NUMBER && toks[i].text == "0") {
      bool is_ptr_zero = false;
      /* Pattern 1: `T *p = 0` or `p = 0` where p is a known pointer var */
      if (i >= 2 && toks[i - 1].kind == EDG_TOK_ASSIGN &&
          toks[i - 2].kind == EDG_TOK_IDENTIFIER) {
        if ((i >= 3 && toks[i - 3].kind == EDG_TOK_STAR) ||
            ptr_vars.count(toks[i - 2].text)) {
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
          ptr_vars.count(toks[i - 2].text)) {
        is_ptr_zero = true;
      }
      /* Pattern 3: `0 == p` / `0 != p` where p is a known pointer var */
      if (!is_ptr_zero && i + 2 < n &&
          (toks[i + 1].kind == EDG_TOK_EQ_EQ || toks[i + 1].kind == EDG_TOK_EXCLAIM_EQ) &&
          toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
          ptr_vars.count(toks[i + 2].text)) {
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

bool has_side_effects(const std::vector<Tok> &toks, size_t s, size_t e) {
  for (size_t i = s; i <= e; ++i) {
    int k = toks[i].kind;
    if (k == EDG_TOK_PLUS_PLUS || k == EDG_TOK_MINUS_MINUS ||
        k == EDG_TOK_ASSIGN || k == EDG_TOK_ASSIGN_OP) {
      return true;
    }
    /* Function call `ident(...)` may have side effects */
    if (k == EDG_TOK_LPAREN && i > s && toks[i - 1].kind == EDG_TOK_IDENTIFIER) {
      return true;
    }
  }
  return false;
}

void check_redundant_expression(const SourceBuffer &buf,
                                const std::vector<Tok> &toks,
                                std::vector<Diagnostic> &out) {
  const size_t n = toks.size();
  for (size_t i = 1; i + 1 < n; ++i) {
    int k = toks[i].kind;
    if (k != EDG_TOK_EQ_EQ && k != EDG_TOK_EXCLAIM_EQ &&
        k != EDG_TOK_AMP_AMP && k != EDG_TOK_PIPE_PIPE) {
      continue;
    }

    /* Scan LHS backward */
    size_t lhs_end = i - 1;
    size_t lhs_start = lhs_end;
    int pdepth = 0, bdepth = 0;
    for (size_t j = lhs_end + 1; j-- > 0; ) {
      int tk = toks[j].kind;
      if (tk == EDG_TOK_RPAREN) ++pdepth;
      else if (tk == EDG_TOK_LPAREN) {
        if (pdepth == 0) break;
        --pdepth;
      } else if (tk == EDG_TOK_RBRACKET) ++bdepth;
      else if (tk == EDG_TOK_LBRACKET) {
        if (bdepth == 0) break;
        --bdepth;
      } else if (pdepth == 0 && bdepth == 0 && is_expr_delim(toks[j], k)) {
        break;
      }
      lhs_start = j;
    }
    if (pdepth != 0 || bdepth != 0) continue;
    /* Guard when loop broke immediately */
    if (toks[lhs_end].kind == EDG_TOK_LPAREN || toks[lhs_end].kind == EDG_TOK_LBRACKET ||
        is_expr_delim(toks[lhs_end], k)) {
      continue;
    }

    /* Scan RHS forward */
    size_t rhs_start = i + 1;
    size_t rhs_end = rhs_start;
    pdepth = 0;
    bdepth = 0;
    bool got_rhs = false;
    for (size_t j = rhs_start; j < n; ++j) {
      int tk = toks[j].kind;
      if (tk == EDG_TOK_LPAREN) ++pdepth;
      else if (tk == EDG_TOK_RPAREN) {
        if (pdepth == 0) break;
        --pdepth;
      } else if (tk == EDG_TOK_LBRACKET) ++bdepth;
      else if (tk == EDG_TOK_RBRACKET) {
        if (bdepth == 0) break;
        --bdepth;
      } else if (pdepth == 0 && bdepth == 0 && is_expr_delim(toks[j], k)) {
        break;
      }
      rhs_end = j;
      got_rhs = true;
    }
    if (!got_rhs || pdepth != 0 || bdepth != 0) continue;

    size_t len_l = lhs_end - lhs_start + 1;
    size_t len_r = rhs_end - rhs_start + 1;
    if (len_l != len_r || len_l == 0) continue;
    if (has_side_effects(toks, lhs_start, lhs_end)) continue;

    /* Ignore float NaN check `x != x`? No, clang-tidy flags or warns, keep simple */
    bool same = true;
    for (size_t t = 0; t < len_l; ++t) {
      if (toks[lhs_start + t].kind != toks[rhs_start + t].kind ||
          toks[lhs_start + t].text != toks[rhs_start + t].text) {
        same = false;
        break;
      }
    }
    if (same) {
      Diagnostic d;
      d.file = buf.path;
      d.line = toks[i].line;
      d.col = toks[i].col;
      d.check = "misc-redundant-expression";
      d.message = "both sides of operator are equivalent";
      out.push_back(std::move(d));
    }
  }
}

/* ========================================================================= */
/* Additional Tier 1 Checks (20 new checks for broad clang-tidy coverage)    */
/* ========================================================================= */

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
      {"<wctype.h>", "<cwctype>"},
  };
  for (const auto &inc : includes) {
    auto it = kMap.find(inc.header);
    if (it != kMap.end()) {
      Diagnostic d;
      d.file = buf.path;
      d.line = inc.line;
      d.col = inc.col;
      d.check = "modernize-deprecated-headers";
      d.message = "inclusion of deprecated C++ header '" + inc.header +
                  "'; consider using '" + it->second + "' instead";
      d.fixes.push_back({inc.offset, inc.len, it->second});
      out.push_back(std::move(d));
    }
  }
}

void check_duplicate_include(const SourceBuffer &buf,
                             const std::vector<IncludeDir> &includes,
                             std::vector<Diagnostic> &out) {
  std::unordered_set<std::string> seen_top;
  for (const auto &inc : includes) {
    if (inc.if_depth != 0) continue;
    if (!seen_top.insert(inc.header).second) {
      Diagnostic d;
      d.file = buf.path;
      d.line = inc.line;
      d.col = inc.col;
      d.check = "readability-duplicate-include";
      d.message = "duplicate include " + inc.header;
      out.push_back(std::move(d));
    }
  }
}

void check_macro_repeated_side_effects(const SourceBuffer &buf,
                                       const std::vector<MacroDef> &macros,
                                       std::vector<Diagnostic> &out) {
  for (const auto &m : macros) {
    std::unordered_map<std::string, int> counts;
    for (size_t i = 0; i < m.body.size(); ++i) {
      if (m.body[i].kind != EDG_TOK_IDENTIFIER) continue;
      if (i > 0 && (m.body[i - 1].kind == EDG_TOK_SHARP || m.body[i - 1].kind == EDG_TOK_PASTE))
        continue;
      if (i + 1 < m.body.size() && m.body[i + 1].kind == EDG_TOK_PASTE) continue;
      if (m.params.count(m.body[i].text)) {
        counts[m.body[i].text]++;
      }
    }
    for (const auto &kv : counts) {
      if (kv.second >= 2) {
        Diagnostic d;
        d.file = buf.path;
        d.line = m.line;
        d.col = 1;
        d.check = "bugprone-macro-repeated-side-effects";
        d.message = "side effects in the argument '" + kv.first +
                    "' of macro '" + m.name + "' are repeated in macro expansion";
        out.push_back(std::move(d));
      }
    }
  }
}

void check_macro_usage(const SourceBuffer &buf,
                       const std::vector<RawDefine> &defines,
                       std::vector<Diagnostic> &out) {
  for (const auto &rd : defines) {
    if (!rd.has_value && !rd.is_func_like) continue; /* include guard / feature flag */
    Diagnostic d;
    d.file = buf.path;
    d.line = rd.line;
    d.col = rd.col;
    d.check = "cppcoreguidelines-macro-usage";
    d.message = rd.is_func_like
                    ? ("function-like macro '" + rd.name + "' used; consider a 'constexpr' template function")
                    : ("macro '" + rd.name + "' used to declare a constant; consider using a 'constexpr' constant");
    out.push_back(std::move(d));
  }
}

void check_extra_token_rules(const SourceBuffer &buf,
                             const std::vector<Tok> &toks,
                             bool is_cpp,
                             const CheckFilter &filter,
                             std::vector<Diagnostic> &out) {
  const bool do_using = is_cpp && filter.is_enabled("modernize-use-using");
  const bool do_bool_lit = is_cpp && filter.is_enabled("modernize-use-bool-literals");
  const bool do_void_arg = is_cpp && filter.is_enabled("modernize-redundant-void-arg");
  const bool do_c_arrays = is_cpp && filter.is_enabled("modernize-avoid-c-arrays");
  const bool do_simp_bool = filter.is_enabled("readability-simplify-boolean-expr");
  const bool do_red_cf = filter.is_enabled("readability-redundant-control-flow");
  const bool do_red_acc = is_cpp && filter.is_enabled("readability-redundant-access-specifiers");
  const bool do_upper_lit = filter.is_enabled("readability-uppercase-literal-suffix");
  const bool do_mislead = filter.is_enabled("readability-misleading-indentation");
  const bool do_named_p = filter.is_enabled("readability-named-parameter");
  const bool do_empty_catch = is_cpp && filter.is_enabled("bugprone-empty-catch");
  const bool do_assign_if = filter.is_enabled("bugprone-assignment-in-if-condition");
  const bool do_miss_comma = filter.is_enabled("bugprone-suspicious-missing-comma");
  const bool do_using_ns = is_cpp && filter.is_enabled("google-build-using-namespace");
  const bool do_cstyle_cast = is_cpp && filter.is_enabled("google-readability-casting");
  const bool do_goto = filter.is_enabled("cppcoreguidelines-avoid-goto");

  const size_t n = toks.size();
  int brace_depth = 0;
  std::vector<std::string> last_access_at_depth(32);

  auto is_builtin_type_kw = [](const Tok &t) {
    return t.is_id("int") || t.is_id("char") || t.is_id("short") || t.is_id("long") ||
           t.is_id("float") || t.is_id("double") || t.is_id("bool") || t.is_id("void") ||
           t.is_id("unsigned") || t.is_id("signed") || t.is_id("size_t") ||
           t.is_id("uint8_t") || t.is_id("uint16_t") || t.is_id("uint32_t") ||
           t.is_id("uint64_t") || t.is_id("int8_t") || t.is_id("int16_t") ||
           t.is_id("int32_t") || t.is_id("int64_t");
  };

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
    if (do_using && t.is_id("typedef")) {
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

    /* 5. modernize-redundant-void-arg: `foo(void)` in C++ */
    if (do_void_arg && t.kind == EDG_TOK_LPAREN && i + 2 < n &&
        toks[i + 1].is_id("void") && toks[i + 2].kind == EDG_TOK_RPAREN &&
        i > 0 && toks[i - 1].kind == EDG_TOK_IDENTIFIER &&
        !toks[i - 1].is_id("sizeof") && !toks[i - 1].is_id("alignof")) {
      Diagnostic d{buf.path, toks[i + 1].line, toks[i + 1].col,
                   "modernize-redundant-void-arg",
                   "redundant void argument list in function declaration",
                   {{toks[i + 1].offset, toks[i + 1].len, ""}}, false};
      out.push_back(std::move(d));
    }

    /* 6. modernize-avoid-c-arrays: `T name[N];` */
    if (do_c_arrays && is_builtin_type_kw(t) && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 2].kind == EDG_TOK_LBRACKET &&
        toks[i + 3].kind != EDG_TOK_RBRACKET) {
      size_t rb = find_matching(toks, i + 2);
      if (rb != std::string::npos && rb + 1 < n &&
          (toks[rb + 1].kind == EDG_TOK_SEMI || toks[rb + 1].kind == EDG_TOK_ASSIGN) &&
          !(t.is_id("char") && rb + 2 < n && toks[rb + 1].kind == EDG_TOK_ASSIGN &&
            toks[rb + 2].kind == EDG_TOK_STRING)) {
        Diagnostic d{buf.path, toks[i + 1].line, toks[i + 1].col,
                     "modernize-avoid-c-arrays",
                     "do not declare C-style arrays, use std::array<> instead",
                     {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 7. readability-simplify-boolean-expr: `== true`, `== false`, `!= true`, `!= false`, `!true`, `!false` */
    if (do_simp_bool) {
      if ((t.kind == EDG_TOK_EQ_EQ || t.kind == EDG_TOK_EXCLAIM_EQ) &&
          i + 1 < n && (toks[i + 1].is_id("true") || toks[i + 1].is_id("false"))) {
        Diagnostic d{buf.path, t.line, t.col, "readability-simplify-boolean-expr",
                     "redundant boolean literal supplied to boolean operator", {}, false};
        out.push_back(std::move(d));
      } else if (t.kind == EDG_TOK_EXCLAIM && i + 1 < n &&
                 (toks[i + 1].is_id("true") || toks[i + 1].is_id("false"))) {
        Diagnostic d{buf.path, t.line, t.col, "readability-simplify-boolean-expr",
                     "redundant boolean literal in logical negation", {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 8. readability-redundant-control-flow: `return;` right before `}` of a void function */
    if (do_red_cf && t.is_id("return") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_SEMI && toks[i + 2].kind == EDG_TOK_RBRACE &&
        brace_depth == 1) {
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
                       "literal has suffix '" + orig_suf + "', which is not uppercase",
                       {{t.offset + suf, orig_suf.size(), upper_suf}}, false};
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

    /* 12. readability-named-parameter: `void f(int) { ... }` */
    if (do_named_p && t.kind == EDG_TOK_LPAREN && i > 0 &&
        toks[i - 1].kind == EDG_TOK_IDENTIFIER &&
        !toks[i - 1].is_id("if") && !toks[i - 1].is_id("for") &&
        !toks[i - 1].is_id("while") && !toks[i - 1].is_id("switch") &&
        !toks[i - 1].is_id("catch")) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_LBRACE &&
          rp == i + 2 && is_builtin_type_kw(toks[i + 1]) && !toks[i + 1].is_id("void")) {
        Diagnostic d{buf.path, toks[i + 1].line, toks[i + 1].col,
                     "readability-named-parameter",
                     "all parameters should be named in a function", {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 13. bugprone-empty-catch: `catch (...) {}` */
    if (do_empty_catch && t.is_id("catch") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n &&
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

    /* 15. bugprone-suspicious-missing-comma: adjacent string literals inside `{ ... }` */
    if (do_miss_comma && t.kind == EDG_TOK_STRING && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_STRING && brace_depth > 0 &&
        ((i > 0 && (toks[i - 1].kind == EDG_TOK_COMMA || toks[i - 1].kind == EDG_TOK_LBRACE)) ||
         (i + 2 < n && (toks[i + 2].kind == EDG_TOK_COMMA || toks[i + 2].kind == EDG_TOK_RBRACE)))) {
      /* Only flag when on different lines or inside a comma-separated list */
      if (i + 2 < n && (toks[i + 2].kind == EDG_TOK_COMMA || toks[i + 2].kind == EDG_TOK_RBRACE) &&
          i > 0 && (toks[i - 1].kind == EDG_TOK_COMMA || toks[i - 1].kind == EDG_TOK_LBRACE)) {
        Diagnostic d{buf.path, toks[i].line, toks[i].col,
                     "bugprone-suspicious-missing-comma",
                     "suspicious string literal, probably missing a comma", {}, false};
        out.push_back(std::move(d));
      }
    }

    /* 16. google-readability-casting: C-style cast `(int)x` in C++ (ignore `(void)x`) */
    if (do_cstyle_cast && t.kind == EDG_TOK_LPAREN && i + 3 < n &&
        is_builtin_type_kw(toks[i + 1])) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp > i + 1 && rp + 1 < n &&
          !(rp == i + 2 && toks[i + 1].is_id("void"))) {
        bool all_type_toks = true;
        for (size_t k = i + 1; k < rp; ++k) {
          if (!(is_builtin_type_kw(toks[k]) || toks[k].is_id("const") ||
                toks[k].kind == EDG_TOK_STAR || toks[k].kind == EDG_TOK_AMP)) {
            all_type_toks = false;
            break;
          }
        }
        bool prev_not_call = (i == 0 || (toks[i - 1].kind != EDG_TOK_IDENTIFIER &&
                                         toks[i - 1].kind != EDG_TOK_RPAREN));
        const Tok &after = toks[rp + 1];
        bool after_expr = (after.kind == EDG_TOK_IDENTIFIER || after.kind == EDG_TOK_NUMBER ||
                           after.kind == EDG_TOK_LPAREN || after.kind == EDG_TOK_STAR ||
                           after.kind == EDG_TOK_AMP);
        if (all_type_toks && prev_not_call && after_expr) {
          Diagnostic d{buf.path, t.line, t.col, "google-readability-casting",
                       "C-style casts are discouraged; use static_cast/const_cast/reinterpret_cast",
                       {}, false};
          out.push_back(std::move(d));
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
  const bool do_dangling = is_cpp && filter.is_enabled("bugprone-dangling-handle");
  const bool do_str_ctor = is_cpp && filter.is_enabled("bugprone-string-constructor");
  const bool do_inc_cond = filter.is_enabled("bugprone-inc-dec-in-conditions");
  const bool do_emplace = is_cpp && filter.is_enabled("modernize-use-emplace");
  const bool do_starts = is_cpp && filter.is_enabled("modernize-use-starts-ends-with");
  const bool do_transp = is_cpp && filter.is_enabled("modernize-use-transparent-functors");
  const bool do_use_auto = is_cpp && filter.is_enabled("modernize-use-auto");
  const bool do_concat_ns = is_cpp && filter.is_enabled("modernize-concat-nested-namespaces");
  const bool do_mk_uniq = is_cpp && filter.is_enabled("modernize-make-unique");
  const bool do_mk_shr = is_cpp && filter.is_enabled("modernize-make-shared");
  const bool do_size_empty = is_cpp && filter.is_enabled("readability-container-size-empty");
  const bool do_smartptr_get = is_cpp && filter.is_enabled("readability-redundant-smartptr-get");
  const bool do_cstr = is_cpp && filter.is_enabled("readability-redundant-string-cstr");
  const bool do_str_cmp = is_cpp && filter.is_enabled("readability-string-compare");
  const bool do_del_null = is_cpp && filter.is_enabled("readability-delete-null-pointer");
  const bool do_const_param_decl = filter.is_enabled("readability-avoid-const-params-in-decls");
  const bool do_isolate = filter.is_enabled("readability-isolate-declaration");
  const bool do_red_inline = is_cpp && filter.is_enabled("readability-redundant-inline-specifier");
  const bool do_magic = filter.is_enabled("readability-magic-numbers");
  const bool do_hdr_def = is_header_path(buf.path) && filter.is_enabled("misc-definitions-in-headers");
  const bool do_hdr_global = is_cpp && is_header_path(buf.path) && filter.is_enabled("google-global-names-in-headers");
  const bool do_str_concat = is_cpp && filter.is_enabled("performance-inefficient-string-concatenation");
  const bool do_vec_op = is_cpp && filter.is_enabled("performance-inefficient-vector-operation");
  const bool do_const_cast = is_cpp && filter.is_enabled("cppcoreguidelines-pro-type-const-cast");
  const bool do_reinterp = is_cpp && filter.is_enabled("cppcoreguidelines-pro-type-reinterpret-cast");
  const bool do_vararg = filter.is_enabled("cppcoreguidelines-pro-type-vararg");
  const bool do_no_malloc = is_cpp && filter.is_enabled("cppcoreguidelines-no-malloc");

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
    if (do_const_cast && t.is_id("const_cast")) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-pro-type-const-cast",
                     "do not use const_cast", {}, false});
    }

    /* 2. cppcoreguidelines-pro-type-reinterpret-cast */
    if (do_reinterp && t.is_id("reinterpret_cast")) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-pro-type-reinterpret-cast",
                     "do not use reinterpret_cast", {}, false});
    }

    /* 3. cppcoreguidelines-pro-type-vararg: C-style `...` parameter (not parameter pack `T...` or `catch (...)`) */
    if (do_vararg && t.kind == EDG_TOK_ELLIPSIS && i > 0 && toks[i - 1].kind == EDG_TOK_COMMA &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_RPAREN) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-pro-type-vararg",
                     "do not define a C-style variadic function; consider using a function parameter pack or currying instead",
                     {}, false});
    }

    /* 4. cppcoreguidelines-no-malloc */
    if (do_no_malloc && (t.is_id("malloc") || t.is_id("calloc") || t.is_id("realloc") || t.is_id("free")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW))) {
      out.push_back({buf.path, t.line, t.col, "cppcoreguidelines-no-malloc",
                     "do not manage memory manually; consider a container or a smart pointer",
                     {}, false});
    }

    /* 5. bugprone-assert-side-effect: `assert(expr)` containing `++`, `--`, or `=` */
    if (do_assert_se && t.is_id("assert") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_PLUS_PLUS || toks[k].kind == EDG_TOK_MINUS_MINUS ||
              toks[k].kind == EDG_TOK_ASSIGN || toks[k].kind == EDG_TOK_ASSIGN_OP) {
            out.push_back({buf.path, t.line, t.col, "bugprone-assert-side-effect",
                           "found assert() with side effect", {}, false});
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
        if (commas.size() == 2 && commas[1] + 2 == rp &&
            toks[commas[1] + 1].kind == EDG_TOK_NUMBER && toks[commas[1] + 1].text == "0") {
          out.push_back({buf.path, t.line, t.col, "bugprone-suspicious-memset-usage",
                         "memset of size zero; did you swap the second and third arguments?",
                         {}, false});
        }
      }
    }

    /* 7. bugprone-sizeof-expression: `sizeof(sizeof(...))` or `sizeof(this)` or `sizeof(123)` */
    if (do_sizeof && t.is_id("sizeof") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp > i + 2) {
        if (toks[i + 2].is_id("sizeof") ||
            (rp == i + 3 && (toks[i + 2].is_id("this") || toks[i + 2].kind == EDG_TOK_NUMBER))) {
          out.push_back({buf.path, t.line, t.col, "bugprone-sizeof-expression",
                         "suspicious usage of 'sizeof(...)'", {}, false});
        }
      }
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

    /* 11. modernize-use-emplace: `.push_back(T(...))` or `.push_back(std::make_pair(...))` */
    if (do_emplace && t.is_id("push_back") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp > i + 3) {
        size_t j = i + 2;
        bool has_std = false;
        if (j + 2 < rp && toks[j].is_id("std") && toks[j + 1].kind == EDG_TOK_COLON_COLON) {
          has_std = true;
          j += 2;
        }
        if (j + 1 < rp && toks[j].kind == EDG_TOK_IDENTIFIER &&
            toks[j + 1].kind == EDG_TOK_LPAREN &&
            (has_std || toks[j].text == "make_pair" ||
             (!toks[j].text.empty() && std::isupper((unsigned char)toks[j].text[0])))) {
          out.push_back({buf.path, t.line, t.col, "modernize-use-emplace",
                         "use emplace_back instead of push_back", {}, false});
        }
      }
    }

    /* 12. modernize-use-starts-ends-with: `.find(x) == 0` / `.rfind(x, 0) == 0` */
    if (do_starts && (t.is_id("find") || t.is_id("rfind")) && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n &&
          (toks[rp + 1].kind == EDG_TOK_EQ_EQ || toks[rp + 1].kind == EDG_TOK_EXCLAIM_EQ) &&
          toks[rp + 2].kind == EDG_TOK_NUMBER && toks[rp + 2].text == "0") {
        out.push_back({buf.path, t.line, t.col, "modernize-use-starts-ends-with",
                       "use starts_with instead of find() == 0", {}, false});
      }
    }

    /* 13. modernize-use-transparent-functors: `std::less<T>` / `std::greater<T>` / `std::equal_to<T>` */
    if (do_transp && (t.is_id("less") || t.is_id("greater") || t.is_id("less_equal") ||
                      t.is_id("greater_equal") || t.is_id("equal_to") || t.is_id("not_equal_to")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LT && toks[i + 2].kind != EDG_TOK_GT) {
      out.push_back({buf.path, t.line, t.col, "modernize-use-transparent-functors",
                     "prefer transparent functors 'std::" + t.text + "<>'", {}, false});
    }

    /* 14. modernize-use-auto: `Foo *p = new Foo(...)` or `int x = static_cast<int>(...)` */
    if (do_use_auto && t.kind == EDG_TOK_IDENTIFIER && i + 4 < n) {
      if (toks[i + 1].kind == EDG_TOK_STAR && toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
          toks[i + 3].kind == EDG_TOK_ASSIGN && toks[i + 4].is_id("new") &&
          i + 5 < n && toks[i + 5].text == t.text) {
        out.push_back({buf.path, t.line, t.col, "modernize-use-auto",
                       "use auto when initializing with new to avoid duplicating the type name",
                       {}, false});
      } else if (toks[i + 1].kind == EDG_TOK_IDENTIFIER && toks[i + 2].kind == EDG_TOK_ASSIGN &&
                 (toks[i + 3].is_id("static_cast") || toks[i + 3].is_id("reinterpret_cast") ||
                  toks[i + 3].is_id("dynamic_cast") || toks[i + 3].is_id("const_cast")) &&
                 i + 5 < n && toks[i + 4].kind == EDG_TOK_LT && toks[i + 5].text == t.text) {
        out.push_back({buf.path, t.line, t.col, "modernize-use-auto",
                       "use auto when initializing with a cast to avoid duplicating the type name",
                       {}, false});
      }
    }

    /* 15. modernize-concat-nested-namespaces: `namespace a { namespace b {` */
    if (do_concat_ns && t.is_id("namespace") && i + 5 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER && toks[i + 2].kind == EDG_TOK_LBRACE &&
        toks[i + 3].is_id("namespace") && toks[i + 4].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 5].kind == EDG_TOK_LBRACE) {
      out.push_back({buf.path, t.line, t.col, "modernize-concat-nested-namespaces",
                     "nested namespaces can be concatenated into 'namespace " +
                         toks[i + 1].text + "::" + toks[i + 4].text + "'",
                     {}, false});
    }

    /* 16 & 17. modernize-make-unique / modernize-make-shared */
    if ((do_mk_uniq && t.is_id("unique_ptr")) || (do_mk_shr && t.is_id("shared_ptr"))) {
      size_t j = i + 1;
      if (j < n && toks[j].kind == EDG_TOK_LT) {
        int ad = 1;
        ++j;
        while (j < n && ad > 0) {
          if (toks[j].kind == EDG_TOK_LT) ++ad;
          else if (toks[j].kind == EDG_TOK_GT) --ad;
          ++j;
        }
        /* Match `unique_ptr<T>(new T...)` or `unique_ptr<T> p(new T...)` */
        if (j < n && toks[j].kind == EDG_TOK_IDENTIFIER) ++j;
        if (j + 1 < n && toks[j].kind == EDG_TOK_LPAREN && toks[j + 1].is_id("new")) {
          bool is_u = t.is_id("unique_ptr");
          out.push_back({buf.path, t.line, t.col,
                         is_u ? "modernize-make-unique" : "modernize-make-shared",
                         is_u ? "use std::make_unique instead" : "use std::make_shared instead",
                         {}, false});
        }
      }
    }

    /* 18. readability-container-size-empty: `.size() == 0` / `.size() != 0` / `.size() > 0` */
    if (do_size_empty && t.is_id("size") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 4 < n && toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        (toks[i + 3].kind == EDG_TOK_EQ_EQ || toks[i + 3].kind == EDG_TOK_EXCLAIM_EQ ||
         toks[i + 3].kind == EDG_TOK_GT) &&
        toks[i + 4].kind == EDG_TOK_NUMBER && toks[i + 4].text == "0") {
      bool is_eq = (toks[i + 3].kind == EDG_TOK_EQ_EQ);
      Diagnostic d{buf.path, t.line, t.col, "readability-container-size-empty",
                   "the 'empty' method should be used to check for emptiness instead of 'size'",
                   {}, false};
      if (is_eq) {
        size_t span_end = toks[i + 4].offset + toks[i + 4].len;
        if (span_end > t.offset) {
          d.fixes.push_back({t.offset, span_end - t.offset, "empty()"});
        }
      }
      out.push_back(std::move(d));
    }

    /* 19. readability-redundant-smartptr-get: `.get()->` */
    if (do_smartptr_get && t.is_id("get") && i > 0 && toks[i - 1].kind == EDG_TOK_DOT &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        toks[i + 3].kind == EDG_TOK_ARROW) {
      size_t start_off = toks[i - 1].offset;
      size_t end_off = toks[i + 2].offset + toks[i + 2].len;
      Diagnostic d{buf.path, t.line, t.col, "readability-redundant-smartptr-get",
                   "redundant get() call on smart pointer", {}, false};
      if (end_off > start_off) {
        d.fixes.push_back({start_off, end_off - start_off, ""});
      }
      out.push_back(std::move(d));
    }

    /* 20. readability-redundant-string-cstr: `std::string(x.c_str())` */
    if (do_cstr && t.is_id("c_str") && i >= 3 && toks[i - 1].kind == EDG_TOK_DOT &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        toks[i - 3].kind == EDG_TOK_LPAREN && i >= 4 && toks[i - 4].is_id("string")) {
      out.push_back({buf.path, t.line, t.col, "readability-redundant-string-cstr",
                     "redundant call to 'c_str'", {}, false});
    }

    /* 21. readability-string-compare: `.compare(...) == 0` / `!= 0` */
    if (do_str_cmp && t.is_id("compare") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n &&
          (toks[rp + 1].kind == EDG_TOK_EQ_EQ || toks[rp + 1].kind == EDG_TOK_EXCLAIM_EQ) &&
          toks[rp + 2].kind == EDG_TOK_NUMBER && toks[rp + 2].text == "0") {
        out.push_back({buf.path, t.line, t.col, "readability-string-compare",
                       "do not use 'compare' to test equality of strings; use the string equality operator instead",
                       {}, false});
      }
    }

    /* 22. readability-delete-null-pointer: `if (p) delete p;` / `if (p != nullptr) delete p;` */
    if (do_del_null && t.is_id("if") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 2 < n) {
        std::string cond_var;
        if (rp == i + 3 && toks[i + 2].kind == EDG_TOK_IDENTIFIER) {
          cond_var = toks[i + 2].text;
        } else if (rp == i + 5 && toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
                   toks[i + 3].kind == EDG_TOK_EXCLAIM_EQ &&
                   (toks[i + 4].is_id("nullptr") || toks[i + 4].is_id("NULL"))) {
          cond_var = toks[i + 2].text;
        }
        if (!cond_var.empty()) {
          size_t body = rp + 1;
          if (toks[body].kind == EDG_TOK_LBRACE && body + 1 < n) ++body;
          if (body + 1 < n && toks[body].is_id("delete") &&
              toks[body + 1].text == cond_var) {
            out.push_back({buf.path, t.line, t.col, "readability-delete-null-pointer",
                           "'if' statement is unnecessary; deleting null pointer has no effect",
                           {}, false});
          }
        }
      }
    }

    /* 23. readability-avoid-const-params-in-decls: `void f(const int x);` */
    if (do_const_param_decl && t.kind == EDG_TOK_LPAREN && i > 0 &&
        toks[i - 1].kind == EDG_TOK_IDENTIFIER && brace_depth == 0) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_SEMI) {
        for (size_t k = i + 1; k + 2 < rp; ++k) {
          if (toks[k].is_id("const") && is_scalar_type_kw(toks[k + 1]) &&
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
        brace_depth > 0) {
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
                       "function defined inside a class is implicitly inline; 'inline' specifier is redundant",
                       {}, false});
      }
    }

    /* 26. readability-magic-numbers: non-trivial numeric literal in code (outside const/constexpr/enum) */
    if (do_magic && t.kind == EDG_TOK_NUMBER && brace_depth > 0) {
      const std::string &s = t.text;
      const bool trivial = is_ignored_number(s);
      if (!trivial) {
        /* Skip if preceded by `const`/`constexpr`/`case`/`[` on same statement */
        bool in_const_init = false;
        for (size_t back = i; back > 0 && back + 6 > i; --back) {
          const Tok &bt = toks[back - 1];
          if (bt.kind == EDG_TOK_SEMI || bt.kind == EDG_TOK_LBRACE || bt.kind == EDG_TOK_RBRACE) break;
          if (bt.is_id("const") || bt.is_id("constexpr") || bt.is_id("case") ||
              bt.kind == EDG_TOK_LBRACKET) {
            in_const_init = true;
            break;
          }
        }
        if (!in_const_init) {
          out.push_back({buf.path, t.line, t.col, "readability-magic-numbers",
                         s + " is a magic number; consider replacing it with a named constant",
                         {}, false});
        }
      }
    }

    /* 27. performance-inefficient-string-concatenation: `s = s + ...` inside a loop */
    if (do_str_concat && loop_depth > 0 && t.kind == EDG_TOK_IDENTIFIER && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_ASSIGN && toks[i + 2].text == t.text &&
        toks[i + 3].kind == EDG_TOK_PLUS &&
        (toks[i + 4].kind == EDG_TOK_STRING || toks[i + 4].kind == EDG_TOK_IDENTIFIER)) {
      out.push_back({buf.path, t.line, t.col, "performance-inefficient-string-concatenation",
                     "string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'append()' instead",
                     {}, false});
    }

    /* 28. performance-inefficient-vector-operation: `.push_back(...)` inside a loop */
    if (do_vec_op && loop_depth > 0 && t.is_id("push_back") && i > 0 &&
        (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW)) {
      out.push_back({buf.path, t.line, t.col, "performance-inefficient-vector-operation",
                     "'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop",
                     {}, false});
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
  /* 1. bugprone-suspicious-include: `#include "foo.cpp"` / `.c` / `.cc` */
  if (filter.is_enabled("bugprone-suspicious-include")) {
    for (const auto &inc : includes) {
      const std::string &h = inc.header;
      auto ends = [&](const char *s) {
        size_t sl = std::strlen(s);
        return h.size() > sl + 1 && h.compare(h.size() - sl - 1, sl, s) == 0;
      };
      if (ends(".c") || ends(".cc") || ends(".cpp") || ends(".cxx") || ends(".c++")) {
        out.push_back({buf.path, inc.line, inc.col, "bugprone-suspicious-include",
                       "suspicious #include of file with source extension " + h, {}, false});
      }
    }
  }

  /* 2. bugprone-multiple-statement-macro: `#define M(...) a; b;` not wrapped in `do { ... } while (0)` */
  if (filter.is_enabled("bugprone-multiple-statement-macro")) {
    for (const auto &m : macros) {
      if (m.body.empty()) continue;
      if (m.body[0].is_id("do") || m.body[0].kind == EDG_TOK_LBRACE) continue;
      int bd = 0;
      int top_semis = 0;
      for (const auto &bt : m.body) {
        if (bt.kind == EDG_TOK_LBRACE || bt.kind == EDG_TOK_LPAREN) ++bd;
        else if ((bt.kind == EDG_TOK_RBRACE || bt.kind == EDG_TOK_RPAREN) && bd > 0) --bd;
        else if (bd == 0 && bt.kind == EDG_TOK_SEMI) ++top_semis;
      }
      if (top_semis >= 2 || (top_semis == 1 && m.body.back().kind != EDG_TOK_SEMI)) {
        out.push_back({buf.path, m.line, 1, "bugprone-multiple-statement-macro",
                       "multiple statement macro '" + m.name + "' used without do { ... } while (0) wrapper",
                       {}, false});
      }
    }
  }

  const bool do_bad_sig = filter.is_enabled("bugprone-bad-signal-to-kill-thread");
  const bool do_cast_void = is_cpp && filter.is_enabled("bugprone-casting-through-void");
  const bool do_chained = filter.is_enabled("bugprone-chained-comparison");
  const bool do_dyn_stat = is_header_path(buf.path) && filter.is_enabled("bugprone-dynamic-static-initializers");
  const bool do_inacc_erase = is_cpp && filter.is_enabled("bugprone-inaccurate-erase");
  const bool do_inc_round = filter.is_enabled("bugprone-incorrect-roundings");
  const bool do_lambda_fn = is_cpp && filter.is_enabled("bugprone-lambda-function-name");
  const bool do_not_null = filter.is_enabled("bugprone-not-null-terminated-result");
  const bool do_posix_ret = filter.is_enabled("bugprone-posix-return");
  const bool do_reserved = filter.is_enabled("bugprone-reserved-identifier");
  const bool do_stand_empty = is_cpp && filter.is_enabled("bugprone-standalone-empty");
  const bool do_susp_strcmp = filter.is_enabled("bugprone-suspicious-string-compare");
  const bool do_term_cont = filter.is_enabled("bugprone-terminating-continue");
  const bool do_throw_miss = is_cpp && filter.is_enabled("bugprone-throw-keyword-missing");
  const bool do_avoid_bind = is_cpp && filter.is_enabled("modernize-avoid-bind");
  const bool do_auto_ptr = is_cpp && filter.is_enabled("modernize-replace-auto-ptr");
  const bool do_disallow = is_cpp && filter.is_enabled("modernize-replace-disallow-copy-and-assign-macro");
  const bool do_rand_shuf = is_cpp && filter.is_enabled("modernize-replace-random-shuffle");
  const bool do_type_traits = is_cpp && filter.is_enabled("modernize-type-traits");
  const bool do_data_ptr = is_cpp && filter.is_enabled("readability-container-data-pointer");
  const bool do_op_repr = is_cpp && filter.is_enabled("readability-operators-representation");
  const bool do_red_str_init = is_cpp && filter.is_enabled("readability-redundant-string-init");
  const bool do_std_minmax = is_cpp && filter.is_enabled("readability-use-std-min-max");
  const bool do_fast_find = is_cpp && filter.is_enabled("performance-faster-string-find");
  const bool do_avoid_endl = is_cpp && filter.is_enabled("performance-avoid-endl");
  const bool do_stat_assert = is_cpp && filter.is_enabled("misc-static-assert");

  const size_t n = toks.size();
  int brace_depth = 0;
  int lambda_depth = 0;
  std::vector<bool> is_lambda_brace;
  bool next_brace_is_lambda = false;
  std::unordered_set<std::string> reported_reserved;

  auto is_rel_op = [](int k) {
    return k == EDG_TOK_LT || k == EDG_TOK_GT || k == EDG_TOK_LE || k == EDG_TOK_GE;
  };

  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    /* Detect lambda `[...] (...) {` */
    if (t.kind == EDG_TOK_LBRACKET &&
        (i == 0 || toks[i - 1].kind == EDG_TOK_ASSIGN || toks[i - 1].kind == EDG_TOK_LPAREN ||
         toks[i - 1].kind == EDG_TOK_COMMA || toks[i - 1].is_id("return"))) {
      size_t rb = find_matching(toks, i);
      if (rb != std::string::npos && rb + 1 < n) {
        size_t after = rb + 1;
        if (toks[after].kind == EDG_TOK_LPAREN) {
          size_t rp = find_matching(toks, after);
          if (rp != std::string::npos) after = rp + 1;
        }
        while (after < n && (toks[after].is_id("mutable") || toks[after].is_id("noexcept") ||
                             toks[after].is_id("constexpr"))) {
          ++after;
        }
        if (after < n && toks[after].kind == EDG_TOK_LBRACE) {
          next_brace_is_lambda = true;
        }
      }
    }
    if (t.kind == EDG_TOK_LBRACE) {
      ++brace_depth;
      is_lambda_brace.push_back(next_brace_is_lambda);
      if (next_brace_is_lambda) ++lambda_depth;
      next_brace_is_lambda = false;
    } else if (t.kind == EDG_TOK_RBRACE) {
      if (brace_depth > 0) --brace_depth;
      if (!is_lambda_brace.empty()) {
        if (is_lambda_brace.back() && lambda_depth > 0) --lambda_depth;
        is_lambda_brace.pop_back();
      }
    }

    /* 3. bugprone-bad-signal-to-kill-thread: `pthread_kill(t, SIGKILL)` */
    if (do_bad_sig && t.is_id("pthread_kill") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].is_id("SIGKILL") || toks[k].is_id("SIGSTOP")) {
            out.push_back({buf.path, t.line, t.col, "bugprone-bad-signal-to-kill-thread",
                           "thread should not be terminated by raising the 'SIGKILL' signal",
                           {}, false});
            break;
          }
        }
      }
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
        (toks[i + 3].kind == EDG_TOK_IDENTIFIER || toks[i + 3].kind == EDG_TOK_NUMBER)) {
      out.push_back({buf.path, toks[i + 2].line, toks[i + 2].col, "bugprone-chained-comparison",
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

    /* 9. bugprone-lambda-function-name: `__func__` inside lambda */
    if (do_lambda_fn && lambda_depth > 0 &&
        (t.is_id("__func__") || t.is_id("__FUNCTION__") || t.is_id("__PRETTY_FUNCTION__"))) {
      out.push_back({buf.path, t.line, t.col, "bugprone-lambda-function-name",
                     "inside a lambda, '" + t.text + "' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly",
                     {}, false});
    }

    /* 10. bugprone-not-null-terminated-result: `memcpy(dst, src, strlen(src))` */
    if (do_not_null && (t.is_id("memcpy") || t.is_id("strncpy")) && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        for (size_t k = i + 2; k + 2 < rp; ++k) {
          if (toks[k].is_id("strlen") && toks[k + 1].kind == EDG_TOK_LPAREN) {
            size_t srp = find_matching(toks, k + 1);
            if (srp != std::string::npos && srp + 1 == rp) {
              out.push_back({buf.path, t.line, t.col, "bugprone-not-null-terminated-result",
                             "the result from calling '" + t.text + "' is not null-terminated",
                             {}, false});
            }
            break;
          }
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

    /* 12. bugprone-reserved-identifier: declaration of `_Upper` or `__name` (excluding builtins) */
    if (do_reserved && t.kind == EDG_TOK_IDENTIFIER && t.text.size() >= 2 && t.text[0] == '_' &&
        (t.text[1] == '_' || (t.text[1] >= 'A' && t.text[1] <= 'Z')) &&
        t.text.rfind("__builtin_", 0) != 0 && t.text != "__func__" &&
        t.text != "__FUNCTION__" && t.text != "__PRETTY_FUNCTION__" &&
        t.text != "__attribute__" && t.text != "__asm__" && t.text != "__restrict" &&
        t.text != "__restrict__" && t.text != "__global__" && t.text != "__device__" &&
        t.text != "__host__" && t.text != "__shared__" &&
        i > 0 && (toks[i - 1].is_id("int") || toks[i - 1].is_id("void") ||
                  toks[i - 1].is_id("class") || toks[i - 1].is_id("struct") ||
                  toks[i - 1].is_id("double") || toks[i - 1].is_id("char")) &&
        reported_reserved.insert(t.text).second) {
      out.push_back({buf.path, t.line, t.col, "bugprone-reserved-identifier",
                     "declaration uses identifier '" + t.text + "', which is a reserved identifier",
                     {}, false});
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

    /* 14. bugprone-suspicious-string-compare: `if (strcmp(a, b))` without `== 0` / `!= 0` */
    if (do_susp_strcmp && (t.is_id("strcmp") || t.is_id("strncmp") || t.is_id("strcasecmp")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_LPAREN && toks[i - 2].is_id("if") &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_RPAREN) {
        out.push_back({buf.path, t.line, t.col, "bugprone-suspicious-string-compare",
                       "function '" + t.text + "' is called without explicitly comparing result",
                       {}, false});
      }
    }

    /* 15. bugprone-terminating-continue: `do { ... continue; ... } while (0)` */
    if (do_term_cont && t.is_id("do") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LBRACE) {
      size_t rb = find_matching(toks, i + 1);
      if (rb != std::string::npos && rb + 4 < n && toks[rb + 1].is_id("while") &&
          toks[rb + 2].kind == EDG_TOK_LPAREN &&
          (toks[rb + 3].text == "0" || toks[rb + 3].is_id("false")) &&
          toks[rb + 4].kind == EDG_TOK_RPAREN) {
        for (size_t k = i + 2; k < rb; ++k) {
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
        toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, t.line, t.col, "modernize-avoid-bind",
                     "prefer a lambda to std::bind", {}, false});
    }

    /* 18. modernize-replace-auto-ptr: `std::auto_ptr` -> `std::unique_ptr` */
    if (do_auto_ptr && t.is_id("auto_ptr")) {
      out.push_back({buf.path, t.line, t.col, "modernize-replace-auto-ptr",
                     "auto_ptr is deprecated, use unique_ptr instead",
                     {{t.offset, t.len, "unique_ptr"}}, false});
    }

    /* 19. modernize-replace-disallow-copy-and-assign-macro */
    if (do_disallow && t.is_id("DISALLOW_COPY_AND_ASSIGN")) {
      out.push_back({buf.path, t.line, t.col, "modernize-replace-disallow-copy-and-assign-macro",
                     "prefer deleting copy constructor and assignment operator over using macro 'DISALLOW_COPY_AND_ASSIGN'",
                     {}, false});
    }

    /* 20. modernize-replace-random-shuffle: `std::random_shuffle(...)` */
    if (do_rand_shuf && t.is_id("random_shuffle") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, t.line, t.col, "modernize-replace-random-shuffle",
                     "'std::random_shuffle' has been removed in C++17; use 'std::shuffle' instead",
                     {}, false});
    }

    /* 21. modernize-type-traits: `std::is_...<...>::value` -> `_v` */
    if (do_type_traits && t.kind == EDG_TOK_IDENTIFIER &&
        (t.text.rfind("is_", 0) == 0 || t.text.rfind("has_", 0) == 0) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LT) {
      size_t j = i + 2;
      int ad = 1;
      while (j < n && ad > 0) {
        if (toks[j].kind == EDG_TOK_LT) ++ad;
        else if (toks[j].kind == EDG_TOK_GT) --ad;
        ++j;
      }
      if (j + 1 < n && toks[j].kind == EDG_TOK_COLON_COLON && toks[j + 1].is_id("value")) {
        out.push_back({buf.path, t.line, t.col, "modernize-type-traits",
                       "use c++17 style variable templates ('" + t.text + "_v')", {}, false});
      }
    }

    /* 22. readability-container-data-pointer: `&v[0]` -> `v.data()` */
    if (do_data_ptr && t.kind == EDG_TOK_AMP && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER && toks[i + 2].kind == EDG_TOK_LBRACKET &&
        toks[i + 3].kind == EDG_TOK_NUMBER && toks[i + 3].text == "0" &&
        toks[i + 4].kind == EDG_TOK_RBRACKET &&
        (i == 0 || toks[i - 1].kind == EDG_TOK_LPAREN || toks[i - 1].kind == EDG_TOK_COMMA ||
         toks[i - 1].kind == EDG_TOK_ASSIGN || toks[i - 1].is_id("return"))) {
      size_t end_off = toks[i + 4].offset + toks[i + 4].len;
      Diagnostic d{buf.path, t.line, t.col, "readability-container-data-pointer",
                   "'data' should be used for accessing the data pointer instead of taking the address of the 0-th element",
                   {}, false};
      if (end_off > t.offset) {
        d.fixes.push_back({t.offset, end_off - t.offset, toks[i + 1].text + ".data()"});
      }
      out.push_back(std::move(d));
    }

    /* 23. readability-operators-representation: `and`, `or`, `not`, `bitand`, `bitor`, `xor` */
    if (do_op_repr && (t.is_id("and") || t.is_id("or") || t.is_id("not") ||
                       t.is_id("bitand") || t.is_id("bitor") || t.is_id("xor") ||
                       t.is_id("compl") || t.is_id("not_eq"))) {
      out.push_back({buf.path, t.line, t.col, "readability-operators-representation",
                     "alternative operator token '" + t.text + "' used; prefer symbolic operator",
                     {}, false});
    }

    /* 24. readability-redundant-string-init: `std::string s = "";` or `std::string s("");` */
    if (do_red_str_init && t.is_id("string") && i + 3 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER) {
      if (toks[i + 2].kind == EDG_TOK_ASSIGN && toks[i + 3].kind == EDG_TOK_STRING &&
          toks[i + 3].text == "\"\"") {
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

    /* 25. readability-use-std-min-max: `if (a < b) a = b;` or `if (a > b) a = b;` */
    if (do_std_minmax && t.is_id("if") && i + 8 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
        (toks[i + 3].kind == EDG_TOK_LT || toks[i + 3].kind == EDG_TOK_GT) &&
        toks[i + 4].kind == EDG_TOK_IDENTIFIER && toks[i + 5].kind == EDG_TOK_RPAREN) {
      size_t body = i + 6;
      if (toks[body].kind == EDG_TOK_LBRACE && body + 1 < n) ++body;
      if (body + 3 < n && toks[body].text == toks[i + 2].text &&
          toks[body + 1].kind == EDG_TOK_ASSIGN && toks[body + 2].text == toks[i + 4].text &&
          toks[body + 3].kind == EDG_TOK_SEMI) {
        out.push_back({buf.path, t.line, t.col, "readability-use-std-min-max",
                       toks[i + 3].kind == EDG_TOK_LT ? "use 'std::max' instead of 'if'"
                                                      : "use 'std::min' instead of 'if'",
                       {}, false});
      }
    }

    /* 26. performance-faster-string-find: `.find("x")` -> `.find('x')` */
    if (do_fast_find &&
        (t.is_id("find") || t.is_id("rfind") || t.is_id("find_first_of") ||
         t.is_id("find_last_of") || t.is_id("find_first_not_of") || t.is_id("find_last_not_of") ||
         t.is_id("starts_with") || t.is_id("ends_with") || t.is_id("contains")) &&
        i > 0 && (toks[i - 1].kind == EDG_TOK_DOT || toks[i - 1].kind == EDG_TOK_ARROW) &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_STRING && toks[i + 2].text.size() == 3 &&
        toks[i + 2].text[0] == '"' && toks[i + 2].text[2] == '"' &&
        toks[i + 2].text[1] != '\\' && toks[i + 2].text[1] != '\'') {
      std::string repl = "'";
      repl += toks[i + 2].text[1];
      repl += "'";
      out.push_back({buf.path, toks[i + 2].line, toks[i + 2].col,
                     "performance-faster-string-find",
                     "'" + t.text + "' called with a string literal consisting of a single character; consider using the more effective overload accepting a character",
                     {{toks[i + 2].offset, toks[i + 2].len, repl}}, false});
    }

    /* 27. performance-avoid-endl: `<< std::endl` -> `<< '\n'` */
    if (do_avoid_endl && t.is_id("endl") && i >= 3 &&
        toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        toks[i - 3].kind == EDG_TOK_LT_LT) {
      size_t start_off = toks[i - 2].offset;
      size_t end_off = t.offset + t.len;
      out.push_back({buf.path, toks[i - 2].line, toks[i - 2].col, "performance-avoid-endl",
                     "do not use std::endl with iostreams; use '\\n' instead",
                     {{start_off, end_off - start_off, "'\\n'"}}, false});
    }

    /* 28. misc-static-assert: `assert(0)` / `assert(false)` */
    if (do_stat_assert && t.is_id("assert") && i + 3 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN &&
        (toks[i + 2].text == "0" || toks[i + 2].is_id("false")) &&
        toks[i + 3].kind == EDG_TOK_RPAREN) {
      out.push_back({buf.path, t.line, t.col, "misc-static-assert",
                     "found assert() that could be replaced by static_assert()", {}, false});
    }
  }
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
  bool do_loop_conv = is_cpp && filter.is_enabled("modernize-loop-convert");
  bool do_macro_enum = is_cpp && filter.is_enabled("modernize-macro-to-enum");
  bool do_minmax_il = is_cpp && filter.is_enabled("modernize-min-max-use-initializer-list");
  bool do_raw_str = is_cpp && filter.is_enabled("modernize-raw-string-literal");
  bool do_shrink = is_cpp && filter.is_enabled("modernize-shrink-to-fit");
  bool do_unary_sa = is_cpp && filter.is_enabled("modernize-unary-static-assert");
  bool do_use_noexc = is_cpp && filter.is_enabled("modernize-use-noexcept");
  bool do_scoped_lk = is_cpp && filter.is_enabled("modernize-use-scoped-lock");
  bool do_std_nums = is_cpp && filter.is_enabled("modernize-use-std-numbers");
  bool do_std_print = is_cpp && filter.is_enabled("modernize-use-std-print");
  bool do_uncaught = is_cpp && filter.is_enabled("modernize-use-uncaught-exceptions");
  bool do_make_pair = is_cpp && filter.is_enabled("google-build-explicit-make-pair");
  bool do_build_ns = is_cpp && filter.is_enabled("google-build-namespaces");
  bool do_rt_int = is_cpp && filter.is_enabled("google-runtime-int");
  bool do_todo = filter.is_enabled("google-readability-todo");
  bool do_uptr_rr = is_cpp && filter.is_enabled("misc-uniqueptr-reset-release");
  bool do_new_del = is_cpp && filter.is_enabled("misc-new-delete-overloads");
  bool do_anon_ns = is_cpp && filter.is_enabled("misc-use-anonymous-namespace");
  bool do_fn_size = filter.is_enabled("readability-function-size");
  bool do_red_cast = is_cpp && filter.is_enabled("readability-redundant-casting");
  bool do_red_pp = filter.is_enabled("readability-redundant-preprocessor");
  bool do_qual_auto = is_cpp && filter.is_enabled("readability-qualified-auto");
  bool do_fn_deref = filter.is_enabled("readability-redundant-function-ptr-dereference");
  bool do_contains = is_cpp && filter.is_enabled("readability-container-contains");
  bool do_imp_bool = is_cpp && filter.is_enabled("readability-implicit-bool-conversion");
  bool do_red_br = filter.is_enabled("bugprone-redundant-branch-condition");
  bool do_sig_hdl = filter.is_enabled("bugprone-signal-handler");
  bool do_memcmp = filter.is_enabled("bugprone-suspicious-memory-comparison");
  bool do_sw_def = filter.is_enabled("bugprone-switch-missing-default-case");
  bool do_self_asgn = is_cpp && filter.is_enabled("bugprone-unhandled-self-assignment");
  bool do_do_while = filter.is_enabled("cppcoreguidelines-avoid-do-while");
  bool do_no_asm = filter.is_enabled("hicpp-no-assembler");
  bool do_msc50 = is_cpp && filter.is_enabled("cert-msc50-cpp");
  bool do_msc51 = is_cpp && filter.is_enabled("cert-msc51-cpp");
  bool do_env33 = filter.is_enabled("cert-env33-c");
  bool do_err34 = filter.is_enabled("cert-err34-c");
  bool do_flp30 = filter.is_enabled("cert-flp30-c");

  const size_t n = toks.size();
  bool is_header = is_header_path(buf.path);

  /* Collect associative container variable names for performance-inefficient-algorithm */
  std::unordered_set<std::string> assoc_vars;
  if (do_ineff_algo) {
    for (size_t i = 0; i + 3 < n; ++i) {
      if (toks[i].is_id("set") || toks[i].is_id("multiset") || toks[i].is_id("map") ||
          toks[i].is_id("multimap") || toks[i].is_id("unordered_set") ||
          toks[i].is_id("unordered_map")) {
        size_t j = i + 1;
        if (j < n && toks[j].kind == EDG_TOK_LT) {
          int depth = 0;
          while (j < n) {
            if (toks[j].kind == EDG_TOK_LT) ++depth;
            else if (toks[j].kind == EDG_TOK_GT) {
              if (--depth <= 0) { ++j; break; }
            }
            ++j;
          }
          while (j < n && (toks[j].kind == EDG_TOK_AMP || toks[j].kind == EDG_TOK_STAR ||
                           toks[j].is_id("const"))) {
            ++j;
          }
          if (j < n && toks[j].kind == EDG_TOK_IDENTIFIER) {
            assoc_vars.insert(toks[j].text);
          }
        }
      }
    }
  }

  /* modernize-macro-to-enum: 2+ consecutive `#define NAME <int>` macros */
  if (do_macro_enum && defines.size() >= 2) {
    size_t run = 0;
    uint32_t prev_line = 0;
    size_t run_start = 0;
    for (size_t i = 0; i < defines.size(); ++i) {
      if (defines[i].is_int_const) {
        if (run > 0 && defines[i].line <= prev_line + 1) {
          ++run;
        } else {
          if (run >= 2) {
            out.push_back({buf.path, defines[run_start].line, defines[run_start].col,
                           "modernize-macro-to-enum",
                           "replace macro with enum", {}, false});
          }
          run = 1;
          run_start = i;
        }
        prev_line = defines[i].line;
      } else {
        if (run >= 2) {
          out.push_back({buf.path, defines[run_start].line, defines[run_start].col,
                         "modernize-macro-to-enum",
                         "replace macro with enum", {}, false});
        }
        run = 0;
      }
    }
    if (run >= 2) {
      out.push_back({buf.path, defines[run_start].line, defines[run_start].col,
                     "modernize-macro-to-enum",
                     "replace macro with enum", {}, false});
    }
  }

  /* Line-based checks: google-readability-todo and readability-redundant-preprocessor */
  if (do_todo || do_red_pp) {
    std::vector<std::string> ifdef_stack;
    const std::string &src = buf.text;
    size_t pos = 0;
    uint32_t lineno = 1;
    while (pos <= src.size()) {
      size_t nl = src.find('\n', pos);
      size_t end = (nl == std::string::npos) ? src.size() : nl;
      std::string line = src.substr(pos, end - pos);

      if (do_todo) {
        size_t sl = line.find("//");
        if (sl != std::string::npos) {
          size_t td = line.find("TODO", sl + 2);
          if (td != std::string::npos) {
            size_t after = td + 4;
            if (after >= line.size() || line[after] != '(') {
              out.push_back({buf.path, lineno, static_cast<uint32_t>(td + 1),
                             "google-readability-todo",
                             "missing username/bug in TODO", {}, false});
            }
          }
        }
      }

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
                  out.push_back({buf.path, lineno, 1, "readability-redundant-preprocessor",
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

  /* misc-new-delete-overloads tracking */
  bool saw_op_new = false, saw_op_delete = false;
  uint32_t op_new_line = 0, op_new_col = 0, op_del_line = 0, op_del_col = 0;

  /* Brace depth for top-level checks */
  int brace_depth = 0;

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
        (t.is_id("find") || t.is_id("count") || t.is_id("lower_bound") || t.is_id("upper_bound")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 4 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
        (toks[i + 3].kind == EDG_TOK_DOT || toks[i + 3].kind == EDG_TOK_ARROW) &&
        toks[i + 4].is_id("begin") &&
        assoc_vars.count(toks[i + 2].text)) {
      out.push_back({buf.path, t.line, t.col, "performance-inefficient-algorithm",
                     "this STL algorithm call should be replaced with a container method",
                     {}, false});
    }

    /* 2. performance-type-promotion-in-math-fn: sin(1.0f), sqrt(x_f) */
    if (do_math_promo &&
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

    /* 4. modernize-loop-convert: for (size_t i = 0; i < v.size(); ++i) */
    if (do_loop_conv && t.is_id("for") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        bool has_size_or_end = false;
        bool has_semi = false;
        for (size_t k = i + 2; k < rp; ++k) {
          if (toks[k].kind == EDG_TOK_SEMI) has_semi = true;
          if (k > i + 2 && (toks[k - 1].kind == EDG_TOK_DOT || toks[k - 1].kind == EDG_TOK_ARROW) &&
              (toks[k].is_id("size") || toks[k].is_id("end"))) {
            has_size_or_end = true;
          }
        }
        if (has_semi && has_size_or_end) {
          out.push_back({buf.path, t.line, t.col, "modernize-loop-convert",
                         "use range-based for loop instead", {}, false});
        }
      }
    }

    /* 5. modernize-min-max-use-initializer-list: std::min(a, std::min(b, c)) */
    if (do_minmax_il && (t.is_id("min") || t.is_id("max")) &&
        i >= 2 && toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std") &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos) {
        for (size_t k = i + 2; k + 2 < rp; ++k) {
          if (toks[k].is_id("std") && toks[k + 1].kind == EDG_TOK_COLON_COLON &&
              toks[k + 2].text == t.text) {
            out.push_back({buf.path, t.line, t.col, "modernize-min-max-use-initializer-list",
                           "do not use nested 'std::" + t.text + "' calls, use an initializer list instead",
                           {}, false});
            break;
          }
        }
      }
    }

    /* 6. modernize-raw-string-literal: string with >= 2 escaped backslashes or quotes */
    if (do_raw_str && t.kind == EDG_TOK_STRING && t.text.size() >= 6 &&
        t.text[0] == '"' && t.text.back() == '"') {
      int esc_count = 0;
      bool has_ctrl = false;
      for (size_t k = 1; k + 1 < t.text.size(); ++k) {
        if (t.text[k] == '\\' && k + 2 < t.text.size()) {
          char nxt = t.text[k + 1];
          if (nxt == '\\' || nxt == '"') ++esc_count;
          else if (nxt == 'n' || nxt == 'r' || nxt == 't' || nxt == '0' || nxt == 'x') has_ctrl = true;
          ++k;
        }
      }
      if (esc_count >= 2 && !has_ctrl) {
        out.push_back({buf.path, t.line, t.col, "modernize-raw-string-literal",
                       "escaped string literal can be written as a raw string literal", {}, false});
      }
    }

    /* 7. modernize-shrink-to-fit: vector<T>(v).swap(v) */
    if (do_shrink && t.is_id("swap") && i >= 4 &&
        toks[i - 1].kind == EDG_TOK_DOT && toks[i - 2].kind == EDG_TOK_RPAREN &&
        toks[i - 3].kind == EDG_TOK_IDENTIFIER &&
        i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        toks[i + 2].text == toks[i - 3].text && toks[i + 3].kind == EDG_TOK_RPAREN) {
      out.push_back({buf.path, t.line, t.col, "modernize-shrink-to-fit",
                     "the shrink_to_fit method should be used to reduce the capacity of a shrinkable container",
                     {}, false});
    }

    /* 8. modernize-unary-static-assert: static_assert(cond, "") */
    if (do_unary_sa && t.is_id("static_assert") && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN) {
      size_t rp = find_matching(toks, i + 1);
      if (rp != std::string::npos && rp >= i + 4 &&
          toks[rp - 1].kind == EDG_TOK_STRING && toks[rp - 1].text == "\"\"" &&
          toks[rp - 2].kind == EDG_TOK_COMMA) {
        size_t del_start = toks[rp - 2].offset;
        size_t del_end = toks[rp - 1].offset + toks[rp - 1].len;
        out.push_back({buf.path, t.line, t.col, "modernize-unary-static-assert",
                       "the message of this static_assert is empty; omit the second argument",
                       {{del_start, del_end - del_start, ""}}, false});
      }
    }

    /* 9. modernize-use-noexcept: `throw()` -> `noexcept` */
    if (do_use_noexc && t.is_id("throw") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN &&
        i > 0 && (toks[i - 1].kind == EDG_TOK_RPAREN || toks[i - 1].is_id("const") ||
                  toks[i - 1].is_id("volatile") || toks[i - 1].is_id("override"))) {
      size_t end_off = toks[i + 2].offset + toks[i + 2].len;
      out.push_back({buf.path, t.line, t.col, "modernize-use-noexcept",
                     "dynamic exception specification 'throw()' is deprecated; consider using 'noexcept' instead",
                     {{t.offset, end_off - t.offset, "noexcept"}}, false});
    }

    /* 10. modernize-use-scoped-lock: std::lock_guard<...> */
    if (do_scoped_lk && t.is_id("lock_guard") && i >= 2 &&
        toks[i - 1].kind == EDG_TOK_COLON_COLON && toks[i - 2].is_id("std")) {
      out.push_back({buf.path, t.line, t.col, "modernize-use-scoped-lock",
                     "use 'std::scoped_lock' instead of 'std::lock_guard'", {}, false});
    }

    /* 11. modernize-use-std-numbers: 3.14159..., 2.71828..., 1.41421... */
    if (do_std_nums && t.kind == EDG_TOK_NUMBER && t.text.size() >= 7 &&
        (t.text.rfind("3.14159", 0) == 0 || t.text.rfind("2.71828", 0) == 0 ||
         t.text.rfind("1.41421", 0) == 0 || t.text.rfind("0.69314", 0) == 0)) {
      out.push_back({buf.path, t.line, t.col, "modernize-use-std-numbers",
                     "prefer mathematical constant from <numbers> over magic literal", {}, false});
    }

    /* 12. modernize-use-std-print: printf(...) / fprintf(stdout, ...) */
    if (do_std_print && (t.is_id("printf") || t.is_id("fprintf")) &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW)) &&
        i + 2 < n && toks[i + 1].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, t.line, t.col, "modernize-use-std-print",
                     "use 'std::print' instead of '" + t.text + "'", {}, false});
    }

    /* 13. modernize-use-uncaught-exceptions */
    if (do_uncaught && t.is_id("uncaught_exception") && i + 2 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN && toks[i + 2].kind == EDG_TOK_RPAREN) {
      out.push_back({buf.path, t.line, t.col, "modernize-use-uncaught-exceptions",
                     "'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead",
                     {{t.offset, t.len, "uncaught_exceptions"}}, false});
    }

    /* 14. google-build-explicit-make-pair: std::make_pair<T1, T2>(...) */
    if (do_make_pair && t.is_id("make_pair") && i + 1 < n && toks[i + 1].kind == EDG_TOK_LT) {
      out.push_back({buf.path, t.line, t.col, "google-build-explicit-make-pair",
                     "for C++11-compatibility, omit template arguments from make_pair OR use pair directly",
                     {}, false});
    }

    /* 15. google-build-namespaces: anonymous namespace in header */
    if (do_build_ns && is_header && t.is_id("namespace") && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LBRACE) {
      out.push_back({buf.path, t.line, t.col, "google-build-namespaces",
                     "do not use unnamed namespaces in header files", {}, false});
    }

    /* 16. google-runtime-int: short / long in C++ */
    if (do_rt_int && (t.is_id("short") || t.is_id("long"))) {
      bool prev_long = (i > 0 && toks[i - 1].is_id("long"));
      if (!prev_long) {
        out.push_back({buf.path, t.line, t.col, "google-runtime-int",
                       "consider replacing '" + t.text + "' with fixed-width integer type (e.g. int16_t, int64_t)",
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
                       "prefer 'unique_ptr<>' assignment over 'reset(release())'", {}, false});
      }
    }

    /* 18. misc-new-delete-overloads */
    if (do_new_del && t.is_id("operator") && i + 1 < n) {
      if (toks[i + 1].is_id("new")) {
        saw_op_new = true;
        op_new_line = t.line;
        op_new_col = t.col;
      } else if (toks[i + 1].is_id("delete")) {
        saw_op_delete = true;
        op_del_line = t.line;
        op_del_col = t.col;
      }
    }

    /* 19. misc-use-anonymous-namespace: static free function in .cc/.cpp */
    if (do_anon_ns && !is_header && brace_depth == 0 && t.is_id("static") && i + 3 < n) {
      size_t j = i + 1;
      while (j < n && (toks[j].is_id("inline") || toks[j].is_id("constexpr") ||
                       toks[j].is_id("const") || toks[j].kind == EDG_TOK_IDENTIFIER ||
                       toks[j].kind == EDG_TOK_STAR || toks[j].kind == EDG_TOK_AMP ||
                       toks[j].kind == EDG_TOK_COLON_COLON)) {
        ++j;
      }
      if (j < n && toks[j].kind == EDG_TOK_LPAREN) {
        size_t rp = find_matching(toks, j);
        if (rp != std::string::npos && rp + 1 < n && toks[rp + 1].kind == EDG_TOK_LBRACE) {
          out.push_back({buf.path, t.line, t.col, "misc-use-anonymous-namespace",
                         "function declared 'static' at file scope; consider using an anonymous namespace instead",
                         {}, false});
        }
      }
    }

    /* 20. readability-function-size: > 100 semicolons in function body or >= 7 parameters */
    if (do_fn_size && t.kind == EDG_TOK_LPAREN && i > 0 &&
        toks[i - 1].kind == EDG_TOK_IDENTIFIER &&
        !toks[i - 1].is_id("if") && !toks[i - 1].is_id("while") &&
        !toks[i - 1].is_id("for") && !toks[i - 1].is_id("switch") &&
        !toks[i - 1].is_id("catch")) {
      size_t rp = find_matching(toks, i);
      if (rp != std::string::npos && rp + 1 < n) {
        size_t lb = rp + 1;
        while (lb < n && (toks[lb].is_id("const") || toks[lb].is_id("noexcept") ||
                          toks[lb].is_id("override") || toks[lb].is_id("final"))) {
          ++lb;
        }
        if (lb < n && toks[lb].kind == EDG_TOK_LBRACE) {
          size_t rb = find_matching(toks, lb);
          if (rb != std::string::npos) {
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
            bool too_big = commas >= 6 || stmts > 100;
            if (find_option(fs, "ParameterThreshold") || find_option(fs, "StatementThreshold") ||
                find_option(fs, "LineThreshold")) {
              const long long params = rp == i + 1 || (rp == i + 2 && toks[i + 1].is_id("void")) ? 0 : commas + 1;
              auto over = [&](const char *option, long long def, long long value) {
                const long long limit = option_int(fs, option, def);
                return limit >= 0 && value > limit;
              };
              too_big = over("ParameterThreshold", -1, params) || over("StatementThreshold", 800, stmts) ||
                        over("LineThreshold", -1, toks[rb].line - toks[lb].line);
            }
            if (too_big) {
              out.push_back({buf.path, toks[i - 1].line, toks[i - 1].col,
                             "readability-function-size",
                             "function '" + toks[i - 1].text + "' exceeds recommended size/complexity thresholds",
                             {}, false});
            }
          }
        }
      }
    }

    /* 21. readability-redundant-casting: static_cast<T>(static_cast<T>(x)) or static_cast<bool>(true/false) */
    if (do_red_cast && t.is_id("static_cast") && i + 4 < n && toks[i + 1].kind == EDG_TOK_LT) {
      size_t gt = find_matching(toks, i + 1);
      if (gt != std::string::npos && gt + 3 < n && toks[gt + 1].kind == EDG_TOK_LPAREN) {
        if (gt == i + 3 && toks[i + 2].is_id("bool") &&
            (toks[gt + 2].is_id("true") || toks[gt + 2].is_id("false")) &&
            toks[gt + 3].kind == EDG_TOK_RPAREN) {
          out.push_back({buf.path, t.line, t.col, "readability-redundant-casting",
                         "redundant explicit casting to the same type 'bool' as the sub-expression",
                         {}, false});
        } else if (toks[gt + 2].is_id("static_cast") && gt + 4 < n &&
                   toks[gt + 3].kind == EDG_TOK_LT &&
                   gt == i + 3 && toks[gt + 4].text == toks[i + 2].text) {
          out.push_back({buf.path, t.line, t.col, "readability-redundant-casting",
                         "redundant explicit casting to the same type '" + toks[i + 2].text + "'",
                         {}, false});
        }
      }
    }

    /* 22. readability-qualified-auto: `auto p = &x;` or `auto p = new T;` */
    if (do_qual_auto && t.is_id("auto") && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_IDENTIFIER && toks[i + 2].kind == EDG_TOK_ASSIGN &&
        (toks[i + 3].kind == EDG_TOK_AMP || toks[i + 3].is_id("new"))) {
      out.push_back({buf.path, t.line, t.col, "readability-qualified-auto",
                     "'auto " + toks[i + 1].text + "' can be declared as 'auto *" + toks[i + 1].text + "'",
                     {}, false});
    }

    /* 23. readability-redundant-function-ptr-dereference: `(*fn)(...)` */
    if (do_fn_deref && t.kind == EDG_TOK_LPAREN && i + 4 < n &&
        toks[i + 1].kind == EDG_TOK_STAR && toks[i + 2].kind == EDG_TOK_IDENTIFIER &&
        toks[i + 3].kind == EDG_TOK_RPAREN && toks[i + 4].kind == EDG_TOK_LPAREN) {
      out.push_back({buf.path, toks[i + 1].line, toks[i + 1].col,
                     "readability-redundant-function-ptr-dereference",
                     "redundant function pointer dereference", {}, false});
    }

    /* 24. readability-container-contains: `c.find(x) != c.end()` or `c.count(x) > 0` */
    if (do_contains && (t.is_id("find") || t.is_id("count")) && i > 0 &&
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
                   (toks[rp + 1].kind == EDG_TOK_GT || toks[rp + 1].kind == EDG_TOK_EXCLAIM_EQ) &&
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

    /* 28. bugprone-suspicious-memory-comparison: memcmp(&a, &b, sizeof(...)) */
    if (do_memcmp && t.is_id("memcmp") && i + 4 < n &&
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
              if (toks[k].is_id("delete") || toks[k].is_id("free")) {
                has_delete_or_free = true;
              }
            }
            if (has_delete_or_free && !has_guard) {
              out.push_back({buf.path, t.line, t.col, "bugprone-unhandled-self-assignment",
                             "'operator=' does not handle self-assignment properly", {}, false});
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
      out.push_back({buf.path, t.line, t.col, "hicpp-no-assembler",
                     "do not use inline assembler in safety-critical code", {}, false});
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

    /* 35. cert-env33-c: system(...) */
    if (do_env33 && (t.is_id("system") || t.is_id("popen") || t.is_id("_popen")) && i + 1 < n &&
        toks[i + 1].kind == EDG_TOK_LPAREN &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW &&
                    toks[i - 1].kind != EDG_TOK_IDENTIFIER))) {
      out.push_back({buf.path, t.line, t.col, "cert-env33-c",
                     "calling '" + t.text + "' uses a command processor", {}, false});
    }

    /* 36. cert-err34-c: atoi / atol / atoll / atof */
    if (do_err34 && (t.is_id("atoi") || t.is_id("atol") || t.is_id("atoll") || t.is_id("atof")) &&
        i + 1 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (i == 0 || (toks[i - 1].kind != EDG_TOK_DOT && toks[i - 1].kind != EDG_TOK_ARROW))) {
      out.push_back({buf.path, t.line, t.col, "cert-err34-c",
                     "'" + t.text + "' used to convert a string to a number, but function will not report conversion errors; consider using 'strtol'/'strtod' instead",
                     {}, false});
    }

    /* 37. cert-flp30-c: a floating-point induction variable */
    if (do_flp30 && t.is_id("for") && i + 3 < n && toks[i + 1].kind == EDG_TOK_LPAREN &&
        (toks[i + 2].text == "float" || toks[i + 2].text == "double")) {
      /* Reported where the increment starts. */
      int semis = 0;
      for (size_t j = i + 2; j + 1 < n && toks[j].kind != EDG_TOK_LBRACE; ++j) {
        if (toks[j].kind == EDG_TOK_SEMI && ++semis == 2) {
          out.push_back({buf.path, toks[j + 1].line, toks[j + 1].col, "cert-flp30-c",
                         "loop induction expression should not have floating-point type", {}, false});
          break;
        }
      }
    }
  }

  if (do_new_del) {
    if (saw_op_new && !saw_op_delete) {
      out.push_back({buf.path, op_new_line, op_new_col, "misc-new-delete-overloads",
                     "declaration of 'operator new' has no matching overloaded 'operator delete'",
                     {}, false});
    } else if (saw_op_delete && !saw_op_new) {
      out.push_back({buf.path, op_del_line, op_del_col, "misc-new-delete-overloads",
                     "declaration of 'operator delete' has no matching overloaded 'operator new'",
                     {}, false});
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

void check_wave5_rules(const SourceBuffer &buf,
                       const std::vector<Tok> &toks,
                       bool is_cpp,
                       const CheckFilter &filter,
                       std::vector<Diagnostic> &out) {
  const bool do_nested = filter.is_enabled("readability-avoid-nested-conditional-operator");
  const bool do_uncond_pp = filter.is_enabled("readability-avoid-unconditional-preprocessor-if");
  const bool do_void_ret = filter.is_enabled("readability-avoid-return-with-void-value");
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
  const bool do_ns_comment = is_cpp && filter.is_enabled("google-readability-namespace-comments");
  const bool do_gtest = is_cpp && filter.is_enabled("google-readability-avoid-underscore-in-googletest-name");

  const bool do_alloc_const = is_cpp && filter.is_enabled("portability-std-allocator-const");
  const bool do_mt = filter.is_enabled("concurrency-mt-unsafe");
  const bool do_cancel = filter.is_enabled("concurrency-thread-canceltype-asynchronous");
  const bool do_anon_static = is_cpp && filter.is_enabled("readability-static-definition-in-anonymous-namespace");

  const size_t n = toks.size();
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
  std::unordered_set<std::string> containers, unique_ptrs, files;
  for (size_t i = 0; i + 1 < n; ++i) {
    if (kind(i) != EDG_TOK_IDENTIFIER) continue;
    const std::string &s = toks[i].text;
    std::unordered_set<std::string> *set = nullptr;
    if (s == "string" || s == "wstring" || s == "string_view" || s == "vector" ||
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

  std::unordered_set<size_t> nested_reported;
  for (size_t i = 0; i < n; ++i) {
    const Tok &t = toks[i];

    if (do_alloc_const && (t.is_id("vector") || t.is_id("deque") || t.is_id("list")) &&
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
        report(t, "portability-std-allocator-const",
               "container using std::allocator<const T> is a deprecated libc++ extension; remove const for compatibility with other standard libraries");
      }
    }

    if (do_mt && t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN) {
      static const std::unordered_set<std::string> kUnsafe = {
          "asctime", "ctime", "exit", "getenv", "getgrgid", "getgrnam", "getlogin", "getpwnam",
          "getpwuid", "gmtime", "localtime", "rand", "readdir", "setenv", "setlocale", "strerror",
          "strsignal", "strtok", "system", "tmpnam", "unsetenv"};
      size_t s = i;
      if (s >= 1 && kind(s - 1) == EDG_TOK_COLON_COLON) s -= (s >= 2 && id(s - 2, "std")) ? 2 : 1;
      const bool member_or_decl =
          s > 0 && (kind(s - 1) == EDG_TOK_DOT || kind(s - 1) == EDG_TOK_ARROW ||
                    kind(s - 1) == EDG_TOK_STAR ||
                    (kind(s - 1) == EDG_TOK_IDENTIFIER && !id(s - 1, "return")));
      if (!member_or_decl && kUnsafe.count(t.text)) {
        report(toks[s], "concurrency-mt-unsafe", "function is not thread safe");
      }
    }

    if (do_cancel && t.is_id("pthread_setcanceltype") && kind(i + 1) == EDG_TOK_LPAREN &&
        id(i + 2, "PTHREAD_CANCEL_ASYNCHRONOUS")) {
      report(t, "concurrency-thread-canceltype-asynchronous",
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
      /* Look through the branches of this `?` for a directly nested one. */
      int depth = 0, skip_at = 0;
      for (size_t j = i + 1; j < n; ++j) {
        const int k = kind(j);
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
          size_t s = j;
          while (s > i + 1) {
            const Tok &p = toks[s - 1];
            if (p.kind == EDG_TOK_QUESTION || p.kind == EDG_TOK_COLON ||
                p.kind == EDG_TOK_LPAREN || p.is_id("return")) break;
            --s;
          }
          if (nested_reported.insert(j).second) {
            report(toks[s], "readability-avoid-nested-conditional-operator",
                   "conditional operator is used as sub-expression of parent conditional operator, refrain from using nested conditional operators");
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
          } else if (id(k, "return") && kind(k + 1) != EDG_TOK_SEMI) {
            report(toks[k], "readability-avoid-return-with-void-value",
                   "return statement within a void function should not have a specified return value");
          }
        }
      }
    }

    if (do_index && (t.kind == EDG_TOK_NUMBER || t.kind == EDG_TOK_STRING) &&
        kind(i + 1) == EDG_TOK_LBRACKET && !id(i ? i - 1 : n, "operator")) {
      report(t, "readability-misplaced-array-index",
             "confusing array subscript expression, usually the index is inside the []");
    }

    if (do_subscript && t.kind == EDG_TOK_IDENTIFIER && containers.count(t.text) &&
        kind(i + 1) == EDG_TOK_DOT && id(i + 2, "data") && kind(i + 3) == EDG_TOK_LPAREN &&
        kind(i + 4) == EDG_TOK_RPAREN && kind(i + 5) == EDG_TOK_LBRACKET) {
      report(toks[i + 2], "readability-simplify-subscript-expr",
             "accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'?");
    }

    if (do_del_rel && t.is_id("delete") && kind(i + 1) == EDG_TOK_IDENTIFIER &&
        unique_ptrs.count(toks[i + 1].text) && kind(i + 2) == EDG_TOK_DOT && id(i + 3, "release")) {
      report(t, "readability-uniqueptr-delete-release",
             "prefer '= nullptr' to reset 'unique_ptr<>' objects");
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
        files.count(toks[i + 1].text)) {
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
      if (kind(j) == EDG_TOK_IDENTIFIER) ++j;
      if (!array && (kind(j) == EDG_TOK_LPAREN || kind(j) == EDG_TOK_LBRACE) && id(j + 1, "new")) {
        for (size_t k = j + 2; k < n; ++k) {
          if (kind(k) == EDG_TOK_LBRACKET) {
            report(toks[j + 1],
                   is_uptr ? "bugprone-unique-ptr-array-mismatch" : "bugprone-shared-ptr-array-mismatch",
                   std::string(is_uptr ? "unique" : "shared") +
                       " pointer to non-array is initialized with array");
            break;
          }
          if (kind(k) != EDG_TOK_IDENTIFIER && kind(k) != EDG_TOK_COLON_COLON) break;
        }
      }
    }

    const bool is_alloc_call =
        (t.is_id("malloc") || t.is_id("calloc") || t.is_id("alloca") || t.is_id("realloc")) &&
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
        if (rp != std::string::npos && rp >= j + 4 && kind(rp - 2) == EDG_TOK_PLUS &&
            kind(rp - 1) == EDG_TOK_NUMBER && toks[rp - 1].text == "1") {
          report(t, "bugprone-misplaced-operator-in-strlen-in-alloc",
                 "addition operator is applied to the argument of strlen instead of its result");
        }
      }
    }
    if (do_alloc_arith && is_alloc_call) {
      size_t close = find_matching(toks, i + 1);
      if (close != std::string::npos &&
          (kind(close + 1) == EDG_TOK_PLUS || kind(close + 1) == EDG_TOK_MINUS)) {
        /* The diagnostic starts at the cast in front of the call, if any. */
        size_t s = i;
        if (s >= 2 && kind(s - 1) == EDG_TOK_RPAREN && kind(s - 2) == EDG_TOK_STAR) {
          while (s > 0 && kind(s) != EDG_TOK_LPAREN) --s;
        }
        report(toks[s], "bugprone-misplaced-pointer-arithmetic-in-alloc",
               "arithmetic operation is applied to the result of " + t.text +
                   "() instead of its size-like argument");
      }
    }

    /* A call of a free function (not a member and not a declaration of one). */
    if ((do_unsafe || do_setjmp) && t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN) {
      size_t p = i;
      if (p >= 1 && kind(p - 1) == EDG_TOK_COLON_COLON) p -= (p >= 2 && id(p - 2, "std")) ? 2 : 1;
      const bool free_call =
          p == 0 || (kind(p - 1) != EDG_TOK_DOT && kind(p - 1) != EDG_TOK_ARROW &&
                     kind(p - 1) != EDG_TOK_STAR && kind(p - 1) != EDG_TOK_AMP &&
                     (kind(p - 1) != EDG_TOK_IDENTIFIER || id(p - 1, "return")));
      if (free_call && do_unsafe) {
        static const struct { const char *name, *why, *instead; } kUnsafe[] = {
            {"gets", "is insecure, was deprecated and removed in C11 and C++14", "fgets"},
            {"asctime", "is not bounds-checking and non-reentrant", "strftime"},
            {"asctime_r", "is not bounds-checking and non-reentrant", "strftime"},
            {"rewind", "has no error detection", "fseek"},
            {"setbuf", "has no error detection", "setvbuf"},
            {"bcmp", "is deprecated", "memcmp"},
            {"bcopy", "is deprecated", "memmove"},
            {"bzero", "is deprecated", "memset"},
            {"getpw", "is dangerous as it may overflow the provided buffer", "getpwuid"},
            {"vfork", "is insecure as it can lead to denial of service situations in the parent process", "posix_spawn"},
        };
        for (const auto &u : kUnsafe) {
          if (t.text == u.name) {
            report(t, "bugprone-unsafe-functions",
                   "function '" + t.text + "' " + u.why + "; '" + u.instead + "' should be used instead");
          }
        }
      }
      if (free_call && do_setjmp && (t.text == "setjmp" || t.text == "longjmp")) {
        report(t, "cert-err52-cpp",
               "do not call '" + t.text + "'; consider using exception handling instead");
      }
    }

    /* Anything but an explicit specialization added to namespace std. */
    if (do_std_ns && t.is_id("namespace") && id(i + 1, "std") && kind(i + 2) == EDG_TOK_LBRACE) {
      size_t end = find_matching(toks, i + 2);
      for (size_t s = i + 3; end != std::string::npos && s < end;) {
        const bool specialization = id(s, "template") && kind(s + 1) == EDG_TOK_LT && kind(s + 2) == EDG_TOK_GT;
        size_t e = s, name = s;
        for (; e < end && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LBRACE &&
               kind(e) != EDG_TOK_LPAREN && kind(e) != EDG_TOK_ASSIGN; ++e) {
          if (kind(e) == EDG_TOK_IDENTIFIER) name = e;
        }
        if (!specialization && e > s) {
          report(toks[name], "cert-dcl58-cpp",
                 "modification of 'std' namespace can result in undefined behavior");
          break;
        }
        for (; e < end && kind(e) != EDG_TOK_SEMI && kind(e) != EDG_TOK_LBRACE; ++e) {}
        if (kind(e) == EDG_TOK_LBRACE) e = find_matching(toks, e);
        if (e == std::string::npos) break;
        s = e + 1;
        if (kind(s) == EDG_TOK_SEMI) ++s;
      }
    }

    if (do_coro && is_lambda_intro(i) && kind(i + 1) != EDG_TOK_RBRACKET) {
      size_t body = lambda_body(i);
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
        if (!matched) {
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

void check_wave7_rules(const SourceBuffer &buf, const std::vector<Tok> &toks, bool is_cpp,
                       const CheckFilter &filter, std::vector<Diagnostic> &out) {
  const bool do_pragma = filter.is_enabled("portability-avoid-pragma-once");
  const bool do_asm = filter.is_enabled("portability-no-assembler");
  const bool do_variadic = is_cpp && filter.is_enabled("modernize-avoid-variadic-functions");
  const bool do_enum_class = is_cpp && filter.is_enabled("cppcoreguidelines-use-enum-class");
  const bool do_enum_init = filter.is_enabled("readability-enum-initial-value");
  const bool do_comma = filter.is_enabled("readability-trailing-comma");
  const bool do_concise = filter.is_enabled("readability-use-concise-preprocessor-directives");
  const bool do_lambda = is_cpp && filter.is_enabled("readability-redundant-lambda-parameter-list");
  const bool do_float = filter.is_enabled("google-runtime-float");
  const bool do_parens = filter.is_enabled("readability-redundant-parentheses");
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
      report(t, "portability-no-assembler", "do not use inline assembler in safety-critical code");
    }

    if (do_float && t.text == "long" && id(i + 1, "double")) {
      report(t, "google-runtime-float", "'long double' type is not portable and should not be used");
    }

    if (do_variadic && t.kind == EDG_TOK_ELLIPSIS && kind(i + 1) == EDG_TOK_RPAREN && i > 0 &&
        (kind(i - 1) == EDG_TOK_COMMA || kind(i - 1) == EDG_TOK_LPAREN)) {
      int depth = 0;
      size_t j = i;
      while (j-- > 0) {
        if (kind(j) == EDG_TOK_RPAREN) ++depth;
        else if (kind(j) == EDG_TOK_LPAREN && depth-- == 0) break;
      }
      if (j != npos && j > 0 && kind(j - 1) == EDG_TOK_IDENTIFIER && !id(j - 1, "catch") &&
          (kind(i + 2) == EDG_TOK_SEMI || kind(i + 2) == EDG_TOK_LBRACE || id(i + 2, "noexcept"))) {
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
      if (do_enum_class && !scoped && name != npos) {
        report(toks[name], "cppcoreguidelines-use-enum-class",
               "enum '" + toks[name].text + "' is unscoped, use 'enum class' instead");
      }
      size_t count = 0, initialized = 0;
      bool first_initialized = false;
      for (size_t k = j + 1; k < end;) {
        bool init = false;
        int depth = 0;
        for (; k < end && !(depth == 0 && kind(k) == EDG_TOK_COMMA); ++k) {
          if (kind(k) == EDG_TOK_LPAREN) ++depth;
          else if (kind(k) == EDG_TOK_RPAREN) --depth;
          else if (depth == 0 && kind(k) == EDG_TOK_ASSIGN) init = true;
        }
        if (count == 0) first_initialized = init;
        initialized += init;
        ++count;
        ++k;
      }
      if (do_enum_init && name != npos && initialized > 0 && initialized < count &&
          !(initialized == 1 && first_initialized)) {
        report(t, "readability-enum-initial-value",
               "initial values in enum '" + toks[name].text +
                   "' are not consistent, consider explicit initialization of all, none or only the first enumerator");
      }
      if (do_comma && end > j + 1 && kind(end - 1) != EDG_TOK_COMMA &&
          toks[end].line != toks[j].line) {
        report_after(toks[end - 1], "readability-trailing-comma", "enum should have a trailing comma");
      }
    }

    /* A braced list spread over lines, and the lists nested in it */
    if (do_comma && t.kind == EDG_TOK_LBRACE && i > 0 && !directive(i) &&
        (kind(i - 1) == EDG_TOK_ASSIGN || kind(i - 1) == EDG_TOK_LPAREN ||
         kind(i - 1) == EDG_TOK_COMMA || id(i - 1, "return"))) {
      const size_t end = find_matching(toks, i);
      std::vector<size_t> open;
      for (size_t k = i; end != npos && k <= end; ++k) {
        if (kind(k) == EDG_TOK_LBRACE) {
          open.push_back(k);
        } else if (kind(k) == EDG_TOK_RBRACE && !open.empty()) {
          if (kind(k - 1) != EDG_TOK_COMMA && kind(k - 1) != EDG_TOK_LBRACE &&
              kind(k - 1) != EDG_TOK_SEMI && toks[open.back()].line != toks[k].line &&
              commas.insert(toks[k - 1].offset).second) {
            report_after(toks[k - 1], "readability-trailing-comma",
                         "initializer list should have a trailing comma");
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
      if (closed && !is_word(after) && kind(after) != EDG_TOK_LPAREN &&
          kind(after) != EDG_TOK_LBRACE) {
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

      if (do_nested && !has_else && braced && id(body + 1, "if") && kind(body + 2) == EDG_TOK_LPAREN) {
        const size_t c2 = find_matching(toks, body + 2);
        if (c2 != npos) {
          const size_t b2 = c2 + 1;
          const size_t e2 = kind(b2) == EDG_TOK_LBRACE ? find_matching(toks, b2)
                                                       : find_statement_end(toks, b2);
          const std::string between = buf.text.substr(toks[body].offset, toks[body + 1].offset - toks[body].offset);
          bool declares = false;
          for (size_t k = j; k < c2; ++k) {
            declares |= kind(k) == EDG_TOK_SEMI ||
                        (kind(k) == EDG_TOK_IDENTIFIER && kind(k + 1) == EDG_TOK_IDENTIFIER) ||
                        (kind(k) == EDG_TOK_STAR && kind(k + 2) == EDG_TOK_ASSIGN);
          }
          if (e2 != npos && e2 + 1 == body_end && !declares && between.find("//") == std::string::npos &&
              between.find("/*") == std::string::npos) {
            report(t, "readability-redundant-nested-if", "nested 'if' statements can be merged together");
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
          if (id(s, "if") && kind(s + 1) == EDG_TOK_LPAREN) {
            const size_t c = find_matching(toks, s + 1);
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

/* A function definition: its name, parameter list and body. */
struct FunctionSpan {
  size_t name, open, close, body, end;
};

static std::vector<FunctionSpan> function_definitions(const std::vector<Tok> &toks) {
  static const std::unordered_set<std::string> kNot = {
      "if", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "noexcept",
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

/* The cognitive complexity of the tokens in (from, to). */
static int cognitive_complexity(const std::vector<Tok> &toks, size_t from, size_t to) {
  int total = 0;
  std::vector<bool> braces{false}; /* true: the block nests */
  int nesting = 0;
  bool opens_nest = false;
  std::string last_logical;
  for (size_t i = from + 1; i < to; ++i) {
    const std::string &t = toks[i].text;
    const bool after_else = i > 0 && toks[i - 1].text == "else";
    if (t == "if" || t == "for" || t == "while" || t == "switch" || t == "catch" || t == "do") {
      const bool do_tail = t == "while" && i > 0 && toks[i - 1].kind == EDG_TOK_RBRACE &&
                           i + 1 < to && toks[i + 1].kind == EDG_TOK_LPAREN &&
                           find_matching(toks, i + 1) + 1 < toks.size() &&
                           toks[find_matching(toks, i + 1) + 1].kind == EDG_TOK_SEMI;
      if (do_tail) continue;
      if (!(t == "if" && after_else)) total += 1 + nesting;
      opens_nest = true;
    } else if (t == "else") {
      total += 1;
      opens_nest = true;
    } else if (t == "?") {
      total += 1 + nesting;
    } else if (t == "goto") {
      total += 1;
    } else if (t == "&&" || t == "||" || t == "and" || t == "or") {
      if (t != last_logical) total += 1;
      last_logical = t;
    } else if (toks[i].kind == EDG_TOK_LBRACKET && i > 0 &&
               (toks[i - 1].kind == EDG_TOK_LPAREN || toks[i - 1].kind == EDG_TOK_COMMA ||
                toks[i - 1].kind == EDG_TOK_ASSIGN || toks[i - 1].text == "return")) {
      opens_nest = true; /* a lambda */
    } else if (toks[i].kind == EDG_TOK_LBRACE) {
      braces.push_back(opens_nest);
      nesting += opens_nest;
      opens_nest = false;
      last_logical.clear();
    } else if (toks[i].kind == EDG_TOK_RBRACE && braces.size() > 1) {
      nesting -= braces.back();
      braces.pop_back();
    } else if (toks[i].kind == EDG_TOK_SEMI) {
      last_logical.clear();
    }
  }
  return total;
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

void check_wave8_rules(const SourceBuffer &buf, const std::vector<Tok> &toks, bool is_cpp,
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
  const bool do_ranges = is_cpp && filter.is_enabled("modernize-use-ranges");
  const bool do_trivial = is_cpp && filter.is_enabled("performance-trivially-destructible");
  const bool do_anon = is_cpp && filter.is_enabled("misc-anonymous-namespace-in-header");
  const bool do_bidi = filter.is_enabled("misc-misleading-identifier");
  const bool do_mutates = is_cpp && filter.is_enabled("bugprone-copy-constructor-mutates-argument");

  const size_t n = toks.size(), npos = std::string::npos;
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
    if (t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN &&
        (i == 0 || kind(i - 1) == EDG_TOK_SEMI || kind(i - 1) == EDG_TOK_LBRACE ||
         kind(i - 1) == EDG_TOK_RBRACE || kind(i - 1) == EDG_TOK_ASSIGN ||
         kind(i - 1) == EDG_TOK_LPAREN || kind(i - 1) == EDG_TOK_RPAREN ||
         kind(i - 1) == EDG_TOK_COMMA || id(i - 1, "return") || id(i - 1, "!"))) {
      for (const Cloexec &c : kCloexec) {
        if (t.text != c.fn) continue;
        const std::string check = std::string("android-cloexec-") + c.check;
        const size_t close = find_matching(toks, i + 1);
        if (close == npos || !filter.is_enabled(check)) break;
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

    if (do_overload && t.text == "operator" && i > 0 && !id(i - 1, "using") &&
        kind(i + 1) != EDG_TOK_ASSIGN) {
      /* Declarations only, not explicit calls; conversions are allowed. */
      if (kind(i + 1) != EDG_TOK_IDENTIFIER && !id(i + 1, "new") && !id(i + 1, "delete") &&
          kind(i - 1) != EDG_TOK_DOT && kind(i - 1) != EDG_TOK_ARROW &&
          !id(i + 1, "bool") && !id(i + 1, "int")) {
        std::string name = "operator" + toks[i + 1].text;
        if (kind(i + 1) == EDG_TOK_LPAREN || kind(i + 1) == EDG_TOK_LBRACKET) name += toks[i + 2].text;
        size_t s = i; /* reported where the declaration starts */
        while (s > 0 && !id(s - 1, ";") && !id(s - 1, "{") && !id(s - 1, "}") && !id(s - 1, ":")) --s;
        report(toks[s], "fuchsia-overloaded-operator", "overloading '" + name + "' is disallowed");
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
      if (cond != npos && kind(cond + 1) == EDG_TOK_LBRACE) {
        const size_t end = find_matching(toks, cond + 1);
        int cases = 0, defaults = 0;
        for (size_t j = cond + 2; end != npos && j < end; ++j) {
          if (id(j, "switch")) { cases = 99; break; }
          cases += id(j, "case");
          defaults += id(j, "default") && kind(j - 1) != EDG_TOK_ASSIGN;
        }
        if (cases == 1) {
          report(t, "readability-trivial-switch",
                 defaults ? "switch could be better written as an if-else statement"
                          : "switch could be better written as an if statement");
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
          report(t, "misc-misleading-identifier", "identifier has right-to-left codepoints");
          break;
        }
      }
    }

    /* `T(T &o)` that writes to `o`. */
    if (do_mutates && t.kind == EDG_TOK_IDENTIFIER && kind(i + 1) == EDG_TOK_LPAREN &&
        id(i + 2, t.text.c_str()) && id(i + 3, "&") && kind(i + 4) == EDG_TOK_IDENTIFIER &&
        kind(i + 5) == EDG_TOK_RPAREN) {
      size_t body = i + 6;
      while (body < n && kind(body) != EDG_TOK_LBRACE && kind(body) != EDG_TOK_SEMI) ++body;
      if (kind(body) == EDG_TOK_LBRACE) {
        const size_t end = find_matching(toks, body);
        for (size_t j = body + 1; end != npos && j + 3 < end; ++j) {
          if (id(j, toks[i + 4].text.c_str()) && id(j + 1, ".") && kind(j + 3) == EDG_TOK_ASSIGN) {
            report(toks[j], "bugprone-copy-constructor-mutates-argument", "mutating copied object");
          }
        }
      }
    }

    if (do_defaults && t.kind == EDG_TOK_LPAREN && i > 0 && kind(i - 1) == EDG_TOK_IDENTIFIER &&
        !id(i - 1, "for") && !id(i - 1, "if") && !id(i - 1, "while") && !id(i - 1, "switch")) {
      const size_t close = find_matching(toks, i);
      if (close == npos || !(kind(close + 1) == EDG_TOK_SEMI || kind(close + 1) == EDG_TOK_LBRACE ||
                             id(close + 1, "const"))) {
        continue;
      }
      int depth = 0;
      size_t start = i + 1;
      for (size_t j = i + 1; j < close; ++j) {
        if (id(j, "(") || id(j, "<") || id(j, "{")) ++depth;
        else if (id(j, ")") || id(j, ">") || id(j, "}")) --depth;
        else if (depth == 0 && id(j, ",")) start = j + 1;
        else if (depth == 0 && kind(j) == EDG_TOK_ASSIGN && j >= start + 2 &&
                 kind(j - 1) == EDG_TOK_IDENTIFIER) {
          report(toks[start], "fuchsia-default-arguments-declarations",
                 "declaring a parameter with a default argument is disallowed");
        }
      }
    }
  }

  if (!(do_moved || do_names || do_complex || do_suspend || do_coref)) return;
  const std::vector<FunctionSpan> functions = function_definitions(toks);

  /* Where each `name(...);` is, so a definition looks its declarations up. */
  std::unordered_map<std::string, std::vector<size_t>> declared;
  for (size_t j = 1; do_names && j + 1 < n; ++j) {
    if (kind(j) != EDG_TOK_IDENTIFIER || kind(j + 1) != EDG_TOK_LPAREN || kind(j - 1) == EDG_TOK_DOT ||
        kind(j - 1) == EDG_TOK_ARROW) {
      continue;
    }
    const size_t close = find_matching(toks, j + 1);
    if (close != npos && kind(close + 1) == EDG_TOK_SEMI) declared[toks[j].text].push_back(j);
  }

  for (const FunctionSpan &f : functions) {
    if (do_complex) {
      const int score = cognitive_complexity(toks, f.body, f.end);
      const long long limit = option_int("readability-function-cognitive-complexity", "Threshold", 25);
      if (score > limit) {
        report(toks[f.name], "readability-function-cognitive-complexity",
               "function '" + toks[f.name].text + "' has cognitive complexity of " +
                   std::to_string(score) + " (threshold " + std::to_string(limit) + ")");
      }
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
      std::vector<std::pair<std::string, int>> locks; /* name, block depth */
      int depth = 0;
      for (size_t j = f.body; j <= f.end; ++j) {
        if (kind(j) == EDG_TOK_LBRACE) ++depth;
        else if (kind(j) == EDG_TOK_RBRACE) {
          --depth;
          while (!locks.empty() && locks.back().second > depth) locks.pop_back();
        } else if (id(j, "lock_guard") || id(j, "unique_lock") || id(j, "scoped_lock") ||
                   id(j, "shared_lock")) {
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

    /* A use of `x` later in the block that ran `std::move(x)`. Deliberately
       narrow: branches and loops that leave the block end the search. */
    for (size_t j = f.body; do_moved && j + 5 < f.end; ++j) {
      if (!(id(j, "std") && id(j + 1, "::") && id(j + 2, "move") && id(j + 3, "(") &&
            kind(j + 4) == EDG_TOK_IDENTIFIER && id(j + 5, ")"))) {
        continue;
      }
      const std::string &var = toks[j + 4].text;
      size_t start = j;
      while (start > f.body && kind(start - 1) != EDG_TOK_SEMI && kind(start - 1) != EDG_TOK_LBRACE &&
             kind(start - 1) != EDG_TOK_RBRACE) --start;
      bool skip = id(start, "return") || id(start, "throw") || id(start, "co_return") ||
                  (id(start, var.c_str()) && id(start + 1, "="));
      int depth = 0;
      size_t k = j + 6;
      while (k < f.end && !(depth == 0 && kind(k) == EDG_TOK_SEMI)) {
        if (kind(k) == EDG_TOK_LPAREN) ++depth;
        else if (kind(k) == EDG_TOK_RPAREN && depth > 0) --depth;
        ++k;
      }
      for (++k, depth = 0; !skip && k < f.end; ++k) {
        if (kind(k) == EDG_TOK_LBRACE) ++depth;
        else if (kind(k) == EDG_TOK_RBRACE && depth-- == 0) break;
        if (depth == 0 && (id(k, "return") || id(k, "break") || id(k, "continue"))) {
          if (!(id(k, "return") && id(k + 1, var.c_str()))) break;
        }
        if (!id(k, var.c_str()) || id(k - 1, ".") || id(k - 1, "->") || id(k - 1, "::")) continue;
        /* reassigned, reinitialised or redeclared */
        if (id(k + 1, "=") || (id(k + 1, ".") && (id(k + 2, "clear") || id(k + 2, "reset") ||
                                                   id(k + 2, "assign"))) ||
            kind(k - 1) == EDG_TOK_IDENTIFIER && !id(k - 1, "return") || id(k - 1, "&") ||
            id(k - 1, ">") || id(k - 1, "*")) {
          break;
        }
        report(toks[k], "bugprone-use-after-move", "'" + var + "' used after it was moved");
        break;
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
        for (size_t p = 0; theirs.size() == mine.size() && p < mine.size(); ++p) {
          differ |= !mine[p].empty() && !theirs[p].empty() && mine[p] != theirs[p];
        }
        if (differ) {
          report(toks[j], "readability-inconsistent-declaration-parameter-name",
                 "function '" + toks[f.name].text + "' has a definition with different parameter names");
          break;
        }
      }
    }
  }
}

void run_tier1_checks(const SourceBuffer &buf,
                      const EdgRawToken *tokens,
                      size_t count,
                      bool is_cpp,
                      const CheckFilter &filter,
                      std::vector<Diagnostic> &out_diags) {
  bool do_braces = filter.is_enabled("readability-braces-around-statements");
  bool do_semi = filter.is_enabled("bugprone-suspicious-semicolon");
  bool do_macro = filter.is_enabled("bugprone-macro-parentheses");
  bool do_macro_rep = filter.is_enabled("bugprone-macro-repeated-side-effects");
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
  if (!any_tier1) return;

  std::vector<Tok> code;
  std::vector<MacroDef> macros;
  std::vector<IncludeDir> includes;
  std::vector<RawDefine> defines;
  code.reserve(count);
  partition_tokens(buf, tokens, count, code, macros, includes, defines);

  if (do_macro) check_macro_parentheses(buf, macros, out_diags);
  if (do_macro_rep) check_macro_repeated_side_effects(buf, macros, out_diags);
  if (do_macro_use) check_macro_usage(buf, defines, out_diags);
  if (do_dep_hdr) check_deprecated_headers(buf, includes, out_diags);
  if (do_dup_inc) check_duplicate_include(buf, includes, out_diags);
  if (do_braces || do_semi || do_clone || do_else_after_ret) {
    check_control_flow(buf, code, do_braces, do_semi, do_clone, do_else_after_ret, out_diags);
  }
  if (do_nullptr) check_use_nullptr(buf, code, out_diags);
  if (do_redundant) check_redundant_expression(buf, code, out_diags);
  check_extra_token_rules(buf, code, is_cpp, filter, out_diags);
  check_wave2_token_rules(buf, code, is_cpp, filter, out_diags);
  check_wave3_rules(buf, code, macros, includes, is_cpp, filter, out_diags);
  check_wave4_rules(buf, code, defines, is_cpp, filter, out_diags);
  check_wave5_rules(buf, code, is_cpp, filter, out_diags);
  check_wave7_rules(buf, code, is_cpp, filter, out_diags);
  check_wave8_rules(buf, code, is_cpp, filter, out_diags);
  const TokenPass pass{buf, code, is_cpp, filter, out_diags};
  for (const Extension &e : extensions()) {
    if (e.tokens != nullptr) e.tokens(pass);
  }
}


}  // namespace edgtidy
