#include "formatter.h"

#include "annotator.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <regex>
#include <sstream>
#include <stack>

namespace edgfmt {

namespace {

std::string make_indent(int cols, const FormatStyle &style) {
  if (cols <= 0) return "";
  if (style.use_tab == UseTabStyle::Never) {
    return std::string((size_t)cols, ' ');
  }
  int tabs = cols / style.tab_width;
  int spaces = cols % style.tab_width;
  return std::string((size_t)tabs, '\t') + std::string((size_t)spaces, ' ');
}

int line_base_indent(const UnwrappedLine &line, const FormatStyle &style) {
  if (line.is_pp_directive) return 0;
  int indent = line.level * style.indent_width;
  if (line.is_access_modifier) {
    indent = std::max(0, indent + style.access_modifier_offset);
  }
  return std::max(0, indent);
}

std::string extract_include_header(const UnwrappedLine &line) {
  for (size_t i = 0; i < line.tokens.size(); i++) {
    const auto &t = line.tokens[i];
    if (t.is(EDG_TOK_HEADER_NAME) || t.is(EDG_TOK_STRING)) {
      return t.text;
    }
  }
  return "";
}

struct CompiledIncludeCategory {
  std::regex re;
  int priority = 0;
};

std::pair<int, std::string> extract_include_sort_key(
    const UnwrappedLine &line, bool case_insensitive,
    const std::vector<CompiledIncludeCategory> &cats) {
  std::string hdr = extract_include_header(line);
  int prio = 0;
  if (!cats.empty()) {
    prio = std::numeric_limits<int>::max();
    for (const auto &c : cats) {
      if (std::regex_search(hdr, c.re)) {
        prio = c.priority;
        break;
      }
    }
  } else {
    prio = (!hdr.empty() && hdr[0] == '"') ? 0 : 1;
  }
  std::string name = hdr;
  if (case_insensitive) {
    for (char &ch : name) ch = (char)std::tolower((unsigned char)ch);
  }
  return {prio, std::move(name)};
}

void sort_include_blocks(std::vector<UnwrappedLine> &lines, const FormatStyle &style) {
  if (style.sort_includes == IncludeSortStyle::Never) return;
  bool ci = (style.sort_includes == IncludeSortStyle::CaseInsensitive);

  std::vector<CompiledIncludeCategory> compiled_cats;
  for (const auto &cat : style.include_categories) {
    if (cat.regex.empty()) continue;
    try {
      auto flags = std::regex::ECMAScript;
      if (!cat.case_sensitive) flags |= std::regex::icase;
      CompiledIncludeCategory cc;
      cc.re = std::regex(cat.regex, flags);
      cc.priority = (cat.sort_priority != 0) ? cat.sort_priority : cat.priority;
      compiled_cats.push_back(std::move(cc));
    } catch (const std::regex_error &) {
      /* Ignore malformed regex entries gracefully */
    }
  }

  size_t i = 0;
  while (i < lines.size()) {
    if (!lines[i].is_include) {
      i++;
      continue;
    }
    size_t start = i;
    size_t j = i + 1;
    while (j < lines.size() && lines[j].is_include && lines[j].empty_lines_before == 0) {
      j++;
    }
    if (j - start > 1) {
      int saved_empty = lines[start].empty_lines_before;
      std::stable_sort(lines.begin() + (ptrdiff_t)start, lines.begin() + (ptrdiff_t)j,
                       [ci, &compiled_cats](const UnwrappedLine &a, const UnwrappedLine &b) {
                         return extract_include_sort_key(a, ci, compiled_cats) <
                                extract_include_sort_key(b, ci, compiled_cats);
                       });
      lines[start].empty_lines_before = saved_empty;
      for (size_t k = start + 1; k < j; k++) {
        lines[k].empty_lines_before = 0;
      }
    }
    i = j;
  }
}

struct EmittedLine {
  std::string code;     /* text before any trailing comment */
  std::string comment;  /* trailing comment text, empty if none */
  bool has_trailing_comment = false;
  bool align_break = false; /* starts a new trailing-comment alignment group */
  int empty_lines_before = 0;
  bool is_verbatim = false;
  int indent = 0;
  int assign_pos = -1; /* offset in `code` of the `=` to align */
  int macro_pos = -1;  /* offset in `code` of an object/function macro's value */
};

/* Formats a preprocessor directive line (preserving `#define` multi-line `\` continuations). */
EmittedLine format_pp_line(const UnwrappedLine &line, const FormatStyle &style) {
  EmittedLine el;
  el.empty_lines_before = line.empty_lines_before;
  const auto &toks = line.tokens;
  if (toks.empty()) return el;

  /* Check if the last token is a single-line trailing comment */
  size_t end_idx = toks.size();
  if (end_idx > 1 && toks.back().is_comment &&
      toks.back().text.find('\n') == std::string::npos &&
      !toks.back().is_escaped_newline_before) {
    el.has_trailing_comment = true;
    el.comment = toks.back().text;
    end_idx--;
  }

  std::string out = "#";
  if (style.indent_pp_directives && line.pp_level > 0 && end_idx > 1) {
    out += std::string((size_t)(line.pp_level * style.indent_width), ' ');
  }
  std::vector<std::string> rows;
  int paren = 0;
  bool value_seen = false;
  for (size_t i = 1; i < end_idx; i++) {
    const auto &t = toks[i];
    if (t.is_escaped_newline_before) {
      rows.push_back(std::move(out));
      out = make_indent(style.indent_width, style);
    } else if (t.space_required_before) {
      out += ' ';
    }
    /* `#define NAME value` / `#define NAME(a) value`: remember where the value starts */
    if (line.is_define && i >= 3 && !value_seen && paren == 0 && rows.empty()) {
      bool params = t.is(EDG_TOK_LPAREN) && i == 3 && !t.had_space_before;
      bool after_name = i == 3 ? !params : toks[i - 1].is(EDG_TOK_RPAREN) && toks[3].is(EDG_TOK_LPAREN);
      if (after_name && t.had_space_before) {
        el.macro_pos = (int)out.size();
        value_seen = true;
      }
    }
    if (t.is(EDG_TOK_LPAREN)) paren++;
    else if (t.is(EDG_TOK_RPAREN) && paren > 0) paren--;
    out += t.text;
  }
  if (!rows.empty()) {
    rows.push_back(std::move(out));
    size_t width = 0;
    for (size_t r = 0; r + 1 < rows.size(); r++) width = std::max(width, rows[r].size() + 1);
    if (style.align_escaped_newlines == EscapedNewlineAlignment::Right && style.column_limit > 0) {
      width = std::max(width, (size_t)style.column_limit - 1);
    }
    out.clear();
    for (size_t r = 0; r + 1 < rows.size(); r++) {
      size_t pad = style.align_escaped_newlines == EscapedNewlineAlignment::DontAlign
                       ? 1
                       : width - rows[r].size();
      out += rows[r] + std::string(pad, ' ') + "\\\n";
    }
    out += rows.back();
  }
  el.code = std::move(out);
  return el;
}

int single_line_length(const UnwrappedLine &line, int base_indent, const FormatStyle &style) {
  int col = base_indent;
  for (size_t i = 0; i < line.tokens.size(); i++) {
    if (i > 0 && line.tokens[i].must_break_before) return -1;
    if (i > 0) {
      if (line.tokens[i].is_comment && i + 1 == line.tokens.size()) {
        col += style.spaces_before_trailing_comments;
      } else if (line.tokens[i].space_required_before) {
        col++;
      }
    }
    if (line.tokens[i].text.find('\n') != std::string::npos) return -1;
    col += (int)line.tokens[i].text.size();
  }
  return col;
}

EmittedLine emit_single_line(const UnwrappedLine &line, int base_indent,
                             const FormatStyle &style) {
  EmittedLine el;
  el.empty_lines_before = line.empty_lines_before;
  const auto &toks = line.tokens;
  size_t end_idx = toks.size();

  if (end_idx > 1 && toks.back().is_comment &&
      toks.back().text.find('\n') == std::string::npos) {
    el.has_trailing_comment = true;
    el.comment = toks.back().text;
    end_idx--;
  }

  std::string out = make_indent(base_indent, style);
  el.indent = base_indent;
  int paren = 0;
  for (size_t i = 0; i < end_idx; i++) {
    if (i > 0 && toks[i].space_required_before) out += ' ';
    if (toks[i].is(EDG_TOK_LPAREN) || toks[i].is(EDG_TOK_LBRACKET)) paren++;
    else if (toks[i].is(EDG_TOK_RPAREN) || toks[i].is(EDG_TOK_RBRACKET)) paren--;
    else if (i > 0 && paren == 0 && el.assign_pos < 0 && !toks[0].is_control_keyword &&
             toks[i].is(EDG_TOK_ASSIGN)) {
      el.assign_pos = (int)out.size();
    }
    out += toks[i].text;
  }
  el.code = std::move(out);
  return el;
}

/* Detects if `line` is a function declaration/definition header and returns the
   index of its parameter-list `(` (or -1 if not a function parameter list). */
int find_function_param_list_open(const std::vector<FormatToken> &toks,
                                  const std::vector<int> &enclosing_open) {
  const size_t n = toks.size();
  size_t first = 0;
  while (first < n && toks[first].is_comment) first++;
  if (first >= n) return -1;
  if (toks[first].is_control_keyword || toks[first].is_text("return") ||
      toks[first].is_text("case") || toks[first].is_text("else") ||
      toks[first].is_text("do") || toks[first].is_text("typedef")) {
    return -1;
  }

  /* Find the first top-level `(` that is not preceded by `=` or a binary op */
  int open_idx = -1;
  for (size_t i = first; i < n; i++) {
    const auto &t = toks[i];
    if (t.is_comment) continue;
    if (enclosing_open[i] >= 0) continue;
    if (t.is(EDG_TOK_ASSIGN) || t.is(EDG_TOK_ASSIGN_OP) ||
        t.role == TokenRole::BinaryOperator || t.is(EDG_TOK_SEMI)) {
      return -1;
    }
    if (t.is(EDG_TOK_LPAREN)) {
      open_idx = (int)i;
      break;
    }
  }
  if (open_idx <= (int)first || toks[(size_t)open_idx].matching_index < 0) return -1;
  int close_idx = toks[(size_t)open_idx].matching_index;

  /* Require either a return type / qualifier before the function name (>= 2 tokens
     before `(`) or a function-definition suffix (`{`, `const`, `noexcept`, `override`,
     `final`, `->`). */
  bool has_prefix_type = (open_idx >= (int)first + 2);
  bool has_fn_suffix = false;
  for (size_t j = (size_t)close_idx + 1; j < n; j++) {
    if (toks[j].is_comment) continue;
    if (toks[j].is(EDG_TOK_LBRACE) || toks[j].is_text("const") ||
        toks[j].is_text("noexcept") || toks[j].is_text("override") ||
        toks[j].is_text("final") || toks[j].is(EDG_TOK_ARROW) ||
        toks[j].is(EDG_TOK_SEMI) || toks[j].is(EDG_TOK_COLON)) {
      has_fn_suffix = true;
    }
    break;
  }
  if (!has_prefix_type && !has_fn_suffix) return -1;

  /* Verify at least one comma at depth 1 inside `(...)` and parameter-like tokens */
  bool has_comma = false;
  bool looks_like_params = false;
  int seg_tokens = 0;
  for (int k = open_idx + 1; k < close_idx; k++) {
    const auto &t = toks[(size_t)k];
    if (t.is_comment) continue;
    if (t.is(EDG_TOK_COMMA) && enclosing_open[(size_t)k] == open_idx) {
      has_comma = true;
      if (seg_tokens >= 2) looks_like_params = true;
      seg_tokens = 0;
    } else {
      if (t.is_type_keyword || t.role == TokenRole::PointerOrReference) {
        looks_like_params = true;
      }
      if (enclosing_open[(size_t)k] == open_idx) seg_tokens++;
    }
  }
  if (seg_tokens >= 2) looks_like_params = true;
  return (has_comma && looks_like_params) ? open_idx : -1;
}

/* Shortest-path DP line wrapper with exact AlignAfterOpenBracket support. */
void wrap_line_dijkstra(const UnwrappedLine &line, int base_indent,
                        const FormatStyle &style, std::vector<EmittedLine> &out_lines) {
  const auto &toks = line.tokens;
  const size_t n = toks.size();
  const int limit = style.column_limit;
  const int cont_indent = base_indent + style.continuation_indent_width;

  /* Precompute paren/bracket nesting depth and enclosing opener index per token */
  std::vector<int> paren_depth(n, 0);
  std::vector<int> enclosing_open(n, -1);
  std::stack<int> open_stack;
  int d = 0;
  for (size_t i = 0; i < n; i++) {
    if (toks[i].is(EDG_TOK_RPAREN) || toks[i].is(EDG_TOK_RBRACKET) ||
        toks[i].is(EDG_TOK_RSPLICE)) {
      if (d > 0) d--;
      if (!open_stack.empty()) open_stack.pop();
    }
    paren_depth[i] = d;
    enclosing_open[i] = open_stack.empty() ? -1 : open_stack.top();
    if (toks[i].is(EDG_TOK_LPAREN) || toks[i].is(EDG_TOK_LBRACKET) ||
        toks[i].is(EDG_TOK_LSPLICE)) {
      open_stack.push((int)i);
      d++;
    }
  }

  int param_list_open = -1;
  if (!style.bin_pack_parameters) {
    param_list_open = find_function_param_list_open(toks, enclosing_open);
  }

  /* Approximate column of each opener if the line were not wrapped before it,
     so AlignAfterOpenBracket can align continuation lines right under `(` + 1. */
  std::vector<int> open_align_col(n, -1);
  if (style.align_after_open_bracket) {
    int col = base_indent;
    for (size_t i = 0; i < n; i++) {
      if (i > 0 && toks[i].space_required_before) col++;
      col += (int)toks[i].text.size();
      if (toks[i].is(EDG_TOK_LPAREN) || toks[i].is(EDG_TOK_LBRACKET)) {
        /* Only align to open bracket if it leaves reasonable room before ColumnLimit
           and the first item inside the parens can fit on the opening line. */
        int max_align = (limit > 0) ? (limit - 20) : col;
        if (col <= max_align && col > cont_indent) {
          open_align_col[i] = col;
        }
      }
    }
  }

  auto indent_for_break = [&](size_t idx) -> int {
    if (idx == 0) return base_indent;
    if (line.is_initializer_item && paren_depth[idx] == 0) {
      return base_indent;
    }
    int enc = enclosing_open[idx];
    /* Breaking immediately after `(` falls back to continuation indent rather
       than aligning under `(` (which wouldn't reduce line width at all). */
    if (style.align_after_open_bracket && enc >= 0 && open_align_col[(size_t)enc] > 0 &&
        idx != (size_t)enc + 1) {
      return open_align_col[(size_t)enc];
    }
    int extra = std::min(paren_depth[idx], 4) * style.indent_width;
    if (enc >= 0 && idx == (size_t)enc + 1) {
      extra = std::min(std::max(0, paren_depth[idx] - 1), 4) * style.indent_width;
    }
    return cont_indent + extra;
  };

  const long long INF = std::numeric_limits<long long>::max() / 4;
  std::vector<long long> dp(n + 1, INF);
  std::vector<size_t> prev_break(n + 1, 0);
  dp[0] = 0;

  for (size_t start = 0; start < n; start++) {
    if (dp[start] >= INF) continue;
    int seg_indent = indent_for_break(start);
    int col = seg_indent;
    int unpacked_param_commas = 0;

    for (size_t end = start; end < n; end++) {
      if (end > start) {
        if (toks[end].must_break_before) break;
        if (toks[end].space_required_before) col++;
      }
      size_t last_nl = toks[end].text.rfind('\n');
      if (last_nl == std::string::npos) {
        col += (int)toks[end].text.size();
      } else {
        col = (int)(toks[end].text.size() - last_nl - 1);
      }

      /* Track commas inside a BinPackParameters:false parameter list that are
         NOT broken after (i.e. another token follows on the same segment). */
      if (param_list_open >= 0 && end > start &&
          toks[end - 1].is(EDG_TOK_COMMA) &&
          enclosing_open[end - 1] == param_list_open) {
        unpacked_param_commas++;
      }

      size_t next_idx = end + 1;
      bool can_end_here = (next_idx == n) || toks[next_idx].can_break_before ||
                          toks[next_idx].must_break_before;
      if (!can_end_here) continue;

      long long cost = dp[start];
      if (limit > 0 && col > limit) {
        long long excess = col - limit;
        cost += 1000LL * excess + 2000LL;
      }
      if (unpacked_param_commas > 0) {
        cost += 500LL * unpacked_param_commas;
      }
      if (next_idx < n) {
        cost += toks[next_idx].split_penalty;
        cost += 15LL * paren_depth[next_idx];
      }

      if (cost < dp[next_idx]) {
        dp[next_idx] = cost;
        prev_break[next_idx] = start;
      }

      if (limit > 0 && col > limit + 40 && next_idx > start + 1) {
        break;
      }
    }
  }

  if (dp[n] >= INF) {
    out_lines.push_back(emit_single_line(line, base_indent, style));
    return;
  }

  std::vector<size_t> breaks;
  for (size_t cur = n; cur > 0; cur = prev_break[cur]) {
    breaks.push_back(prev_break[cur]);
  }
  std::reverse(breaks.begin(), breaks.end());

  for (size_t b = 0; b < breaks.size(); b++) {
    size_t s = breaks[b];
    size_t e = (b + 1 < breaks.size()) ? breaks[b + 1] : n;
    EmittedLine el;
    el.empty_lines_before = (b == 0) ? line.empty_lines_before : 0;
    el.align_break = (b > 0);

    size_t code_end = e;
    if (code_end > s + 1 && toks[code_end - 1].is_comment &&
        toks[code_end - 1].text.find('\n') == std::string::npos) {
      el.has_trailing_comment = true;
      el.comment = toks[code_end - 1].text;
      code_end--;
    }

    std::string seg = make_indent(indent_for_break(s), style);
    for (size_t k = s; k < code_end; k++) {
      if (k > s && toks[k].space_required_before) seg += ' ';
      seg += toks[k].text;
    }
    el.code = std::move(seg);
    out_lines.push_back(std::move(el));
  }
}

void align_trailing_comments(std::vector<EmittedLine> &emitted, const FormatStyle &style) {
  if (!style.align_trailing_comments) return;

  size_t i = 0;
  while (i < emitted.size()) {
    if (!emitted[i].has_trailing_comment || emitted[i].is_verbatim) {
      i++;
      continue;
    }
    size_t start = i;
    size_t max_code = emitted[i].code.size();
    size_t j = i + 1;
    while (j < emitted.size() && emitted[j].has_trailing_comment &&
           !emitted[j].is_verbatim && !emitted[j].align_break &&
           emitted[j].empty_lines_before == 0) {
      if (emitted[j].code.size() > max_code) max_code = emitted[j].code.size();
      j++;
    }
    if (j - start > 1) {
      size_t target_col = max_code + (size_t)style.spaces_before_trailing_comments;
      /* Check that aligning doesn't blow past ColumnLimit for the group */
      bool fits = true;
      if (style.column_limit > 0) {
        for (size_t k = start; k < j; k++) {
          if (target_col + emitted[k].comment.size() > (size_t)style.column_limit) {
            fits = false;
            break;
          }
        }
      }
      if (fits) {
        for (size_t k = start; k < j; k++) {
          size_t pad = target_col - emitted[k].code.size();
          emitted[k].code += std::string(pad, ' ') + emitted[k].comment;
          emitted[k].has_trailing_comment = false;
          emitted[k].comment.clear();
        }
      }
    }
    i = j;
  }
}

/* AlignConsecutiveAssignments / AlignConsecutiveMacros: pad runs of adjacent
   lines so that the `=` (or macro value) columns line up. */
void align_consecutive(std::vector<EmittedLine> &emitted, const FormatStyle &style,
                       int EmittedLine::*pos) {
  auto eligible = [pos](const EmittedLine &el) {
    return !el.is_verbatim && el.*pos >= 0 && el.code.find('\n') == std::string::npos;
  };
  size_t i = 0;
  while (i < emitted.size()) {
    if (!eligible(emitted[i])) {
      i++;
      continue;
    }
    size_t j = i + 1;
    int target = emitted[i].*pos;
    while (j < emitted.size() && eligible(emitted[j]) && emitted[j].empty_lines_before == 0 &&
           !emitted[j].align_break && emitted[j].indent == emitted[i].indent) {
      target = std::max(target, emitted[j].*pos);
      j++;
    }
    for (size_t k = i; k < j; k++) {
      EmittedLine &el = emitted[k];
      int pad = target - el.*pos;
      if (pad == 0 || (style.column_limit > 0 && (int)el.code.size() + pad > style.column_limit))
        continue;
      el.code.insert((size_t)(el.*pos), (size_t)pad, ' ');
    }
    i = j;
  }
}

bool is_closing_line(const UnwrappedLine &l) {
  return !l.tokens.empty() && l.tokens[0].is(EDG_TOK_RBRACE);
}

bool is_simple_statement(const UnwrappedLine &l) {
  if (l.is_pp_directive || l.is_verbatim || l.is_comment_only || l.is_access_modifier ||
      l.is_case_or_default || l.opens != OpenKind::None || l.body != BodyKind::None ||
      l.tokens.empty() || is_closing_line(l)) {
    return false;
  }
  size_t e = l.tokens.size();
  while (e > 0 && l.tokens[e - 1].is_comment) e--;
  return e > 0 && l.tokens[e - 1].is(EDG_TOK_SEMI);
}

/* Joins lines [i, end) into line i when the result fits in the column limit. */
bool try_join(std::vector<UnwrappedLine> &lines, size_t i, size_t end, const FormatStyle &style) {
  UnwrappedLine joined = lines[i];
  for (size_t k = i + 1; k < end; k++) {
    const UnwrappedLine &l = lines[k];
    if (l.is_pp_directive || l.is_verbatim || l.is_comment_only || l.empty_lines_before > 0 ||
        l.tokens.empty() || joined.tokens.back().is_comment) {
      return false;
    }
    size_t first = joined.tokens.size();
    joined.tokens.insert(joined.tokens.end(), l.tokens.begin(), l.tokens.end());
    joined.tokens[first].space_required_before = true;
    joined.tokens[first].must_break_before = false;
    joined.orig_end_line = std::max(joined.orig_end_line, l.orig_end_line);
  }
  int len = single_line_length(joined, line_base_indent(joined, style), style);
  if (len < 0 || (style.column_limit > 0 && len > style.column_limit)) return false;
  joined.opens = OpenKind::None;
  joined.body = BodyKind::None;
  lines[i] = std::move(joined);
  lines.erase(lines.begin() + (ptrdiff_t)i + 1, lines.begin() + (ptrdiff_t)end);
  return true;
}

/* The AllowShort*OnASingleLine options. The builder always splits these
   constructs, so the result doesn't depend on the input layout. */
void join_short_lines(std::vector<UnwrappedLine> &lines, const FormatStyle &style) {
  const bool allman = style.break_before_braces == BraceBreakingStyle::Allman ||
                      style.break_before_braces == BraceBreakingStyle::GNU;
  for (size_t i = 0; i + 1 < lines.size(); i++) {
    const UnwrappedLine &head = lines[i];
    if (head.is_pp_directive || head.is_verbatim || head.is_comment_only) continue;

    if (head.body != BodyKind::None && head.opens == OpenKind::None) {
      const UnwrappedLine &body = lines[i + 1];
      if (!is_simple_statement(body) || body.level != head.level + 1) continue;
      const ShortIfStyle ifs = style.allow_short_if_statements_on_a_single_line;
      bool ok = false;
      if (head.body == BodyKind::If) {
        bool has_else = i + 2 < lines.size() && !lines[i + 2].tokens.empty() &&
                        lines[i + 2].tokens[0].is_text("else");
        ok = ifs == ShortIfStyle::Always || (ifs == ShortIfStyle::WithoutElse && !has_else);
      } else if (head.body == BodyKind::ElseIf || head.body == BodyKind::Else) {
        ok = ifs == ShortIfStyle::Always;
      } else if (head.body == BodyKind::Loop) {
        ok = style.allow_short_loops_on_a_single_line;
      }
      if (ok) try_join(lines, i, i + 2, style);
      continue;
    }

    if (head.is_case_or_default) {
      if (!style.allow_short_case_labels_on_a_single_line || head.opens != OpenKind::None) continue;
      size_t e = i + 1;
      while (e < lines.size() && lines[e].level > head.level && is_simple_statement(lines[e])) e++;
      bool complete = e < lines.size() && (lines[e].is_case_or_default || is_closing_line(lines[e]));
      if (e > i + 1 && complete) try_join(lines, i, e, style);
      continue;
    }

    /* Braced blocks: `head {` or, with Allman braces, `head` followed by `{`. */
    size_t open = i;
    if (head.opens == OpenKind::None && lines[i + 1].opens != OpenKind::None &&
        lines[i + 1].tokens[0].is(EDG_TOK_LBRACE)) {
      open = i + 1;
    }
    const UnwrappedLine &o = lines[open];
    bool ok = false;
    switch (o.opens) {
      case OpenKind::Function: {
        const ShortFunctionStyle fs = style.allow_short_functions_on_a_single_line;
        ok = fs == ShortFunctionStyle::All || (fs == ShortFunctionStyle::Inline && o.in_record);
        break;
      }
      case OpenKind::Lambda:
        ok = !allman;
        break;
      case OpenKind::Enum:
        ok = !allman && style.allow_short_enums_on_a_single_line;
        break;
      case OpenKind::Control:
      case OpenKind::Block: {
        if (style.allow_short_blocks_on_a_single_line != ShortBlockStyle::Always || allman) break;
        ok = true;
        for (const auto &t : head.tokens) {
          if (t.is_text("if")) {
            ok = style.allow_short_if_statements_on_a_single_line != ShortIfStyle::Never;
          } else if (t.is_text("for") || t.is_text("while")) {
            ok = style.allow_short_loops_on_a_single_line;
          } else if (t.is_text("else") || t.is_text("switch")) {
            ok = false;
          } else {
            continue;
          }
          break;
        }
        break;
      }
      default:
        break;
    }
    if (!ok) continue;
    size_t close = open + 1;
    while (close < lines.size() && lines[close].level > lines[open].level &&
           lines[close].opens == OpenKind::None && lines[close].body == BodyKind::None &&
           !lines[close].is_case_or_default) {
      close++;
    }
    if (close >= lines.size() || !is_closing_line(lines[close]) ||
        lines[close].opens != OpenKind::None || lines[close].level != lines[open].level) {
      continue;
    }
    bool has_else = false;
    for (const auto &t : lines[close].tokens) has_else |= t.is_text("else") || t.is_text("while");
    if (close + 1 < lines.size() && !lines[close + 1].tokens.empty()) {
      has_else |= lines[close + 1].tokens[0].is_text("else");
    }
    if (has_else) continue;
    if (o.opens == OpenKind::Enum) {
      /* A trailing comma keeps one enumerator per line, as clang-format does. */
      const auto &last = lines[close - 1].tokens;
      size_t e = last.size();
      while (e > 0 && last[e - 1].is_comment) e--;
      if (close > open + 1 && e > 0 && last[e - 1].is(EDG_TOK_COMMA)) continue;
    }
    /* Functions and blocks: at most one statement. Enums: any number of items. */
    if (o.opens != OpenKind::Enum &&
        (close > open + 2 || (close == open + 2 && !is_simple_statement(lines[open + 1])))) {
      continue;
    }
    try_join(lines, i, close + 1, style);
  }
}

/* BreakTemplateDeclarations: MultiLine puts `template <...>` in front of the
   declaration when the two fit on one line. */
void join_template_headers(std::vector<UnwrappedLine> &lines, const FormatStyle &style) {
  if (style.break_template_declarations) return;
  for (size_t i = lines.size(); i >= 2; i--) {
    const size_t h = i - 2;
    const UnwrappedLine &head = lines[h];
    if (head.is_pp_directive || head.is_verbatim || head.tokens.empty() ||
        !head.tokens[0].is_text("template") || !head.tokens.back().is(EDG_TOK_GT)) {
      continue;
    }
    const OpenKind opens = lines[h + 1].opens;
    if (try_join(lines, h, h + 2, style)) lines[h].opens = opens;
  }
}

void separate_access_modifiers(std::vector<UnwrappedLine> &lines, const FormatStyle &style) {
  const EmptyLineBeforeAccessStyle mode = style.empty_line_before_access_modifier;
  if (mode == EmptyLineBeforeAccessStyle::Leave) return;
  for (size_t i = 1; i < lines.size(); i++) {
    if (!lines[i].is_access_modifier || lines[i - 1].is_pp_directive) continue;
    if (mode == EmptyLineBeforeAccessStyle::Never) {
      lines[i].empty_lines_before = 0;
    } else if (mode == EmptyLineBeforeAccessStyle::Always || lines[i - 1].opens == OpenKind::None) {
      bool starts_block = lines[i - 1].is_comment_only || lines[i - 1].is_access_modifier;
      if (!starts_block) lines[i].empty_lines_before = std::max(lines[i].empty_lines_before, 1);
    } else {
      lines[i].empty_lines_before = 0;
    }
  }
}

std::string render_emitted(std::vector<EmittedLine> &emitted, const FormatStyle &style) {
  if (style.align_consecutive_macros) align_consecutive(emitted, style, &EmittedLine::macro_pos);
  if (style.align_consecutive_assignments)
    align_consecutive(emitted, style, &EmittedLine::assign_pos);
  align_trailing_comments(emitted, style);

  std::string out;
  for (size_t i = 0; i < emitted.size(); i++) {
    const auto &el = emitted[i];
    if (i > 0) {
      out += '\n';
      for (int e = 0; e < el.empty_lines_before; e++) {
        out += '\n';
      }
    }
    out += el.code;
    if (el.has_trailing_comment) {
      out += std::string((size_t)style.spaces_before_trailing_comments, ' ');
      out += el.comment;
    }
  }
  return out;
}

/* InsertNewlineAtEOF and LineEnding, applied to the whole result. */
std::string finish_text(std::string out, const std::string &orig, const FormatStyle &style) {
  if (!out.empty() && out.back() != '\n' &&
      (style.insert_newline_at_eof || (!orig.empty() && orig.back() == '\n'))) {
    out += '\n';
  }
  /* The byte order mark is not a token, so put it back. */
  if (orig.compare(0, 3, "\xef\xbb\xbf") == 0 && out.compare(0, 3, "\xef\xbb\xbf") != 0) {
    out.insert(0, "\xef\xbb\xbf");
  }
  size_t lf = 0, crlf = 0;
  for (size_t i = 0; i < orig.size(); i++) {
    if (orig[i] != '\n') continue;
    if (i > 0 && orig[i - 1] == '\r') crlf++;
    else lf++;
  }
  bool use_crlf = style.line_ending == LineEndingStyle::CRLF;
  if (style.line_ending == LineEndingStyle::DeriveLF) use_crlf = crlf > lf;
  if (style.line_ending == LineEndingStyle::DeriveCRLF) use_crlf = crlf >= lf;
  std::string res;
  res.reserve(out.size() + (use_crlf ? out.size() / 16 : 0));
  for (size_t i = 0; i < out.size(); i++) {
    if (out[i] == '\r' && i + 1 < out.size() && out[i + 1] == '\n') continue;
    if (out[i] == '\n' && use_crlf) res += '\r';
    res += out[i];
  }
  return res;
}

bool overlaps_ranges(uint32_t s, uint32_t e, const std::vector<LineRange> &ranges) {
  if (s == 0 || e == 0) return false;
  for (const auto &r : ranges) {
    if (s <= r.end && e >= r.start) return true;
  }
  return false;
}

std::vector<std::string> split_orig_lines(const std::string &src) {
  std::vector<std::string> res;
  size_t pos = 0;
  while (pos < src.size()) {
    size_t nl = src.find('\n', pos);
    if (nl == std::string::npos) {
      res.push_back(src.substr(pos));
      break;
    }
    res.push_back(src.substr(pos, nl - pos));
    pos = nl + 1;
  }
  return res;
}

} // namespace

std::string format_lines(std::vector<UnwrappedLine> &lines, const FormatStyle &style,
                         const std::string &orig_src,
                         const std::vector<LineRange> &ranges) {
  for (auto &line : lines) {
    if (!line.is_verbatim) {
      annotate_line(line, style);
    }
  }

  join_short_lines(lines, style);
  join_template_headers(lines, style);

  /* Range-restricted formatting (--lines=<start>:<end>):
     Only reformat unwrapped lines overlapping `ranges`; copy untouched lines
     directly from `orig_src` so diffs outside the selected ranges are zero. */
  if (!ranges.empty() && !orig_src.empty()) {
    std::vector<std::string> orig = split_orig_lines(orig_src);
    std::string out;
    size_t cur_orig_line = 1; /* 1-based next original line to emit */

    for (size_t i = 0; i < lines.size(); i++) {
      const auto &ul = lines[i];
      if (ul.is_verbatim || !overlaps_ranges(ul.orig_start_line, ul.orig_end_line, ranges)) {
        continue;
      }
      /* Emit untouched original lines before ul.orig_start_line */
      while (cur_orig_line < ul.orig_start_line && cur_orig_line <= orig.size()) {
        out += orig[cur_orig_line - 1];
        out += '\n';
        cur_orig_line++;
      }
      /* Format this contiguous group of overlapping unwrapped lines together
         (so trailing-comment alignment works within the formatted hunk). */
      std::vector<EmittedLine> hunk;
      uint32_t hunk_end = ul.orig_end_line;
      size_t j = i;
      while (j < lines.size() && !lines[j].is_verbatim &&
             overlaps_ranges(lines[j].orig_start_line, lines[j].orig_end_line, ranges)) {
        const auto &hl = lines[j];
        if (hl.is_pp_directive) {
          hunk.push_back(format_pp_line(hl, style));
        } else {
          int bi = line_base_indent(hl, style);
          int len = single_line_length(hl, bi, style);
          if (len >= 0 && (style.column_limit == 0 || len <= style.column_limit)) {
            hunk.push_back(emit_single_line(hl, bi, style));
          } else {
            wrap_line_dijkstra(hl, bi, style, hunk);
          }
        }
        if (j == i && !hunk.empty()) hunk[0].empty_lines_before = 0;
        if (hl.orig_end_line > hunk_end) hunk_end = hl.orig_end_line;
        j++;
      }
      out += render_emitted(hunk, style);
      out += '\n';
      cur_orig_line = (size_t)hunk_end + 1;
      i = j - 1;
    }
    while (cur_orig_line <= orig.size()) {
      out += orig[cur_orig_line - 1];
      out += '\n';
      cur_orig_line++;
    }
    return out;
  }

  sort_include_blocks(lines, style);
  separate_access_modifiers(lines, style);

  std::vector<EmittedLine> emitted;
  emitted.reserve(lines.size() + 16);
  for (size_t i = 0; i < lines.size(); i++) {
    const auto &line = lines[i];
    if (line.is_verbatim) {
      EmittedLine el;
      el.is_verbatim = true;
      el.empty_lines_before = line.empty_lines_before;
      el.code = line.verbatim_text;
      emitted.push_back(std::move(el));
      continue;
    }
    if (line.is_pp_directive) {
      emitted.push_back(format_pp_line(line, style));
      continue;
    }
    int base_indent = line_base_indent(line, style);
    int len = single_line_length(line, base_indent, style);
    if (len >= 0 && (style.column_limit == 0 || len <= style.column_limit)) {
      emitted.push_back(emit_single_line(line, base_indent, style));
    } else {
      wrap_line_dijkstra(line, base_indent, style, emitted);
    }
  }

  return finish_text(render_emitted(emitted, style), orig_src, style);
}

} // namespace edgfmt
