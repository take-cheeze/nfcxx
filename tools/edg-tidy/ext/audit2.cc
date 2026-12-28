/* audit2: token checks rewritten after the per-check audit against clang-tidy; see ext.h. */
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

/* ---- readability-named-parameter ---- */
void named_parameter(const TokenPass &pass) {
  if (!pass.filter.is_enabled("readability-named-parameter")) return;
  const Toks &t = pass.toks;
  const size_t n = t.size();
  static const std::unordered_set<std::string> builtin = {
      "void", "bool", "char", "short", "int", "long", "float", "double", "unsigned", "signed", "wchar_t",
      "char8_t", "char16_t", "char32_t", "auto", "const", "volatile"};
  std::unordered_set<std::string> classes;
  for (size_t i = 0; i + 1 < n; ++i) {
    if ((t[i].is_id("class") || t[i].is_id("struct")) && is_word(t[i + 1])) classes.insert(t[i + 1].text);
  }
  for (size_t i = 1; i < n; ++i) {
    if (t[i].kind != EDG_TOK_LPAREN) continue;
    const Tok &name = t[i - 1];
    bool declarator = false;
    if (is_word(name) && !is_keyword_before_paren(name.text) && !builtin.count(name.text) && i >= 2) {
      const Tok &before = t[i - 2];
      declarator = (is_word(before) && !is_keyword_before_paren(before.text)) || before.kind == EDG_TOK_STAR ||
                   before.kind == EDG_TOK_AMP || before.kind == EDG_TOK_AMP_AMP || before.kind == EDG_TOK_GT ||
                   before.kind == EDG_TOK_COLON_COLON || before.kind == EDG_TOK_TILDE || classes.count(name.text);
    }
    bool postfix = false;
    for (size_t b = 1; b <= 3 && b <= i; ++b) {
      if (t[i - b].is_id("operator")) declarator = true, postfix = t[i - 1].text == "++" || t[i - 1].text == "--";
    }
    if (!declarator || postfix) continue;
    const size_t close = find_matching(t, i);
    if (close == std::string::npos || close + 1 >= n || close == i + 1) continue;
    /* a definition: a body, maybe behind qualifiers and member initializers */
    size_t k = close + 1;
    while (k < n && (t[k].is_id("const") || t[k].is_id("noexcept") || t[k].is_id("override") || t[k].is_id("final") ||
                     t[k].kind == EDG_TOK_AMP || t[k].kind == EDG_TOK_AMP_AMP)) {
      ++k;
    }
    if (k >= n || (t[k].kind != EDG_TOK_LBRACE && t[k].kind != EDG_TOK_COLON)) continue;
    size_t first = i + 1;
    int depth = 0;
    for (size_t p = i + 1; p <= close; ++p) {
      const int kind = t[p].kind;
      if (kind == EDG_TOK_LPAREN || kind == EDG_TOK_LT || kind == EDG_TOK_LBRACKET || kind == EDG_TOK_LBRACE) ++depth;
      else if (kind == EDG_TOK_RPAREN && p != close) --depth;
      else if (kind == EDG_TOK_GT || kind == EDG_TOK_RBRACKET || kind == EDG_TOK_RBRACE) --depth;
      else if (kind == EDG_TOK_GT_GT) depth -= 2;
      if (p != close && (kind != EDG_TOK_COMMA || depth != 0)) continue;
      size_t end = first; /* one past the declarator: before `= default value` */
      while (end < p && t[end].kind != EDG_TOK_ASSIGN) ++end;
      const size_t from = first;
      first = p + 1;
      if (end == from) continue;
      const Tok &last = t[end - 1];
      bool unnamed = last.kind == EDG_TOK_STAR || last.kind == EDG_TOK_AMP || last.kind == EDG_TOK_AMP_AMP ||
                     last.kind == EDG_TOK_GT || last.kind == EDG_TOK_GT_GT ||
                     (is_word(last) && builtin.count(last.text));
      if (is_word(last) && !unnamed) {
        /* a lone type name, or `ns::Type` */
        size_t q = end - 1;
        while (q > from && t[q - 1].kind == EDG_TOK_COLON_COLON) q -= q >= from + 2 ? 2 : 1;
        unnamed = q == from || (q == from + 1 && t[from].is_id("const"));
      }
      if (!unnamed || last.is_id("void")) continue;
      const size_t after = last.offset + last.len;
      if (pass.buf.text.substr(after, t[p].offset - after).find("/*") != std::string::npos) continue;
      pass.report(last.line, last.col + last.len, "readability-named-parameter",
                  "all parameters should be named in a function");
      break;
    }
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
      if (!name) continue;
      size_t s = start(i);
      if (name == std::string("sqrt3") && s >= 2 && t[s - 1].text == "/" && value_is(s - 2, 1)) {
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
  for (size_t i = 0; i + 2 < t.size(); ++i) {
    const bool file = t[i].is_id("fprintf");
    if ((!file && !t[i].is_id("printf")) || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    size_t s = i;
    if (s >= 1 && t[s - 1].kind == EDG_TOK_COLON_COLON) s -= s >= 2 && t[s - 2].is_id("std") ? 2 : 1;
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
                std::string("use '") + (line ? "std::println" : "std::print") + "' instead of '" + t[i].text + "'");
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
        i + 3 >= n || t[i + 1].kind != EDG_TOK_LT || t[i + 2].kind == EDG_TOK_GT) {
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
    const bool temporary = t[k].kind == EDG_TOK_LPAREN || t[k].kind == EDG_TOK_LBRACE;
    const bool base = i >= 3 && (t[i - 3].kind == EDG_TOK_COLON || t[i - 3].is_id("public"));
    /* a variable that the default constructor builds is reported at its name */
    if (angle == 0 && k + 1 < n && is_word(t[k]) && t[k + 1].kind == EDG_TOK_SEMI &&
        (i < 3 || (!t[i - 3].is_id("typedef") && !t[i - 3].is_id("using")))) {
      pass.report(t[k], "modernize-use-transparent-functors", "prefer transparent functors '" + t[i].text + "<>'");
      continue;
    }
    if (angle == 0 && (!temporary || base)) continue;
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

void audit2_tokens(const TokenPass &pass) {
  void_arg(pass);
  concat_namespaces(pass);
  named_parameter(pass);
  std_numbers(pass);
  std_print(pass);
  starts_ends_with(pass);
  transparent_functors(pass);
  operators_representation(pass);
  function_ptr_dereference(pass);
}

static RegisterExtension reg({{}, {}, {}, audit2_tokens, nullptr});

}  // namespace
}  // namespace edgtidy
