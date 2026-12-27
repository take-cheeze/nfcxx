#include "unwrapped_line.h"

#include <algorithm>

namespace edgfmt {

namespace {

enum class ScopeKind {
  Block,      /* function body, if/for/while/try/etc. */
  Record,     /* struct/class/union/enum */
  Namespace,  /* namespace / extern "C" */
  Switch,     /* switch (...) { ... } */
  Initializer /* = { ... } or { ... } expression/aggregate */
};

struct ScopeFrame {
  ScopeKind kind = ScopeKind::Block;
  bool indented = true;
  bool in_case_body = false;
  bool is_enum = false;
  bool is_extern_c = false;
  std::string namespace_name;
  size_t open_emitted_lines = 0;
};

struct PPBranchFrame {
  std::vector<ScopeFrame> entry_scopes;
  int entry_level = 0;
  std::vector<ScopeFrame> best_scopes;
  int best_level = 0;
  bool has_branch = false;
};

class UnwrappedLineBuilder {
public:
  UnwrappedLineBuilder(const std::string &src,
                       const std::vector<FormatToken> &tokens,
                       const FormatStyle &style)
      : src_(src), tokens_(tokens), style_(style) {}

  std::vector<UnwrappedLine> run() {
    size_t i = 0;
    size_t n = tokens_.size();
    while (i < n) {
      const FormatToken &t = tokens_[i];

      /* Handle clang-format off ... on verbatim regions */
      if (t.is_comment && check_clang_format_toggle(t.text) == 1) {
        flush_line();
        size_t region_start = t.offset;
        /* Back up to start of line so leading indent of the off-comment is kept */
        while (region_start > 0 && src_[region_start - 1] != '\n') region_start--;
        int empty_before = compute_empty_lines_before(t);
        i++;
        size_t region_end = src_.size();
        while (i < n) {
          if (tokens_[i].is_comment && check_clang_format_toggle(tokens_[i].text) == -1) {
            region_end = tokens_[i].offset + tokens_[i].length;
            i++;
            break;
          }
          i++;
        }
        UnwrappedLine vl;
        vl.is_verbatim = true;
        vl.empty_lines_before = empty_before;
        vl.verbatim_text = src_.substr(region_start, region_end - region_start);
        lines_.push_back(std::move(vl));
        continue;
      }

      /* Preprocessor directive: `#` at start of line (not preceded by `\` continuation) */
      if (t.is(EDG_TOK_SHARP) && t.is_first_on_line && !t.is_escaped_newline_before) {
        flush_line();
        i = parse_pp_directive(i);
        continue;
      }

      /* Standalone comment line */
      if (t.is_comment && t.is_first_on_line && cur_.tokens.empty()) {
        UnwrappedLine cl;
        cl.level = current_level();
        cl.empty_lines_before = compute_empty_lines_before(t);
        cl.is_comment_only = true;
        cl.tokens.push_back(t);
        set_line_span(cl);
        lines_.push_back(std::move(cl));
        i++;
        continue;
      }

      /* Statement-like macro without semicolon (e.g. BEGIN_EDG_NAMESPACE,
         USING_NAMESPACE_EDG, or user-configured StatementMacros) */
      if (paren_depth_ == 0 && cur_.tokens.empty() &&
          t.is(EDG_TOK_IDENTIFIER) && !t.is_keyword &&
          is_statement_macro_at(i)) {
        cur_.level = current_level();
        cur_.empty_lines_before = compute_empty_lines_before(t);
        cur_.tokens.push_back(t);
        i++;
        /* Optional macro argument list `MACRO(...)` on the same statement */
        if (i < n && tokens_[i].is(EDG_TOK_LPAREN) && !tokens_[i].is_first_on_line) {
          int d = 0;
          while (i < n) {
            if (tokens_[i].is(EDG_TOK_LPAREN)) d++;
            else if (tokens_[i].is(EDG_TOK_RPAREN)) d--;
            cur_.tokens.push_back(tokens_[i]);
            i++;
            if (d == 0) break;
          }
        }
        /* If followed by `;`, consume it too */
        if (i < n && tokens_[i].is(EDG_TOK_SEMI)) {
          cur_.tokens.push_back(tokens_[i]);
          i++;
        }
        attach_trailing_comment(i);
        flush_line();
        continue;
      }

      /* Trailing comment on the just-flushed line (same physical line) */
      if (t.is_comment && !t.is_first_on_line && cur_.tokens.empty() && !lines_.empty() &&
          !lines_.back().is_verbatim && !lines_.back().tokens.empty() &&
          lines_.back().tokens.back().end_line == t.line) {
        lines_.back().tokens.push_back(t);
        i++;
        continue;
      }

      /* Start a new line if cur_ is empty */
      if (cur_.tokens.empty()) {
        cur_.level = current_level();
        cur_.empty_lines_before = compute_empty_lines_before(t);
        cur_.is_initializer_item = in_initializer_scope() || in_enum_scope();
      }

      /* Track paren/bracket nesting inside the current unwrapped line */
      if (t.is(EDG_TOK_LPAREN) || t.is(EDG_TOK_LBRACKET) || t.is(EDG_TOK_LSPLICE)) {
        paren_depth_++;
        cur_.tokens.push_back(t);
        i++;
        continue;
      }
      if (t.is(EDG_TOK_RPAREN) || t.is(EDG_TOK_RBRACKET) || t.is(EDG_TOK_RSPLICE)) {
        if (paren_depth_ > 0) paren_depth_--;
        cur_.tokens.push_back(t);
        i++;
        continue;
      }

      /* Semicolon ends statement when not inside (...) or [...] */
      if (t.is(EDG_TOK_SEMI) && paren_depth_ == 0) {
        cur_.tokens.push_back(t);
        i++;
        attach_trailing_comment(i);
        flush_line();
        continue;
      }

      /* Inside a multi-line initializer table `{ row1, row2, ... }` or multi-line
         enum `{ A, B, ... }`, break after `,` when the next token was on a new
         physical line (preserves table rows and enumerator lines). */
      if (t.is(EDG_TOK_COMMA) && paren_depth_ == 0 &&
          (in_initializer_scope() || in_enum_scope())) {
        cur_.tokens.push_back(t);
        i++;
        attach_trailing_comment(i);
        if (i < n && (tokens_[i].is_first_on_line || tokens_[i].is(EDG_TOK_RBRACE))) {
          flush_line();
        }
        continue;
      }

      /* Access specifiers: `public:`, `private:`, `protected:` inside a record */
      if (t.is_access_specifier && paren_depth_ == 0 && cur_.tokens.empty() &&
          i + 1 < n && tokens_[i + 1].is(EDG_TOK_COLON)) {
        cur_.level = current_level();
        cur_.empty_lines_before = compute_empty_lines_before(t);
        cur_.is_access_modifier = true;
        cur_.tokens.push_back(t);
        cur_.tokens.push_back(tokens_[i + 1]);
        i += 2;
        attach_trailing_comment(i);
        flush_line();
        continue;
      }

      /* `case ...:` or `default:` inside a switch */
      if (paren_depth_ == 0 && cur_.tokens.empty() &&
          (t.is_text("case") || t.is_text("default")) &&
          in_switch_scope()) {
        /* Exit previous case body indent if active */
        if (scopes_.back().in_case_body) {
          scopes_.back().in_case_body = false;
        }
        cur_.level = current_level();
        cur_.empty_lines_before = compute_empty_lines_before(t);
        cur_.is_case_or_default = true;
        int local_depth = 0;
        while (i < n) {
          const FormatToken &ct = tokens_[i];
          cur_.tokens.push_back(ct);
          if (ct.is(EDG_TOK_LPAREN) || ct.is(EDG_TOK_LBRACKET)) local_depth++;
          else if ((ct.is(EDG_TOK_RPAREN) || ct.is(EDG_TOK_RBRACKET)) && local_depth > 0)
            local_depth--;
          i++;
          if (ct.is(EDG_TOK_COLON) && local_depth == 0) break;
          if (ct.is(EDG_TOK_SEMI) || ct.is(EDG_TOK_LBRACE) || ct.is(EDG_TOK_RBRACE)) break;
        }
        attach_trailing_comment(i);
        flush_line();
        scopes_.back().in_case_body = true;
        continue;
      }

      /* Opening brace `{` */
      if (t.is(EDG_TOK_LBRACE)) {
        /* Check if this is an inline braced initializer or expression `{ ... }`
           (e.g., `int x = {1, 2};`, `return {a, b};`, `foo({1, 2})`, or inside parens).
           Nested `{ ... }` inside a multi-line initializer table row also stays inline. */
        if (paren_depth_ > 0 || in_initializer_scope() || is_inline_braced_initializer(i)) {
          cur_.tokens.push_back(t);
          i++;
          int brace_d = 1;
          while (i < n && brace_d > 0) {
            if (tokens_[i].is(EDG_TOK_LBRACE)) brace_d++;
            else if (tokens_[i].is(EDG_TOK_RBRACE)) brace_d--;
            cur_.tokens.push_back(tokens_[i]);
            i++;
          }
          continue;
        }

        ScopeKind sk = classify_brace_scope(i);
        bool break_before = should_break_before_brace(sk);
        bool is_enum = (sk == ScopeKind::Record) && is_enum_header();
        bool is_extern_c = (sk == ScopeKind::Namespace) && is_extern_c_header();
        std::string ns_name =
            (sk == ScopeKind::Namespace && !is_extern_c) ? extract_namespace_name() : "";

        /* Check if this is a short/empty block `{}` that can stay on one line */
        if (i + 1 < n && tokens_[i + 1].is(EDG_TOK_RBRACE) &&
            sk != ScopeKind::Namespace) {
          bool allow_empty =
              (style_.allow_short_blocks_on_a_single_line != ShortBlockStyle::Never) ||
              (style_.allow_short_functions_on_a_single_line != ShortFunctionStyle::None);
          if (allow_empty && !break_before) {
            cur_.tokens.push_back(t);
            cur_.tokens.push_back(tokens_[i + 1]);
            i += 2;
            /* If followed by `;` (e.g. `struct Foo {};`), keep `;` on the same line */
            if (i < n && tokens_[i].is(EDG_TOK_SEMI)) {
              cur_.tokens.push_back(tokens_[i]);
              i++;
            }
            attach_trailing_comment(i);
            flush_line();
            continue;
          }
        }

        if (break_before && !cur_.tokens.empty()) {
          attach_trailing_comment(i);
          flush_line();
          cur_.level = current_level();
          cur_.empty_lines_before = 0;
        }
        cur_.tokens.push_back(t);
        i++;
        attach_trailing_comment(i);
        flush_line();

        ScopeFrame sf;
        sf.kind = sk;
        sf.indented = should_indent_scope(sk);
        sf.is_enum = is_enum;
        sf.is_extern_c = is_extern_c;
        sf.namespace_name = std::move(ns_name);
        sf.open_emitted_lines = lines_.size();
        scopes_.push_back(std::move(sf));
        continue;
      }

      /* Closing brace `}` */
      if (t.is(EDG_TOK_RBRACE) && paren_depth_ == 0) {
        if (!cur_.tokens.empty()) {
          flush_line();
        }
        ScopeFrame popped_frame;
        if (!scopes_.empty()) {
          popped_frame = std::move(scopes_.back());
          scopes_.pop_back();
        }
        ScopeKind popped_kind = popped_frame.kind;
        cur_.level = current_level();
        cur_.empty_lines_before = compute_empty_lines_before(t);
        cur_.tokens.push_back(t);
        i++;

        /* Attach trailing `;` (e.g. `};` for struct/class/enum/array) or `else` / `catch` / `while` */
        if (i < n && tokens_[i].is(EDG_TOK_SEMI)) {
          cur_.tokens.push_back(tokens_[i]);
          i++;
          attach_trailing_comment(i);
          flush_line();
          continue;
        }
        if (i < n && !tokens_[i].is_comment &&
            (tokens_[i].is_text("else") || tokens_[i].is_text("catch") ||
             tokens_[i].is_text("while"))) {
          bool break_before_else =
              (style_.break_before_braces == BraceBreakingStyle::Allman ||
               style_.break_before_braces == BraceBreakingStyle::Stroustrup ||
               style_.break_before_braces == BraceBreakingStyle::GNU);
          if (break_before_else) {
            attach_trailing_comment(i);
            flush_line();
          }
          continue;
        }
        /* Struct/typedef declarator after `}` like `} Foo;` or `} name_t;` */
        if (popped_kind == ScopeKind::Record && i < n && !tokens_[i].is_comment &&
            !is_statement_macro_at(i) &&
            ((tokens_[i].is(EDG_TOK_IDENTIFIER) && !tokens_[i].is_keyword) ||
             tokens_[i].is(EDG_TOK_STAR) || tokens_[i].is(EDG_TOK_COMMA))) {
          continue;
        }
        attach_trailing_comment(i);
        /* FixNamespaceComments: append `// namespace <name>` on multi-line namespace `}` */
        if (style_.fix_namespace_comments &&
            popped_kind == ScopeKind::Namespace && !popped_frame.is_extern_c &&
            lines_.size() > popped_frame.open_emitted_lines &&
            !cur_.tokens.empty() && !cur_.tokens.back().is_comment) {
          FormatToken cmt;
          cmt.kind = EDG_TOK_UNKNOWN;
          cmt.role = TokenRole::LineComment;
          cmt.is_comment = true;
          cmt.is_trailing_comment = true;
          cmt.text = popped_frame.namespace_name.empty()
                         ? "// namespace"
                         : ("// namespace " + popped_frame.namespace_name);
          cmt.line = t.line;
          cmt.end_line = t.line;
          cur_.tokens.push_back(std::move(cmt));
        }
        flush_line();
        continue;
      }

      /* `else` or `do` followed by a statement on the next line */
      if (paren_depth_ == 0 && (t.is_text("else") || t.is_text("do")) &&
          i + 1 < n && !tokens_[i + 1].is(EDG_TOK_LBRACE) &&
          !(t.is_text("else") && tokens_[i + 1].is_text("if"))) {
        cur_.tokens.push_back(t);
        i++;
        attach_trailing_comment(i);
        flush_line();
        continue;
      }

      /* `template <...>` header on its own line */
      if (paren_depth_ == 0 && cur_.tokens.empty() && t.is_text("template") &&
          i + 1 < n && tokens_[i + 1].is(EDG_TOK_LT)) {
        cur_.tokens.push_back(t);
        i++;
        int angle_d = 0;
        while (i < n) {
          const FormatToken &at = tokens_[i];
          cur_.tokens.push_back(at);
          if (at.is(EDG_TOK_LT)) angle_d++;
          else if (at.is(EDG_TOK_GT)) {
            angle_d--;
            if (angle_d == 0) {
              i++;
              break;
            }
          } else if (at.is(EDG_TOK_GT_GT)) {
            angle_d -= 2;
            if (angle_d <= 0) {
              i++;
              break;
            }
          }
          i++;
        }
        attach_trailing_comment(i);
        flush_line();
        continue;
      }

      /* Default: append token to current line */
      cur_.tokens.push_back(t);
      i++;
    }

    flush_line();
    return lines_;
  }

private:
  const std::string &src_;
  const std::vector<FormatToken> &tokens_;
  const FormatStyle &style_;

