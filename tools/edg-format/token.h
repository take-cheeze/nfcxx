#ifndef EDG_FORMAT_TOKEN_H
#define EDG_FORMAT_TOKEN_H

#include "edg_lex_bridge.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace edgfmt {

enum class TokenRole {
  Unknown = 0,
  LineComment,
  BlockComment,
  PointerOrReference,
  UnaryOperator,
  BinaryOperator,
  TemplateOpener,
  TemplateCloser,
  CStyleCastLParen,
  CStyleCastRParen,
  ConditionalExpr,     /* ? or : in ternary */
  InheritanceColon,    /* : in class A : B */
  CtorInitializerColon,/* : in Foo() : x(1) */
  RangeBasedForColon,  /* : in for (auto x : v) */
  BitFieldColon,       /* : in int x : 4; */
  LabelColon,          /* : in label: / case X: / public: */
  TrailingReturnArrow, /* -> in auto f() -> int */
  AttributeLBracket,   /* [[ or [[= */
  AttributeRBracket,   /* ]] */
  LambdaLBracket,
  LambdaRBracket,
  FunctionCallLParen,
  ControlLParen,
  DesignatedInitDot,
  ImplicitStringLiteral,
};

struct FormatToken {
  EdgRawTokKind kind = EDG_TOK_UNKNOWN;
  TokenRole role = TokenRole::Unknown;

  std::string text;
  size_t offset = 0;      /* byte offset in original source */
  size_t length = 0;      /* byte length in original source */
  uint32_t line = 0;      /* 1-based physical line */
  uint32_t col = 0;       /* 1-based physical column */
  uint32_t end_line = 0;  /* 1-based physical end line */

  int newlines_before = 0;
  bool had_space_before = false;
  bool is_first_on_line = false;
  bool is_comment = false;
  bool is_trailing_comment = false;
  bool is_keyword = false;
  bool is_type_keyword = false;
  bool is_control_keyword = false;
  bool is_access_specifier = false;
  bool is_escaped_newline_before = false; /* preceded by `\` + `\n` */

  /* Filled by TokenAnnotator: */
  bool space_required_before = false;
  bool can_break_before = false;
  bool must_break_before = false;
  int split_penalty = 100;
  int matching_index = -1; /* index within its UnwrappedLine */

  bool is(EdgRawTokKind k) const { return kind == k; }
  bool is_one_of(EdgRawTokKind a, EdgRawTokKind b) const { return kind == a || kind == b; }
  bool is_text(const char *s) const { return text == s; }
};

// Reconstructs a lossless stream of FormatTokens (including all // and /* */ comments
// and blank-line counts) by merging EDG's raw tokens with the original source.
std::vector<FormatToken> reconstruct_tokens(const std::string &src,
                                            const EdgRawToken *raw,
                                            size_t count);

bool is_cpp_keyword(const std::string &s);
bool is_type_keyword(const std::string &s);
bool is_control_keyword(const std::string &s);
bool is_access_specifier(const std::string &s);

/* Returns +1 for `clang-format off`, -1 for `clang-format on`, 0 otherwise. */
int check_clang_format_toggle(const std::string &comment_text);

} // namespace edgfmt

#endif // EDG_FORMAT_TOKEN_H
