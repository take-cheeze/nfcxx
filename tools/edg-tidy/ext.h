#ifndef EDG_TIDY_EXT_H
#define EDG_TIDY_EXT_H

/* Checks added from their own files under ext/: each file registers its names
   and, if it has them, a token pass and a filter for semantic diagnostics. */

#include <regex>
#include <unordered_set>
#include <initializer_list>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "config.h"
#include "diagnostic.h"
#include "edg_tidy_bridge.h"

namespace edgtidy {

struct Tok {
  int kind = 0;
  uint32_t line = 0;
  uint32_t col = 0;
  size_t offset = 0;
  uint32_t len = 0;
  std::string text;

  bool is_id(std::string_view s) const {
    return kind == EDG_TOK_IDENTIFIER && text == s;
  }
};

/* Index of the bracket closing the one at `open_idx`, or npos. */
size_t find_matching(const std::vector<Tok> &toks, size_t open_idx);
/* Index of the last token of the statement starting at `start`, or npos. */
size_t find_statement_end(const std::vector<Tok> &toks, size_t start);
bool is_header_path(const std::string &path);
/* Whether the range object named by [from, to) is reached without a call:
   the use-ranges checks leave `v[i]`, `opt->` and `f()` alone, as their
   begin() and end() may name different ranges. */
bool plain_range(const std::vector<Tok> &t, size_t from, size_t to);
/* Where clang-tidy puts the closing brace of a body that ends at `p`. */
size_t closing_brace_position(const std::string &s, size_t p, bool ended);
/* The code tokens of `buf`: no newlines, comments or directives. */
std::vector<Tok> code_tokens(const SourceBuffer &buf, bool is_cpp);

/* Which tokens stand in the arguments of one of the file's function-like
   macros. */
inline std::vector<bool> macro_argument_tokens(const SourceBuffer &buf, const std::vector<Tok> &toks) {
  std::unordered_set<std::string> names;
  static const std::regex define("(^|\\n)[ \\t]*#[ \\t]*define[ \\t]+([A-Za-z_]\\w*)\\(");
  for (std::sregex_iterator m(buf.text.begin(), buf.text.end(), define), end; m != end; ++m) names.insert((*m)[2]);
  std::vector<bool> inside(toks.size(), false);
  if (names.empty()) return inside;
  int depth = 0; /* parentheses since the outermost invocation's */
  for (size_t i = 0; i < toks.size(); ++i) {
    if (depth == 0) {
      if (i + 1 < toks.size() && toks[i + 1].kind == EDG_TOK_LPAREN && names.count(toks[i].text)) {
        depth = 1;
        ++i;
      }
      continue;
    }
    inside[i] = true;
    if (toks[i].kind == EDG_TOK_LPAREN) ++depth;
    else if (toks[i].kind == EDG_TOK_RPAREN) --depth;
  }
  return inside;
}

/* The code tokens of the primary file: no newlines, comments or directives. */
struct TokenPass {
  const SourceBuffer &buf;
  const std::vector<Tok> &toks;
  bool is_cpp;
  const CheckFilter &filter;
  std::vector<Diagnostic> &out;

  void report(uint32_t line, uint32_t col, const char *check, const std::string &msg) const {
    out.push_back({buf.path, line, col, check, msg, {}, false});
  }
  void report(const Tok &t, const char *check, const std::string &msg) const {
    report(t.line, t.col, check, msg);
  }
};

/* What a `#define` of the primary file expands to, as far as the token passes
   care: a use of the name stands for these at the use. */
struct MacroShape {
  bool do_loop = false;
  bool loop = false; /* any loop, do included */
  int negated = -1;  /* the parameter the body writes as `!(x)` */
};
std::unordered_map<std::string, MacroShape> macro_shapes(const std::string &text);

/* Sees each semantic diagnostic before it is kept; `at` is its byte offset.
   May move or reword `d`; returns false to drop it. */
using PostFilter = bool (*)(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d);
using TokenCheck = void (*)(const TokenPass &pass);

struct Extension {
  std::vector<CheckInfo> checks;
  std::vector<const char *> opt_in; /* off unless a --checks glob names them */
  std::vector<const char *> renames; /* aliases that report under their own name */
  TokenCheck tokens = nullptr;
  PostFilter post = nullptr;
};

std::vector<Extension> &extensions();

struct RegisterExtension {
  explicit RegisterExtension(const Extension &e) { extensions().push_back(e); }
};

}  // namespace edgtidy

#endif  // EDG_TIDY_EXT_H