  std::vector<UnwrappedLine> lines_;
  UnwrappedLine cur_;
  std::vector<ScopeFrame> scopes_;
  std::vector<PPBranchFrame> pp_stack_;
  int paren_depth_ = 0;

  int current_level() const {
    int lvl = 0;
    for (const auto &sf : scopes_) {
      if (sf.indented) lvl++;
      if (sf.kind == ScopeKind::Switch) {
        if (style_.indent_case_labels) lvl++;
        if (sf.in_case_body) lvl++;
      }
    }
    return lvl;
  }

  bool in_switch_scope() const {
    return !scopes_.empty() && scopes_.back().kind == ScopeKind::Switch;
  }

  bool in_initializer_scope() const {
    return !scopes_.empty() && scopes_.back().kind == ScopeKind::Initializer;
  }

  bool in_enum_scope() const {
    return !scopes_.empty() && scopes_.back().is_enum;
  }

  static bool is_all_caps_macro_name(const std::string &s) {
    if (s.size() < 4) return false;
    bool has_underscore = false;
    bool has_upper = false;
    for (char c : s) {
      if (c == '_') {
        has_underscore = true;
      } else if (c >= 'A' && c <= 'Z') {
        has_upper = true;
      } else if (c >= '0' && c <= '9') {
        continue;
      } else {
        return false;
      }
    }
    return has_upper && has_underscore;
  }

