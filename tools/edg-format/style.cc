#include "style.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace edgfmt {

static std::string to_lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

static std::string trim(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && std::isspace((unsigned char)s[a])) a++;
  size_t b = s.size();
  while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

static bool file_exists(const std::string &path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static void add_default_statement_macros(FormatStyle &out) {
  static const char *kDefault[] = {
      "BEGIN_EDG_NAMESPACE", "END_EDG_NAMESPACE", "USING_NAMESPACE_EDG",
      "EXTERN_C_BEGIN",      "EXTERN_C_END",      "Q_OBJECT",
      "Q_GADGET",            "Q_NAMESPACE",       "MRB_BEGIN_DECL",
      "MRB_END_DECL",
  };
  for (const char *m : kDefault) out.statement_macros.insert(m);
}

bool get_predefined_style(const std::string &name, FormatStyle &out) {
  std::string low = to_lower(name);
  out = FormatStyle{};
  add_default_statement_macros(out);
  if (low == "llvm") {
    out.based_on_style = "LLVM";
    out.indent_width = 2;
    out.continuation_indent_width = 4;
    out.column_limit = 80;
    out.pointer_alignment = PointerAlignmentStyle::Right;
    out.break_before_braces = BraceBreakingStyle::Attach;
    out.cpp11_braced_list_style = true;
    out.fix_namespace_comments = false;
    out.bin_pack_parameters = true;
    out.break_before_ternary_operators = true;
    return true;
  }
  if (low == "google") {
    out.based_on_style = "Google";
    out.break_template_declarations = true;
    out.allow_short_loops_on_a_single_line = true;
    out.keep_empty_lines_at_the_start_of_blocks = false;
    out.align_escaped_newlines = EscapedNewlineAlignment::Left;
    out.indent_width = 2;
    out.continuation_indent_width = 4;
    out.column_limit = 80;
    out.access_modifier_offset = -1;
    out.indent_case_labels = true;
    out.pointer_alignment = PointerAlignmentStyle::Left;
    out.break_before_braces = BraceBreakingStyle::Attach;
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::All;
    out.allow_short_if_statements_on_a_single_line = ShortIfStyle::WithoutElse;
    out.spaces_before_trailing_comments = 2;
    out.cpp11_braced_list_style = true;
    out.fix_namespace_comments = true;
    out.bin_pack_parameters = true;
    out.break_before_ternary_operators = true;
    return true;
  }
  if (low == "chromium") {
    get_predefined_style("Google", out);
    out.based_on_style = "Chromium";
    out.allow_short_if_statements_on_a_single_line = ShortIfStyle::Never;
    out.allow_short_loops_on_a_single_line = false;
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::Inline;
    out.cpp11_braced_list_style = true;
    out.fix_namespace_comments = true;
    out.bin_pack_parameters = false;
    out.break_before_ternary_operators = true;
    out.include_categories = {
        {"^<ext/.*\\.h>", 2, 0, false},
        {"^<.*\\.h>", 1, 0, false},
        {"^<.*", 2, 0, false},
        {".*", 3, 0, false},
    };
    return true;
  }
  if (low == "mozilla") {
    out.based_on_style = "Mozilla";
    out.break_template_declarations = true;
    out.space_after_template_keyword = false;
    out.indent_width = 2;
    out.continuation_indent_width = 2;
    out.column_limit = 80;
    out.pointer_alignment = PointerAlignmentStyle::Left;
    out.break_before_braces = BraceBreakingStyle::Linux;
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::Inline;
    return true;
  }
  if (low == "webkit") {
    out.based_on_style = "WebKit";
    out.allow_short_blocks_on_a_single_line = ShortBlockStyle::Empty;
    out.space_in_empty_block = true;
    out.indent_width = 4;
    out.continuation_indent_width = 4;
    out.column_limit = 0;
    out.pointer_alignment = PointerAlignmentStyle::Left;
    out.break_before_braces = BraceBreakingStyle::Linux;
    out.break_before_binary_operators = BinaryOperatorBreakStyle::All;
    out.namespace_indentation = NamespaceIndentationKind::Inner;
    return true;
  }
  if (low == "microsoft") {
    out.based_on_style = "Microsoft";
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::None;
    out.allow_short_enums_on_a_single_line = false;
    out.indent_width = 4;
    out.continuation_indent_width = 4;
    out.column_limit = 120;
    out.pointer_alignment = PointerAlignmentStyle::Right;
    out.break_before_braces = BraceBreakingStyle::Allman;
    return true;
  }
  if (low == "gnu") {
    out.based_on_style = "GNU";
    out.indent_width = 2;
    out.continuation_indent_width = 4;
    out.column_limit = 79;
    out.pointer_alignment = PointerAlignmentStyle::Right;
    out.break_before_braces = BraceBreakingStyle::GNU;
    out.space_before_parens = SpaceBeforeParensStyle::Always;
    out.break_before_binary_operators = BinaryOperatorBreakStyle::All;
    return true;
  }
  if (low == "nfcxx") {
    /* Matches nfcxx's C/C++ style in be/ and lib/: 2-space indent, 120-col limit,
       right-aligned pointers, Linux braces (new line before { on functions, attached
       on control statements), aligned trailing comments, no include reordering. */
    out.based_on_style = "nfcxx";
    out.break_template_declarations = true;
    out.allow_short_loops_on_a_single_line = true;
    out.empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::Leave;
    out.align_escaped_newlines = EscapedNewlineAlignment::DontAlign;
    out.indent_width = 2;
    out.continuation_indent_width = 2;
    out.column_limit = 120;
    out.pointer_alignment = PointerAlignmentStyle::Right;
    out.break_before_braces = BraceBreakingStyle::Linux;
    out.indent_case_labels = true;
    out.align_trailing_comments = true;
    out.spaces_before_trailing_comments = 2;
    out.sort_includes = IncludeSortStyle::Never;
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::Inline;
    out.allow_short_if_statements_on_a_single_line = ShortIfStyle::WithoutElse;
    out.allow_short_blocks_on_a_single_line = ShortBlockStyle::Empty;
    return true;
  }
  if (low == "rmc") {
    /* Matches rpg-maker-clone/.clang-format (Chromium-based): 2-space indent,
       4-space continuation indent, 80-col limit, -1 access modifier offset,
       left-aligned pointers, attached braces, Cpp11BracedListStyle,
       FixNamespaceComments, BinPackParameters: false,
       BreakBeforeTernaryOperators: true, CaseSensitive include sorting. */
    get_predefined_style("Chromium", out);
    out.based_on_style = "rmc";
    out.indent_width = 2;
    out.continuation_indent_width = 4;
    out.column_limit = 80;
    out.access_modifier_offset = -1;
    out.indent_case_labels = true;
    out.pointer_alignment = PointerAlignmentStyle::Left;
    out.break_before_braces = BraceBreakingStyle::Attach;
    out.cpp11_braced_list_style = true;
    out.fix_namespace_comments = true;
    out.bin_pack_parameters = false;
    out.break_before_ternary_operators = true;
    out.sort_includes = IncludeSortStyle::CaseSensitive;
    out.spaces_before_trailing_comments = 2;
    out.allow_short_functions_on_a_single_line = ShortFunctionStyle::Inline;
    out.allow_short_if_statements_on_a_single_line = ShortIfStyle::Never;
    out.allow_short_blocks_on_a_single_line = ShortBlockStyle::Never;
    return true;
  }
  return false;
}

static bool parse_bool(const std::string &v, bool &out) {
  std::string low = to_lower(v);
  if (low == "true" || low == "yes" || low == "1") {
    out = true;
    return true;
  }
  if (low == "false" || low == "no" || low == "0") {
    out = false;
    return true;
  }
  return false;
}

static bool apply_kv(const std::string &key, const std::string &val,
                     FormatStyle &s, std::string &err) {
  std::string v = trim(val);
  if (v.size() >= 2 && ((v.front() == '\'' && v.back() == '\'') ||
                        (v.front() == '"' && v.back() == '"'))) {
    v = v.substr(1, v.size() - 2);
  }
  if (key == "BasedOnStyle") {
    if (!get_predefined_style(v, s)) {
      err = "Unknown BasedOnStyle: " + v;
      return false;
    }
    return true;
  }
  if (key == "IndentWidth") {
    s.indent_width = std::max(0, std::stoi(v));
    return true;
  }
  if (key == "TabWidth") {
    s.tab_width = std::max(1, std::stoi(v));
    return true;
  }
  if (key == "ContinuationIndentWidth") {
    s.continuation_indent_width = std::max(0, std::stoi(v));
    return true;
  }
  if (key == "ColumnLimit") {
    s.column_limit = std::max(0, std::stoi(v));
    return true;
  }
  if (key == "AccessModifierOffset") {
    s.access_modifier_offset = std::stoi(v);
    return true;
  }
  if (key == "MaxEmptyLinesToKeep") {
    s.max_empty_lines_to_keep = std::max(0, std::stoi(v));
    return true;
  }
  if (key == "UseTab") {
    std::string low = to_lower(v);
    if (low == "never") s.use_tab = UseTabStyle::Never;
    else if (low == "forindentation" || low == "forcontinuationandindentation")
      s.use_tab = UseTabStyle::ForIndentation;
    else if (low == "always") s.use_tab = UseTabStyle::Always;
    return true;
  }
  if (key == "BreakBeforeBraces") {
    std::string low = to_lower(v);
    if (low == "attach" || low == "mozilla") s.break_before_braces = BraceBreakingStyle::Attach;
    else if (low == "allman") s.break_before_braces = BraceBreakingStyle::Allman;
    else if (low == "linux" || low == "webkit") s.break_before_braces = BraceBreakingStyle::Linux;
    else if (low == "stroustrup") s.break_before_braces = BraceBreakingStyle::Stroustrup;
    else if (low == "gnu") s.break_before_braces = BraceBreakingStyle::GNU;
    return true;
  }
  if (key == "PointerAlignment") {
    std::string low = to_lower(v);
    if (low == "left") s.pointer_alignment = PointerAlignmentStyle::Left;
    else if (low == "right") s.pointer_alignment = PointerAlignmentStyle::Right;
    else if (low == "middle") s.pointer_alignment = PointerAlignmentStyle::Middle;
    return true;
  }
  if (key == "SpaceBeforeParens") {
    std::string low = to_lower(v);
    if (low == "never") s.space_before_parens = SpaceBeforeParensStyle::Never;
    else if (low == "always") s.space_before_parens = SpaceBeforeParensStyle::Always;
    else s.space_before_parens = SpaceBeforeParensStyle::ControlStatements;
    return true;
  }
  if (key == "NamespaceIndentation") {
    std::string low = to_lower(v);
    if (low == "none") s.namespace_indentation = NamespaceIndentationKind::None;
    else if (low == "inner") s.namespace_indentation = NamespaceIndentationKind::Inner;
    else if (low == "all") s.namespace_indentation = NamespaceIndentationKind::All;
    return true;
  }
  if (key == "SortIncludes") {
    std::string low = to_lower(v);
    if (low == "never" || low == "false") s.sort_includes = IncludeSortStyle::Never;
    else if (low == "caseinsensitive") s.sort_includes = IncludeSortStyle::CaseInsensitive;
    else s.sort_includes = IncludeSortStyle::CaseSensitive;
    return true;
  }
  if (key == "AllowShortFunctionsOnASingleLine") {
    std::string low = to_lower(v);
    if (low == "none") s.allow_short_functions_on_a_single_line = ShortFunctionStyle::None;
    else if (low == "empty") s.allow_short_functions_on_a_single_line = ShortFunctionStyle::Empty;
    else if (low == "inline" || low == "inlineonly")
      s.allow_short_functions_on_a_single_line = ShortFunctionStyle::Inline;
    else s.allow_short_functions_on_a_single_line = ShortFunctionStyle::All;
    return true;
  }
  if (key == "AllowShortIfStatementsOnASingleLine") {
    std::string low = to_lower(v);
    if (low == "never" || low == "false")
      s.allow_short_if_statements_on_a_single_line = ShortIfStyle::Never;
    else if (low == "withoutelse")
      s.allow_short_if_statements_on_a_single_line = ShortIfStyle::WithoutElse;
    else
      s.allow_short_if_statements_on_a_single_line = ShortIfStyle::Always;
    return true;
  }
  if (key == "AllowShortBlocksOnASingleLine") {
    std::string low = to_lower(v);
    if (low == "never" || low == "false")
      s.allow_short_blocks_on_a_single_line = ShortBlockStyle::Never;
    else if (low == "empty")
      s.allow_short_blocks_on_a_single_line = ShortBlockStyle::Empty;
    else
      s.allow_short_blocks_on_a_single_line = ShortBlockStyle::Always;
    return true;
  }
  if (key == "BreakBeforeBinaryOperators") {
    std::string low = to_lower(v);
    if (low == "none") s.break_before_binary_operators = BinaryOperatorBreakStyle::None;
    else if (low == "nonassignment")
      s.break_before_binary_operators = BinaryOperatorBreakStyle::NonAssignment;
    else
      s.break_before_binary_operators = BinaryOperatorBreakStyle::All;
    return true;
  }
  if (key == "IndentCaseLabels") {
    parse_bool(v, s.indent_case_labels);
    return true;
  }
  if (key == "SpaceAfterCStyleCast") {
    parse_bool(v, s.space_after_c_style_cast);
    return true;
  }
  if (key == "SpaceInEmptyParentheses") {
    parse_bool(v, s.space_in_empty_parentheses);
    return true;
  }
  if (key == "SpacesInParentheses") {
    parse_bool(v, s.spaces_in_parentheses);
    return true;
  }
  if (key == "SpacesInAngles") {
    parse_bool(v, s.spaces_in_angles);
    return true;
  }
  if (key == "AlignAfterOpenBracket") {
    std::string low = to_lower(v);
    s.align_after_open_bracket = (low != "dontalign" && low != "false");
    return true;
  }
  if (key == "AlignTrailingComments") {
    std::string low = to_lower(v);
    s.align_trailing_comments = (low != "false" && low != "never");
    return true;
  }
  if (key == "SpacesBeforeTrailingComments") {
    s.spaces_before_trailing_comments = std::max(1, std::stoi(v));
    return true;
  }
  if (key == "StatementMacros") {
    /* Inline list: [FOO, BAR] */
    if (v.size() >= 2 && v.front() == '[' && v.back() == ']') {
      std::string inner = v.substr(1, v.size() - 2);
      size_t pos = 0;
      while (pos < inner.size()) {
        size_t c = inner.find(',', pos);
        std::string item = trim(c == std::string::npos ? inner.substr(pos)
                                                       : inner.substr(pos, c - pos));
        if (item.size() >= 2 && ((item.front() == '\'' && item.back() == '\'') ||
                                 (item.front() == '"' && item.back() == '"'))) {
          item = item.substr(1, item.size() - 2);
        }
        if (!item.empty()) s.statement_macros.insert(item);
        pos = (c == std::string::npos) ? inner.size() : c + 1;
      }
    }
    return true;
  }
  if (key == "IndentPPDirectives") {
    std::string low = to_lower(v);
    s.indent_pp_directives = (low != "none" && low != "false");
    return true;
  }
  if (key == "Cpp11BracedListStyle") {
    parse_bool(v, s.cpp11_braced_list_style);
    return true;
  }
  if (key == "FixNamespaceComments") {
    parse_bool(v, s.fix_namespace_comments);
    return true;
  }
  if (key == "BinPackParameters") {
    parse_bool(v, s.bin_pack_parameters);
    return true;
  }
  if (key == "BreakBeforeTernaryOperators") {
    parse_bool(v, s.break_before_ternary_operators);
    return true;
  }
  if (key == "AllowShortLoopsOnASingleLine") {
    parse_bool(v, s.allow_short_loops_on_a_single_line);
    return true;
  }
  if (key == "AllowShortCaseLabelsOnASingleLine") {
    parse_bool(v, s.allow_short_case_labels_on_a_single_line);
    return true;
  }
  if (key == "AllowShortEnumsOnASingleLine") {
    parse_bool(v, s.allow_short_enums_on_a_single_line);
    return true;
  }
  if (key == "KeepEmptyLinesAtTheStartOfBlocks") {
    parse_bool(v, s.keep_empty_lines_at_the_start_of_blocks);
    return true;
  }
  if (key == "InsertNewlineAtEOF") {
    parse_bool(v, s.insert_newline_at_eof);
    return true;
  }
  if (key == "SpaceAfterLogicalNot") {
    parse_bool(v, s.space_after_logical_not);
    return true;
  }
  if (key == "SpaceAfterTemplateKeyword") {
    parse_bool(v, s.space_after_template_keyword);
    return true;
  }
  if (key == "SpaceBeforeAssignmentOperators") {
    parse_bool(v, s.space_before_assignment_operators);
    return true;
  }
  if (key == "SpaceBeforeCaseColon") {
    parse_bool(v, s.space_before_case_colon);
    return true;
  }
  if (key == "SpaceBeforeCpp11BracedList") {
    parse_bool(v, s.space_before_cpp11_braced_list);
    return true;
  }
  if (key == "SpaceBeforeCtorInitializerColon") {
    parse_bool(v, s.space_before_ctor_initializer_colon);
    return true;
  }
  if (key == "SpaceBeforeInheritanceColon") {
    parse_bool(v, s.space_before_inheritance_colon);
    return true;
  }
  if (key == "SpaceBeforeRangeBasedForLoopColon") {
    parse_bool(v, s.space_before_range_based_for_loop_colon);
    return true;
  }
  if (key == "SpaceInEmptyBlock") {
    parse_bool(v, s.space_in_empty_block);
    return true;
  }
  if (key == "SpacesInSquareBrackets") {
    parse_bool(v, s.spaces_in_square_brackets);
    return true;
  }
  if (key == "AlwaysBreakTemplateDeclarations" || key == "BreakTemplateDeclarations") {
    std::string low = to_lower(v);
    s.break_template_declarations = low == "yes" || low == "true";
    return true;
  }
  if (key == "AlignConsecutiveAssignments" || key == "AlignConsecutiveMacros") {
    std::string low = to_lower(v);
    bool on = low != "none" && low != "false";
    (key == "AlignConsecutiveMacros" ? s.align_consecutive_macros : s.align_consecutive_assignments) = on;
    return true;
  }
  if (key == "EmptyLineBeforeAccessModifier") {
    std::string low = to_lower(v);
    if (low == "never") s.empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::Never;
    else if (low == "leave") s.empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::Leave;
    else if (low == "always") s.empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::Always;
    else s.empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::LogicalBlock;
    return true;
  }
  if (key == "AlignEscapedNewlines") {
    std::string low = to_lower(v);
    if (low == "dontalign") s.align_escaped_newlines = EscapedNewlineAlignment::DontAlign;
    else if (low == "left") s.align_escaped_newlines = EscapedNewlineAlignment::Left;
    else s.align_escaped_newlines = EscapedNewlineAlignment::Right;
    return true;
  }
  if (key == "LineEnding") {
    std::string low = to_lower(v);
    if (low == "lf") s.line_ending = LineEndingStyle::LF;
    else if (low == "crlf") s.line_ending = LineEndingStyle::CRLF;
    else if (low == "derivecrlf") s.line_ending = LineEndingStyle::DeriveCRLF;
    else s.line_ending = LineEndingStyle::DeriveLF;
    return true;
  }
  if (key == "BitFieldColonSpacing") {
    std::string low = to_lower(v);
    if (low == "none") s.bit_field_colon_spacing = BitFieldColonStyle::None;
    else if (low == "before") s.bit_field_colon_spacing = BitFieldColonStyle::Before;
    else if (low == "after") s.bit_field_colon_spacing = BitFieldColonStyle::After;
    else s.bit_field_colon_spacing = BitFieldColonStyle::Both;
    return true;
  }
  /* Ignore unknown clang-format keys gracefully so real-world .clang-format
     files (e.g. 3rd/mir/.clang-format) work out of the box. */
  return true;
}

static std::string unquote_yaml(const std::string &raw) {
  std::string v = trim(raw);
  if (v.size() >= 2 && ((v.front() == '\'' && v.back() == '\'') ||
                        (v.front() == '"' && v.back() == '"'))) {
    return v.substr(1, v.size() - 2);
  }
  return v;
}

static std::string strip_yaml_comment(const std::string &line) {
  bool in_sq = false;
  bool in_dq = false;
  for (size_t i = 0; i < line.size(); i++) {
    char c = line[i];
    if (c == '\'' && !in_dq) in_sq = !in_sq;
    else if (c == '"' && !in_sq) in_dq = !in_dq;
    else if (c == '#' && !in_sq && !in_dq) return line.substr(0, i);
  }
  return line;
}

static void apply_include_category_kv(const std::string &k, const std::string &v,
                                      IncludeCategory &cat) {
  std::string uv = unquote_yaml(v);
  if (k == "Regex") {
    cat.regex = uv;
  } else if (k == "Priority") {
    cat.priority = std::stoi(uv);
  } else if (k == "SortPriority") {
    cat.sort_priority = std::stoi(uv);
  } else if (k == "CaseSensitive") {
    parse_bool(uv, cat.case_sensitive);
  }
}

bool parse_style_yaml(const std::string &text, FormatStyle &style, std::string &err) {
  std::string t = trim(text);
  if (t.empty()) return true;

  /* Inline JSON/YAML flow mapping: {BasedOnStyle: LLVM, IndentWidth: 4} */
  if (t.front() == '{' && t.back() == '}') {
    std::string body = t.substr(1, t.size() - 2);
    size_t pos = 0;
    while (pos < body.size()) {
      size_t comma = body.find(',', pos);
      std::string item = (comma == std::string::npos) ? body.substr(pos)
                                                      : body.substr(pos, comma - pos);
      pos = (comma == std::string::npos) ? body.size() : comma + 1;
      item = trim(item);
      if (item.empty()) continue;
      size_t colon = item.find(':');
      if (colon == std::string::npos) continue;
      std::string k = trim(item.substr(0, colon));
      std::string v = trim(item.substr(colon + 1));
      if (!apply_kv(k, v, style, err)) return false;
    }
    return true;
  }

  /* Line-oriented YAML (.clang-format) */
  std::istringstream iss(text);
  std::string line;
  std::string active_section;
  while (std::getline(iss, line)) {
    line = strip_yaml_comment(line);
    size_t indent = 0;
    while (indent < line.size() && (line[indent] == ' ' || line[indent] == '\t')) indent++;
    std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed == "---" || trimmed == "...") continue;

    /* Nested lines (indented or list items under an active section) */
    if (indent > 0 || trimmed.front() == '-') {
      if (active_section == "StatementMacros" && trimmed.front() == '-') {
        std::string item = unquote_yaml(trimmed.substr(1));
        if (!item.empty()) style.statement_macros.insert(item);
      } else if (active_section == "IncludeCategories") {
        if (trimmed.front() == '-') {
          style.include_categories.push_back(IncludeCategory{});
          std::string rest = trim(trimmed.substr(1));
          size_t colon = rest.find(':');
          if (colon != std::string::npos) {
            std::string k = trim(rest.substr(0, colon));
            std::string v = trim(rest.substr(colon + 1));
            apply_include_category_kv(k, v, style.include_categories.back());
          }
        } else if (!style.include_categories.empty()) {
          size_t colon = trimmed.find(':');
          if (colon != std::string::npos) {
            std::string k = trim(trimmed.substr(0, colon));
            std::string v = trim(trimmed.substr(colon + 1));
            apply_include_category_kv(k, v, style.include_categories.back());
          }
        }
      } else if (active_section == "AlignConsecutiveAssignments" ||
                 active_section == "AlignConsecutiveMacros") {
        size_t colon = trimmed.find(':');
        if (colon != std::string::npos && trim(trimmed.substr(0, colon)) == "Enabled") {
          parse_bool(unquote_yaml(trimmed.substr(colon + 1)),
                     active_section == "AlignConsecutiveMacros" ? style.align_consecutive_macros
                                                                : style.align_consecutive_assignments);
        }
      } else if (active_section == "AlignTrailingComments") {
        size_t colon = trimmed.find(':');
        if (colon != std::string::npos) {
          std::string k = trim(trimmed.substr(0, colon));
          std::string v = unquote_yaml(trimmed.substr(colon + 1));
          if (k == "Kind") {
            std::string low = to_lower(v);
            style.align_trailing_comments = (low != "never" && low != "false");
          }
        }
      }
      continue;
    }

    size_t colon = trimmed.find(':');
    if (colon == std::string::npos) continue;
    std::string k = trim(trimmed.substr(0, colon));
    std::string v = trim(trimmed.substr(colon + 1));
    if (v.empty()) {
      active_section = k;
      if (k == "IncludeCategories") {
        style.include_categories.clear();
      }
      continue;
    }
    active_section.clear();
    if (!apply_kv(k, v, style, err)) return false;
  }
  return true;
}

