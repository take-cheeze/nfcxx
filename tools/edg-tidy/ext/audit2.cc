/* audit2: token checks rewritten after the per-check audit against clang-tidy; see ext.h. */
#include <regex>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "ext.h"
#include "tier1_checks.h"

namespace edgtidy {
namespace {

using Toks = std::vector<Tok>;

bool is_word(const Tok &t) { return t.kind == EDG_TOK_IDENTIFIER; }

bool is_keyword_before_paren(const std::string &s) {
  static const std::unordered_set<std::string> k = {
      "if", "for", "while", "switch", "catch", "return", "sizeof", "alignof", "decltype", "throw",
      "static_assert", "noexcept", "alignas", "constexpr", "new", "delete", "case", "else", "do",
      "and", "or", "not", "co_return", "co_await", "co_yield", "__attribute__", "__declspec"};
  return k.count(s) != 0;
}

/* The tokens of each `extern "C" { ... }`, and of `extern "C" ...;`. */
std::vector<char> c_linkage(const Toks &toks) {
  std::vector<char> out(toks.size(), 0);
  for (size_t i = 0; i + 2 < toks.size(); ++i) {
    if (!toks[i].is_id("extern") || toks[i + 1].text != "\"C\"") continue;
    const size_t end = toks[i + 2].kind == EDG_TOK_LBRACE ? find_matching(toks, i + 2) : find_statement_end(toks, i + 2);
    for (size_t k = i; end != std::string::npos && k <= end; ++k) out[k] = 1;
  }
  return out;
}

/* ---- modernize-redundant-void-arg ---- */
void void_arg(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-redundant-void-arg")) return;
  const Toks &t = pass.toks;
  const std::vector<char> in_c = c_linkage(t);
  for (size_t i = 1; i + 2 < t.size(); ++i) {
    if (t[i].kind != EDG_TOK_LPAREN || !t[i + 1].is_id("void") || t[i + 2].kind != EDG_TOK_RPAREN || in_c[i]) continue;
    const Tok &p = t[i - 1];
    /* a name being declared, `(*p)`, a lambda's `[]` or `operator()` */
    const bool named = is_word(p) && !is_keyword_before_paren(p.text);
    if (!named && p.kind != EDG_TOK_RPAREN && p.kind != EDG_TOK_RBRACKET) continue;
    /* `(void) x` is a cast */
    if (i + 3 < t.size()) {
      const Tok &n = t[i + 3];
      if (n.kind == EDG_TOK_NUMBER || n.kind == EDG_TOK_STRING || n.kind == EDG_TOK_LPAREN ||
          (is_word(n) && n.text != "const" && n.text != "noexcept" && n.text != "override" && n.text != "final" &&
           n.text != "throw" && n.text != "volatile")) {
        continue;
      }
    }
    Diagnostic d{pass.buf.path, t[i + 1].line, t[i + 1].col, "modernize-redundant-void-arg",
                 "redundant void argument list", {{t[i + 1].offset, t[i + 1].len, ""}}, false};
    pass.out.push_back(std::move(d));
  }
}

/* ---- modernize-concat-nested-namespaces ---- */
void concat_namespaces(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-concat-nested-namespaces")) return;
  if (edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2017) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  /* The `{` of the named namespace at `i`, or npos. */
  const auto body = [&](size_t i) -> size_t {
    size_t k = i + 1;
    if (k >= n || !is_word(t[k])) return std::string::npos;
    while (++k < n && (t[k].kind == EDG_TOK_COLON_COLON || is_word(t[k]))) {
    }
    return k < n && t[k].kind == EDG_TOK_LBRACE ? k : std::string::npos;
  };
  std::unordered_set<size_t> taken;
  for (size_t i = 0; i < n; ++i) {
    if (!t[i].is_id("namespace") || taken.count(i) || (i > 0 && (t[i - 1].is_id("using") || t[i - 1].is_id("inline")))) {
      continue;
    }
    size_t open = body(i);
    bool report = false;
    while (open != std::string::npos) {
      const size_t close = find_matching(t, open);
      size_t in = open + 1;
      if (in < n && t[in].is_id("inline") && (edg_tidy_cxx_year == 0 || edg_tidy_cxx_year >= 2020)) ++in;
      if (close == std::string::npos || in >= n || !t[in].is_id("namespace")) break;
      const size_t inner = body(in);
      if (inner == std::string::npos || find_matching(t, inner) + 1 != close) break;
      taken.insert(in);
      report = true;
      open = inner;
    }
    if (report) pass.report(t[i], "modernize-concat-nested-namespaces", "nested namespaces can be concatenated");
  }
}

/* ---- modernize-use-std-numbers ---- */
void std_numbers(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-std-numbers")) return;
  if (edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2020) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  static const std::pair<const char *, double> constants[] = {
      {"e", 2.718281828459045235},      {"egamma", 0.577215664901532861}, {"inv_pi", 0.318309886183790672},
      {"inv_sqrt3", 0.577350269189625765}, {"inv_sqrtpi", 0.564189583547756287}, {"ln10", 2.302585092994045684},
      {"ln2", 0.693147180559945309},    {"log10e", 0.434294481903251828}, {"log2e", 1.442695040888963407},
      {"phi", 1.618033988749894848},    {"pi", 3.141592653589793238},     {"sqrt2", 1.414213562373095049},
      {"sqrt3", 1.732050807568877294}};
  double threshold = 0.001;
  if (const std::string *o = find_option("modernize-use-std-numbers", "DiffThreshold")) threshold = atof(o->c_str());
  const auto report = [&](const Tok &at, const std::string &msg) { pass.report(at, "modernize-use-std-numbers", msg); };
  /* `std::sqrt` / `sqrt` / `::sqrt` ending at `i`: the first token of the name. */
  const auto start = [&](size_t i) {
    if (i >= 1 && t[i - 1].kind == EDG_TOK_COLON_COLON) return i >= 2 && t[i - 2].is_id("std") ? i - 2 : i - 1;
    return i;
  };
  const auto value_is = [&](size_t i, double v) {
    if (i < n && t[i].is_id("M_PI")) return v == 3.141592653589793238;
    if (i < n && t[i].is_id("M_E")) return v == 2.718281828459045235;
    if (i >= n || t[i].kind != EDG_TOK_NUMBER) return false;
    char *end = nullptr;
    const double x = strtod(t[i].text.c_str(), &end);
    return end != t[i].text.c_str() && x == v;
  };
  std::unordered_set<size_t> used;
  for (size_t i = 0; i < n; ++i) {
    const Tok &k = t[i];
    if (k.is_id("sqrt") || k.is_id("log") || k.is_id("exp") || k.is_id("log2") || k.is_id("log10")) {
      if (i + 3 >= n || t[i + 1].kind != EDG_TOK_LPAREN || t[i + 3].kind != EDG_TOK_RPAREN) continue;
      const char *name = nullptr;
      if (k.text == "sqrt" && value_is(i + 2, 2)) name = "sqrt2";
      if (k.text == "sqrt" && value_is(i + 2, 3)) name = "sqrt3";
      if (k.text == "log" && value_is(i + 2, 2)) name = "ln2";
      if (k.text == "log" && value_is(i + 2, 10)) name = "ln10";
      if (k.text == "exp" && value_is(i + 2, 1)) name = "e";
      if (k.text == "log2" && value_is(i + 2, 2.718281828459045235)) name = "log2e";
      const bool root_pi = k.text == "sqrt" && value_is(i + 2, 3.141592653589793238);
      if (!name && !root_pi) continue;
      size_t s = start(i);
      if (root_pi) {
        if (!(s >= 2 && t[s - 1].text == "/" && value_is(s - 2, 1))) continue;
        name = "inv_sqrtpi", s -= 2;
      }
      if (name == std::string("sqrt3") && s >= 2 && t[s - 1].text == "/" && value_is(s - 2, 1)) {
        report(t[s], "prefer 'std::numbers::sqrt3' to this formula"); /* the root itself too */
        name = "inv_sqrt3", s -= 2;
      }
      report(t[s], std::string("prefer 'std::numbers::") + name + "' to this formula");
      continue;
    }
    if (k.is_id("M_PI") && i >= 2 && t[i - 1].text == "/" && value_is(i - 2, 1)) {
      report(t[i - 2], "prefer 'std::numbers::inv_pi' to this formula");
      continue;
    }
    if (k.kind != EDG_TOK_NUMBER || used.count(i)) continue;
    const std::string &s = k.text;
    if (s.find('.') == std::string::npos && s.find_first_of("eE") == std::string::npos) continue;
    if (s.size() > 1 && (s[1] == 'x' || s[1] == 'X')) continue;
    char *end = nullptr;
    const long double exact = strtold(s.c_str(), &end);
    const bool is_float = *end == 'f' || *end == 'F';
    const bool is_long = *end == 'l' || *end == 'L';
    const double v = is_float ? static_cast<double>(static_cast<float>(exact)) : static_cast<double>(exact);
    for (const auto &c : constants) {
      const double diff = std::fabs(v - c.second);
      if (diff >= threshold) continue;
      char buf[64];
      snprintf(buf, sizeof buf, "%.2e", diff);
      report(k, std::string("prefer 'std::numbers::") + c.first +
                    (is_float ? "_v<float>" : is_long ? "_v<long double>" : "") + "' to this literal, differs by '" +
                    buf + "'");
      break;
    }
  }
}

/* ---- modernize-use-std-print ---- */
void std_print(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-std-print")) return;
  if (edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2023) return;
  const Toks &t = pass.toks;
  const char *check = "modernize-use-std-print";
  const std::vector<std::string> plain = option_list(check, "PrintfLikeFunctions", "::printf;absl::PrintF");
  const std::vector<std::string> to_file = option_list(check, "FprintfLikeFunctions", "::fprintf;absl::FPrintF");
  const std::string print = option_string(check, "ReplacementPrintFunction", "std::print");
  const std::string println = option_string(check, "ReplacementPrintlnFunction", "std::println");
  for (size_t i = 0; i + 2 < t.size(); ++i) {
    if (t[i].kind != EDG_TOK_IDENTIFIER || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    /* What qualifies the name as written, `std::` being the C library's `::`. */
    size_t s = i;
    std::string scope;
    for (; s >= 2 && t[s - 1].kind == EDG_TOK_COLON_COLON && t[s - 2].kind == EDG_TOK_IDENTIFIER; s -= 2) {
      scope = t[s - 2].text + "::" + scope;
    }
    if (s >= 1 && t[s - 1].kind == EDG_TOK_COLON_COLON) --s;
    const std::string written = "::" + (scope == "std::" ? "" : scope) + t[i].text;
    auto listed = [&](const std::vector<std::string> &names) {
      for (const std::string &name : names) {
        const std::string tail = name.compare(0, 2, "::") == 0 ? name : "::" + name;
        if (tail.size() >= written.size() &&
            tail.compare(tail.size() - written.size(), written.size(), written) == 0) {
          return true;
        }
      }
      return false;
    };
    const bool file = listed(to_file);
    if (!file && !listed(plain)) continue;
    if (s > 0) {
      const Tok &p = t[s - 1];
      /* only a call whose value is not used */
      if (p.kind != EDG_TOK_SEMI && p.kind != EDG_TOK_LBRACE && p.kind != EDG_TOK_RBRACE &&
          p.kind != EDG_TOK_RPAREN && p.kind != EDG_TOK_COLON && !p.is_id("else") && !p.is_id("do")) {
        continue;
      }
    }
    size_t fmt = i + 2;
    if (file) {
      const size_t close = find_matching(t, i + 1);
      int depth = 0;
      while (fmt < close && (depth != 0 || t[fmt].kind != EDG_TOK_COMMA)) {
        if (t[fmt].kind == EDG_TOK_LPAREN) ++depth;
        if (t[fmt].kind == EDG_TOK_RPAREN) --depth;
        ++fmt;
      }
      ++fmt;
    }
    if (fmt >= t.size() || t[fmt].kind != EDG_TOK_STRING) continue;
    while (fmt + 1 < t.size() && t[fmt + 1].kind == EDG_TOK_STRING) ++fmt;
    const std::string &f = t[fmt].text;
    const bool line = f.size() >= 3 && f.compare(f.size() - 3, 3, "\\n\"") == 0;
    pass.report(t[s], "modernize-use-std-print",
                "use '" + (line ? println : print) + "' instead of '" + t[i].text + "'");
  }
}

/* ---- modernize-use-starts-ends-with ---- */
void starts_ends_with(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-starts-ends-with")) return;
  if (edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2020) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  for (size_t i = 1; i + 2 < n; ++i) {
    const std::string &m = t[i].text;
    if (m != "find" && m != "rfind" && m != "compare" && m != "substr") continue;
    if ((t[i - 1].kind != EDG_TOK_DOT && t[i - 1].kind != EDG_TOK_ARROW) || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos || close + 1 >= n) continue;
    std::vector<std::pair<size_t, size_t>> args; /* [first, last] */
    int depth = 0;
    for (size_t k = i + 2, first = i + 2; k <= close; ++k) {
      if (t[k].kind == EDG_TOK_LPAREN || t[k].kind == EDG_TOK_LBRACE) ++depth;
      if ((t[k].kind == EDG_TOK_RPAREN && k != close) || t[k].kind == EDG_TOK_RBRACE) --depth;
      if (k == close || (depth == 0 && t[k].kind == EDG_TOK_COMMA)) {
        if (k > first) args.push_back({first, k - 1});
        first = k + 1;
      }
    }
    /* the comparison: `call ==/!= x` or `x ==/!= call` */
    const auto eq = [&](size_t k) { return k < n && (t[k].kind == EDG_TOK_EQ_EQ || t[k].kind == EDG_TOK_EXCLAIM_EQ); };
    const bool after = eq(close + 1) && close + 2 < n;
    const bool zero_after = after && t[close + 2].text == "0";
    size_t object = i - 2;
    while (object >= 2 && (t[object - 1].kind == EDG_TOK_DOT || t[object - 1].kind == EDG_TOK_ARROW)) object -= 2;
    const bool zero_before = object >= 2 && eq(object - 1) && t[object - 2].text == "0";
    const auto text = [&](const std::pair<size_t, size_t> &a) {
      std::string s;
      for (size_t k = a.first; k <= a.second; ++k) s += t[k].text;
      return s;
    };
    /* `n` is the length of the literal or `x.size()` of the compared `x` */
    const auto length_of = [&](const std::string &len, const std::pair<size_t, size_t> &what) {
      const Tok &w = t[what.first];
      if (what.first == what.second && w.kind == EDG_TOK_STRING) {
        size_t chars = 0;
        const size_t q = w.text.find('"');
        for (size_t k = q + 1; k + 1 < w.text.size(); ++k, ++chars) {
          if (w.text[k] == '\\') ++k;
        }
        return len == std::to_string(chars);
      }
      return len == text(what) + ".size()" || len == text(what) + ".length()";
    };
    const char *with = "starts_with";
    bool hit = false;
    if (m == "find") {
      hit = (args.size() == 1 || (args.size() == 2 && text(args[1]) == "0")) && (zero_after || zero_before);
    } else if (m == "rfind" && args.size() == 1 && close + 2 < n && t[close + 1].text == "==" ) {
      /* against the size of the string less that of the needle */
      std::string rest;
      for (size_t k = close + 2; k < n && t[k].kind != EDG_TOK_SEMI && !(t[k].kind == EDG_TOK_RPAREN &&
           (rest.empty() || rest.back() != '(')); ++k) {
        rest += t[k].text;
      }
      const size_t minus = rest.find(".size()-");
      const Tok &w = t[args[0].first];
      if (minus != std::string::npos) {
        const std::string tail = rest.substr(minus + 8);
        hit = (w.kind == EDG_TOK_STRING && tail == std::to_string(w.text.size() - 2)) ||
              tail == text(args[0]) + ".size()" || tail == text(args[0]) + ".length()";
      }
      with = "ends_with";
    } else if (m == "rfind") {
      hit = args.size() == 2 && text(args[1]) == "0" && (zero_after || zero_before);
    } else if (m == "compare" && args.size() == 3 && (zero_after || zero_before)) {
      const std::string pos = text(args[0]), len = text(args[1]);
      if (pos == "0") {
        hit = length_of(len, args[2]);
      } else if (pos.find(".size()-") != std::string::npos || pos.find(".length()-") != std::string::npos) {
        hit = length_of(len, args[2]);
        with = "ends_with";
      }
    } else if (m == "substr" && args.size() == 2 && text(args[0]) == "0" && after) {
      hit = length_of(text(args[1]), {close + 2, close + 2});
    }
    if (hit) {
      pass.report(t[i], "modernize-use-starts-ends-with", std::string("use ") + with + " instead of " + m);
    }
  }
}

/* ---- modernize-use-transparent-functors ---- */
void transparent_functors(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-use-transparent-functors")) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  static const std::unordered_set<std::string> functors = {
      "plus", "minus", "multiplies", "divides", "modulus", "negate", "equal_to", "not_equal_to",
      "greater", "less", "greater_equal", "less_equal", "logical_and", "logical_or", "logical_not",
      "bit_and", "bit_or", "bit_xor", "bit_not"};
  int angle = 0;
  for (size_t i = 0; i < n; ++i) {
    const int kind = t[i].kind;
    if (kind == EDG_TOK_LT && i > 0 && is_word(t[i - 1])) ++angle;
    else if (kind == EDG_TOK_GT && angle > 0) --angle;
    else if (kind == EDG_TOK_GT_GT && angle > 0) angle = angle > 2 ? angle - 2 : 0;
    else if (kind == EDG_TOK_SEMI || kind == EDG_TOK_LBRACE || kind == EDG_TOK_RBRACE) angle = 0;
    if (!functors.count(t[i].text) || i < 2 || t[i - 1].kind != EDG_TOK_COLON_COLON || !t[i - 2].is_id("std") ||
        i + 3 >= n || t[i + 1].kind != EDG_TOK_LT || t[i + 2].kind == EDG_TOK_GT || t[i + 2].kind == EDG_TOK_GT_GT) {
      continue;
    }
    size_t k = i + 2;
    int depth = 1;
    bool pointer = false;
    for (; k < n && depth > 0; ++k) {
      if (t[k].kind == EDG_TOK_LT) ++depth;
      else if (t[k].kind == EDG_TOK_GT) --depth;
      else if (t[k].kind == EDG_TOK_GT_GT) depth -= 2;
      else if (t[k].kind == EDG_TOK_STAR) pointer = true;
    }
    if (pointer || k >= n) continue;
    /* a template argument, or a temporary: `std::plus<int>()` */
    const bool temporary = t[k].kind == EDG_TOK_LPAREN;
    const bool base = i >= 3 && (t[i - 3].kind == EDG_TOK_COLON || t[i - 3].is_id("public"));
    /* a variable that the default constructor builds is reported at its name */
    bool member = false;
    for (size_t b = i, depth = 0; b-- > 0 && angle == 0;) {
      if (t[b].kind == EDG_TOK_RBRACE) ++depth;
      if (t[b].kind != EDG_TOK_LBRACE) continue;
      if (depth > 0) { --depth; continue; }
      for (size_t h = b; h-- > 0 && t[h].kind != EDG_TOK_SEMI && t[h].kind != EDG_TOK_RBRACE &&
                         t[h].kind != EDG_TOK_LBRACE && t[h].kind != EDG_TOK_RPAREN;) {
        member = member || t[h].is_id("struct") || t[h].is_id("class");
      }
      break;
    }
    if (!member && angle == 0 && k + 1 < n && is_word(t[k]) && t[k + 1].kind == EDG_TOK_SEMI &&
        (i < 3 || (!t[i - 3].is_id("typedef") && !t[i - 3].is_id("using")))) {
      pass.report(t[k], "modernize-use-transparent-functors", "prefer transparent functors '" + t[i].text + "<>'");
      continue;
    }
    if (angle == 0 && (!temporary || base)) continue;
    /* SafeMode: a temporary's `<>` could pick another overload. */
    if (angle == 0 && option_bool("modernize-use-transparent-functors", "SafeMode", false)) continue;
    pass.report(t[i - 2], "modernize-use-transparent-functors", "prefer transparent functors '" + t[i].text + "<>'");
  }
}

/* ---- readability-operators-representation ---- */
void operators_representation(const TokenPass &pass) {
  const char *check = "readability-operators-representation";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  std::unordered_set<std::string> wanted;
  for (const char *option : {"BinaryOperators", "OverloadedOperators"}) {
    for (const std::string &w : option_list(check, option, "")) wanted.insert(w);
  }
  if (wanted.empty()) return;
  static const std::pair<const char *, const char *> pairs[] = {
      {"&&", "and"}, {"||", "or"}, {"&=", "and_eq"}, {"|=", "or_eq"}, {"^=", "xor_eq"},
      {"!=", "not_eq"}, {"&", "bitand"}, {"|", "bitor"}, {"^", "xor"}};
  const Toks &t = pass.toks;
  for (size_t i = 1; i < t.size(); ++i) {
    const std::string written = pass.buf.text.substr(t[i].offset, t[i].len);
    for (const auto &p : pairs) {
      const bool symbol = written == p.first, word = written == p.second;
      if (!symbol && !word) continue;
      /* binary: something to the left */
      const Tok &l = t[i - 1];
      if (!(is_word(l) || l.kind == EDG_TOK_NUMBER || l.kind == EDG_TOK_STRING || l.kind == EDG_TOK_RPAREN ||
            l.kind == EDG_TOK_RBRACKET) ||
          l.is_id("operator") || l.is_id("return")) {
        continue;
      }
      if (symbol && wanted.count(p.second)) {
        pass.report(t[i], check, "'" + written + "' is a traditional token spelling, consider using an alternative token '" +
                                     p.second + "' for consistency");
      } else if (word && wanted.count(p.first)) {
        pass.report(t[i], check, "'" + written + "' is an alternative token spelling, consider using a traditional token '" +
                                     p.first + "' for consistency");
      }
    }
  }
}

/* ---- readability-redundant-function-ptr-dereference ---- */
void function_ptr_dereference(const TokenPass &pass) {
  if (!pass.filter.is_enabled("readability-redundant-function-ptr-dereference")) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  std::unordered_set<std::string> pointers, functions;
  for (size_t i = 1; i + 2 < n; ++i) {
    if (t[i].kind == EDG_TOK_LPAREN && (t[i + 1].kind == EDG_TOK_STAR || t[i + 1].kind == EDG_TOK_AMP) &&
        is_word(t[i + 2]) && i + 4 < n && t[i + 3].kind == EDG_TOK_RPAREN && t[i + 4].kind == EDG_TOK_LPAREN &&
        is_word(t[i - 1])) {
      /* `void (*p)()` is a pointer, `void (&r)()` a function by another name */
      (t[i + 1].kind == EDG_TOK_STAR ? pointers : functions).insert(t[i + 2].text);
    } else if (is_word(t[i]) && t[i + 1].kind == EDG_TOK_LPAREN && is_word(t[i - 1]) &&
               !is_keyword_before_paren(t[i - 1].text)) {
      functions.insert(t[i].text);
    }
  }
  for (size_t i = 0; i + 1 < n; ++i) {
    if (t[i].kind != EDG_TOK_LPAREN || t[i + 1].kind != EDG_TOK_STAR) continue;
    size_t k = i + 1;
    while (k < n && t[k].kind == EDG_TOK_STAR) ++k;
    if (k + 2 >= n || t[k + 1].kind != EDG_TOK_RPAREN || t[k + 2].kind != EDG_TOK_LPAREN) continue;
    const size_t stars = k - i - 1;
    const bool pointer = pointers.count(t[k].text) != 0;
    if (!pointer && !functions.count(t[k].text)) continue;
    for (size_t s = i + 1; s + (pointer ? 1 : 0) < i + 1 + stars; ++s) {
      pass.report(t[s], "readability-redundant-function-ptr-dereference",
                  "redundant repeated dereference of function pointer");
    }
  }
}


/* ---- declarations, as far as the tokens tell them ---- */

struct Decl {
  std::string type;  /* the last name of the type: `string`, `unique_ptr`, `int` */
  std::string full;  /* as written, without cv and `*`/`&` */
  int stars = 0;
  bool reference = false, constant = false, array = false, conflict = false;
  size_t token = 0; /* where it is declared */
};

struct Decls {
  std::unordered_map<std::string, std::vector<Decl>> vars; /* in file order */
  mutable size_t at = SIZE_MAX; /* the token the check looks at: the latest declaration before it counts */
  std::unordered_map<std::string, Decl> returns; /* functions, by their return type */
  std::unordered_map<std::string, std::vector<std::string>> params; /* function -> parameter types */