  bool is_statement_macro_at(size_t idx) const {
    const FormatToken &t = tokens_[idx];
    bool known = style_.statement_macros.count(t.text) > 0;
    if (!known && !is_all_caps_macro_name(t.text)) return false;

    /* Find the token right after `MACRO` (or `MACRO(...)` for explicitly listed StatementMacros) */
    size_t after = idx + 1;
    if (after < tokens_.size() && tokens_[after].is(EDG_TOK_LPAREN) &&
        !tokens_[after].is_first_on_line) {
      if (!known) return false;
      int d = 0;
      while (after < tokens_.size()) {
        if (tokens_[after].is(EDG_TOK_LPAREN)) d++;
        else if (tokens_[after].is(EDG_TOK_RPAREN)) d--;
        after++;
        if (d == 0) break;
      }
    }
    /* Skip any trailing comment on the same line */
    if (after < tokens_.size() && tokens_[after].is_comment &&
        !tokens_[after].is_first_on_line) {
      after++;
    }
    /* It's a standalone statement macro if the next token starts on a new physical
       line (or EOF) — i.e., it wasn't followed on the same line by a declarator/expr. */
    if (after >= tokens_.size()) return true;
    return tokens_[after].is_first_on_line;
  }

  static void set_line_span(UnwrappedLine &ul) {
    if (ul.tokens.empty()) return;
    ul.orig_start_line = ul.tokens.front().line;
    ul.orig_end_line = ul.tokens.back().end_line;
    for (const auto &tk : ul.tokens) {
      if (tk.line > 0 && (ul.orig_start_line == 0 || tk.line < ul.orig_start_line))
        ul.orig_start_line = tk.line;
      if (tk.end_line > ul.orig_end_line) ul.orig_end_line = tk.end_line;
    }
  }

