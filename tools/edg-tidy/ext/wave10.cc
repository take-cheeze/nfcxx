/* Wave 10: macro conditions, unsafe format strings, zero initializers,
   templated virtuals, pragma comment, to_underlying.
   Token-only checks; see ext.h. */
#include "ext.h"
#include "tier1_checks.h"

#include <cctype>
#include <cstring>
#include <cstdlib>
#include <regex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edgtidy {
namespace {

const auto &toks_of(const TokenPass &pass) { return pass.toks; }

/* ---- bugprone-macro-condition ---- */
/* An object-like macro with a nonempty replacement list tested both with
   `defined(X)` and by value in #if/#elif conditions. One warning per macro
   definition, at the second kind of use. */
void macro_condition(const TokenPass &pass) {
  if (!pass.filter.is_enabled("bugprone-macro-condition")) return;
  struct DefUse { bool seen_defined = false, seen_value = false, reported = false; };
  std::unordered_map<std::string, int> active;
  std::unordered_map<int, DefUse> uses;
  int next_def = 1;
  const auto scan_cond = [&](const std::string &cond, uint32_t ln) {
    size_t i = 0;
    while (i < cond.size()) {
      if (!std::isalpha(static_cast<unsigned char>(cond[i])) && cond[i] != '_') { ++i; continue; }
      size_t j = i;
      while (j < cond.size() && (std::isalnum(static_cast<unsigned char>(cond[j])) || cond[j] == '_')) ++j;
      const std::string word = cond.substr(i, j - i);
      if (word == "defined") {
        size_t k = j;
        while (k < cond.size() && (cond[k] == ' ' || cond[k] == '\t')) ++k;
        if (k < cond.size() && cond[k] == '(') ++k;
        while (k < cond.size() && (cond[k] == ' ' || cond[k] == '\t')) ++k;
        size_t e = k;
        while (e < cond.size() && (std::isalnum(static_cast<unsigned char>(cond[e])) || cond[e] == '_')) ++e;
        if (e > k) {
          const auto it = active.find(cond.substr(k, e - k));
          if (it != active.end()) {
            DefUse &u = uses[it->second];
            if (u.seen_value && !u.seen_defined && !u.reported) {
              u.reported = true;
              pass.report(ln, static_cast<uint32_t>(k + 1), "bugprone-macro-condition",
                          "macro '" + cond.substr(k, e - k) + "' is tested both for definition and for value");
            }
            u.seen_defined = true;
          }
        }
        i = e;
        continue;
      }
      const auto it = active.find(word);
      if (it != active.end()) {
        DefUse &u = uses[it->second];
        if (u.seen_defined && !u.seen_value && !u.reported) {
          u.reported = true;
          pass.report(ln, static_cast<uint32_t>(i + 1), "bugprone-macro-condition",
                      "macro '" + word + "' is tested both for definition and for value");
        }
        u.seen_value = true;
      }
      i = j;
    }
  };
  uint32_t line = 1;
  for (size_t at = 0; at < pass.buf.text.size(); ++line) {
    size_t end = pass.buf.text.find('\n', at);
    if (end == std::string::npos) end = pass.buf.text.size();
    std::string text = pass.buf.text.substr(at, end - at);
    if (!text.empty() && text.back() == '\r') text.pop_back();
    size_t p = 0;
    while (p < text.size() && (text[p] == ' ' || text[p] == '\t')) ++p;
    if (p < text.size() && text[p] == '#') {
      size_t q = p + 1;
      while (q < text.size() && (text[q] == ' ' || text[q] == '\t')) ++q;
      size_t ns = q;
      while (ns < text.size() && std::isalpha(static_cast<unsigned char>(text[ns]))) ++ns;
      const std::string dname = text.substr(q, ns - q);
      if (dname == "define" || dname == "undef") {
        size_t k = ns;
        while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
        size_t e = k;
        while (e < text.size() && (std::isalnum(static_cast<unsigned char>(text[e])) || text[e] == '_')) ++e;
        if (e > k) {
          const std::string name = text.substr(k, e - k);
          const bool func_like = e < text.size() && text[e] == '(';
          if (dname == "undef" || func_like || e >= text.size()) active.erase(name);
          else active[name] = next_def++;
        }
      } else if (dname == "if" || dname == "elif") {
        scan_cond(text.substr(ns), line);
      }
    }
    at = end + 1;
  }
}

/* ---- bugprone-unsafe-format-string ---- */
/* Unbounded %s in a printf-family format (needs precision) or a scanf-family
   format (needs a field width). */
void unsafe_format_string(const TokenPass &pass) {
  if (!pass.filter.is_enabled("bugprone-unsafe-format-string")) return;
  static const std::unordered_set<std::string> kScanf = {"scanf", "fscanf", "sscanf", "vscanf", "vfscanf", "vsscanf"};
  static const std::unordered_set<std::string> kPrintf = {"printf", "fprintf", "sprintf", "snprintf",
                                                          "vprintf", "vfprintf", "vsprintf", "vsnprintf"};
  const std::vector<Tok> &t = toks_of(pass);
  const size_t n = t.size(), npos = std::string::npos;
  for (size_t i = 0; i < n; ++i) {
    if (t[i].kind != EDG_TOK_IDENTIFIER || i + 1 >= n || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const bool scan = kScanf.count(t[i].text) != 0, pr = kPrintf.count(t[i].text) != 0;
    if (!scan && !pr) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == npos) continue;
    const size_t want = (scan || t[i].text == "printf" || t[i].text == "vprintf") ? 0
                        : (t[i].text == "snprintf" || t[i].text == "vsnprintf") ? 2 : 1;
    size_t arg = 0;
    int depth = 0;
    for (size_t k = i + 2; k < close; ++k) {
      if (t[k].text == "(" || t[k].text == "[" || t[k].text == "{") ++depth;
      else if (t[k].text == ")" || t[k].text == "]" || t[k].text == "}") --depth;
      else if (depth == 0 && t[k].kind == EDG_TOK_COMMA) { if (++arg > want) break; }
      if (arg == want && t[k].kind == EDG_TOK_STRING) {
        const std::string &s = t[k].text;
        for (size_t m = 0; m + 1 < s.size(); ++m) {
          if (s[m] != '%') continue;
          if (s[m + 1] == '%') { ++m; continue; }
          size_t w = m + 1;
          while (w < s.size() && std::strchr("#0- +", s[w])) ++w;
          bool has_width = false;
          while (w < s.size() && std::isdigit(static_cast<unsigned char>(s[w]))) { has_width = true; ++w; }
          bool has_prec = false;
          if (w < s.size() && s[w] == '.') {
            has_prec = true;
            ++w;
            while (w < s.size() && std::isdigit(static_cast<unsigned char>(s[w]))) ++w;
          }
          while (w < s.size() && std::strchr("hlLzjt", s[w])) ++w;
          if (w < s.size() && s[w] == 's' && (scan ? !has_width : !has_prec)) {
            pass.report(t[k], "bugprone-unsafe-format-string",
                        "unbounded '%s' in '" + t[i].text + "' format string; use a field width or precision limit");
            break;
          }
        }
        break;
      }
    }
  }
}

/* ---- readability-redundant-zero-initializer ---- */
/* `int b[5] = {0};` -> `int b[5] = {};` (explicit bound, single element, 1-D). */
void redundant_zero_initializer(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("readability-redundant-zero-initializer")) return;
  const std::vector<Tok> &t = toks_of(pass);
  const size_t n = t.size(), npos = std::string::npos;
  for (size_t i = 1; i < n; ++i) {
    if (t[i].kind != EDG_TOK_IDENTIFIER || t[i + 1].kind != EDG_TOK_LBRACKET) continue;
    if (t[i - 1].text == "." || t[i - 1].text == "->" || t[i - 1].text == "::") continue;
    const size_t rb = find_matching(t, i + 1);
    if (rb == npos || rb <= i + 2 || rb + 1 >= n || t[rb + 1].kind == EDG_TOK_LBRACKET) continue; /* 1-D, explicit bound */
    size_t j = rb + 1;
    if (t[j].text == "=") ++j;
    if (j + 2 < n && t[j].kind == EDG_TOK_LBRACE && t[j + 1].kind == EDG_TOK_NUMBER && t[j + 1].text == "0" &&
        t[j + 2].kind == EDG_TOK_RBRACE) {
      pass.report(t[j + 1], "readability-redundant-zero-initializer",
                  "redundant zero initializer for an array; use '{}' instead");
    }
  }
}

