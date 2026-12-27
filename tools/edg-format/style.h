#ifndef EDG_FORMAT_STYLE_H
#define EDG_FORMAT_STYLE_H

#include <string>
#include <unordered_set>
#include <vector>

namespace edgfmt {

enum class UseTabStyle { Never, ForIndentation, Always };
enum class BraceBreakingStyle { Attach, Allman, Linux, Stroustrup, GNU };
enum class PointerAlignmentStyle { Left, Right, Middle };
enum class SpaceBeforeParensStyle { ControlStatements, Always, Never };
enum class NamespaceIndentationKind { None, Inner, All };
enum class IncludeSortStyle { Never, CaseSensitive, CaseInsensitive };
enum class ShortFunctionStyle { None, Empty, Inline, All };
enum class ShortIfStyle { Never, WithoutElse, Always };
enum class ShortBlockStyle { Never, Empty, Always };
enum class BinaryOperatorBreakStyle { None, NonAssignment, All };

struct IncludeCategory {
  std::string regex;
  int priority = 0;
  int sort_priority = 0;
  bool case_sensitive = false;
};

struct FormatStyle {
  std::string based_on_style = "LLVM";
  int indent_width = 2;
  int tab_width = 8;
  int continuation_indent_width = 4;
  int column_limit = 80;
  int access_modifier_offset = -2;
  int max_empty_lines_to_keep = 1;

  UseTabStyle use_tab = UseTabStyle::Never;
  BraceBreakingStyle break_before_braces = BraceBreakingStyle::Attach;
  PointerAlignmentStyle pointer_alignment = PointerAlignmentStyle::Right;
  SpaceBeforeParensStyle space_before_parens = SpaceBeforeParensStyle::ControlStatements;
  NamespaceIndentationKind namespace_indentation = NamespaceIndentationKind::None;
  IncludeSortStyle sort_includes = IncludeSortStyle::CaseSensitive;
  ShortFunctionStyle allow_short_functions_on_a_single_line = ShortFunctionStyle::All;
  ShortIfStyle allow_short_if_statements_on_a_single_line = ShortIfStyle::Never;
  ShortBlockStyle allow_short_blocks_on_a_single_line = ShortBlockStyle::Never;
  BinaryOperatorBreakStyle break_before_binary_operators = BinaryOperatorBreakStyle::None;

  bool indent_case_labels = false;
  bool space_after_c_style_cast = false;
  bool space_in_empty_parentheses = false;
  bool spaces_in_parentheses = false;
  bool spaces_in_angles = false;
  bool align_after_open_bracket = true;
  bool align_trailing_comments = true;
  int spaces_before_trailing_comments = 1;
  bool indent_pp_directives = false;
  bool cpp11_braced_list_style = false;
  bool fix_namespace_comments = false;
  bool bin_pack_parameters = true;
  bool break_before_ternary_operators = true;
  std::vector<IncludeCategory> include_categories;
  std::unordered_set<std::string> statement_macros;
};

/* Returns a built-in preset style (LLVM, Google, Chromium, Mozilla, WebKit,
   Microsoft, GNU, nfcxx, rmc). Returns false if unknown. */
bool get_predefined_style(const std::string &name, FormatStyle &out);

/* Parses a .clang-format YAML file or inline `{Key: Value, ...}` string onto
   `style`. Returns true on success; on failure sets `err`. */
bool parse_style_yaml(const std::string &text, FormatStyle &style, std::string &err);

/* Resolves `--style=...` (including `file`, `file:<path>`, inline `{...}`, or
   preset name) with `--fallback-style=...` and `filename` for directory walk. */
bool resolve_style(const std::string &style_arg, const std::string &fallback_style,
                   const std::string &filename, FormatStyle &out, std::string &err);

/* Serializes `style` as `.clang-format` YAML (`--dump-config`). */
std::string dump_style_yaml(const FormatStyle &style);

} // namespace edgfmt

#endif // EDG_FORMAT_STYLE_H