  int compute_empty_lines_before(const FormatToken &t) const {
    if (lines_.empty()) return 0;
    int blank = std::max(0, t.newlines_before - 1);
    return std::min(blank, style_.max_empty_lines_to_keep);
  }

  void attach_trailing_comment(size_t &i) {
    if (i < tokens_.size() && tokens_[i].is_comment && !tokens_[i].is_first_on_line) {
      cur_.tokens.push_back(tokens_[i]);
      i++;
    }
  }

  void flush_line() {
    if (cur_.tokens.empty()) return;
    set_line_span(cur_);
    lines_.push_back(std::move(cur_));
    cur_ = UnwrappedLine{};
  }

  size_t parse_pp_directive(size_t i) {
    UnwrappedLine pp;
    pp.is_pp_directive = true;
    pp.level = 0;
    pp.pp_level = (int)pp_stack_.size();
    pp.empty_lines_before = compute_empty_lines_before(tokens_[i]);
    pp.tokens.push_back(tokens_[i]);
    i++;

    /* Directive name (if any) on the same logical line */
    std::string dir_name;
    if (i < tokens_.size() && !tokens_[i].is_first_on_line && !tokens_[i].is_comment) {
      dir_name = tokens_[i].text;
    }

    if (dir_name == "include" || dir_name == "include_next") {
      pp.is_include = true;
    } else if (dir_name == "define") {
      pp.is_define = true;
    }

    /* Update #if / #elif / #else / #endif branch stack so unbalanced braces inside
       conditional compilation don't corrupt indentation of the rest of the file. */
    if (dir_name == "if" || dir_name == "ifdef" || dir_name == "ifndef") {
      PPBranchFrame bf;
      bf.entry_scopes = scopes_;
      bf.entry_level = current_level();
      pp_stack_.push_back(std::move(bf));
    } else if (dir_name == "elif" || dir_name == "elifdef" || dir_name == "elifndef" ||
               dir_name == "else") {
      if (!pp_stack_.empty()) {
        PPBranchFrame &bf = pp_stack_.back();
        if (!bf.has_branch) {
          bf.best_scopes = scopes_;
          bf.best_level = current_level();
          bf.has_branch = true;
        }
        scopes_ = bf.entry_scopes;
        pp.pp_level = std::max(0, (int)pp_stack_.size() - 1);
      }
    } else if (dir_name == "endif") {
      if (!pp_stack_.empty()) {
        PPBranchFrame bf = std::move(pp_stack_.back());
        pp_stack_.pop_back();
        if (bf.has_branch) {
          scopes_ = bf.best_scopes;
        }
        pp.pp_level = (int)pp_stack_.size();
      }
    }

    /* Consume all tokens belonging to this logical directive line (including
       backslash-newline continuations). */
    while (i < tokens_.size()) {
      const FormatToken &nt = tokens_[i];
      if (nt.is_first_on_line && !nt.is_escaped_newline_before) {
        break;
      }
      pp.tokens.push_back(nt);
      i++;
    }

    set_line_span(pp);
    lines_.push_back(std::move(pp));
    return i;
  }