/* ---- portability-template-virtual-member-function ---- */
void template_virtual(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("portability-template-virtual-member-function")) return;
  const std::vector<Tok> &t = toks_of(pass);
  const size_t n = t.size(), npos = std::string::npos;
  for (size_t i = 0; i < n; ++i) {
    if (!t[i].is_id("template") || i + 1 >= n || t[i + 1].kind != EDG_TOK_LT) continue;
    const size_t gt = find_matching(t, i + 1);
    if (gt == npos) continue;
    size_t j = gt + 1;
    if (j >= n || !(t[j].is_id("class") || t[j].is_id("struct") || t[j].is_id("union"))) continue;
    while (j < n && t[j].kind != EDG_TOK_LBRACE && t[j].kind != EDG_TOK_SEMI) ++j; /* name and bases */
    if (j >= n || t[j].kind != EDG_TOK_LBRACE) continue;
    const size_t body_end = find_matching(t, j);
    if (body_end == npos) continue;
    int depth = 1;
    for (size_t k = j + 1; k < body_end; ++k) {
      if (t[k].kind == EDG_TOK_LBRACE) ++depth;
      else if (t[k].kind == EDG_TOK_RBRACE) --depth;
      else if (depth == 1 && t[k].is_id("virtual")) {
        for (size_t m = k + 1; m < body_end; ++m) {
          if (t[m].kind == EDG_TOK_LPAREN) {
            pass.report(t[k], "portability-template-virtual-member-function",
                        "virtual member function in a template class has unspecified instantiation");
            break;
          }
          if (t[m].kind == EDG_TOK_SEMI || t[m].kind == EDG_TOK_LBRACE || t[m].kind == EDG_TOK_ASSIGN) break;
        }
      }
    }
  }
}

