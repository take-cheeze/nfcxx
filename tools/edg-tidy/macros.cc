#include "macros.h"

#include <set>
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
  bool expands = true; /* told to look, whether the macros' own bodies are read too */
};

const IgnoresMacros kChecks[] = {
    {"bugprone-chained-comparison", false, false},
    {"bugprone-lambda-function-name", false, false},
    {"bugprone-narrowing-conversions", true, false},
    {"cert-dcl16-c", true, true},
    {"cppcoreguidelines-narrowing-conversions", true, false},
    {"cppcoreguidelines-avoid-non-const-global-variables", false, false},
    {"cppcoreguidelines-use-enum-class", false, false},
    {"modernize-make-shared", true, false, false},
    {"modernize-make-unique", true, false, false},
    {"modernize-pass-by-value", false, false},
    {"modernize-type-traits", false, false},
    {"cppcoreguidelines-use-default-member-init", false, false},
    {"modernize-use-bool-literals", true, false},
    {"modernize-use-default-member-init", false, false},
    {"modernize-use-designated-initializers", true, false},
    {"modernize-use-equals-default", true, false},
    {"modernize-use-equals-delete", true, false},
    {"modernize-use-using", true, false},
    {"readability-function-size", true, false},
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

/* readability-identifier-length's LineCountThreshold: a variable last named
   that many lines on, its own included, is left alone. */
void drop_short_lived(const SourceBuffer &buf, std::vector<Diagnostic> &diags) {
  const long long limit = option_int("readability-identifier-length", "LineCountThreshold", 0);
  if (limit <= 0) return;
  std::vector<Tok> toks;
  diags.erase(std::remove_if(diags.begin(), diags.end(),
                             [&](const Diagnostic &d) {
                               if (d.check != "readability-identifier-length" ||
                                   d.message.compare(0, 15, "variable name '") != 0) {
                                 return false;
                               }
                               if (toks.empty()) toks = code_tokens(buf, true);
                               const size_t at = buf.offset_of(d.line, d.col);
                               auto it = std::lower_bound(toks.begin(), toks.end(), at,
                                                          [](const Tok &t, size_t o) { return t.offset < o; });
                               if (it == toks.end() || it->offset != at) return false;
                               const std::string &name = it->text;
                               uint32_t last = it->line;
                               int depth = 0;
                               for (auto k = it + 1; k != toks.end() && depth >= 0; ++k) {
                                 if (k->text == "{") ++depth;
                                 else if (k->text == "}") --depth;
                                 else if (k->text == name && (k - 1)->text != "." && (k - 1)->text != "->") last = k->line;
                               }
                               return static_cast<long long>(last - it->line) + 1 <= limit;
                             }),
              diags.end());
}

}  // namespace

void note_macro_range(const std::string &path, uint32_t line, uint32_t col, uint32_t end_line, uint32_t end_col) {
  noted()[path].push_back({line, col, end_line, end_col});
}

void ignore_macros(const SourceBuffer &buf, std::vector<Diagnostic> &diags) {
  drop_short_lived(buf, diags);
  /* "@private-new" marks a `new` whose constructor the smart-pointer factories cannot call. */
  std::set<uint32_t> private_news;
  for (const Diagnostic &d : diags) {
    if (d.check == "@private-new") private_news.insert(d.line);
  }
  diags.erase(std::remove_if(diags.begin(), diags.end(),
                             [&](const Diagnostic &d) {
                               return d.check == "@private-new" ||
                                      ((d.check == "modernize-make-shared" || d.check == "modernize-make-unique") &&
                                       private_news.count(d.line) != 0);
                             }),
              diags.end());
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
                               if (r == nullptr) return false;
                               /* Told to look, the finding is placed at an invocation, never in a `#define`. */
                               const bool leave = option_bool(d.check, "IgnoreMacros", r->def);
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
                               return (leave && holds(uses, at, r->body_only)) || holds(bodies, at, false);
                             }),
              diags.end());
  /* A `typedef` spelled in a macro's argument is reported, not rewritten. */
  for (Diagnostic &d : diags) {
    if (read && d.check == "modernize-use-using" && holds(uses, buf.offset_of(d.line, d.col), false)) d.fixes.clear();
  }
}

bool wants_macro_bodies(const std::string &check) {
  const IgnoresMacros *r = rule_of(check);
  return r != nullptr && r->expands && r->def && !option_bool(check, "IgnoreMacros", r->def);
}

