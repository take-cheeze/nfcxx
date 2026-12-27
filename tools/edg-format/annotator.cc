#include "annotator.h"

#include <stack>

namespace edgfmt {

namespace {

bool is_word_like(const FormatToken &t) {
  return t.is(EDG_TOK_IDENTIFIER) || t.is(EDG_TOK_NUMBER) ||
         t.is(EDG_TOK_STRING) || t.is(EDG_TOK_CHAR) ||
         t.is(EDG_TOK_HEADER_NAME);
}

bool is_assignment_op(const FormatToken &t) {
  return t.is(EDG_TOK_ASSIGN) || t.is(EDG_TOK_ASSIGN_OP);
}

bool is_comparison_op(const FormatToken &t) {
  return t.is(EDG_TOK_EQ_EQ) || t.is(EDG_TOK_EXCLAIM_EQ) ||
         t.is(EDG_TOK_LE) || t.is(EDG_TOK_GE) || t.is(EDG_TOK_SPACESHIP);
}

bool is_always_binary_op(const FormatToken &t) {
  return is_assignment_op(t) || is_comparison_op(t) ||
         t.is(EDG_TOK_SLASH) || t.is(EDG_TOK_PERCENT) ||
         t.is(EDG_TOK_PIPE) || t.is(EDG_TOK_PIPE_PIPE) ||
         t.is(EDG_TOK_CARET) || t.is(EDG_TOK_LT_LT) ||
         t.is(EDG_TOK_GT_GT);
}

bool is_expr_start_prev(const FormatToken &prev) {
  return prev.is(EDG_TOK_LPAREN) || prev.is(EDG_TOK_LBRACKET) ||
         prev.is(EDG_TOK_LBRACE) || prev.is(EDG_TOK_LSPLICE) ||
         prev.is(EDG_TOK_COMMA) || prev.is(EDG_TOK_SEMI) ||
         prev.is(EDG_TOK_COLON) || prev.is(EDG_TOK_QUESTION) ||
         prev.is(EDG_TOK_EXCLAIM) || prev.is(EDG_TOK_TILDE) ||
         prev.is(EDG_TOK_PLUS) || prev.is(EDG_TOK_MINUS) ||
         prev.is(EDG_TOK_STAR) || prev.is(EDG_TOK_AMP) ||
         prev.is(EDG_TOK_AMP_AMP) || prev.is(EDG_TOK_LT) ||
         prev.is(EDG_TOK_CUDA_OPEN) || prev.is(EDG_TOK_CARET_CARET) ||
         is_always_binary_op(prev) ||
         prev.is_text("return") || prev.is_text("case") ||
         prev.is_text("throw") || prev.is_text("co_return") ||
         prev.is_text("co_yield") || prev.is_text("co_await") ||
         prev.is_text("new") || prev.is_text("delete") ||
         prev.is_text("sizeof") || prev.is_text("alignof");
}

/* Heuristic: is `<` at `idx` the opener of a template argument/parameter list? */
int find_matching_template_closer(const std::vector<FormatToken> &toks, size_t open_idx) {
  if (open_idx == 0) return -1;
  const FormatToken &prev = toks[open_idx - 1];
  /* Must follow an identifier, `template`, `operator`, or a cast keyword */
  if (!prev.is(EDG_TOK_IDENTIFIER) && !prev.is(EDG_TOK_RSPLICE)) return -1;
  if (prev.is_keyword && !prev.is_text("template") &&
      !prev.is_text("static_cast") && !prev.is_text("reinterpret_cast") &&
      !prev.is_text("const_cast") && !prev.is_text("dynamic_cast") &&
      !prev.is_text("bit_cast") && !prev.is_text("typename")) {
    return -1;
  }
  /* Don't confuse `a < b` in `if (a < b)` unless followed by balanced `>` and
     template-like continuation (`::`, `(`, `{`, `,`, `>`, identifier, `*`, `&`, `;`). */
  int depth = 0;
  int paren_d = 0;
  for (size_t j = open_idx; j < toks.size(); j++) {
    const FormatToken &tk = toks[j];
    if (tk.is_comment) continue;
    if (tk.is(EDG_TOK_SEMI) || tk.is(EDG_TOK_LBRACE) || tk.is(EDG_TOK_RBRACE) ||
        tk.is(EDG_TOK_PIPE_PIPE) || tk.is(EDG_TOK_AMP_AMP)) {
      if (paren_d == 0) return -1;
    }
    if (tk.is(EDG_TOK_LPAREN) || tk.is(EDG_TOK_LBRACKET)) {
      paren_d++;
    } else if (tk.is(EDG_TOK_RPAREN) || tk.is(EDG_TOK_RBRACKET)) {
      if (paren_d == 0) return -1;
      paren_d--;
    } else if (paren_d == 0) {
      if (tk.is(EDG_TOK_LT)) {
        depth++;
      } else if (tk.is(EDG_TOK_GT)) {
        depth--;
        if (depth == 0) {
          /* Check what follows `>` */
          if (j + 1 >= toks.size()) return (int)j;
          const FormatToken &next = toks[j + 1];
          if (prev.is_text("template") || prev.is_text("static_cast") ||
              prev.is_text("reinterpret_cast") || prev.is_text("const_cast") ||
              prev.is_text("dynamic_cast")) {
            return (int)j;
          }
          if (next.is(EDG_TOK_COLON_COLON) || next.is(EDG_TOK_LPAREN) ||
              next.is(EDG_TOK_LBRACE) || next.is(EDG_TOK_SEMI) ||
              next.is(EDG_TOK_COMMA) || next.is(EDG_TOK_GT) ||
              next.is(EDG_TOK_RPAREN) || next.is(EDG_TOK_STAR) ||
              next.is(EDG_TOK_AMP) || next.is(EDG_TOK_AMP_AMP) ||
              next.is(EDG_TOK_ELLIPSIS) || next.is(EDG_TOK_ASSIGN) ||
              next.is(EDG_TOK_IDENTIFIER)) {
            /* Exclude `a < b && c > d` — already rejected by `&&` above,
               and exclude `x < 0` followed by nothing template-like. */
            if (j == open_idx + 1) return -1; /* empty `<>` only for template<> */
            return (int)j;
          }
          return -1;
        }
      } else if (tk.is(EDG_TOK_GT_GT)) {
        if (depth == 2) return (int)j;
        if (depth < 2) return -1;
        depth -= 2;
      }
    }
  }
  return -1;
}

bool looks_like_type_before_ptr(const std::vector<FormatToken> &toks, size_t idx) {
  if (idx == 0) return false;
  const FormatToken &prev = toks[idx - 1];
  if (prev.is_type_keyword) return true;
  if (prev.role == TokenRole::TemplateCloser) return true;
  if (prev.role == TokenRole::PointerOrReference) return true;
  if (prev.is(EDG_TOK_RSPLICE)) return true; /* [:R:]* */

  /* Check if `idx` is inside a parameter list or declaration:
     e.g., `Foo *x`, `Foo &x`, `const Foo *x`, `Foo *`, `(Foo *)x` */
  if (prev.is(EDG_TOK_IDENTIFIER) && !prev.is_keyword) {
    /* Look at what precedes `prev` */
    if (idx == 1) {
      /* `Foo *x;` at start of line */
      if (idx + 1 < toks.size()) {
        const FormatToken &next = toks[idx + 1];
        if (next.is(EDG_TOK_IDENTIFIER) || next.is(EDG_TOK_STAR) ||
            next.is(EDG_TOK_RPAREN) || next.is(EDG_TOK_COMMA) ||
            next.is(EDG_TOK_GT) || next.is_text("const") || next.is_text("volatile")) {
          return true;
        }
      }
    } else {
      const FormatToken &pp = toks[idx - 2];
      if (pp.is(EDG_TOK_LPAREN) || pp.is(EDG_TOK_COMMA) ||
          pp.is(EDG_TOK_LT) || pp.is(EDG_TOK_COLON_COLON) ||
          pp.is(EDG_TOK_ARROW) || pp.is_type_keyword) {
        /* If followed by `)`, `,`, `>`, `*`, `&`, `const`, or an identifier (not an operator/number) */
        if (idx + 1 < toks.size()) {
          const FormatToken &next = toks[idx + 1];
          if (next.is(EDG_TOK_RPAREN) || next.is(EDG_TOK_COMMA) ||
              next.is(EDG_TOK_GT) || next.is(EDG_TOK_STAR) ||
              next.is(EDG_TOK_AMP) || next.is(EDG_TOK_ELLIPSIS) ||
              next.is_text("const") || next.is_text("volatile") ||
              next.is_text("restrict") || next.is_text("__restrict") ||
              (next.is(EDG_TOK_IDENTIFIER) && !next.is_keyword)) {
            /* Distinguish `f(a * b)` vs `void f(Foo *b)` — if preceded by `(` or `,`
               and line starts with a type/keyword or prev starts with uppercase or ends with _t/_ptr */
            bool prev_typey = (!prev.text.empty() && std::isupper((unsigned char)prev.text[0])) ||
                              (prev.text.size() > 2 && prev.text.compare(prev.text.size() - 2, 2, "_t") == 0) ||
                              (prev.text.size() > 4 && prev.text.compare(prev.text.size() - 4, 4, "_ptr") == 0) ||
                              pp.is_type_keyword || pp.is(EDG_TOK_COLON_COLON) ||
                              pp.is(EDG_TOK_ARROW);
            if (prev_typey || next.is(EDG_TOK_RPAREN) || next.is(EDG_TOK_COMMA) ||
                next.is(EDG_TOK_GT) || next.is(EDG_TOK_STAR) || next.is_text("const")) {
              return true;
            }
          }
        }
      }
    }
  }
  return false;
}

/* Is the `{` at `open` a braced initializer (`T{1}`), not a type or function body? */
bool is_braced_list(const std::vector<FormatToken> &toks, size_t open) {
  for (size_t k = 0; k < open; k++) {
    if (toks[k].is_text("struct") || toks[k].is_text("class") || toks[k].is_text("union") ||
        toks[k].is_text("enum") || toks[k].is_text("namespace") || toks[k].is_text("->")) {
      return false;
    }
  }
  for (size_t k = open + 1; k < toks.size(); k++) {
    if (toks[k].is(EDG_TOK_RBRACE)) return true;
  }
  return false;
}

} // namespace

void annotate_line(UnwrappedLine &line, const FormatStyle &style) {
  auto &toks = line.tokens;
  const size_t n = toks.size();
  if (n == 0) return;

  /* Pass 1: match parens/brackets/braces/splices/angles and identify attributes & casts */
  std::stack<size_t> paren_stack;
  std::stack<size_t> bracket_stack;
  for (size_t i = 0; i < n; i++) {
    auto &t = toks[i];
    if (t.is_comment) continue;

    if (t.is(EDG_TOK_LPAREN)) {
      if (i > 0 && toks[i - 1].is_control_keyword) {
        t.role = TokenRole::ControlLParen;
      } else if (i > 0 && (toks[i - 1].is(EDG_TOK_IDENTIFIER) && !toks[i - 1].is_keyword)) {
        t.role = TokenRole::FunctionCallLParen;
      }
      paren_stack.push(i);
    } else if (t.is(EDG_TOK_RPAREN)) {
      if (!paren_stack.empty()) {
        size_t open = paren_stack.top();
        paren_stack.pop();
        toks[open].matching_index = (int)i;
        t.matching_index = (int)open;

        /* Detect C-style cast: `(type)` followed by an expression start */
        bool looks_cast = (i > open + 1) && (open == 0 || is_expr_start_prev(toks[open - 1]) ||
                                             toks[open - 1].role == TokenRole::CStyleCastRParen);
        if (looks_cast && i + 1 < n) {
          const FormatToken &after = toks[i + 1];
          bool after_expr = is_word_like(after) || after.is(EDG_TOK_LPAREN) ||
                            after.is(EDG_TOK_STAR) || after.is(EDG_TOK_AMP) ||
                            after.is(EDG_TOK_MINUS) || after.is(EDG_TOK_TILDE) ||
                            after.is(EDG_TOK_EXCLAIM);
          bool inside_type = true;
          for (size_t k = open + 1; k < i; k++) {
            const auto &m = toks[k];
            if (!(m.is_type_keyword || m.is(EDG_TOK_IDENTIFIER) ||
                  m.is(EDG_TOK_STAR) || m.is(EDG_TOK_AMP) ||
                  m.is(EDG_TOK_COLON_COLON) || m.is(EDG_TOK_LT) || m.is(EDG_TOK_GT))) {
              inside_type = false;
              break;
            }
          }
          bool has_type_kw = false;
          for (size_t k = open + 1; k < i; k++) {
            if (toks[k].is_type_keyword || toks[k].is(EDG_TOK_STAR)) {
              has_type_kw = true;
              break;
            }
          }
          if (after_expr && inside_type && has_type_kw) {
            toks[open].role = TokenRole::CStyleCastLParen;
            t.role = TokenRole::CStyleCastRParen;
          }
        }
      }
    } else if (t.is(EDG_TOK_LBRACKET)) {
      if (i + 1 < n && toks[i + 1].is(EDG_TOK_LBRACKET)) {
        t.role = TokenRole::AttributeLBracket;
        toks[i + 1].role = TokenRole::AttributeLBracket;
      }
      bracket_stack.push(i);
    } else if (t.is(EDG_TOK_RBRACKET)) {
      if (!bracket_stack.empty()) {
        size_t open = bracket_stack.top();
        bracket_stack.pop();
        toks[open].matching_index = (int)i;
        t.matching_index = (int)open;
        if (toks[open].role == TokenRole::AttributeLBracket) {
          t.role = TokenRole::AttributeRBracket;
        }
      }
    } else if (t.is(EDG_TOK_LT) && t.role == TokenRole::Unknown && !line.is_pp_directive) {
      int close = find_matching_template_closer(toks, i);
      if (close >= 0) {
        t.role = TokenRole::TemplateOpener;
        t.matching_index = close;
        if (toks[(size_t)close].is(EDG_TOK_GT)) {
          toks[(size_t)close].role = TokenRole::TemplateCloser;
          toks[(size_t)close].matching_index = (int)i;
        }
      }
    }
  }

  /* Pass 2: classify *, &, &&, +, -, !, ~, ^^, :, -> */
  int ternary_depth = 0;
  for (size_t i = 0; i < n; i++) {
    auto &t = toks[i];
    if (t.is_comment) continue;

    if (t.is(EDG_TOK_CARET_CARET) || t.is(EDG_TOK_TILDE) || t.is(EDG_TOK_EXCLAIM)) {
      t.role = TokenRole::UnaryOperator;
      continue;
    }

    if (t.is(EDG_TOK_PLUS) || t.is(EDG_TOK_MINUS)) {
      if (i == 0 || is_expr_start_prev(toks[i - 1]) ||
          toks[i - 1].role == TokenRole::CStyleCastRParen) {
        t.role = TokenRole::UnaryOperator;
      } else {
        t.role = TokenRole::BinaryOperator;
      }
      continue;
    }

    if (t.is(EDG_TOK_STAR) || t.is(EDG_TOK_AMP) || t.is(EDG_TOK_AMP_AMP)) {
      if (i == 0 || is_expr_start_prev(toks[i - 1]) ||
          toks[i - 1].role == TokenRole::CStyleCastRParen) {
        t.role = TokenRole::UnaryOperator;
      } else if (looks_like_type_before_ptr(toks, i)) {
        t.role = TokenRole::PointerOrReference;
      } else {
        t.role = TokenRole::BinaryOperator;
      }
      continue;
    }

    if (t.is(EDG_TOK_ARROW)) {
      if (i > 0 && (toks[i - 1].is(EDG_TOK_RPAREN) || toks[i - 1].is_text("const") ||
                    toks[i - 1].is_text("noexcept") || toks[i - 1].is_text("override"))) {
        t.role = TokenRole::TrailingReturnArrow;
      }
      continue;
    }

    if (t.is(EDG_TOK_QUESTION)) {
      t.role = TokenRole::ConditionalExpr;
      ternary_depth++;
      continue;
    }

    if (t.is(EDG_TOK_COLON)) {
      if (line.is_access_modifier || line.is_case_or_default ||
          (i == 1 && toks[0].is(EDG_TOK_IDENTIFIER) && i + 1 == n)) {
        t.role = TokenRole::LabelColon;
      } else if (ternary_depth > 0) {
        t.role = TokenRole::ConditionalExpr;
        ternary_depth--;
      } else if (i > 0 && toks[0].is_text("for")) {
        t.role = TokenRole::RangeBasedForColon;
      } else if (i > 0 && (toks[i - 1].is(EDG_TOK_RPAREN) || toks[i - 1].is_text("noexcept"))) {
        t.role = TokenRole::CtorInitializerColon;
      } else if (i > 0 && i + 1 < n && toks[i + 1].is(EDG_TOK_NUMBER) &&
                 toks[i - 1].is(EDG_TOK_IDENTIFIER)) {
        t.role = TokenRole::BitFieldColon;
      } else {
        t.role = TokenRole::InheritanceColon;
      }
      continue;
    }

    if (is_always_binary_op(t) ||
        (t.is(EDG_TOK_LT) && t.role != TokenRole::TemplateOpener) ||
        (t.is(EDG_TOK_GT) && t.role != TokenRole::TemplateCloser)) {
      t.role = TokenRole::BinaryOperator;
    }
  }

  /* Pass 3: compute SpaceRequiredBefore, CanBreakBefore, MustBreakBefore, SplitPenalty */
  for (size_t i = 0; i < n; i++) {
    auto &cur = toks[i];
    if (i == 0) {
      cur.space_required_before = false;
      cur.can_break_before = false;
      continue;
    }
    const auto &prev = toks[i - 1];

    /* Special handling for preprocessor directives */
    if (line.is_pp_directive) {
      if (prev.is(EDG_TOK_SHARP) && i == 1) {
        cur.space_required_before = false;
      } else if (line.is_define && i == 3 && cur.is(EDG_TOK_LPAREN) && !cur.had_space_before) {
        /* Function-like macro `#define FOO(x)` MUST NOT have a space before `(`! */
        cur.space_required_before = false;
      } else if (line.is_define) {
        /* Inside `#define`, preserve original adjacency for macro pasting/calls */
        cur.space_required_before = cur.had_space_before;
      } else if (cur.is_comment) {
        cur.space_required_before = true;
      } else if (prev.is(EDG_TOK_LPAREN) || cur.is(EDG_TOK_RPAREN) ||
                 cur.is(EDG_TOK_COMMA) || prev.is(EDG_TOK_EXCLAIM)) {
        cur.space_required_before = false;
      } else if (cur.is(EDG_TOK_LPAREN) && prev.is(EDG_TOK_IDENTIFIER) &&
                 !prev.is_text("if") && !prev.is_text("elif")) {
        cur.space_required_before = false;
      } else {
        cur.space_required_before = true;
      }
      cur.can_break_before = false;
      continue;
    }

    /* Comments */
    if (cur.is_comment) {
      cur.space_required_before = true;
      cur.can_break_before = false;
      continue;
    }
    if (prev.is_comment) {
      bool no_space = (prev.role == TokenRole::BlockComment) &&
                      (cur.is(EDG_TOK_COMMA) || cur.is(EDG_TOK_SEMI) ||
                       cur.is(EDG_TOK_RPAREN) || cur.is(EDG_TOK_RBRACKET));
      cur.space_required_before = !no_space;
      cur.can_break_before = (prev.role == TokenRole::BlockComment);
      cur.must_break_before = (prev.role == TokenRole::LineComment);
      continue;
    }

    /* Default spacing rules */
    bool sp = true;

    /* No space before `;`, `,`, `.`, `->`, `.*`, `->*`, `::`, `)`, `]`, `:]`, `>>>` */
    if (cur.is(EDG_TOK_SEMI) || cur.is(EDG_TOK_COMMA) ||
        cur.is(EDG_TOK_DOT) || cur.is(EDG_TOK_DOT_STAR) ||
        cur.is(EDG_TOK_ARROW_STAR) || cur.is(EDG_TOK_COLON_COLON) ||
        cur.is(EDG_TOK_RSPLICE) || cur.is(EDG_TOK_CUDA_CLOSE)) {
      sp = false;
    }
    if (cur.is(EDG_TOK_ARROW)) {
      sp = (cur.role == TokenRole::TrailingReturnArrow);
    }
    if (prev.is(EDG_TOK_ARROW)) {
      sp = (prev.role == TokenRole::TrailingReturnArrow);
    }
    if (cur.is(EDG_TOK_RPAREN)) {
      sp = prev.is(EDG_TOK_LPAREN) ? style.space_in_empty_parentheses
                                   : style.spaces_in_parentheses;
    }
    if (prev.is(EDG_TOK_LPAREN)) {
      sp = cur.is(EDG_TOK_RPAREN) ? style.space_in_empty_parentheses
                                  : style.spaces_in_parentheses;
    }
    if (cur.is(EDG_TOK_RBRACKET) || prev.is(EDG_TOK_LBRACKET) ||
        prev.is(EDG_TOK_LSPLICE) || prev.is(EDG_TOK_CUDA_OPEN)) {
      sp = false;
    }
    if (cur.is(EDG_TOK_LBRACKET)) {
      sp = prev.is_text("return") || prev.is_text("co_return") ||
           prev.is(EDG_TOK_COMMA) || prev.is(EDG_TOK_ASSIGN) ||
           is_always_binary_op(prev);
      if (prev.is(EDG_TOK_LBRACKET) && cur.role == TokenRole::AttributeLBracket) sp = false;
    }
    if (cur.is(EDG_TOK_CUDA_OPEN)) {
      sp = false;
    }
    /* No space after `.`, `.*`, `->*`, `::`, unary ops (`!`, `~`, `^^`, unary `+`/`-`/`*`/`&`) */
    if (prev.is(EDG_TOK_DOT) || prev.is(EDG_TOK_DOT_STAR) ||
        prev.is(EDG_TOK_ARROW_STAR) || prev.is(EDG_TOK_COLON_COLON) ||
        prev.role == TokenRole::UnaryOperator) {
      sp = false;
    }
    /* Space before `::` only after keywords/operators/punctuation that require it */
    if (cur.is(EDG_TOK_COLON_COLON)) {
      if (prev.is_keyword || is_always_binary_op(prev) || prev.is(EDG_TOK_COMMA) ||
          prev.is(EDG_TOK_COLON) || prev.is(EDG_TOK_QUESTION)) {
        sp = true;
      }
    }
    /* `++` / `--` */
    if ((cur.is(EDG_TOK_PLUS_PLUS) || cur.is(EDG_TOK_MINUS_MINUS)) &&
        (prev.is(EDG_TOK_IDENTIFIER) || prev.is(EDG_TOK_RPAREN) || prev.is(EDG_TOK_RBRACKET))) {
      sp = false;
    }
    if ((prev.is(EDG_TOK_PLUS_PLUS) || prev.is(EDG_TOK_MINUS_MINUS)) &&
        (cur.is(EDG_TOK_IDENTIFIER) || cur.is(EDG_TOK_LPAREN) || cur.is(EDG_TOK_STAR))) {
      sp = false;
    }
    /* `(` spacing */
    if (cur.is(EDG_TOK_LPAREN)) {
      if (prev.is(EDG_TOK_LPAREN) || prev.is(EDG_TOK_LBRACKET) ||
          prev.is(EDG_TOK_COLON_COLON) || prev.is(EDG_TOK_DOT) ||
          prev.is(EDG_TOK_ARROW) || prev.is(EDG_TOK_CUDA_CLOSE) ||
          prev.role == TokenRole::UnaryOperator ||
          prev.role == TokenRole::TemplateCloser) {
        sp = false;
      } else if (prev.is_control_keyword || prev.is_text("return") ||
                 prev.is_text("co_return") || prev.is_text("case") ||
                 prev.is_text("throw") || prev.is_text("delete") ||
                 prev.is_text("new")) {
        sp = (style.space_before_parens != SpaceBeforeParensStyle::Never);
      } else if (prev.is(EDG_TOK_IDENTIFIER)) {
        sp = (style.space_before_parens == SpaceBeforeParensStyle::Always);
      }
    }
    /* C-style cast `(int)x` */
    if (prev.role == TokenRole::CStyleCastRParen) {
      sp = style.space_after_c_style_cast;
    }
    /* Template `< ... >` */
    if (cur.role == TokenRole::TemplateOpener) {
      sp = prev.is_text("template");
    }
    if (prev.role == TokenRole::TemplateOpener) {
      sp = style.spaces_in_angles;
    }
    if (cur.role == TokenRole::TemplateCloser) {
      sp = style.spaces_in_angles;
    }
    /* Pointer / reference alignment (`int *x` vs `int* x` vs `int * x`) */
    if (cur.role == TokenRole::PointerOrReference) {
      if (prev.role == TokenRole::PointerOrReference || prev.is(EDG_TOK_LPAREN)) {
        sp = false;
      } else {
        sp = (style.pointer_alignment != PointerAlignmentStyle::Left);
      }
    }
    if (prev.role == TokenRole::PointerOrReference) {
      if (cur.role == TokenRole::PointerOrReference ||
          cur.is(EDG_TOK_RPAREN) || cur.is(EDG_TOK_COMMA) ||
          cur.is(EDG_TOK_SEMI) || cur.is(EDG_TOK_GT) ||
          cur.is(EDG_TOK_LPAREN) || cur.is(EDG_TOK_LBRACKET)) {
        sp = false;
      } else {
        sp = (style.pointer_alignment != PointerAlignmentStyle::Right);
      }
    }
    /* Labels `foo:`, `public:`, `case X:` */
    if (cur.role == TokenRole::LabelColon) {
      sp = false;
    }
    /* Configurable spacing */
    if (prev.is(EDG_TOK_EXCLAIM) && style.space_after_logical_not) sp = true;
    if (cur.is(EDG_TOK_LPAREN) && prev.is(EDG_TOK_RBRACKET) &&
        prev.role != TokenRole::AttributeRBracket) {
      sp = false; /* `[](int x)`, `table[i](x)` */
    }
    if (cur.role == TokenRole::TemplateOpener && prev.is_text("template")) {
      sp = style.space_after_template_keyword;
    }
    if (is_assignment_op(cur) && !prev.is_text("operator") &&
        prev.role != TokenRole::AttributeLBracket && prev.role != TokenRole::PointerOrReference &&
        !prev.is(EDG_TOK_LBRACKET)) {
      sp = style.space_before_assignment_operators;
    }
    if (cur.role == TokenRole::LabelColon && line.is_case_or_default) {
      sp = style.space_before_case_colon;
    }
    if (cur.role == TokenRole::CtorInitializerColon) sp = style.space_before_ctor_initializer_colon;
    if (cur.role == TokenRole::InheritanceColon && !toks[0].is_text("enum")) {
      sp = style.space_before_inheritance_colon;
    }
    if (cur.role == TokenRole::RangeBasedForColon) sp = style.space_before_range_based_for_loop_colon;
    if (cur.role == TokenRole::BitFieldColon) {
      sp = style.bit_field_colon_spacing == BitFieldColonStyle::Both ||
           style.bit_field_colon_spacing == BitFieldColonStyle::Before;
    }
    if (prev.role == TokenRole::BitFieldColon) {
      sp = style.bit_field_colon_spacing == BitFieldColonStyle::Both ||
           style.bit_field_colon_spacing == BitFieldColonStyle::After;
    }
    if (style.spaces_in_square_brackets) {
      /* Subscripts and array bounds only, not attributes, lambdas or `[]`. */
      if (prev.is(EDG_TOK_LBRACKET) && !cur.is(EDG_TOK_RBRACKET) && !cur.is(EDG_TOK_LBRACKET) &&
          prev.role != TokenRole::AttributeLBracket) {
        sp = true;
      }
      if (cur.is(EDG_TOK_RBRACKET) && !prev.is(EDG_TOK_LBRACKET) && !prev.is(EDG_TOK_RBRACKET) &&
          cur.role != TokenRole::AttributeRBracket) {
        sp = true;
      }
    }
    if (cur.is(EDG_TOK_LBRACE) && style.cpp11_braced_list_style &&
        ((prev.is(EDG_TOK_IDENTIFIER) && !prev.is_keyword) || prev.role == TokenRole::TemplateCloser) &&
        is_braced_list(toks, i)) {
      sp = style.space_before_cpp11_braced_list;
    }
    /* Inline `{` / `}` */
    if (prev.is(EDG_TOK_LBRACE) && cur.is(EDG_TOK_RBRACE)) {
      sp = style.space_in_empty_block;
    } else if (style.cpp11_braced_list_style &&
               (prev.is(EDG_TOK_LBRACE) || cur.is(EDG_TOK_RBRACE))) {
      sp = false;
    }
    /* Ellipsis `...` */
    if (cur.is(EDG_TOK_ELLIPSIS) &&
        (prev.is(EDG_TOK_IDENTIFIER) || prev.is(EDG_TOK_STAR) || prev.is(EDG_TOK_AMP))) {
      sp = false;
    }
    /* `operator+`, `operator()`, `operator[]` */
    if (prev.is_text("operator") && !cur.is(EDG_TOK_IDENTIFIER)) {
      sp = false;
    }
    /* `[[=attr]]` C++26 reflection annotation */
    if (prev.role == TokenRole::AttributeLBracket && cur.is(EDG_TOK_ASSIGN)) {
      sp = false;
    }
    if (i >= 2 && toks[i - 2].role == TokenRole::AttributeLBracket && prev.is(EDG_TOK_ASSIGN)) {
      sp = false;
    }

    cur.space_required_before = sp;

    /* Breakability & split penalties for the line-wrapping solver */
    bool can_break = false;
    int penalty = 100;

    if (prev.is(EDG_TOK_COMMA)) {
      can_break = true;
      penalty = 20;
    } else if (prev.is(EDG_TOK_SEMI)) {
      can_break = true;
      penalty = 15;
    } else if (prev.is(EDG_TOK_LPAREN) || prev.is(EDG_TOK_LBRACKET)) {
      can_break = true;
      penalty = 35;
    } else if (cur.role == TokenRole::BinaryOperator || prev.role == TokenRole::BinaryOperator) {
      bool break_before_op = false;
      if (style.break_before_binary_operators == BinaryOperatorBreakStyle::All) {
        break_before_op = true;
      } else if (style.break_before_binary_operators == BinaryOperatorBreakStyle::NonAssignment) {
        break_before_op = !is_assignment_op(cur.role == TokenRole::BinaryOperator ? cur : prev);
      }
      if (break_before_op && cur.role == TokenRole::BinaryOperator) {
        can_break = true;
        penalty = is_assignment_op(cur) ? 25 : 30;
      } else if (!break_before_op && prev.role == TokenRole::BinaryOperator) {
        can_break = true;
        penalty = is_assignment_op(prev) ? 25 : 30;
      }
    } else if (cur.is(EDG_TOK_QUESTION) || cur.role == TokenRole::ConditionalExpr) {
      can_break = true;
      penalty = style.break_before_ternary_operators ? 35 : 150;
    } else if (prev.role == TokenRole::ConditionalExpr && !cur.is(EDG_TOK_LBRACE)) {
      can_break = true;
      penalty = style.break_before_ternary_operators ? 150 : 35;
    } else if (prev.is(EDG_TOK_STRING) && cur.is(EDG_TOK_STRING)) {
      can_break = true;
      penalty = 15;
    } else if (cur.is(EDG_TOK_LBRACE)) {
      can_break = false;
    } else if (sp) {
      can_break = true;
      penalty = 120;
    }

    cur.can_break_before = can_break;
    cur.split_penalty = penalty;
  }

  /* A comment the source put on its own line keeps it, and nothing may ever
     follow a line comment: the statement after a `GUARD({` or `CASE(x)` with no
     `;` would otherwise be pulled up behind it. */
  for (size_t i = 1; i < n; i++) {
    const bool own_line = toks[i].is_comment && toks[i].is_first_on_line;
    if (own_line || toks[i - 1].role == TokenRole::LineComment) {
      toks[i].must_break_before = true;
      toks[i].space_required_before = true;
    }
  }
}

} // namespace edgfmt