static bool find_config_file(const std::string &filename, std::string &found_path) {
  std::string dir = filename;
  size_t slash = dir.find_last_of('/');
  if (slash == std::string::npos) {
    dir = ".";
  } else if (slash == 0) {
    dir = "/";
  } else {
    dir = dir.substr(0, slash);
  }

  /* Canonicalize starting directory if possible */
  char *rp = realpath(dir.c_str(), nullptr);
  if (rp) {
    dir = rp;
    free(rp);
  }

  for (;;) {
    std::string cand1 = dir + "/.clang-format";
    if (file_exists(cand1)) {
      found_path = cand1;
      return true;
    }
    std::string cand2 = dir + "/_clang-format";
    if (file_exists(cand2)) {
      found_path = cand2;
      return true;
    }
    if (dir == "/" || dir.empty() || dir == ".") break;
    size_t p = dir.find_last_of('/');
    if (p == std::string::npos) break;
    dir = (p == 0) ? "/" : dir.substr(0, p);
  }
  return false;
}

bool resolve_style(const std::string &style_arg, const std::string &fallback_style,
                   const std::string &filename, FormatStyle &out, std::string &err) {
  if (!get_predefined_style(fallback_style.empty() ? "LLVM" : fallback_style, out)) {
    err = "Unknown fallback style: " + fallback_style;
    return false;
  }
  if (style_arg.empty() || style_arg == "file") {
    std::string cfg;
    if (find_config_file(filename.empty() ? "." : filename, cfg)) {
      std::ifstream ifs(cfg);
      std::stringstream ss;
      ss << ifs.rdbuf();
      return parse_style_yaml(ss.str(), out, err);
    }
    return true;
  }
  if (style_arg.rfind("file:", 0) == 0) {
    std::string cfg = style_arg.substr(5);
    std::ifstream ifs(cfg);
    if (!ifs) {
      err = "Cannot open style file: " + cfg;
      return false;
    }
    std::stringstream ss;
    ss << ifs.rdbuf();
    return parse_style_yaml(ss.str(), out, err);
  }
  if (style_arg.front() == '{') {
    return parse_style_yaml(style_arg, out, err);
  }
  if (get_predefined_style(style_arg, out)) {
    return true;
  }
  err = "Unknown style: " + style_arg;
  return false;
}