  bool is_braced_initializer_context() const {
    if (cur_.tokens.empty()) return false;
    const FormatToken &prev = cur_.tokens.back();
    return prev.is(EDG_TOK_ASSIGN) || prev.is(EDG_TOK_COMMA) ||
           prev.is(EDG_TOK_LPAREN) || prev.is(EDG_TOK_LBRACKET) ||
           prev.is(EDG_TOK_QUESTION) || prev.is(EDG_TOK_COLON) ||
           prev.is_text("return");
  }

  bool is_inline_braced_initializer(size_t brace_idx) const {
    if (!is_braced_initializer_context()) return false;
    int d = 1;
    size_t j = brace_idx + 1;
    int toks = 0;
    uint32_t open_line = tokens_[brace_idx].line;
    bool spans_lines = false;
    bool has_trailing_comma = false;
    size_t est_len = (size_t)(current_level() * style_.indent_width);
    for (const auto &tk : cur_.tokens) est_len += tk.text.size() + 1;
    while (j < tokens_.size() && d > 0 && toks < 40) {
      if (tokens_[j].line != open_line) spans_lines = true;
      est_len += tokens_[j].text.size() + 1;
      if (tokens_[j].is(EDG_TOK_LBRACE)) {
        d++;
      } else if (tokens_[j].is(EDG_TOK_RBRACE)) {
        d--;
        if (d == 0 && j > brace_idx + 1 && tokens_[j - 1].is(EDG_TOK_COMMA)) {
          has_trailing_comma = true;
        }
      } else if (tokens_[j].is(EDG_TOK_SEMI)) {
        return false;
      }
      j++;
      toks++;
    }
    /* Keep single-line short initializers inline only if they fit ColumnLimit;
       otherwise promote to a ScopeKind::Initializer block on pass 1 for idempotence. */
    bool fits_limit = (style_.column_limit == 0) ||
                      (est_len + 2 <= (size_t)style_.column_limit);
    return d == 0 && !spans_lines && !has_trailing_comma && fits_limit;
  }

