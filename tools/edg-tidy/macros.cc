#include "macros.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <unordered_set>

#include "config.h"
#include "ext.h"

namespace edgtidy {
namespace {

struct Span {
  size_t begin, end; /* the name and the last character */
};

struct Range {
  uint32_t line, col, end_line, end_col;
};

std::map<std::string, std::vector<Range>> &noted() {
  static std::map<std::string, std::vector<Range>> ranges;
  return ranges;
}

/* The checks with the option: its default, and whether it leaves only the
   bodies out, keeping what is written in an invocation's arguments. */
struct IgnoresMacros {
  const char *check;
  bool def;
  bool body_only;
};

const IgnoresMacros kChecks[] = {
    {"bugprone-chained-comparison", false, false},
    {"bugprone-lambda-function-name", false, false},
    {"cert-dcl16-c", true, true},
    {"cppcoreguidelines-avoid-non-const-global-variables", false, false},
    {"cppcoreguidelines-use-enum-class", false, false},
    {"modernize-pass-by-value", false, false},
    {"modernize-type-traits", false, false},
    {"modernize-use-bool-literals", true, false},
    {"modernize-use-designated-initializers", true, false},
    {"modernize-use-equals-default", true, false},
    {"modernize-use-equals-delete", true, false},
    {"modernize-use-using", true, false},
    {"readability-avoid-const-params-in-decls", true, false},
    {"readability-avoid-return-with-void-value", true, false},
    {"readability-inconsistent-declaration-parameter-name", true, false},
    {"readability-redundant-casting", true, false},
    {"readability-redundant-declaration", true, false},
    {"readability-redundant-member-init", false, false},
    {"readability-redundant-smartptr-get", true, false},
    {"readability-trivial-switch", true, false},
    {"readability-uppercase-literal-suffix", true, true},
};

const IgnoresMacros *rule_of(const std::string &check) {
  for (const IgnoresMacros &r : kChecks) {
    if (check == r.check) return &r;
  }
  return nullptr;
}

bool word_char(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_'; }

/* The invocations of the macros this file defines, for a run without the
   front end, and the `#define` directives themselves. */
void text_spans(const SourceBuffer &buf, std::vector<Span> &uses, std::vector<Span> &bodies) {
  const std::string &s = buf.text;
  std::unordered_set<std::string> names;
  for (size_t line : buf.line_offsets) {
    size_t at = s.find_first_not_of(" \t", line);
    if (at == std::string::npos || s[at] != '#') continue;
    at = s.find_first_not_of(" \t", at + 1);
    if (at == std::string::npos || s.compare(at, 6, "define") != 0) continue;
    at = s.find_first_not_of(" \t", at + 6);
    if (at == std::string::npos) continue;
    size_t end = at;
    while (end < s.size() && word_char(s[end])) ++end;
    names.insert(s.substr(at, end - at));
    size_t last = s.find('\n', end);
    while (last != std::string::npos && (s[last - 1] == '\\' || (s[last - 1] == '\r' && s[last - 2] == '\\'))) {
      last = s.find('\n', last + 1);
    }
    bodies.push_back({line, last == std::string::npos ? s.size() : last});
  }
  if (names.empty()) return;
  const std::vector<Tok> toks = code_tokens(buf, true);
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != EDG_TOK_IDENTIFIER || !names.count(toks[i].text)) continue;
    Span span{toks[i].offset, toks[i].offset + toks[i].len - 1};
    if (i + 1 < toks.size() && toks[i + 1].text == "(") {
      const size_t close = find_matching(toks, i + 1);
      if (close != std::string::npos) span.end = toks[close].offset;
    }
    uses.push_back(span);
  }
}

}  // namespace

void note_macro_range(const std::string &path, uint32_t line, uint32_t col, uint32_t end_line, uint32_t end_col) {
  noted()[path].push_back({line, col, end_line, end_col});
}

void ignore_macros(const SourceBuffer &buf, std::vector<Diagnostic> &diags) {
  bool read = false;
  std::vector<Span> uses, bodies;
  auto holds = [](const std::vector<Span> &spans, size_t at, bool body_only) {
    /* Sorted by start, and invocations do not overlap. */
    auto it = std::upper_bound(spans.begin(), spans.end(), at,
                               [](size_t a, const Span &s) { return a < s.begin; });
    if (it == spans.begin()) return false;
    --it;
    return body_only ? it->begin == at : at <= it->end;
  };
  diags.erase(std::remove_if(diags.begin(), diags.end(),
                             [&](const Diagnostic &d) {
                               const IgnoresMacros *r = rule_of(d.check);
                               if (r == nullptr || !option_bool(d.check, "IgnoreMacros", r->def)) return false;
                               if (!read) {
                                 read = true;
                                 text_spans(buf, uses, bodies);
                                 for (const Range &m : noted()[buf.path]) {
                                   uses.push_back({buf.offset_of(m.line, m.col), buf.offset_of(m.end_line, m.end_col)});
                                 }
                                 std::sort(uses.begin(), uses.end(), [](const Span &a, const Span &b) {
                                   return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
                                 });
                                 uses.erase(std::unique(uses.begin(), uses.end(),
                                                        [](const Span &a, const Span &b) { return b.begin <= a.end; }),
                                            uses.end());
                               }
                               const size_t at = buf.offset_of(d.line, d.col);
                               return holds(uses, at, r->body_only) || holds(bodies, at, false);
                             }),
              diags.end());
}

}  // namespace edgtidy
