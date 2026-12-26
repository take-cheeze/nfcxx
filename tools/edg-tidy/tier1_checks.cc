#include "tier1_checks.h"

#include <cstring>
#include <string>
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

/* Split raw EDG token stream into:
   1. `code`: non-newline, non-preprocessor tokens
   2. `macros`: function-like `#define` macros for bugprone-macro-parentheses */
void partition_tokens(const SourceBuffer &buf,
                      const EdgRawToken *raw,
                      size_t count,
                      std::vector<Tok> &code,
                      std::vector<MacroDef> &macros) {
  size_t i = 0;
  bool at_line_start = true;
  while (i < count) {
    const EdgRawToken &r = raw[i];
    if (r.kind == EDG_TOK_NEWLINE) {
      at_line_start = true;
      ++i;
      continue;
    }
    if (at_line_start && r.kind == EDG_TOK_SHARP) {
      /* Collect entire preprocessor directive (including backslash-continued lines) */
      std::vector<Tok> dir;
      while (i < count) {
        if (raw[i].kind == EDG_TOK_NEWLINE) {
          /* Check if previous non-newline token was backslash continuation */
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

      /* Parse function-like #define NAME(a, b) body */
      if (dir.size() >= 4 && dir[1].is_id("define") &&
          dir[2].kind == EDG_TOK_IDENTIFIER &&
          dir[3].kind == EDG_TOK_LPAREN &&
          dir[3].line == dir[2].line &&
          dir[3].col == dir[2].col + dir[2].len) {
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
  bool do_clone = filter.is_enabled("bugprone-branch-clone");
  bool do_nullptr = is_cpp && filter.is_enabled("modernize-use-nullptr");
  bool do_else_after_ret = filter.is_enabled("readability-else-after-return");
  bool do_redundant = filter.is_enabled("misc-redundant-expression");

  if (!do_braces && !do_semi && !do_macro && !do_clone &&
      !do_nullptr && !do_else_after_ret && !do_redundant) {
    return;
  }

  std::vector<Tok> code;
  std::vector<MacroDef> macros;
  code.reserve(count);
  partition_tokens(buf, tokens, count, code, macros);

  if (do_macro) {
    check_macro_parentheses(buf, macros, out_diags);
  }
  if (do_braces || do_semi || do_clone || do_else_after_ret) {
    check_control_flow(buf, code, do_braces, do_semi, do_clone, do_else_after_ret, out_diags);
  }
  if (do_nullptr) {
    check_use_nullptr(buf, code, out_diags);
  }
  if (do_redundant) {
    check_redundant_expression(buf, code, out_diags);
  }
}

}  // namespace edgtidy