  static bool is_leading_decl_prefix(const FormatToken &tk) {
    return tk.is_text("typedef") || tk.is_text("static") ||
           tk.is_text("const") || tk.is_text("volatile") ||
           tk.is_text("mutable") || tk.is_text("inline") ||
           tk.is_text("constexpr") || tk.is_text("thread_local") ||
           tk.is_text("register") || tk.is_text("auto") ||
           tk.is_text("__extension__") || tk.is_text("restrict") ||
           tk.is_text("__restrict") || tk.is_text("__restrict__");
  }

  bool is_enum_header() const {
    for (const auto &tk : cur_.tokens) {
      if (tk.is_comment || is_leading_decl_prefix(tk) || tk.is_text("extern")) continue;
      return tk.is_text("enum");
    }
    return false;
  }

  bool is_extern_c_header() const {
    bool saw_extern = false;
    bool has_string = false;
    bool has_paren = false;
    for (const auto &tk : cur_.tokens) {
      if (tk.is_comment) continue;
      if (tk.is_text("extern")) saw_extern = true;
      if (tk.is(EDG_TOK_STRING)) has_string = true;
      if (tk.is(EDG_TOK_LPAREN)) has_paren = true;
    }
    return saw_extern && has_string && !has_paren;
  }

  std::string extract_namespace_name() const {
    bool after_ns = false;
    std::string name;
    for (const auto &tk : cur_.tokens) {
      if (tk.is_comment) continue;
      if (!after_ns) {
        if (tk.is_text("namespace")) after_ns = true;
        continue;
      }
      if (tk.is_text("inline")) continue;
      if (tk.is(EDG_TOK_IDENTIFIER) || tk.is(EDG_TOK_COLON_COLON)) {
        name += tk.text;
      }
    }
    return name;
  }

