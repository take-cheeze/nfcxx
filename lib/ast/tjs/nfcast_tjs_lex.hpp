// nfcast-tjs lexer (M1): dependency-free C++17 port of rpg-maker-clone/scripts/tjs2/tjs_lexer.rb.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nfcast {
namespace tjs {

enum TokenKind {
  TK_EOF = 0,
  TK_IDENT,
  TK_KEYWORD,
  TK_NUMBER,
  TK_STRING,
  TK_OP,
  TK_REGEX,
  TK_UNKNOWN
};

struct Token {
  TokenKind kind = TK_EOF;
  std::string value;   // ident/keyword/string/op/unknown text
  std::string flags;    // regex flags (when kind == TK_REGEX)
  double num = 0;      // numeric value when kind == TK_NUMBER
  bool is_int = false;
  int line = 1;
};

// TjsLexer for TJS2 source. Never raises on unfamiliar input: unknown characters
// become TK_UNKNOWN tokens, unterminated strings/comments are consumed
// tolerantly. Mirrors tjs_lexer.rb.
struct TjsLexer {
  std::string src;
  std::size_t pos = 0;
  int line = 1;
  std::vector<Token> tokens;

  explicit TjsLexer(std::string_view s);

  void run();
  bool eof() const { return pos >= src.size(); }
  char cur() const { return eof() ? '\0' : src[pos]; }
  char peek(std::size_t off = 1) const {
    std::size_t i = pos + off;
    return (i < src.size()) ? src[i] : '\0';
  }

  static bool is_keyword(const std::string& w);

 private:
  void scan_comment();
  void scan_string(char quote);
  void scan_ident();
  void scan_number();
  void scan_operator_or_unknown();
  void scan_regex();

  bool regex_context() const;
  bool regex_closing_on_line() const;
};

std::vector<Token> tokenize(std::string_view src);

} // namespace tjs
} // namespace nfcast
