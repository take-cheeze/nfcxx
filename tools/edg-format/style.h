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
enum class EmptyLineBeforeAccessStyle { Never, Leave, LogicalBlock, Always };
enum class EscapedNewlineAlignment { DontAlign, Left, Right };
enum class LineEndingStyle { LF, CRLF, DeriveLF, DeriveCRLF };
enum class BitFieldColonStyle { Both, None, Before, After };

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

  EmptyLineBeforeAccessStyle empty_line_before_access_modifier = EmptyLineBeforeAccessStyle::LogicalBlock;
  EscapedNewlineAlignment align_escaped_newlines = EscapedNewlineAlignment::Right;
  LineEndingStyle line_ending = LineEndingStyle::DeriveLF;
  BitFieldColonStyle bit_field_colon_spacing = BitFieldColonStyle::Both;

  bool allow_short_loops_on_a_single_line = false;
  bool allow_short_case_labels_on_a_single_line = false;
  bool allow_short_enums_on_a_single_line = true;
  bool keep_empty_lines_at_the_start_of_blocks = true;
  bool break_template_declarations = false; /* false: MultiLine */
  bool align_consecutive_assignments = false;
  bool align_consecutive_macros = false;
  bool insert_newline_at_eof = false;
  bool space_after_logical_not = false;
  bool space_after_template_keyword = true;
  bool space_before_assignment_operators = true;
  bool space_before_case_colon = false;
  bool space_before_cpp11_braced_list = false;
  bool space_before_ctor_initializer_colon = true;
  bool space_before_inheritance_colon = true;
  bool space_before_range_based_for_loop_colon = true;
  bool space_in_empty_block = false;
  bool spaces_in_square_brackets = false;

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