  ScopeKind classify_brace_scope(size_t brace_idx) const {
    (void)brace_idx;
    if (is_braced_initializer_context()) {
      return ScopeKind::Initializer;
    }
    for (const auto &tk : cur_.tokens) {
      if (tk.is_comment) continue;
      if (is_leading_decl_prefix(tk)) continue;
      if (tk.is_text("namespace")) return ScopeKind::Namespace;
      if (tk.is_text("extern")) {
        /* Only `extern "C" {` (no parens / function declarator) is a linkage block;
           otherwise `extern struct { ... } g;` continues scanning for `struct`. */
        if (is_extern_c_header()) return ScopeKind::Namespace;
        continue;
      }
      if (tk.is_text("switch")) return ScopeKind::Switch;
      if (tk.is_text("struct") || tk.is_text("class") ||
          tk.is_text("union") || tk.is_text("enum")) {
        /* Make sure it's not a function returning `struct Foo f() {` */
        bool has_paren = false;
        for (const auto &tk2 : cur_.tokens) {
          if (tk2.is(EDG_TOK_LPAREN)) {
            has_paren = true;
            break;
          }
        }
        if (!has_paren) return ScopeKind::Record;
      }
      break;
    }
    return ScopeKind::Block;
  }

  bool should_indent_scope(ScopeKind sk) const {
    if (sk == ScopeKind::Namespace) {
      if (style_.namespace_indentation == NamespaceIndentationKind::All) return true;
      if (style_.namespace_indentation == NamespaceIndentationKind::Inner) {
        for (const auto &s : scopes_) {
          if (s.kind == ScopeKind::Namespace) return true;
        }
      }
      return false;
    }
    if (sk == ScopeKind::Switch) {
      /* Switch body indent is handled via indent_case_labels + in_case_body */
      return false;
    }
    return true;
  }

  bool is_function_header() const {
    if (cur_.tokens.empty()) return false;
    /* Heuristic: contains `)` and does not start with a control keyword */
    for (const auto &tk : cur_.tokens) {
      if (tk.is_comment) continue;
      if (tk.is_control_keyword || tk.is_text("else") || tk.is_text("do") ||
          tk.is_text("try") || tk.is_text("namespace") || tk.is_text("extern")) {
        return false;
      }
      break;
    }
    for (const auto &tk : cur_.tokens) {
      if (tk.is(EDG_TOK_RPAREN)) return true;
    }
    return false;
  }

  bool should_break_before_brace(ScopeKind sk) const {
    switch (style_.break_before_braces) {
      case BraceBreakingStyle::Attach:
        return false;
      case BraceBreakingStyle::Allman:
      case BraceBreakingStyle::GNU:
        return true;
      case BraceBreakingStyle::Linux:
        return sk == ScopeKind::Record || sk == ScopeKind::Namespace || is_function_header();
      case BraceBreakingStyle::Stroustrup:
        return is_function_header();
    }
    return false;
  }
};

} // namespace

std::vector<UnwrappedLine> build_unwrapped_lines(const std::string &src,
                                                 const std::vector<FormatToken> &tokens,
                                                 const FormatStyle &style) {
  UnwrappedLineBuilder builder(src, tokens, style);
  return builder.run();
}

} // namespace edgfmt