/* ---- portability-avoid-pragma-comment ---- */
void pragma_comment(const TokenPass &pass) {
  if (!pass.filter.is_enabled("portability-avoid-pragma-comment")) return;
  static const std::regex kPragmaComment("^[ \\t]*#[ \\t]*pragma[ \\t]+comment\\b");
  uint32_t line = 1;
  for (size_t at = 0; at < pass.buf.text.size(); ++line) {
    size_t end = pass.buf.text.find('\n', at);
    if (end == std::string::npos) end = pass.buf.text.size();
    std::string text = pass.buf.text.substr(at, end - at);
    if (!text.empty() && text.back() == '\r') text.pop_back();
    if (std::regex_search(text, kPragmaComment)) {
      pass.report(line, static_cast<uint32_t>(text.find('#') + 1), "portability-avoid-pragma-comment",
                  "avoid '#pragma comment'; use the build system instead");
    }
    at = end + 1;
  }
}

/* ---- modernize-use-to-underlying ---- */
/* `static_cast<int>(E::Red)` / `static_cast<unsigned>(E{})` for a scoped enum. */
void use_to_underlying(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-to-underlying")) return;
  const std::vector<Tok> &t = toks_of(pass);
  const size_t n = t.size(), npos = std::string::npos;
  std::unordered_set<std::string> scoped;
  for (size_t i = 0; i + 2 < n; ++i) {
    if (t[i].is_id("enum") && t[i + 1].is_id("class") && t[i + 2].kind == EDG_TOK_IDENTIFIER)
      scoped.insert(t[i + 2].text);
  }
  if (scoped.empty()) return;
  for (size_t i = 0; i < n; ++i) {
    if (!t[i].is_id("static_cast") || i + 1 >= n || t[i + 1].kind != EDG_TOK_LT) continue;
    const size_t gt = find_matching(t, i + 1);
    if (gt == npos || gt + 1 >= n || t[gt + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t cp = find_matching(t, gt + 1);
    if (cp == npos) continue;
    bool is_int = false;
    for (size_t k = i + 2; k < gt; ++k) {
      if (t[k].kind == EDG_TOK_IDENTIFIER &&
          (t[k].text == "int" || t[k].text == "unsigned" || t[k].text == "long" || t[k].text == "short" ||
           t[k].text == "char" || t[k].text == "bool" || t[k].text == "signed" || t[k].text == "wchar_t" ||
           t[k].text == "char16_t" || t[k].text == "char32_t"))
        is_int = true;
    }
    bool enum_operand = false;
    for (size_t k = gt + 2; k + 1 < cp; ++k) {
      if (t[k].kind == EDG_TOK_IDENTIFIER && scoped.count(t[k].text) &&
          (t[k + 1].kind == EDG_TOK_COLON_COLON || t[k + 1].kind == EDG_TOK_LBRACE ||
           t[k + 1].kind == EDG_TOK_LPAREN))
        enum_operand = true;
    }
    if (is_int && enum_operand)
      pass.report(t[i], "modernize-use-to-underlying",
                  "use std::to_underlying() instead of casting a scoped enum to an integer");
  }
}

void tokens(const TokenPass &pass) {
  macro_condition(pass);
  unsafe_format_string(pass);
  redundant_zero_initializer(pass);
  template_virtual(pass);
  pragma_comment(pass);
  use_to_underlying(pass);
}

static RegisterExtension reg({
    {
     {"bugprone-macro-condition", 1, false, nullptr},
     {"bugprone-unsafe-format-string", 1, false, nullptr},
     {"readability-redundant-zero-initializer", 1, false, nullptr},
     {"portability-template-virtual-member-function", 1, false, nullptr},
     {"portability-avoid-pragma-comment", 1, false, nullptr},
     {"modernize-use-to-underlying", 1, false, nullptr},
    },
    {},
    {},
    tokens,
    nullptr});

}  // namespace
}  // namespace edgtidy