  const Decl *var(const std::string &n) const {
    const auto f = vars.find(n);
    if (f == vars.end()) return nullptr;
    for (auto it = f->second.rbegin(); it != f->second.rend(); ++it) {
      if (it->token < at) return &*it;
    }
    return &f->second.front(); /* a member declared after its use */
  }
  const Decl *result(const std::string &n) const {
    const auto f = returns.find(n);
    return f == returns.end() || f->second.conflict ? nullptr : &f->second;
  }
};

/* Reads `[const] a::b<c> [const] [*&]*` at `i`; returns the index after it, or `i` if it is no type. */
size_t read_type(const Toks &t, size_t i, Decl &d) {
  const size_t n = t.size(), start = i;
  static const std::unordered_set<std::string> qualifiers = {"const", "volatile", "static", "constexpr",
                                                             "extern", "inline", "mutable"};
  static const std::unordered_set<std::string> words = {"unsigned", "signed", "long", "short", "int",
                                                        "char", "float", "double", "bool", "void", "auto"};
  while (i < n && qualifiers.count(t[i].text)) d.constant |= t[i++].text == "const";
  if (i >= n || !is_word(t[i]) || is_keyword_before_paren(t[i].text)) return start;
  if (words.count(t[i].text)) {
    while (i < n && words.count(t[i].text)) {
      d.full += (d.full.empty() ? "" : " ") + t[i].text;
      d.type = t[i++].text;
    }
  } else {
    while (true) {
      d.type = t[i].text;
      d.full += t[i++].text;
      if (i < n && t[i].kind == EDG_TOK_LT) {
        int depth = 0;
        const size_t from = i;
        for (; i < n; ++i) {
          if (t[i].kind == EDG_TOK_LT) ++depth;
          else if (t[i].kind == EDG_TOK_GT) --depth;
          else if (t[i].kind == EDG_TOK_GT_GT) depth -= 2;
          else if (t[i].kind == EDG_TOK_SEMI || t[i].kind == EDG_TOK_LBRACE) return start;
          d.full += t[i].text;
          if (depth <= 0) break;
        }
        if (i >= n || i == from) return start;
        ++i;
      }
      if (i + 1 >= n || t[i].kind != EDG_TOK_COLON_COLON || !is_word(t[i + 1])) break;
      d.full += "::";
      ++i;
    }
  }
  for (; i < n; ++i) {
    if (t[i].text == "const") d.constant |= d.stars == 0;
    else if (t[i].kind == EDG_TOK_STAR) ++d.stars;
    else if (t[i].kind == EDG_TOK_AMP || t[i].kind == EDG_TOK_AMP_AMP) d.reference = true;
    else break;
  }
  return i;
}

Decls declarations(const Toks &t) {
  Decls out;
  const size_t n = t.size();
  const auto note_var = [&](const std::string &name, Decl d, size_t at) {
    d.token = at;
    out.vars[name].push_back(d);
  };
  const auto note = [](std::unordered_map<std::string, Decl> &m, const std::string &name, const Decl &d) {
    const auto at = m.emplace(name, d);
    if (!at.second && (at.first->second.full != d.full || at.first->second.stars != d.stars)) {
      at.first->second.conflict = true;
    }
  };
  for (size_t i = 0; i < n; ++i) {
    if (i > 0) {
      const int k = t[i - 1].kind;
      if (k != EDG_TOK_SEMI && k != EDG_TOK_LBRACE && k != EDG_TOK_RBRACE && k != EDG_TOK_LPAREN &&
          k != EDG_TOK_COMMA && k != EDG_TOK_COLON && k != EDG_TOK_GT) {
        continue;
      }
    }
    Decl d;
    size_t k = read_type(t, i, d);
    if (k == i || k >= n || !is_word(t[k])) continue;
    while (k + 1 < n) {
      const std::string name = t[k].text;
      const int after = t[k + 1].kind;
      if (after == EDG_TOK_LPAREN) {
        /* a function, or a variable built from arguments: record both */
        note(out.returns, name, d);
        const size_t close = find_matching(t, k + 1);
        std::vector<std::string> types;
        for (size_t p = k + 2; close != std::string::npos && p < close;) {
          Decl pd;
          const size_t e = read_type(t, p, pd);
          /* `b(s.data())` is an initializer, not a parameter list */
          if (e == p || e >= n || !(is_word(t[e]) || t[e].kind == EDG_TOK_COMMA || t[e].kind == EDG_TOK_RPAREN ||
                                    t[e].kind == EDG_TOK_ASSIGN || t[e].kind == EDG_TOK_ELLIPSIS)) {
            types.clear();
            break;
          }
          types.push_back(pd.stars ? pd.type + "*" : pd.type);
          int depth = 0;
          for (p = e; p < close && (depth != 0 || t[p].kind != EDG_TOK_COMMA); ++p) {
            if (t[p].kind == EDG_TOK_LPAREN) ++depth;
            if (t[p].kind == EDG_TOK_RPAREN) --depth;
          }
          ++p;
        }
        if (!types.empty()) out.params[name] = types;
        else note_var(name, d, k);
        break;
      }
      if (after != EDG_TOK_SEMI && after != EDG_TOK_ASSIGN && after != EDG_TOK_COMMA && after != EDG_TOK_RPAREN &&
          after != EDG_TOK_LBRACE && after != EDG_TOK_LBRACKET && after != EDG_TOK_COLON) {
        break;
      }
      Decl v = d;
      v.array = after == EDG_TOK_LBRACKET;
      note_var(name, v, k);
      /* `int a, *b;` */
      size_t c = k + 1;
      int depth = 0;
      for (; c < n; ++c) {
        const int ck = t[c].kind;
        if (ck == EDG_TOK_LPAREN || ck == EDG_TOK_LBRACE || ck == EDG_TOK_LBRACKET) ++depth;
        else if (ck == EDG_TOK_RPAREN || ck == EDG_TOK_RBRACE || ck == EDG_TOK_RBRACKET) --depth;
        if (depth < 0 || (depth == 0 && (ck == EDG_TOK_SEMI || ck == EDG_TOK_COMMA))) break;
      }
      if (c >= n || t[c].kind != EDG_TOK_COMMA || depth != 0 || t[i > 0 ? i - 1 : 0].kind == EDG_TOK_LPAREN) break;
      d.stars = 0;
      d.reference = false;
      for (k = c + 1; k < n && (t[k].kind == EDG_TOK_STAR || t[k].kind == EDG_TOK_AMP); ++k) {
        t[k].kind == EDG_TOK_STAR ? void(++d.stars) : void(d.reference = true);
      }
      if (k >= n || !is_word(t[k])) break;
    }
  }
  return out;
}

bool is_string_type(const std::string &s) {
  return s == "string" || s == "wstring" || s == "u8string" || s == "u16string" || s == "u32string" ||
         s == "basic_string";
}
bool is_view_type(const std::string &s) { return s == "string_view" || s == "wstring_view" || s == "basic_string_view"; }

/* The start of the object expression whose last token is `i`: `a`, `p->b`, `(*p)`, `f().c`. */
size_t object_start(const Toks &t, size_t i) {
  for (;;) {
    if (t[i].kind == EDG_TOK_RPAREN || t[i].kind == EDG_TOK_RBRACKET) {
      int depth = 0;
      for (;; --i) {
        if (t[i].kind == EDG_TOK_RPAREN || t[i].kind == EDG_TOK_RBRACKET) ++depth;
        if (t[i].kind == EDG_TOK_LPAREN || t[i].kind == EDG_TOK_LBRACKET) --depth;
        if (depth == 0 || i == 0) break;
      }
      if (i > 0 && is_word(t[i - 1]) && !is_keyword_before_paren(t[i - 1].text)) --i;
      else return i;
    }
    if (i >= 2 && (t[i - 1].kind == EDG_TOK_DOT || t[i - 1].kind == EDG_TOK_ARROW ||
                   t[i - 1].kind == EDG_TOK_COLON_COLON)) {
      i -= 2;
      continue;
    }
    return i;
  }
}

/* Whether the expression t[from..to] is used as a truth value. */
bool used_as_bool(const Toks &t, size_t from, size_t to) {
  if (to + 1 >= t.size()) return false;
  const Tok *before = from > 0 ? &t[from - 1] : nullptr;
  const Tok &after = t[to + 1];
  const auto joins = [](const Tok &k) { return k.kind == EDG_TOK_AMP_AMP || k.kind == EDG_TOK_PIPE_PIPE; };
  if (before && before->kind == EDG_TOK_EXCLAIM) return true;
  if (before && before->kind == EDG_TOK_LPAREN && from >= 2 && (t[from - 2].is_id("if") || t[from - 2].is_id("while")) &&
      (after.kind == EDG_TOK_RPAREN || joins(after))) {
    return true;
  }
  if (before && joins(*before)) return after.kind == EDG_TOK_RPAREN || after.kind == EDG_TOK_SEMI || joins(after);
  /* the whole operand: `j < v.size() &&` compares, it does not test */
  const bool starts = before && (before->kind == EDG_TOK_LPAREN || before->kind == EDG_TOK_ASSIGN ||
                                 before->kind == EDG_TOK_SEMI || before->kind == EDG_TOK_LBRACE || before->is_id("return"));
  return starts && (joins(after) || after.kind == EDG_TOK_QUESTION);
}

bool is_null(const Tok &t) { return t.is_id("nullptr") || t.is_id("NULL") || (t.kind == EDG_TOK_NUMBER && t.text == "0"); }
bool is_equality(const Tok &t) { return t.kind == EDG_TOK_EQ_EQ || t.kind == EDG_TOK_EXCLAIM_EQ; }

void report_once(const TokenPass &pass, uint32_t line, uint32_t col, const char *check, const std::string &msg,
                 std::vector<FixIt> fixes = {}) {
  for (auto it = pass.out.rbegin(); it != pass.out.rend(); ++it) {
    if (it->line == line && it->col == col && it->check == check) return;
  }
  pass.out.push_back({pass.buf.path, line, col, check, msg, std::move(fixes), false});
}

/* ---- readability-container-size-empty ---- */
void size_empty(const TokenPass &pass, const Decls &decls) {
  const char *check = "readability-container-size-empty";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  static const std::unordered_set<std::string> containers = {
      "vector", "string", "wstring", "string_view", "deque", "list", "set", "map", "multiset", "multimap",
      "unordered_set", "unordered_map", "array", "span", "basic_string"};
  const auto container = [&](const std::string &name) {
    const Decl *d = decls.var(name);
    return d && containers.count(d->type);
  };
  /* ExcludedComparisonTypes: not compared to an empty object. */
  const std::vector<std::string> excluded = option_list(check, "ExcludedComparisonTypes", "::std::array");
  const auto report = [&](size_t at, const std::string &how, std::vector<FixIt> fix = {}) {
    report_once(pass, t[at].line, t[at].col, check,
                "the 'empty' method should be used to check for emptiness instead of " + how, std::move(fix));
  };
  for (size_t i = 0; i + 2 < n; ++i) {
    decls.at = i;
    if ((t[i].is_id("size") || t[i].is_id("length")) && i >= 2 &&
        (t[i - 1].kind == EDG_TOK_DOT || t[i - 1].kind == EDG_TOK_ARROW) && t[i + 1].kind == EDG_TOK_LPAREN &&
        t[i + 2].kind == EDG_TOK_RPAREN && i + 3 < n) {
      const size_t from = object_start(t, i - 2), to = i + 2;
      const std::string how = "'" + t[i].text + "'";
      bool hit = false, fix = false;
      const auto test = [&](const std::string &op, const std::string &v) {
        return ((op == "==" || op == "!=" || op == ">") && v == "0") || ((op == "<" || op == ">=") && v == "1");
      };
      const auto flip = [](const std::string &op) {
        return op == "<" ? std::string(">") : op == ">" ? std::string("<") : op == "<=" ? std::string(">=")
               : op == ">=" ? std::string("<=") : op;
      };
      /* `m[1].length()`: a sub_match has no empty() */
      const Decl *base = decls.var(t[from].text);
      if (base && (base->type == "smatch" || base->type == "cmatch" || base->type == "match_results") && from != i - 2) {
        continue;
      }
      size_t last = to;
      if (to + 2 < n && test(t[to + 1].text, t[to + 2].text)) {
        hit = true, fix = t[to + 1].text == "==";
        last = to + 2;
      } else if (from >= 2 && t[from - 2].kind == EDG_TOK_NUMBER && test(flip(t[from - 1].text), t[from - 2].text)) {
        hit = true;
      } else if (used_as_bool(t, from, to)) {
        hit = container(t[i - 2].text);
      } else if (from > 0 && t[from - 1].is_id("return") && t[to + 1].kind == EDG_TOK_SEMI && container(t[i - 2].text)) {
        /* returned from a function declared `bool` */
        int depth = 0;
        for (size_t k = from - 1; k > 0; --k) {
          if (t[k].kind == EDG_TOK_RBRACE) ++depth;
          if (t[k].kind == EDG_TOK_LBRACE && depth-- == 0) {
            depth = 0;
            size_t p = k;
            while (p > 0 && t[p].kind != EDG_TOK_LPAREN) --p;
            hit = p >= 2 && t[p - 2].is_id("bool");
            break;
          }
        }
      } else if (from >= 2 && (t[from - 1].kind == EDG_TOK_LPAREN || t[from - 1].kind == EDG_TOK_COMMA) &&
                 (t[to + 1].kind == EDG_TOK_RPAREN || t[to + 1].kind == EDG_TOK_COMMA) && container(t[i - 2].text)) {
        size_t p = from - 1, arg = 0;
        while (p > 0 && t[p].kind != EDG_TOK_LPAREN) arg += t[p--].kind == EDG_TOK_COMMA;
        const auto f = p > 0 ? decls.params.find(t[p - 1].text) : decls.params.end();
        hit = f != decls.params.end() && arg < f->second.size() && f->second[arg] == "bool";
      }
      if (!hit) continue;
      std::vector<FixIt> fixes;
      if (fix) fixes.push_back({t[i].offset, t[last].offset + t[last].len - t[i].offset, "empty()"});
      report(from, how, std::move(fixes));
      continue;
    }
    /* `s == ""`, `v != std::vector<int>()` */
    if (is_word(t[i]) && is_equality(t[i + 1]) && container(t[i].text) &&
        (i == 0 || (t[i - 1].kind != EDG_TOK_DOT && t[i - 1].kind != EDG_TOK_ARROW))) {
      bool empty = t[i + 2].text == "\"\"";
      Decl d;
      const size_t e = read_type(t, i + 2, d);
      if (e != i + 2 && e + 1 < n && containers.count(d.type) && t[e].kind == EDG_TOK_LPAREN &&
          t[e + 1].kind == EDG_TOK_RPAREN) {
        empty = true;
      }
      const Decl *object = decls.var(t[i].text);
      if (empty && !(object && names_class(excluded, object->type))) report(i, "comparing to an empty object");
    }
  }
}

/* ---- readability-redundant-smartptr-get ---- */
void smartptr_get(const TokenPass &pass, const Decls &decls) {
  const char *check = "readability-redundant-smartptr-get";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  for (size_t i = 2; i + 3 < n; ++i) {
    decls.at = i;
    if (!t[i].is_id("get") || t[i + 1].kind != EDG_TOK_LPAREN || t[i + 2].kind != EDG_TOK_RPAREN) continue;
    const bool arrow = t[i - 1].kind == EDG_TOK_ARROW;
    if (!arrow && t[i - 1].kind != EDG_TOK_DOT) continue;
    const size_t from = object_start(t, i - 2), to = i + 2;
    std::string name = t[i - 2].text;
    const bool deref = t[i - 2].kind == EDG_TOK_RPAREN && i >= 5 && t[i - 4].kind == EDG_TOK_STAR;
    if (deref) name = t[i - 3].text;
    const Decl *d = decls.var(name);
    /* a parameter declared `auto` may well be a smart pointer */
    const bool unknown = d && d->type == "auto" && t[to + 1].kind == EDG_TOK_ARROW;
    if (!d || arrow || deref || (!unknown && ((d->type != "unique_ptr" && d->type != "shared_ptr") || d->stars))) continue;
    const Tok *before = from > 0 ? &t[from - 1] : nullptr;
    const bool starred = before && before->kind == EDG_TOK_STAR &&
                         (from < 2 || (!is_word(t[from - 2]) && t[from - 2].kind != EDG_TOK_RPAREN &&
                                       t[from - 2].kind != EDG_TOK_NUMBER));
    const bool compared = (is_equality(t[to + 1]) && to + 2 < n && is_null(t[to + 2])) ||
                          (from >= 2 && is_equality(t[from - 1]) && is_null(t[from - 2]));
    if (!starred && t[to + 1].kind != EDG_TOK_ARROW && !compared && !used_as_bool(t, from, to)) continue;
    report_once(pass, t[from].line, t[from].col, check, "redundant get() call on smart pointer",
                {{t[i - 1].offset, t[to].offset + t[to].len - t[i - 1].offset, ""}});
  }
}

/* ---- readability-redundant-string-cstr ---- */
void string_cstr(const TokenPass &pass, const Decls &decls) {
  const char *check = "readability-redundant-string-cstr";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  const auto stringy = [&](const std::string &name, int stars) {
    const Decl *d = decls.var(name);
    return d && (is_string_type(d->type) || is_view_type(d->type)) && d->stars == stars;
  };
  for (size_t i = 2; i + 2 < n; ++i) {
    decls.at = i;
    if ((!t[i].is_id("c_str") && !t[i].is_id("data")) || t[i + 1].kind != EDG_TOK_LPAREN ||
        t[i + 2].kind != EDG_TOK_RPAREN) {
      continue;
    }
    const bool arrow = t[i - 1].kind == EDG_TOK_ARROW;
    if (!arrow && t[i - 1].kind != EDG_TOK_DOT) continue;
    const Decl *d = decls.var(t[i - 2].text);
    if (!d || !is_string_type(d->type) || d->stars != (arrow ? 1 : 0)) continue;
    const size_t from = object_start(t, i - 2), to = i + 2;
    if (from == 0 || to + 1 >= n) continue;
    const Tok &b = t[from - 1];
    const int next = t[to + 1].kind;
    if (next == EDG_TOK_DOT || next == EDG_TOK_ARROW || next == EDG_TOK_LBRACKET) continue;
    bool hit = false;
    if (b.kind == EDG_TOK_ASSIGN || b.kind == EDG_TOK_ASSIGN_OP) {
      hit = from >= 2 && stringy(t[from - 2].text, 0);
    } else if (is_equality(b) || b.kind == EDG_TOK_PLUS || b.kind == EDG_TOK_LT) {
      hit = from >= 2 && stringy(t[from - 2].text, 0);
    } else if (is_equality(t[to + 1]) || next == EDG_TOK_PLUS) {
      /* `s.data() + s.size()` adds to a pointer: the string is not the operand. */
      const int after = to + 3 < n ? t[to + 3].kind : EDG_TOK_SEMI;
      hit = to + 2 < n && stringy(t[to + 2].text, 0) && after != EDG_TOK_DOT && after != EDG_TOK_LBRACKET;
    } else if (b.kind == EDG_TOK_LPAREN || b.kind == EDG_TOK_COMMA) {
      size_t p = from - 1, arg = 0;
      int depth = 0;
      while (p > 0) {
        if (t[p].kind == EDG_TOK_RPAREN) ++depth;
        if (t[p].kind == EDG_TOK_LPAREN && depth-- == 0) break;
        if (t[p].kind == EDG_TOK_COMMA && depth == 0) ++arg;
        --p;
      }
      if (p < 2) continue;
      const std::string &callee = t[p - 1].text;
      if (t[p - 2].kind == EDG_TOK_DOT && p >= 3 && stringy(t[p - 3].text, 0)) {
        hit = arg == 0 && (callee == "append" || callee == "assign" || callee == "compare" || callee == "find" ||
                           callee == "rfind" || callee == "starts_with" || callee == "ends_with");
      } else if (stringy(callee, 0) || is_string_type(callee)) {
        hit = arg == 0 && from == p + 1 && next == EDG_TOK_RPAREN; /* `std::string b(s.c_str())` */
      } else {
        const auto f = decls.params.find(callee);
        hit = f != decls.params.end() && arg < f->second.size() &&
              (is_string_type(f->second[arg]) || is_view_type(f->second[arg]));
      }
    }
    if (hit) {
      report_once(pass, t[from].line, t[from].col, check, "redundant call to '" + t[i].text + "'",
                  {{t[i - 1].offset, t[to].offset + t[to].len - t[i - 1].offset, ""}});
    }
  }
}

/* ---- readability-string-compare ---- */
void string_compare(const TokenPass &pass, const Decls &decls) {
  const char *check = "readability-string-compare";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const std::vector<std::string> classes = option_list(check, "StringLikeClasses", "");
  const size_t n = t.size();
  for (size_t i = 2; i + 2 < n; ++i) {
    decls.at = i;
    if (!t[i].is_id("compare") || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const bool arrow = t[i - 1].kind == EDG_TOK_ARROW;
    if (!arrow && t[i - 1].kind != EDG_TOK_DOT) continue;
    const Decl *d = decls.var(t[i - 2].text);
    if (!d || !(classes.empty() ? is_string_type(d->type) || is_view_type(d->type) : names_class(classes, d->type)) || d->stars != (arrow ? 1 : 0)) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos || close + 2 >= n) continue;
    int depth = 0, commas = 0;
    for (size_t k = i + 2; k < close; ++k) {
      if (t[k].kind == EDG_TOK_LPAREN || t[k].kind == EDG_TOK_LBRACE) ++depth;
      if (t[k].kind == EDG_TOK_RPAREN || t[k].kind == EDG_TOK_RBRACE) --depth;
      commas += depth == 0 && t[k].kind == EDG_TOK_COMMA;
    }
    if (commas) continue;
    const size_t from = object_start(t, i - 2);
    const bool hit = (is_equality(t[close + 1]) && t[close + 2].text == "0") ||
                     (from >= 2 && is_equality(t[from - 1]) && t[from - 2].text == "0") ||
                     used_as_bool(t, from, close) ||
                     (from >= 3 && t[from - 1].kind == EDG_TOK_ASSIGN && t[from - 3].is_id("bool"));
    if (hit) {
      const size_t at = from >= 2 && is_equality(t[from - 1]) && t[from - 2].text == "0" ? from - 2 : from;
      report_once(pass, t[at].line, t[at].col, check,
                  "do not use 'compare' to test equality of strings; use the string equality operator instead");
    }
  }
}

/* ---- readability-redundant-casting ---- */
void redundant_casting(const TokenPass &pass, const Decls &decls) {
  const char *check = "readability-redundant-casting";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  static const std::unordered_set<std::string> builtin = {"int", "char", "long", "short", "float", "double",
                                                          "bool", "unsigned", "signed"};
  const auto spelled = [](const Decl &d, int extra) {
    return d.full + (d.stars + extra ? " " + std::string(d.stars + extra, '*') : "");
  };
  /* `using I = int;`, `typedef long L;`: what the file's own aliases of the
     built-in types stand for, which IgnoreTypeAliases sees through. */
  std::unordered_map<std::string, std::string> aliases;
  if (option_bool(check, "IgnoreTypeAliases", false)) {
    for (size_t i = 0; i + 3 < n; ++i) {
      const bool use = t[i].is_id("using") && t[i + 2].kind == EDG_TOK_ASSIGN;
      if (!use && !t[i].is_id("typedef")) continue;
      std::string type;
      size_t j = i + (use ? 3 : 1);
      while (j < n && builtin.count(t[j].text)) type += (type.empty() ? "" : " ") + t[j++].text;
      if (type.empty() || j >= n) continue;
      if (use && t[j].kind == EDG_TOK_SEMI) aliases[t[i + 1].text] = type;
      if (!use && j + 1 < n && t[j + 1].kind == EDG_TOK_SEMI) aliases[t[j].text] = type;
    }
  }
  const auto meant = [&](const std::string &type) {
    const auto it = aliases.find(type);
    return it == aliases.end() ? type : it->second;
  };
  for (size_t i = 0; i + 3 < n; ++i) {
    decls.at = i;
    Decl to;
    size_t open = 0, start = i;
    const bool named = t[i].is_id("static_cast") || t[i].is_id("reinterpret_cast");
    if (named && t[i + 1].kind == EDG_TOK_LT) {
      const size_t e = read_type(t, i + 2, to);
      if (e == i + 2 || e + 1 >= n || t[e].kind != EDG_TOK_GT || t[e + 1].kind != EDG_TOK_LPAREN) continue;
      open = e + 1;
    } else if (t[i].kind == EDG_TOK_LPAREN && i > 0 && !is_word(t[i - 1]) && t[i - 1].kind != EDG_TOK_GT) {
      const size_t e = read_type(t, i + 1, to); /* `(T)x` */
      if (e == i + 1 || e + 1 >= n || t[e].kind != EDG_TOK_RPAREN || !is_word(t[e + 1]) || !builtin.count(to.type)) {
        continue;
      }
      open = e;
    } else if (builtin.count(t[i].text) && t[i + 1].kind == EDG_TOK_LPAREN && i > 0 &&
               (t[i - 1].kind == EDG_TOK_ASSIGN || t[i - 1].kind == EDG_TOK_LPAREN || t[i - 1].is_id("return"))) {
      read_type(t, i, to); /* `int(x)` */
      to.type = to.full = t[i].text;
      to.stars = 0;
      open = i + 1;
    } else {
      continue;
    }
    if (to.reference || to.constant) continue;
    /* the operand: `x`, `&x`, or (for a named cast) an arithmetic expression of one type */
    size_t first = open + 1, last = first;
    if (named || t[open].kind == EDG_TOK_LPAREN) {
      const size_t close = find_matching(t, open);
      if (close == std::string::npos || close == open + 1) continue;
      last = close - 1;
    }
    int address = 0;
    if (t[first].kind == EDG_TOK_AMP) ++first, address = 1;
    const Decl *d = nullptr;
    bool same = first <= last;
    for (size_t k = first; same && k <= last; ++k) {
      if (t[k].kind == EDG_TOK_PLUS || t[k].kind == EDG_TOK_MINUS || t[k].kind == EDG_TOK_STAR) {
        same = !address && k > first && to.stars == 0;
      } else if (t[k].kind == EDG_TOK_NUMBER) {
        same = k > first && to.type == "int" && t[k].text.find_first_not_of("0123456789") == std::string::npos;
      } else {
        const Decl *x = is_word(t[k]) ? decls.var(t[k].text) : nullptr;
        same = x && !x->array && (!d || meant(d->full) == meant(x->full));
        d = x;
      }
    }
    /* `static_cast<bool>(true)`, `static_cast<T>(static_cast<T>(x))` */
    bool literal = false;
    if (named && first == last && to.full == "bool" && (t[first].is_id("true") || t[first].is_id("false"))) literal = true;
    if (named && first + 3 < last && t[first].text == t[i].text && t[first + 1].kind == EDG_TOK_LT) {
      Decl inner;
      const size_t e = read_type(t, first + 2, inner);
      literal = e != first + 2 && t[e].kind == EDG_TOK_GT && inner.full == to.full && inner.stars == to.stars;
    }
    if (!literal && (!same || !d || meant(d->full) != meant(to.full) || d->stars + address != to.stars ||
                     d->constant)) {
      continue;
    }
    static const std::unordered_set<std::string> classes = {"string", "vector", "map", "set", "unique_ptr"};
    if (to.stars == 0 && !builtin.count(meant(to.type))) continue;
    const std::string aka = aliases.count(to.full) != 0 && to.stars == 0 ? " (aka '" + meant(to.full) + "')" : "";
    report_once(pass, t[start].line, t[start].col, check,
                "redundant explicit casting to the same type '" + spelled(to, 0) + "'" + aka +
                    " as the sub-expression, remove this casting");
  }
}

/* ---- readability-qualified-auto ---- */
void qualified_auto(const TokenPass &pass, const Decls &decls) {
  if (!pass.is_cpp || edg_tidy_semantic_run) return; /* ext/expr.inc has the types */
  const char *check = pass.filter.is_enabled("readability-qualified-auto") ? "readability-qualified-auto" : nullptr;
  if (!check && pass.filter.is_enabled("llvm-qualified-auto")) check = "readability-qualified-auto";
  if (!check) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  for (size_t i = 0; i + 3 < n; ++i) {
    decls.at = i;
    if (!t[i].is_id("auto")) continue;
    const bool constant = i > 0 && t[i - 1].is_id("const");
    size_t k = i + 1;
    const bool east = k < n && t[k].is_id("const");
    if (east) ++k;
    if (k + 2 >= n || !is_word(t[k]) || (t[k + 1].kind != EDG_TOK_ASSIGN && t[k + 1].kind != EDG_TOK_COLON)) continue;
    bool pointer = false, pointee_const = false;
    size_t v = k + 2;
    const auto from_decl = [&](const Decl *d, int minus) {
      if (!d) return false;
      const int stars = d->stars + (d->array ? 1 : 0) - minus;
      pointee_const = d->constant;
      return stars > 0;
    };
    if (t[k + 1].kind == EDG_TOK_COLON) {
      const Decl *d = decls.var(t[v].text);
      pointer = d && d->array && d->stars > 0 && (pointee_const = d->constant, true);
    } else if (t[v].is_id("new")) {
      pointer = true;
    } else if (t[v].kind == EDG_TOK_AMP && is_word(t[v + 1]) && v + 2 < n && t[v + 2].kind == EDG_TOK_SEMI) {
      const Decl *d = decls.var(t[v + 1].text);
      pointer = d != nullptr;
      pointee_const = d && d->constant;
    } else if (is_word(t[v]) && v + 1 < n && t[v + 1].kind == EDG_TOK_LPAREN) {
      const size_t close = find_matching(t, v + 1);
      pointer = close != std::string::npos && close + 1 < n && t[close + 1].kind == EDG_TOK_SEMI &&
                from_decl(decls.result(t[v].text), 0);
    } else if (is_word(t[v]) && v + 1 < n && (t[v + 1].kind == EDG_TOK_SEMI || t[v + 1].kind == EDG_TOK_RPAREN)) {
      pointer = from_decl(decls.var(t[v].text), 0);
    } else if (t[v].kind == EDG_TOK_LBRACKET) {
      /* a lambda called at once, returning a call of a pointer function */
      const size_t capture = find_matching(t, v);
      size_t body = capture == std::string::npos ? n : capture + 1;
      while (body < n && t[body].kind != EDG_TOK_LBRACE) ++body;
      if (body + 3 < n && t[body + 1].is_id("return") && is_word(t[body + 2]) && t[body + 3].kind == EDG_TOK_LPAREN) {
        const size_t end = find_matching(t, body);
        pointer = end != std::string::npos && end + 1 < n && t[end + 1].kind == EDG_TOK_LPAREN &&
                  from_decl(decls.result(t[body + 2].text), 0);
      }
    }
    if (!pointer) continue;
    /* A declaration of several names is left alone. */
    bool more = false;
    int depth = 0;
    for (size_t j = v; j < n && !(depth == 0 && t[j].kind == EDG_TOK_SEMI); ++j) {
      if (t[j].kind == EDG_TOK_LPAREN || t[j].kind == EDG_TOK_LBRACE || t[j].kind == EDG_TOK_LBRACKET) ++depth;
      else if (t[j].kind == EDG_TOK_RPAREN || t[j].kind == EDG_TOK_RBRACE || t[j].kind == EDG_TOK_RBRACKET) {
        if (--depth < 0) break;
      } else if (depth == 0 && t[j].kind == EDG_TOK_COMMA) {
        more = true;
        break;
      }
    }
    if (more) continue;
    const bool top = constant || east;
    const std::string was = std::string(top ? "const " : "") + "auto " + t[k].text;
    const std::string now = std::string(pointee_const ? "const " : "") + "auto *" + (top ? "const " : "") + t[k].text;
    const Tok &at = constant ? t[i - 1] : t[i];
    report_once(pass, at.line, at.col, check, "'" + was + "' can be declared as '" + now + "'");
  }
}

/* ---- modernize-make-unique / modernize-make-shared ---- */
void make_smart(const TokenPass &pass, const Decls &decls) {
  if (!pass.is_cpp) return;
  const bool unique = pass.filter.is_enabled("modernize-make-unique");
  const bool shared = pass.filter.is_enabled("modernize-make-shared");
  if (!unique && !shared) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  std::unordered_set<std::string> aggregates, constructed;
  for (size_t i = 0; i + 2 < n; ++i) {
    if (!(t[i].is_id("struct") || t[i].is_id("class")) || t[i + 2].kind != EDG_TOK_LBRACE) continue;
    const size_t end = find_matching(t, i + 2);
    aggregates.insert(t[i + 1].text);
    for (size_t k = i + 3; end != std::string::npos && k + 1 < end; ++k) {
      if (t[k].text == t[i + 1].text && t[k + 1].kind == EDG_TOK_LPAREN) constructed.insert(t[k].text);
    }
  }
  const auto report = [&](const Tok &at, const std::string &pointer) {
    const bool u = pointer == "unique_ptr";
    if (!(u ? unique : shared)) return;
    const char *const check = u ? "modernize-make-unique" : "modernize-make-shared";
    report_once(pass, at.line, at.col, check,
                "use " + option_string(check, "MakeSmartPtrFunction", u ? "std::make_unique" : "std::make_shared") +
                    " instead");
  };
  const bool unique_keeps = option_bool("modernize-make-unique", "IgnoreDefaultInitialization", true);
  const bool shared_keeps = option_bool("modernize-make-shared", "IgnoreDefaultInitialization", true);
  /* `new T...` as the only argument of t[open], for a pointer of the kind `u` */
  const auto plain_new = [&](size_t open, bool u) {
    if (open + 2 >= n || !t[open + 1].is_id("new")) return false;
    const size_t close = find_matching(t, open);
    if (close == std::string::npos) return false;
    /* `new int` leaves the value unset, which the factories do not. */
    static const std::unordered_set<std::string> builtins = {"int",  "char",   "short", "long",     "float", "double",
                                                             "bool", "unsigned", "signed", "size_t", "wchar_t"};
    size_t last = open + 2;
    while (last + 1 < close && (builtins.count(t[last].text) || t[last].kind == EDG_TOK_COLON_COLON)) ++last;
    if ((u ? unique_keeps : shared_keeps) && last + 1 == close && builtins.count(t[last].text)) return false;
    int depth = 0;
    for (size_t k = open + 2; k < close; ++k) {
      if (depth == 0 && t[k].kind == EDG_TOK_LBRACKET) return false; /* an array */
      if (t[k].kind == EDG_TOK_LPAREN || t[k].kind == EDG_TOK_LBRACE || t[k].kind == EDG_TOK_LBRACKET) ++depth;
      if (t[k].kind == EDG_TOK_RPAREN || t[k].kind == EDG_TOK_RBRACE || t[k].kind == EDG_TOK_RBRACKET) --depth;
      if (depth == 0 && t[k].kind == EDG_TOK_COMMA) return false;
    }
    return true;
  };
  for (size_t i = 0; i + 3 < n; ++i) {
    decls.at = i;
    if ((t[i].is_id("unique_ptr") || t[i].is_id("shared_ptr")) && t[i + 1].kind == EDG_TOK_LT) {
      Decl d;
      const size_t start = i >= 2 && t[i - 1].kind == EDG_TOK_COLON_COLON ? i - 2 : i;
      const size_t e = read_type(t, start, d);
      if (e == start || e + 1 >= n || d.stars || d.full.find("[]") != std::string::npos) continue;
      if (is_word(t[e]) && (t[e + 1].kind == EDG_TOK_LPAREN || t[e + 1].kind == EDG_TOK_LBRACE)) {
        if (plain_new(e + 1, t[i].text == "unique_ptr")) report(t[e], t[i].text);
      } else if ((t[e].kind == EDG_TOK_LPAREN || t[e].kind == EDG_TOK_LBRACE) && plain_new(e, t[i].text == "unique_ptr")) {
        report(t[start], t[i].text);
      }
    } else if (t[i].is_id("reset") && i >= 2 && t[i - 1].kind == EDG_TOK_DOT && t[i + 1].kind == EDG_TOK_LPAREN) {
      const Decl *d = decls.var(t[i - 2].text);
      if (d && (d->type == "unique_ptr" || d->type == "shared_ptr") && plain_new(i + 1, d->type == "unique_ptr")) report(t[i], d->type);
    }
  }
}

/* ---- modernize-use-nullptr: the forms tier 1's own pass does not know ---- */
void more_nullptr(const TokenPass &pass, const Decls &decls) {
  const char *check = "modernize-use-nullptr";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  const auto report = [&](size_t i) {
    report_once(pass, t[i].line, t[i].col, check, "use nullptr", {{t[i].offset, t[i].len, "nullptr"}});
  };
  const auto zero = [&](size_t i) {
    return i < n && t[i].kind == EDG_TOK_NUMBER && t[i].text[0] == '0' &&
           t[i].text.find_first_not_of("uUlL", 1) == std::string::npos;
  };
  const auto null = [&](size_t i) { return zero(i) || (i < n && t[i].is_id("NULL")); };
  const auto pointer = [&](const std::string &name) {
    const Decl *d = decls.var(name);
    return d && d->stars > 0 && !d->array;
  };
  int braces = 0, pointer_body = 0; /* the depth of a function returning a pointer */
  for (size_t i = 1; i < n; ++i) {
    decls.at = i;
    if (t[i].kind == EDG_TOK_LBRACE) {
      ++braces;
      if (!pointer_body && t[i - 1].kind == EDG_TOK_RPAREN) {
        size_t p = i - 1;
        for (int depth = 0; p > 0; --p) {
          if (t[p].kind == EDG_TOK_RPAREN) ++depth;
          if (t[p].kind == EDG_TOK_LPAREN && --depth == 0) break;
        }
        if (p >= 2 && is_word(t[p - 1]) && t[p - 2].kind == EDG_TOK_STAR) pointer_body = braces;
      }
    } else if (t[i].kind == EDG_TOK_RBRACE) {
      if (braces-- == pointer_body) pointer_body = 0;
    }
    if (pointer_body && t[i].is_id("return") && null(i + 1) && i + 2 < n && t[i + 2].kind == EDG_TOK_SEMI) report(i + 1);
    if (!null(i)) continue;
    const Tok &b = t[i - 1];
    if (b.kind == EDG_TOK_LPAREN && i >= 2) {
      /* `m(0)`; a call of a member or of a qualified function is none. */
      const bool qualified = i >= 3 && (t[i - 3].kind == EDG_TOK_DOT || t[i - 3].kind == EDG_TOK_ARROW ||
                                        t[i - 3].kind == EDG_TOK_COLON_COLON);
      if (is_word(t[i - 2]) && !qualified && pointer(t[i - 2].text)) report(i);
      const auto f = decls.params.find(t[i - 2].text);
      if (!qualified && f != decls.params.end() && !f->second.empty() && f->second[0].back() == '*') report(i);
    } else if (b.kind == EDG_TOK_RPAREN && i >= 3 && t[i - 2].kind == EDG_TOK_STAR) {
      report(i); /* `(char *)0` */
    } else if (b.kind == EDG_TOK_ASSIGN && i >= 4) {
      /* `void (*fp)() = 0`, `int S::*mp = 0`, `T *p = 0` in a parameter list */
      const bool function = t[i - 2].kind == EDG_TOK_RPAREN && t[i - 3].kind == EDG_TOK_LPAREN;
      bool declared = false;
      if (function) {
        size_t p = i - 4;
        while (p > 1 && t[p].kind != EDG_TOK_LPAREN) --p;
        declared = p + 1 < n && t[p + 1].kind == EDG_TOK_STAR;
      }
      if (declared || (t[i - 3].kind == EDG_TOK_STAR && is_word(t[i - 2]) &&
                       (t[i - 4].kind == EDG_TOK_COLON_COLON || t[i - 4].kind == EDG_TOK_LPAREN ||
                        t[i - 4].kind == EDG_TOK_COMMA || (is_word(t[i - 4]) && !t[i - 4].is_id("return"))))) {
        report(i);
      }
    } else if (b.kind == EDG_TOK_LBRACE || b.kind == EDG_TOK_COMMA) {
      /* `T *a[] = {0, NULL}` */
      size_t p = i - 1;
      while (p > 0 && (t[p].kind == EDG_TOK_COMMA || null(p) || t[p].is_id("nullptr"))) --p;
      if (p >= 4 && t[p].kind == EDG_TOK_LBRACE && t[p - 1].kind == EDG_TOK_ASSIGN && t[p - 2].kind == EDG_TOK_RBRACKET) {
        size_t q = p - 2;
        while (q > 1 && t[q].kind != EDG_TOK_LBRACKET) --q;
        if (q >= 2 && t[q - 2].kind == EDG_TOK_STAR) report(i);
      }
    }
  }
}

/* ---- modernize-use-bool-literals: the forms tier 1's own pass does not know ---- */
void more_bool_literals(const TokenPass &pass, const Decls &decls) {
  const char *check = "modernize-use-bool-literals";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  const auto report = [&](size_t i) {
    report_once(pass, t[i].line, t[i].col, check, "converting integer literal to bool, use bool literal instead");
  };
  const auto integer = [&](size_t i) {
    return i < n && t[i].kind == EDG_TOK_NUMBER && t[i].text.find('.') == std::string::npos;
  };
  const auto boolean = [&](const std::string &name) {
    const Decl *d = decls.var(name);
    return d && d->type == "bool" && !d->stars && !d->array;
  };
  const auto ends = [&](size_t i) {
    return i < n && (t[i].kind == EDG_TOK_SEMI || t[i].kind == EDG_TOK_COMMA || t[i].kind == EDG_TOK_RPAREN ||
                     t[i].kind == EDG_TOK_RBRACE);
  };
  int braces = 0, bool_body = 0;
  /* the open brackets, with the commas seen in each: no walking back over long lists */
  std::vector<std::pair<size_t, size_t>> open;
  /* the last `=`, `;` or `{` */
  size_t anchor = 0;
  for (size_t i = 1; i < n; ++i) {
    decls.at = i;
    const int kind = t[i - 1].kind;
    if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LBRACE || kind == EDG_TOK_LBRACKET) open.push_back({i - 1, 0});
    else if ((kind == EDG_TOK_RPAREN || kind == EDG_TOK_RBRACE || kind == EDG_TOK_RBRACKET) && !open.empty()) open.pop_back();
    else if (kind == EDG_TOK_COMMA && !open.empty()) ++open.back().second;
    if (kind == EDG_TOK_ASSIGN || kind == EDG_TOK_SEMI || kind == EDG_TOK_LBRACE) anchor = i - 1;
    if (t[i].kind == EDG_TOK_LBRACE) {
      ++braces;
      if (!bool_body && t[i - 1].kind == EDG_TOK_RPAREN) {
        size_t p = i - 1;
        while (p > 0 && t[p].kind != EDG_TOK_LPAREN) --p;
        if (p >= 2 && t[p - 2].is_id("bool")) bool_body = braces;
      }
    } else if (t[i].kind == EDG_TOK_RBRACE) {
      if (braces-- == bool_body) bool_body = 0;
    }
    if (!integer(i)) continue;
    size_t at = i;
    const size_t start = at - 1;
    const Tok &b = t[start];
    if (bool_body && b.is_id("return") && ends(at + 1)) report(at);
    if (b.kind == EDG_TOK_ASSIGN && start >= 1 && boolean(t[start - 1].text) && ends(at + 1)) report(at);
    if (b.kind == EDG_TOK_LBRACE && start >= 1 && boolean(t[start - 1].text) && ends(at + 1)) report(at);
    if ((b.kind == EDG_TOK_LPAREN || b.kind == EDG_TOK_COMMA) && start >= 1 && ends(at + 1)) {
      if (open.empty() || t[open.back().first].kind != EDG_TOK_LPAREN) continue;
      const size_t p = open.back().first, arg = open.back().second;
      if (p == 0) continue;
      const auto f = decls.params.find(t[p - 1].text);
      if (f != decls.params.end() && arg < f->second.size() && f->second[arg] == "bool") report(at);
      else if (arg == 0 && boolean(t[p - 1].text)) report(at); /* `n(0)` */
    }
    /* `static_cast<bool>(1)`, `(bool)0` */
    if (b.kind == EDG_TOK_LPAREN && start >= 4 && t[start - 1].kind == EDG_TOK_GT && t[start - 2].is_id("bool")) report(start - 4);
    if (b.kind == EDG_TOK_RPAREN && start >= 2 && t[start - 1].is_id("bool") && t[start - 2].kind == EDG_TOK_LPAREN) report(start - 2);
    /* `bool d = c ? 1 : 0;` */
    if (b.kind == EDG_TOK_QUESTION || b.kind == EDG_TOK_COLON) {
      const size_t p = anchor;
      if (p == 0 || start - p > 64) continue;
      int depth = 0;
      for (size_t k = p; k < at; ++k) {
        depth += t[k].kind == EDG_TOK_LPAREN ? 1 : t[k].kind == EDG_TOK_RPAREN ? -1 : 0;
      }
      if (depth == 0 && ends(at + 1) && t[p].kind == EDG_TOK_ASSIGN && boolean(t[p - 1].text)) report(at);
    }
  }
}

/* ---- readability-delete-null-pointer: the forms tier 1's own pass does not know ---- */
void more_delete_null(const TokenPass &pass) {
  const char *check = "readability-delete-null-pointer";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  for (size_t i = 0; i + 4 < n; ++i) {
    if (!t[i].is_id("if") || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos || close + 2 >= n) continue;
    size_t a = i + 2, b = close; /* the pointer in the condition */
    if (b >= a + 3 && is_equality(t[b - 2]) && is_null(t[b - 1])) b -= 2;
    else if (b >= a + 3 && is_equality(t[a + 1]) && is_null(t[a])) a += 2;
    std::string pointer;
    bool path = a < b;
    for (size_t k = a; k < b; ++k) {
      path &= (k - a) % 2 == 0 ? is_word(t[k]) : t[k].kind == EDG_TOK_DOT || t[k].kind == EDG_TOK_ARROW;
      pointer += t[k].text;
    }
    if (!path) continue;
    size_t k = close + 1;
    const bool block = t[k].kind == EDG_TOK_LBRACE;
    if (block) ++k;
    if (k + 1 >= n || !t[k].is_id("delete")) continue;
    ++k;
    if (k + 1 < n && t[k].kind == EDG_TOK_LBRACKET) k += 2;
    std::string deleted;
    while (k < n && t[k].kind != EDG_TOK_SEMI) deleted += t[k++].text;
    if (deleted != pointer || (block && (k + 1 >= n || t[k + 1].kind != EDG_TOK_RBRACE))) continue;
    report_once(pass, t[i].line, t[i].col, check, "'if' statement is unnecessary; deleting null pointer has no effect");
  }
}


/* ---- modernize-type-traits ---- */
void type_traits(const TokenPass &pass) {
  const char *check = "modernize-type-traits";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  if (edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2014) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  for (size_t i = 2; i + 1 < n; ++i) {
    if (t[i - 1].kind != EDG_TOK_COLON_COLON || !t[i - 2].is_id("std") || t[i + 1].kind != EDG_TOK_LT) continue;
    size_t j = i + 2;
    for (int depth = 1; j < n; ++j) {
      if (t[j].kind == EDG_TOK_LT) ++depth;
      else if (t[j].kind == EDG_TOK_GT) --depth;
      else if (t[j].kind == EDG_TOK_GT_GT) depth -= 2;
      else if (t[j].kind == EDG_TOK_SEMI) depth = 0, --j;
      if (depth <= 0) break;
    }
    if (j + 2 >= n || t[j + 1].kind != EDG_TOK_COLON_COLON) continue;
    const bool value = t[j + 2].is_id("value"), type = t[j + 2].is_id("type");
    const std::string &name = t[i].text;
    if (!(value ? name.rfind("is_", 0) == 0 || name.rfind("has_", 0) == 0 || name == "alignment_of" ||
                      name == "rank" || name == "extent" || name == "tuple_size" || name == "negation" ||
                      name == "conjunction" || name == "disjunction"
                : type && (name.rfind("remove_", 0) == 0 || name.rfind("add_", 0) == 0 || name.rfind("make_", 0) == 0 ||
                           name == "enable_if" || name == "conditional" || name == "decay" || name == "common_type" ||
                           name == "underlying_type" || name == "result_of" || name == "invoke_result"))) {
      continue;
    }
    const size_t start = i >= 3 && t[i - 3].kind == EDG_TOK_COLON_COLON ? i - 3 : i - 2;
    pass.report(t[start], check, value ? "use c++17 style variable templates" : "use c++14 style type templates");
  }
}

/* ---- readability-simplify-boolean-expr: the literal forms ---- */
void simplify_boolean(const TokenPass &pass) {
  const char *check = "readability-simplify-boolean-expr";
  if (!pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  const auto literal = [&](size_t i) { return i < n && (t[i].is_id("true") || t[i].is_id("false")); };
  const auto report = [&](size_t i, const char *what) {
    report_once(pass, t[i].line, t[i].col, check, std::string("redundant boolean literal ") + what);
  };
  /* `return true;` or `x = true;`, maybe braced: the literal's index, and where it ends */
  struct Branch { size_t at = 0, end = 0; std::string target; };
  const auto branch = [&](size_t i) {
    Branch b;
    const bool block = i < n && t[i].kind == EDG_TOK_LBRACE;
    if (block) ++i;
    if (i + 2 < n && t[i].is_id("return") && literal(i + 1) && t[i + 2].kind == EDG_TOK_SEMI) {
      b = {i + 1, i + 2, "return"};
    } else if (i + 3 < n && is_word(t[i]) && t[i + 1].kind == EDG_TOK_ASSIGN && literal(i + 2) &&
               t[i + 3].kind == EDG_TOK_SEMI) {
      b = {i + 2, i + 3, t[i].text};
    }
    if (b.at && block) {
      if (b.end + 1 >= n || t[b.end + 1].kind != EDG_TOK_RBRACE) return Branch();
      ++b.end;
    }
    return b;
  };
  const std::vector<bool> in_argument = macro_argument_tokens(pass.buf, t);
  for (size_t i = 1; i + 1 < n; ++i) {
    if (literal(i)) {
      const Tok &b = t[i - 1], &a = t[i + 1];
      const auto joins = [](const Tok &k) {
        return is_equality(k) || k.kind == EDG_TOK_AMP_AMP || k.kind == EDG_TOK_PIPE_PIPE;
      };
      /* One a macro's argument spells is that macro's business. */
      if ((joins(b) || joins(a)) && !in_argument[i]) report(i, "supplied to boolean operator");
      if (b.kind == EDG_TOK_QUESTION && a.kind == EDG_TOK_COLON && literal(i + 2)) {
        report(i, "in ternary expression result");
      }
      if (b.kind == EDG_TOK_LPAREN && a.kind == EDG_TOK_RPAREN && i >= 2 && t[i - 2].is_id("if")) {
        report(i, "in if statement condition");
      }
      continue;
    }
    if (!t[i].is_id("if") || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos || close + 1 >= n) continue;
    const Branch then = branch(close + 1);
    if (!then.at) continue;
    /* The fall-through return pairs only with an `if` that is a statement of a
       block, and not with the last of a chain of them. */
    const int before = t[i - 1].kind;
    const bool in_block = before == EDG_TOK_SEMI || before == EDG_TOK_LBRACE || before == EDG_TOK_RBRACE ||
                          before == EDG_TOK_COLON;
    const bool chained = before == EDG_TOK_SEMI && i >= 4 && literal(i - 2) && t[i - 3].is_id("return") &&
                         t[i - 4].kind == EDG_TOK_RPAREN;
    Branch other;
    if (then.end + 1 < n && t[then.end + 1].is_id("else")) other = branch(then.end + 2);
    else if (then.target == "return" && in_block && !chained) other = branch(then.end + 1); /* `if (x) return true; return false;` */
    if (!other.at || other.target != then.target || t[other.at].text == t[then.at].text) continue;
    /* An `else if` at the end of a chain is left alone unless asked for. */
    if (t[i - 1].is_id("else") &&
        !option_bool("readability-simplify-boolean-expr",
                     then.target == "return" ? "ChainedConditionalReturn" : "ChainedConditionalAssignment", false)) {
      continue;
    }
    report(then.at, then.target == "return" ? "in conditional return statement" : "in conditional assignment");
  }
}

/* ---- misc-static-assert ---- */
void static_assertion(const TokenPass &pass) {
  const char *check = "misc-static-assert";
  if (!pass.filter.is_enabled(check)) return;
  if (pass.is_cpp ? edg_tidy_cxx_year != 0 && edg_tidy_cxx_year < 2011 : false) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  std::unordered_set<std::string> constants = {"true", "sizeof", "alignof", "NULL"};
  for (size_t i = 0; i + 2 < n; ++i) {
    /* `const int k = 3`, `constexpr bool yes()` */
    if (t[i].is_id("constexpr") || t[i].is_id("const")) {
      size_t k = i + 2;
      if (k + 1 < n && is_word(t[k]) && ((t[k + 1].kind == EDG_TOK_ASSIGN && k + 3 < n && t[k + 2].kind == EDG_TOK_NUMBER) ||
                                         (t[i].is_id("constexpr") && t[k + 1].kind == EDG_TOK_LPAREN))) {
        constants.insert(t[k].text);
      }
    }
  }
  const std::string &text = pass.buf.text;
  for (size_t p = text.find("#define "); p != std::string::npos; p = text.find("#define ", p + 8)) {
    const std::string line = text.substr(p + 8, text.find('\n', p) - p - 8);
    const size_t space = line.find(' ');
    if (space != std::string::npos && line.find_first_not_of("0123456789 ()", space) == std::string::npos) {
      constants.insert(line.substr(0, space));
    }
  }
  for (size_t i = 0; i + 2 < n; ++i) {
    if (!t[i].is_id("assert") || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos || close == i + 2) continue;
    /* `assert(false)` and `assert(0 && "why")` mark what must not be reached */
    const Tok &first = t[i + 2];
    if (first.is_id("false") || first.text == "0" || (first.kind == EDG_TOK_EXCLAIM && t[i + 3].kind == EDG_TOK_STRING)) {
      continue;
    }
    bool constant = true;
    for (size_t k = i + 2; constant && k < close; ++k) {
      if (t[k].is_id("sizeof") || t[k].is_id("alignof")) {
        const size_t end = find_matching(t, k + 1);
        if (end != std::string::npos) k = end;
      } else if (is_word(t[k])) {
        constant = constants.count(t[k].text) != 0;
      } else {
        constant = t[k].kind != EDG_TOK_ASSIGN && t[k].kind != EDG_TOK_PLUS_PLUS && t[k].kind != EDG_TOK_MINUS_MINUS;
      }
    }
    if (constant) pass.report(t[i], check, "found assert() that could be replaced by static_assert()");
  }
}

/* ---- misc-new-delete-overloads ---- */
void new_delete_overloads(const TokenPass &pass) {
  const char *check = "misc-new-delete-overloads";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  struct Found { size_t scope, at; int what; bool array; };
  std::vector<Found> found;
  std::vector<std::pair<size_t, bool>> scopes = {{0, false}}; /* the `{`, and whether access is private */
  for (size_t i = 0; i < n; ++i) {
    if (t[i].kind == EDG_TOK_LBRACE) {
      scopes.push_back({i + 1, i >= 2 && (t[i - 2].is_id("class"))});
    } else if (t[i].kind == EDG_TOK_RBRACE && scopes.size() > 1) {
      scopes.pop_back();
    } else if (i + 1 < n && t[i + 1].kind == EDG_TOK_COLON && (t[i].is_id("public") || t[i].is_id("protected"))) {
      scopes.back().second = false;
    } else if (i + 1 < n && t[i + 1].kind == EDG_TOK_COLON && t[i].is_id("private")) {
      scopes.back().second = true;
    }
    if (!t[i].is_id("operator") || i + 2 >= n || scopes.back().second) continue;
    const bool is_new = t[i + 1].is_id("new");
    if (!is_new && !t[i + 1].is_id("delete")) continue;
    const bool array = t[i + 2].kind == EDG_TOK_LBRACKET;
    size_t open = i + (array ? 4 : 2);
    if (open >= n || t[open].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(t, open);
    if (close == std::string::npos || (close + 2 < n && t[close + 1].kind == EDG_TOK_ASSIGN && t[close + 2].is_id("delete"))) {
      continue;
    }
    /* a placement form has more than the size (new) or the pointer and size (delete) */
    std::vector<std::string> extra;
    int commas = 0;
    for (size_t k = open + 1; k < close; ++k) {
      if (t[k].kind == EDG_TOK_COMMA) ++commas;
      else if (commas && is_word(t[k])) extra.push_back(t[k].text);
    }
    if (commas && (is_new || std::find(extra.begin(), extra.end(), "size_t") == extra.end())) continue;
    found.push_back({scopes.back().first, i, is_new ? 0 : 1, array});
  }
  for (const Found &f : found) {
    bool matched = false;
    for (const Found &g : found) matched |= g.scope == f.scope && g.array == f.array && g.what != f.what;
    if (matched) continue;
    const std::string mine = std::string("operator ") + (f.what == 0 ? "new" : "delete") + (f.array ? "[]" : "");
    const std::string other = std::string("operator ") + (f.what == 0 ? "delete" : "new") + (f.array ? "[]" : "");
    pass.report(t[f.at], check, "declaration of '" + mine + "' has no matching declaration of '" + other +
                                    "' at the same scope");
  }
}

void audit2_tokens(const TokenPass &pass) {
  void_arg(pass);
  concat_namespaces(pass);
  std_numbers(pass);
  std_print(pass);
  starts_ends_with(pass);
  transparent_functors(pass);
  operators_representation(pass);
  function_ptr_dereference(pass);
  const Decls decls = declarations(pass.toks);
  size_empty(pass, decls);
  smartptr_get(pass, decls);
  string_cstr(pass, decls);
  string_compare(pass, decls);
  redundant_casting(pass, decls);
  qualified_auto(pass, decls);
  make_smart(pass, decls);
  more_nullptr(pass, decls);
  more_bool_literals(pass, decls);
  more_delete_null(pass);
  type_traits(pass);
  simplify_boolean(pass);
  static_assertion(pass);
  new_delete_overloads(pass);
}

/* Semantic findings that clang places elsewhere in the text than the front end does. */
bool audit2_post(const SourceBuffer &buf, size_t at, const char *, Diagnostic &d) {
  const std::string &text = buf.text;
  if (at >= text.size()) return true;
  const auto move_to = [&](size_t to) { d.col = static_cast<uint32_t>(d.col + to - at); };
  const auto after_spaces = [&](size_t p) {
    while (p < at && isspace(static_cast<unsigned char>(text[p]))) ++p;
    return p;
  };
  const size_t line = text.rfind('\n', at) == std::string::npos ? 0 : text.rfind('\n', at) + 1;
  if (d.check == "modernize-pass-by-value") {
    size_t p = at; /* back to the '(' or ',' before the parameter */
    for (int depth = 0; p > line; --p) {
      const char c = text[p - 1];
      if (c == '>' || c == ')') ++depth;
      else if (c == '<') --depth;
      else if (c == '(' && depth-- == 0) break;
      else if (c == ',' && depth == 0) break;
    }
    if (p > line) move_to(after_spaces(p));
  } else if (d.check == "performance-no-automatic-move" && text.compare(at, 6, "return") == 0) {
    size_t p = at + 6;
    while (p < text.size() && text[p] == ' ') ++p;
    move_to(p);
  } else if (d.check == "misc-unconventional-assign-operator" || d.check == "readability-const-return-type") {
    /* where the declaration starts */
    size_t p = text.find_last_of(";{}:\n", at);
    while (p != std::string::npos && p > 0 && text[p] == ':' && (text[p - 1] == ':' || text[p + 1] == ':')) {
      p = text.find_last_of(";{}:\n", p - 2);
    }
    const size_t start = after_spaces(p == std::string::npos ? 0 : p + 1);
    move_to(start);
    /* IgnoreMacros: a `const` that only a macro writes is left alone. */
    if (d.check == "readability-const-return-type" &&
        option_bool("readability-const-return-type", "IgnoreMacros", true)) {
      const size_t end = std::min(text.find_first_of(";{", start), text.size());
      static const std::regex written("\\bconst\\b");
      if (!std::regex_search(text.substr(start, end - start), written)) return false;
    }
  } else if (d.check == "misc-throw-by-value-catch-by-reference" && text.compare(at, 5, "catch") == 0) {
    const size_t open = text.find('(', at);
    if (open != std::string::npos) {
      size_t p = open + 1;
      while (p < text.size() && text[p] == ' ') ++p;
      move_to(p);
    }
  }
  return true;
}

static RegisterExtension reg({{}, {}, {}, audit2_tokens, audit2_post});

}  // namespace
}  // namespace edgtidy