std::string dump_style_yaml(const FormatStyle &s) {
  std::ostringstream os;
  os << "---\n";
  os << "BasedOnStyle: " << s.based_on_style << "\n";
  os << "IndentWidth: " << s.indent_width << "\n";
  os << "TabWidth: " << s.tab_width << "\n";
  os << "ContinuationIndentWidth: " << s.continuation_indent_width << "\n";
  os << "ColumnLimit: " << s.column_limit << "\n";
  os << "AccessModifierOffset: " << s.access_modifier_offset << "\n";
  os << "MaxEmptyLinesToKeep: " << s.max_empty_lines_to_keep << "\n";
  os << "UseTab: "
     << (s.use_tab == UseTabStyle::Never
             ? "Never"
             : (s.use_tab == UseTabStyle::Always ? "Always" : "ForIndentation"))
     << "\n";
  os << "BreakBeforeBraces: "
     << (s.break_before_braces == BraceBreakingStyle::Attach
             ? "Attach"
             : (s.break_before_braces == BraceBreakingStyle::Allman
                    ? "Allman"
                    : (s.break_before_braces == BraceBreakingStyle::Linux
                           ? "Linux"
                           : (s.break_before_braces == BraceBreakingStyle::Stroustrup
                                  ? "Stroustrup"
                                  : "GNU"))))
     << "\n";
  os << "PointerAlignment: "
     << (s.pointer_alignment == PointerAlignmentStyle::Left
             ? "Left"
             : (s.pointer_alignment == PointerAlignmentStyle::Right ? "Right" : "Middle"))
     << "\n";
  os << "SpaceBeforeParens: "
     << (s.space_before_parens == SpaceBeforeParensStyle::Always
             ? "Always"
             : (s.space_before_parens == SpaceBeforeParensStyle::Never
                    ? "Never"
                    : "ControlStatements"))
     << "\n";
  os << "NamespaceIndentation: "
     << (s.namespace_indentation == NamespaceIndentationKind::None
             ? "None"
             : (s.namespace_indentation == NamespaceIndentationKind::Inner ? "Inner" : "All"))
     << "\n";
  os << "SortIncludes: "
     << (s.sort_includes == IncludeSortStyle::Never
             ? "Never"
             : (s.sort_includes == IncludeSortStyle::CaseInsensitive ? "CaseInsensitive"
                                                                     : "CaseSensitive"))
     << "\n";
  os << "IndentCaseLabels: " << (s.indent_case_labels ? "true" : "false") << "\n";
  os << "SpaceAfterCStyleCast: " << (s.space_after_c_style_cast ? "true" : "false") << "\n";
  os << "SpaceInEmptyParentheses: " << (s.space_in_empty_parentheses ? "true" : "false") << "\n";
  os << "SpacesInParentheses: " << (s.spaces_in_parentheses ? "true" : "false") << "\n";
  os << "SpacesInAngles: " << (s.spaces_in_angles ? "true" : "false") << "\n";
  os << "AlignAfterOpenBracket: " << (s.align_after_open_bracket ? "Align" : "DontAlign") << "\n";
  os << "AlignTrailingComments: " << (s.align_trailing_comments ? "true" : "false") << "\n";
  os << "SpacesBeforeTrailingComments: " << s.spaces_before_trailing_comments << "\n";
  os << "IndentPPDirectives: " << (s.indent_pp_directives ? "BeforeHash" : "None") << "\n";
  os << "Cpp11BracedListStyle: " << (s.cpp11_braced_list_style ? "true" : "false") << "\n";
  os << "FixNamespaceComments: " << (s.fix_namespace_comments ? "true" : "false") << "\n";
  os << "BinPackParameters: " << (s.bin_pack_parameters ? "true" : "false") << "\n";
  os << "BreakBeforeTernaryOperators: "
     << (s.break_before_ternary_operators ? "true" : "false") << "\n";
  os << "AllowShortLoopsOnASingleLine: " << (s.allow_short_loops_on_a_single_line ? "true" : "false") << "\n";
  os << "AllowShortCaseLabelsOnASingleLine: " << (s.allow_short_case_labels_on_a_single_line ? "true" : "false") << "\n";
  os << "AllowShortEnumsOnASingleLine: " << (s.allow_short_enums_on_a_single_line ? "true" : "false") << "\n";
  os << "KeepEmptyLinesAtTheStartOfBlocks: " << (s.keep_empty_lines_at_the_start_of_blocks ? "true" : "false") << "\n";
  os << "InsertNewlineAtEOF: " << (s.insert_newline_at_eof ? "true" : "false") << "\n";
  os << "SpaceAfterLogicalNot: " << (s.space_after_logical_not ? "true" : "false") << "\n";
  os << "SpaceAfterTemplateKeyword: " << (s.space_after_template_keyword ? "true" : "false") << "\n";
  os << "SpaceBeforeAssignmentOperators: " << (s.space_before_assignment_operators ? "true" : "false") << "\n";
  os << "SpaceBeforeCaseColon: " << (s.space_before_case_colon ? "true" : "false") << "\n";
  os << "SpaceBeforeCpp11BracedList: " << (s.space_before_cpp11_braced_list ? "true" : "false") << "\n";
  os << "SpaceBeforeCtorInitializerColon: " << (s.space_before_ctor_initializer_colon ? "true" : "false") << "\n";
  os << "SpaceBeforeInheritanceColon: " << (s.space_before_inheritance_colon ? "true" : "false") << "\n";
  os << "SpaceBeforeRangeBasedForLoopColon: " << (s.space_before_range_based_for_loop_colon ? "true" : "false") << "\n";
  os << "SpaceInEmptyBlock: " << (s.space_in_empty_block ? "true" : "false") << "\n";
  os << "SpacesInSquareBrackets: " << (s.spaces_in_square_brackets ? "true" : "false") << "\n";
  os << "AlwaysBreakTemplateDeclarations: " << (s.break_template_declarations ? "Yes" : "MultiLine") << "\n";
  os << "AlignConsecutiveAssignments: " << (s.align_consecutive_assignments ? "Consecutive" : "None") << "\n";
  os << "AlignConsecutiveMacros: " << (s.align_consecutive_macros ? "Consecutive" : "None") << "\n";
  static const char *const kFn[] = {"None", "Empty", "Inline", "All"};
  static const char *const kIf[] = {"Never", "WithoutElse", "AllIfsAndElse"};
  static const char *const kBlock[] = {"Never", "Empty", "Always"};
  static const char *const kAccess[] = {"Never", "Leave", "LogicalBlock", "Always"};
  static const char *const kEsc[] = {"DontAlign", "Left", "Right"};
  static const char *const kEol[] = {"LF", "CRLF", "DeriveLF", "DeriveCRLF"};
  static const char *const kBit[] = {"Both", "None", "Before", "After"};
  os << "AllowShortFunctionsOnASingleLine: " << kFn[(int)s.allow_short_functions_on_a_single_line] << "\n";
  os << "AllowShortIfStatementsOnASingleLine: " << kIf[(int)s.allow_short_if_statements_on_a_single_line] << "\n";
  os << "AllowShortBlocksOnASingleLine: " << kBlock[(int)s.allow_short_blocks_on_a_single_line] << "\n";
  os << "EmptyLineBeforeAccessModifier: " << kAccess[(int)s.empty_line_before_access_modifier] << "\n";
  os << "AlignEscapedNewlines: " << kEsc[(int)s.align_escaped_newlines] << "\n";
  os << "LineEnding: " << kEol[(int)s.line_ending] << "\n";
  os << "BitFieldColonSpacing: " << kBit[(int)s.bit_field_colon_spacing] << "\n";
  if (!s.include_categories.empty()) {
    os << "IncludeCategories:\n";
    for (const auto &cat : s.include_categories) {
      os << "  - Regex: '" << cat.regex << "'\n";
      os << "    Priority: " << cat.priority << "\n";
      os << "    SortPriority: " << cat.sort_priority << "\n";
      os << "    CaseSensitive: " << (cat.case_sensitive ? "true" : "false") << "\n";
    }
  }
  os << "...\n";
  return os.str();
}

} // namespace edgfmt