namespace {

struct Macro {
  bool function = false;
  std::vector<std::string> params;
  std::string body;
};

/* The end of the string, character, comment or word that starts at `i`. */
size_t lexeme_end(const std::string &s, size_t i) {
  if (s[i] == '"' || s[i] == '\'') {
    size_t e = i + 1;
    while (e < s.size() && s[e] != s[i] && s[e] != '\n') e += s[e] == '\\' ? 2 : 1;
    return std::min(s.size(), e + 1);
  }
  if (s.compare(i, 2, "//") == 0) return std::min(s.size(), s.find('\n', i));
  if (s.compare(i, 2, "/*") == 0) {
    const size_t e = s.find("*/", i + 2);
    return e == std::string::npos ? s.size() : e + 2;
  }
  size_t e = i;
  while (e < s.size() && word_char(s[e])) ++e;
  return e == i ? i + 1 : e;
}

/* The arguments of an invocation whose `(` is at `open`, and its `)`. */
size_t arguments(const std::string &s, size_t open, std::vector<Span> &args) {
  int depth = 0;
  size_t from = open + 1;
  for (size_t i = open; i < s.size(); i = lexeme_end(s, i)) {
    if (s[i] == '(' || s[i] == '{' || s[i] == '[') {
      ++depth;
    } else if (s[i] == ')' || s[i] == '}' || s[i] == ']') {
      if (--depth == 0) {
        args.push_back({from, i});
        return i;
      }
    } else if (s[i] == ',' && depth == 1) {
      args.push_back({from, i});
      from = i + 1;
    }
  }
  return std::string::npos;
}

void put(Expansion &out, const std::string &text, size_t origin, bool expanded) {
  for (char c : text) {
    out.text += c;
    out.origin.push_back(origin);
    out.expanded.push_back(expanded);
  }
}

/* A macro's body in place of its invocation: what the body writes is where
   the invocation starts, what an argument writes is where it stands. */
void expand_body(const std::map<std::string, Macro> &macros, const std::string &source, const Macro &m,
                 const std::vector<Span> &args, size_t at, int depth, Expansion &out) {
  const std::string &b = m.body;
  for (size_t i = 0; i < b.size();) {
    const size_t e = lexeme_end(b, i);
    const std::string word = b.substr(i, e - i);
    const auto param = std::find(m.params.begin(), m.params.end(), word);
    const auto inner = macros.find(word);
    if (param != m.params.end() && static_cast<size_t>(param - m.params.begin()) < args.size()) {
      const Span a = args[param - m.params.begin()];
      for (size_t k = a.begin; k < a.end; ++k) {
        put(out, std::string(1, source[k] == '\n' ? ' ' : source[k]), k, true);
      }
    } else if (inner != macros.end() && !inner->second.function && depth < 4 && &inner->second != &m) {
      expand_body(macros, source, inner->second, {}, at, depth + 1, out);
    } else {
      put(out, word, at, true);
    }
    i = e;
  }
}

}  // namespace

Expansion expand_file_macros(const SourceBuffer &buf) {
  const std::string &s = buf.text;
  std::map<std::string, Macro> macros;
  Expansion out;
  for (size_t i = 0; i < s.size();) {
    const size_t line = s.rfind('\n', i == 0 ? 0 : i - 1);
    const size_t first = s.find_first_not_of(" \t", line == std::string::npos || i == 0 ? 0 : line + 1);
    if (s[i] == '#' && first == i) {
      /* A directive is copied as written; a `#define` is noted. */
      size_t end = s.find('\n', i);
      while (end != std::string::npos && (s[end - 1] == '\\' || (s[end - 1] == '\r' && s[end - 2] == '\\'))) {
        end = s.find('\n', end + 1);
      }
      if (end == std::string::npos) end = s.size();
      for (size_t k = i; k < end; ++k) put(out, std::string(1, s[k]), k, false);
      size_t p = s.find_first_not_of(" \t", i + 1);
      if (p != std::string::npos && s.compare(p, 6, "define") == 0) {
        p = s.find_first_not_of(" \t", p + 6);
        size_t q = p;
        while (q < end && word_char(s[q])) ++q;
        Macro m;
        const std::string name = s.substr(p, q - p);
        if (q < end && s[q] == '(') {
          m.function = true;
          const size_t close = s.find(')', q);
          for (size_t k = q + 1; k < close && close < end;) {
            const size_t e = lexeme_end(s, k);
            if (word_char(s[k])) m.params.push_back(s.substr(k, e - k));
            k = e;
          }
          q = close < end ? close + 1 : end;
        }
        for (size_t k = q; k < end;) {
          const size_t e = lexeme_end(s, k);
          if (s[k] == '\\' || s[k] == '\n' || s[k] == '\r' || s.compare(k, 2, "//") == 0 || s.compare(k, 2, "/*") == 0) {
            m.body += ' ';
          } else {
            m.body.append(s, k, e - k);
          }
          k = e;
        }
        if (m.body.find('#') == std::string::npos) macros[name] = m;
      }
      i = end;
      continue;
    }
    const size_t e = lexeme_end(s, i);
    const auto use = macros.find(s.substr(i, e - i));
    size_t after = e;
    std::vector<Span> args;
    if (use != macros.end() && use->second.function) {
      size_t open = s.find_first_not_of(" \t\r\n", e);
      const size_t close = open != std::string::npos && s[open] == '(' ? arguments(s, open, args) : std::string::npos;
      after = close == std::string::npos ? std::string::npos : close + 1;
    }
    if (use == macros.end() || after == std::string::npos) {
      for (size_t k = i; k < e; ++k) put(out, std::string(1, s[k]), k, false);
      i = e;
      continue;
    }
    expand_body(macros, s, use->second, args, i, 0, out);
    /* The lines an invocation spans are kept. */
    for (size_t k = i; k < after; ++k) {
      if (s[k] == '\n') put(out, "\n", k, false);
    }
    i = after;
  }
  return out;
}

}  // namespace edgtidy
