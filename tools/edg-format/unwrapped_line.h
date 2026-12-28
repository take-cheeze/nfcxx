#ifndef EDG_FORMAT_UNWRAPPED_LINE_H
#define EDG_FORMAT_UNWRAPPED_LINE_H

#include "style.h"
#include "token.h"

#include <string>
#include <vector>

namespace edgfmt {

/* What the trailing `{` of a line opens (None: the line doesn't open a block). */
enum class OpenKind { None, Function, Lambda, Record, Enum, Control, Block };
/* Control header whose unbraced body is on the following line(s). */
enum class BodyKind { None, If, ElseIf, Else, Loop, Other };

struct UnwrappedLine {
  int level = 0;                 /* logical indent level */
  int pp_level = 0;              /* preprocessor #if nesting depth */
  int empty_lines_before = 0;    /* blank lines preserved before this line */
  uint32_t orig_start_line = 0;  /* 1-based first original physical line */
  uint32_t orig_end_line = 0;    /* 1-based last original physical line */
  bool is_pp_directive = false;  /* starts with # */
  bool is_include = false;       /* #include ... */
  bool is_define = false;        /* #define ... */
  bool is_verbatim = false;      /* clang-format off ... on region */
  bool is_comment_only = false;  /* standalone comment line */
  bool is_access_modifier = false;
  bool is_case_or_default = false;
  bool is_label = false;
  bool is_initializer_item = false;
  bool in_record = false;        /* directly inside a class/struct/union body */
  OpenKind opens = OpenKind::None;
  BodyKind body = BodyKind::None;
  std::string verbatim_text;     /* populated when is_verbatim == true */
  std::vector<FormatToken> tokens;
};

/* Parses the lossless FormatToken stream into logical UnwrappedLines, tracking
   scopes, brace styles, #if/#else/#endif branches, and clang-format off/on. */
std::vector<UnwrappedLine> build_unwrapped_lines(const std::string &src,
                                                 const std::vector<FormatToken> &tokens,
                                                 const FormatStyle &style);

} // namespace edgfmt

#endif // EDG_FORMAT_UNWRAPPED_LINE_H
