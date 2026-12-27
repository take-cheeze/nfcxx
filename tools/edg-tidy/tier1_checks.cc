#include "tier1_checks.h"

#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edgtidy {

namespace {

struct Tok {
  int kind = 0;
  uint32_t line = 0;
  uint32_t col = 0;
  size_t offset = 0;
  uint32_t len = 0;
  std::string text;

  bool is_id(const char *s) const {
    return kind == EDG_TOK_IDENTIFIER && text == s;
  }
};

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

/* Match `(` -> `)`, `{` -> `}`, `[` -> `]`. Returns closing index or npos. */
size_t find_matching(const std::vector<Tok> &toks, size_t open_idx) {
  int open_k = toks[open_idx].kind;
  int close_k = (open_k == EDG_TOK_LPAREN) ? EDG_TOK_RPAREN
              : (open_k == EDG_TOK_LBRACE) ? EDG_TOK_RBRACE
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

/* Find the end index (inclusive) of a single statement starting at `start`. */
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

  for (size_t i = 0; i < n; ++i) {
    if (toks[i].is_id("NULL")) {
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
}

}  // namespace edgtidy
