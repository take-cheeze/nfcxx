/* Cases the older token checks miss: see ext.h. */
#include "ext.h"
#include "tier1_checks.h"

#include <cctype>

namespace edgtidy {

std::unordered_map<std::string, MacroShape> macro_shapes(const std::string &text) {
  std::unordered_map<std::string, MacroShape> out;
  std::unordered_map<std::string, std::vector<std::string>> mentions;
  auto word_char = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
  for (size_t line = 0; line < text.size();) {
    size_t end = text.find('\n', line);
    std::string l = text.substr(line, end == std::string::npos ? end : end - line);
    while (end != std::string::npos && !l.empty() && (l.back() == '\\' || (l.back() == '\r'))) {
      l.pop_back();
      line = end + 1;
      end = text.find('\n', line);
      l += ' ' + text.substr(line, end == std::string::npos ? end : end - line);
    }
    line = end == std::string::npos ? text.size() : end + 1;
    size_t i = l.find_first_not_of(" \t");
    if (i == std::string::npos || l[i] != '#') continue;
    i = l.find_first_not_of(" \t", i + 1);
    if (i == std::string::npos || l.compare(i, 6, "define") != 0) continue;
    i = l.find_first_not_of(" \t", i + 6);
    if (i == std::string::npos) continue;
    /* The tokens of the rest, comments and literals dropped. */
    std::vector<std::string> t;
    bool function_like = false;
    while (i < l.size()) {
      const char c = l[i];
      if (std::isspace((unsigned char)c)) {
        ++i;
      } else if (l.compare(i, 2, "//") == 0) {
        break;
      } else if (l.compare(i, 2, "/*") == 0) {
        const size_t c_end = l.find("*/", i + 2);
        i = c_end == std::string::npos ? l.size() : c_end + 2;
      } else if (c == '"' || c == '\'') {
        for (++i; i < l.size() && l[i] != c; ++i) {
          if (l[i] == '\\') ++i;
        }
        ++i;
        t.push_back("\"");
      } else if (word_char(c)) {
        const size_t s = i;
        while (i < l.size() && word_char(l[i])) ++i;
        t.push_back(l.substr(s, i - s));
        if (t.size() == 1) function_like = i < l.size() && l[i] == '(';
      } else {
        t.push_back(std::string(1, c));
        ++i;
      }
    }
    if (t.empty()) continue;
    const std::string name = t[0];
    size_t body = 1;
    std::vector<std::string> params;
    if (function_like) {
      for (body = 2; body < t.size() && t[body] != ")"; ++body) {
        if (t[body] != ",") params.push_back(t[body]);
      }
      ++body;
    }
    MacroShape m;
    for (size_t j = body; j < t.size(); ++j) {
      m.do_loop |= t[j] == "do";
      m.loop |= t[j] == "do" || t[j] == "for" || t[j] == "while";
      mentions[name].push_back(t[j]);
      if (t[j] == "!" && j + 3 < t.size() && t[j + 1] == "(") {
        const bool wrapped = t[j + 2] == "(" && j + 5 < t.size() && t[j + 4] == ")" && t[j + 5] == ")";
        const std::string &x = t[wrapped ? j + 3 : j + 2];
        if (!wrapped && t[j + 3] != ")") continue;
        for (size_t p = 0; p < params.size(); ++p) {
          if (params[p] == x) m.negated = (int)p;
        }
      }
    }
    out[name] = m;
  }
  /* A macro that uses a looping one loops too. */
  for (bool changed = true; changed;) {
    changed = false;
    for (const auto &[name, words] : mentions) {
      for (const std::string &w : words) {
        const auto used = out.find(w);
        if (used == out.end()) continue;
        const MacroShape u = used->second; /* a copy: `out[name]` follows */
        MacroShape &m = out[name];
        if ((u.do_loop && !m.do_loop) || (u.loop && !m.loop)) {
          m.do_loop |= u.do_loop;
          m.loop |= u.loop;
          changed = true;
        }
      }
    }
  }
  return out;
}

namespace {

bool one_of(const std::string &s, std::initializer_list<const char *> list) {
  for (const char *w : list) {
    if (s == w) return true;
  }
  return false;
}

bool is_word(const Tok &t) { return t.kind == EDG_TOK_IDENTIFIER; }

/* The opening bracket of the one closing at `close`, or npos. */
size_t opener(const std::vector<Tok> &toks, size_t close, int open_kind) {
  const int close_kind = toks[close].kind;
  int depth = 0;
  for (size_t i = close + 1; i-- > 0;) {
    if (toks[i].kind == close_kind) ++depth;
    if (toks[i].kind == open_kind && --depth == 0) return i;
    if (open_kind == EDG_TOK_LT && toks[i].kind == EDG_TOK_SEMI) break;
  }
  return std::string::npos;
}

/* modernize-avoid-c-arrays: one report a declaration, where its type starts. */
void c_arrays(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("modernize-avoid-c-arrays")) return;
  const std::vector<Tok> &toks = pass.toks;
  const size_t n = toks.size();
  const size_t npos = std::string::npos;
  std::unordered_set<size_t> seen;
  /* Where the walk back from a comma ended, so that a long list is walked once. */
  std::unordered_map<size_t, std::pair<size_t, size_t>> walked; /* comma -> {start, paren} */
  std::vector<size_t> commas;
  /* Declarations with C linkage keep their arrays. */
  std::vector<bool> extern_c(n, false);
  for (size_t i = 0; i + 2 < n; ++i) {
    if (!toks[i].is_id("extern") || toks[i + 1].kind != EDG_TOK_STRING || toks[i + 1].text != "\"C\"") continue;
    size_t end = i + 2;
    while (end < n && toks[end].kind != EDG_TOK_LBRACE && toks[end].kind != EDG_TOK_SEMI) ++end;
    if (end < n && toks[end].kind == EDG_TOK_LBRACE) end = find_matching(toks, end);
    if (end == npos || end >= n) end = n - 1;
    for (size_t k = i; k <= end; ++k) extern_c[k] = true;
    i = end;
  }
  auto report = [&](size_t at, bool vector_too) {
    if (extern_c[at] || !seen.insert(at).second) return;
    pass.report(toks[at], "modernize-avoid-c-arrays",
                vector_too ? "do not declare C-style arrays, use 'std::array' or 'std::vector' instead"
                           : "do not declare C-style arrays, use 'std::array' instead");
  };
  const bool strings = option_bool("modernize-avoid-c-arrays", "AllowStringArrays", false);
  /* Where the type that ends before `end` starts. */
  auto type_start = [&](size_t end) {
    size_t k = end;
    while (k > 0) {
      const int before = toks[k - 1].kind;
      if (before == EDG_TOK_GT) {
        const size_t o = opener(toks, k - 1, EDG_TOK_LT);
        if (o == npos) break;
        k = o;
      } else if (is_word(toks[k - 1]) || before == EDG_TOK_COLON_COLON || before == EDG_TOK_STAR ||
                 before == EDG_TOK_AMP) {
        --k;
      } else {
        break;
      }
    }
    while (k < end && one_of(toks[k].text, {"static", "const", "constexpr", "extern", "inline", "mutable",
                                            "volatile", "typedef"})) {
      ++k;
    }
    return k;
  };
  for (size_t i = 2; i + 1 < n; ++i) {
    if (toks[i].kind != EDG_TOK_LBRACKET) continue;
    /* `T (&name)[n]` and `T (*name)[n]`. */
    if (toks[i - 1].kind == EDG_TOK_RPAREN && i >= 5 && is_word(toks[i - 2]) && toks[i - 4].kind == EDG_TOK_LPAREN &&
        (toks[i - 3].kind == EDG_TOK_AMP || toks[i - 3].kind == EDG_TOK_STAR) &&
        (is_word(toks[i - 5]) || toks[i - 5].kind == EDG_TOK_GT)) {
      const size_t start = type_start(i - 4);
      if (start < i - 4 && !one_of(toks[start].text, {"return", "new", "delete", "sizeof", "throw"})) {
        report(start, false);
      }
      continue;
    }
    if (!is_word(toks[i - 1])) continue;
    /* `std::unique_ptr<unsigned char[]>`: the array type is a template argument. */
    if (toks[i + 1].kind == EDG_TOK_RBRACKET && i + 2 < n && !toks[i + 2].text.empty() && toks[i + 2].text[0] == '>') {
      const size_t start = type_start(i);
      if (start < i && start > 0 && (toks[start - 1].kind == EDG_TOK_LT || toks[start - 1].kind == EDG_TOK_COMMA)) {
        report(start, false);
        continue;
      }
    }
    /* `char s[] = "...";`: the literal sizes it. */
    if (strings && i + 3 < n && toks[i + 1].kind == EDG_TOK_RBRACKET && toks[i + 2].kind == EDG_TOK_ASSIGN &&
        toks[i + 3].kind == EDG_TOK_STRING) {
      continue;
    }
    if (toks[i - 2].is_id("operator") || toks[i - 2].is_id("new") || toks[i - 1].is_id("operator") || toks[i - 1].is_id("delete") ||
        toks[i - 1].is_id("return") || toks[i + 1].kind == EDG_TOK_LBRACKET) {
      continue;
    }
    /* `using A = T[N];` */
    if (toks[i - 2].kind == EDG_TOK_ASSIGN && i >= 4 && toks[i - 4].is_id("using")) {
      report(i - 1, false);
      continue;
    }
    const Tok &before = toks[i - 2];
    if (!(is_word(before) || before.kind == EDG_TOK_STAR || before.kind == EDG_TOK_AMP ||
          before.kind == EDG_TOK_GT || before.kind == EDG_TOK_RBRACE || before.kind == EDG_TOK_COMMA)) {
      continue;
    }
    /* Back to where the declaration, or the parameter, starts. */
    size_t start = 0, comma = npos, paren = npos;
    bool expression = false, passed_comma = false;
    commas.clear();
    for (size_t j = i - 1; j-- > 0;) {
      const int k = toks[j].kind;
      if (k == EDG_TOK_SEMI || k == EDG_TOK_LBRACE || k == EDG_TOK_COLON) {
        start = j + 1;
        break;
      }
      if (k == EDG_TOK_LPAREN) {
        paren = j;
        start = (comma == npos ? j : comma) + 1;
        break;
      }
      if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_GT || k == EDG_TOK_RBRACE) {
        const size_t o = opener(toks, j, k == EDG_TOK_RPAREN ? EDG_TOK_LPAREN
                                         : k == EDG_TOK_RBRACKET ? EDG_TOK_LBRACKET
                                         : k == EDG_TOK_GT ? EDG_TOK_LT : EDG_TOK_LBRACE);
        const bool body = k == EDG_TOK_RBRACE && o != npos && o > 0 &&
                          !(passed_comma || toks[o - 1].is_id("struct") || toks[o - 1].is_id("union") ||
                            (o > 1 && (toks[o - 2].is_id("struct") || toks[o - 2].is_id("union"))));
        if (o == npos || body || (k == EDG_TOK_RPAREN && !passed_comma)) {
          start = j + 1;
          break;
        }
        j = o;
        continue;
      }
      if (k == EDG_TOK_COMMA) {
        passed_comma = true;
        if (comma == npos) comma = j;
        const auto known = walked.find(j);
        if (known != walked.end()) {
          paren = known->second.second;
          start = paren == npos ? known->second.first : comma + 1;
          break;
        }
        commas.push_back(j);
      }
      if (k == EDG_TOK_ASSIGN && !passed_comma) expression = true;
    }
    for (size_t c : commas) walked[c] = {start, paren};
    if (expression) continue;
    /* `return {a, b[i]};` declares nothing. */
    if (passed_comma && start >= 2 && toks[start - 1].kind == EDG_TOK_LBRACE &&
        (toks[start - 2].is_id("return") || toks[start - 2].kind == EDG_TOK_ASSIGN ||
         toks[start - 2].kind == EDG_TOK_LPAREN || toks[start - 2].kind == EDG_TOK_COMMA)) {
      continue;
    }
    while (start < i && (one_of(toks[start].text, {"static", "const", "constexpr", "constinit", "extern",
                                                   "inline", "mutable", "volatile", "thread_local",
                                                   "register", "typedef", "public", "private",
                                                   "protected"}) ||
                         toks[start].kind == EDG_TOK_COLON)) {
      ++start;
    }
    if (start + 1 >= i || !is_word(toks[start]) ||
        one_of(toks[start].text, {"return", "delete", "new", "throw", "sizeof", "case", "goto", "auto",
                                  "co_return", "co_yield", "else", "do", "using"})) {
      continue;
    }
    /* Only type words may stand before the first declarator: `a.b[i] += x[j]` is no declaration. */
    bool type_like = true;
    for (size_t j = start; j < i && type_like; ++j) {
      const int k = toks[j].kind;
      if (toks[j].is_id("sizeof")) type_like = false;
      if (k == EDG_TOK_LT || k == EDG_TOK_LBRACE) {
        j = find_matching(toks, j);
        /* A `<` that nothing closes is a comparison. */
        if (j == npos && k == EDG_TOK_LT) type_like = false;
        if (j == npos) break;
        continue;
      }
      if ((k == EDG_TOK_COMMA || k == EDG_TOK_LBRACKET) && j < start + 2) type_like = false; /* `{a[i], b[i]}` */
      if (k == EDG_TOK_ASSIGN || k == EDG_TOK_LBRACKET || k == EDG_TOK_COMMA) break;
      type_like = is_word(toks[j]) || k == EDG_TOK_COLON_COLON || k == EDG_TOK_STAR || k == EDG_TOK_AMP;
    }
    if (!type_like) continue;
    if (paren != npos) {
      if (paren > 0 && toks[paren - 1].is_id("main")) continue;
      /* `f(x * y[1])` is a product. */
      const bool builtin = one_of(toks[start].text, {"char", "int", "unsigned", "signed", "long", "short",
                                                     "float", "double", "bool", "void", "wchar_t"});
      if (!builtin && !is_word(toks[i - 2])) continue;
    }
    report(start, paren != npos && toks[i + 1].kind == EDG_TOK_RBRACKET);
  }
}

/* readability-simplify-boolean-expr: `!(a == b || !c)`. clang-tidy wants a comparison or a negation
   among the operands, so that applying DeMorgan's theorem does not only add negations. */
struct Operand {
  enum Kind { kOther, kNot, kCompare, kLogical } kind = kOther;
  bool parenthesized = false;
  size_t split = 0; /* the `&&` or `||` */
  size_t from = 0, to = 0;
};

/* What [from, to) is at its top, parentheses aside. */
Operand operand_shape(const std::vector<Tok> &toks, size_t from, size_t to) {
  Operand o;
  while (from + 1 < to && toks[from].kind == EDG_TOK_LPAREN && find_matching(toks, from) == to - 1) {
    o.parenthesized = true;
    ++from, --to;
  }
  o.from = from, o.to = to;
  if (from >= to) return o;
  int depth = 0;
  size_t either = 0, both = 0;
  bool compares = false, less = false, greater = false, other = false, joined = false;
  for (size_t i = from; i < to; ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) ++depth;
    if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_RBRACE) --depth;
    if (depth != 0) continue;
    if (k == EDG_TOK_QUESTION || k == EDG_TOK_ASSIGN || k == EDG_TOK_COMMA) return o;
    if (k == EDG_TOK_PIPE_PIPE) either = i;
    if (k == EDG_TOK_AMP_AMP) both = i;
    other |= toks[i].text == "|" || toks[i].text == "^";
    joined |= toks[i].text == "+" || toks[i].text == "*" || toks[i].text == "/" || toks[i].text == "%";
    /* A comparison with a string literal or with an iterator is an overloaded operator, which does not count. */
    const bool string = i > from && i + 1 < to &&
                        (toks[i - 1].kind == EDG_TOK_STRING || toks[i + 1].kind == EDG_TOK_STRING);
    const auto iterator = [&](size_t end) {
      return end > from + 3 && toks[end - 1].kind == EDG_TOK_RPAREN && toks[end - 2].kind == EDG_TOK_LPAREN &&
             (toks[end - 3].text == "end" || toks[end - 3].text == "begin") &&
             (toks[end - 4].text == "." || toks[end - 4].text == "->");
    };
    if (k == EDG_TOK_EQ_EQ || k == EDG_TOK_EXCLAIM_EQ) compares |= !string && !iterator(i) && !iterator(to);
    if (k == EDG_TOK_LE || k == EDG_TOK_GE) compares |= !string;
    less |= k == EDG_TOK_LT;
    greater |= k == EDG_TOK_GT;
  }
  if (either != 0 || both != 0) {
    o.kind = Operand::kLogical;
    o.split = either != 0 ? either : both;
    return o;
  }
  if (other) return o;
  compares |= less != greater; /* both: template arguments */
  if (compares) o.kind = Operand::kCompare;
  else if (toks[from].kind == EDG_TOK_EXCLAIM && !joined) o.kind = Operand::kNot;
  return o;
}

/* A `!` as it stands: clang-tidy does not look for one through parentheses. */
bool bare_not(const Operand &o) { return o.kind == Operand::kNot && !o.parenthesized; }

/* clang-tidy's nestedDemorgan: a comparison, or `&&`/`||` over a negation or, `levels` deeper, over one of these. */
bool nested_negatable(const std::vector<Tok> &toks, const Operand &o, int levels) {
  if (o.kind == Operand::kCompare) return true;
  if (o.kind != Operand::kLogical) return false;
  const Operand l = operand_shape(toks, o.from, o.split), r = operand_shape(toks, o.split + 1, o.to);
  return bare_not(l) || bare_not(r) ||
         (levels > 0 && (nested_negatable(toks, l, levels - 1) || nested_negatable(toks, r, levels - 1)));
}

bool negatable(const std::vector<Tok> &toks, size_t from, size_t to) {
  const Operand o = operand_shape(toks, from, to);
  if (o.kind != Operand::kLogical) return false;
  /* SimplifyDeMorganRelaxed: any negated `&&` or `||`. */
  if (option_bool("readability-simplify-boolean-expr", "SimplifyDeMorganRelaxed", false)) return true;
  const Operand l = operand_shape(toks, o.from, o.split), r = operand_shape(toks, o.split + 1, o.to);
  return bare_not(l) || bare_not(r) || nested_negatable(toks, l, 1) || nested_negatable(toks, r, 1);
}

/* Loops and `!(x)` that come out of the file's own macros, reported where the
   macro is used. */
void macro_uses(const TokenPass &pass) {
  const bool do_do = pass.filter.is_enabled("cppcoreguidelines-avoid-do-while");
  const bool do_not = pass.filter.is_enabled("readability-simplify-boolean-expr");
  if (!do_do && !do_not) return;
  const std::vector<Tok> &toks = pass.toks;
  const auto macros = macro_shapes(pass.buf.text);
  if (macros.empty()) return;
  for (size_t i = 0; i < toks.size(); ++i) {
    const auto m = macros.find(toks[i].text);
    if (m == macros.end()) continue;
    if (do_do && m->second.do_loop && !option_bool("cppcoreguidelines-avoid-do-while", "IgnoreMacros", false)) pass.report(toks[i], "cppcoreguidelines-avoid-do-while", "avoid do-while loops");
    if (!do_not || !option_bool("readability-simplify-boolean-expr", "SimplifyDeMorgan", true) || m->second.negated < 0 || i + 1 >= toks.size() || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t close = find_matching(toks, i + 1);
    if (close == std::string::npos) continue;
    int param = 0, depth = 0;
    size_t from = i + 2;
    for (size_t j = i + 2; j <= close; ++j) {
      const int k = toks[j].kind;
      if (j == close || (depth == 0 && k == EDG_TOK_COMMA)) {
        if (param++ == m->second.negated) {
          if (negatable(toks, from, j)) {
            pass.report(toks[i], "readability-simplify-boolean-expr",
                        "boolean expression can be simplified by DeMorgan's theorem");
          }
          break;
        }
        from = j + 1;
      }
      if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) ++depth;
      if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_RBRACE) --depth;
    }
  }
}

void de_morgan(const TokenPass &pass) {
  if (!pass.filter.is_enabled("readability-simplify-boolean-expr") ||
      !option_bool("readability-simplify-boolean-expr", "SimplifyDeMorgan", true)) {
    return;
  }
  const std::vector<Tok> &toks = pass.toks;
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].kind != EDG_TOK_EXCLAIM || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t end = find_matching(toks, i + 1);
    if (end != std::string::npos && negatable(toks, i + 2, end)) {
      pass.report(toks[i], "readability-simplify-boolean-expr",
                  "boolean expression can be simplified by DeMorgan's theorem");
    }
  }
}

/* readability-isolate-declaration for class types and qualified declarations. */
void isolate_declaration(const TokenPass &pass) {
  if (!pass.filter.is_enabled("readability-isolate-declaration")) return;
  const std::vector<Tok> &toks = pass.toks;
  const size_t n = toks.size();
  const size_t npos = std::string::npos;
  std::unordered_set<size_t> done;
  for (const Diagnostic &d : pass.out) {
    if (d.check == "readability-isolate-declaration") done.insert((size_t)d.line << 16 | d.col);
  }
  /* `[*&const]* name` then what may follow a declarator; the index after the name, or npos. */
  auto declarator = [&](size_t i) {
    while (i < n && (toks[i].kind == EDG_TOK_STAR || toks[i].kind == EDG_TOK_AMP || toks[i].is_id("const"))) ++i;
    if (i + 1 >= n || !is_word(toks[i])) return npos;
    const int k = toks[i + 1].kind;
    return k == EDG_TOK_ASSIGN || k == EDG_TOK_LBRACE || k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET ||
                   k == EDG_TOK_COMMA || k == EDG_TOK_SEMI
               ? i + 1
               : npos;
  };
  std::vector<bool> code; /* per open brace: is it a function's body or a block in one */
  for (size_t i = 0; i < n; ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_LBRACE) {
      const bool record = (i > 0 && one_of(toks[i - 1].text, {"struct", "class", "union"})) ||
                          (i > 1 && one_of(toks[i - 2].text, {"struct", "class", "union"}));
      code.push_back((!record && !code.empty() && code.back()) ||
                     (i > 0 && (toks[i - 1].kind == EDG_TOK_RPAREN ||
                                one_of(toks[i - 1].text, {"const", "noexcept", "override"}))));
    } else if (k == EDG_TOK_RBRACE && !code.empty()) {
      code.pop_back();
    }
    if (!(k == EDG_TOK_LBRACE || k == EDG_TOK_RBRACE || k == EDG_TOK_SEMI) || code.empty() || !code.back()) {
      continue;
    }
    const size_t start = i + 1;
    size_t j = start;
    while (j < n && one_of(toks[j].text, {"static", "const", "constexpr", "volatile", "thread_local"})) ++j;
    if (j >= n || !is_word(toks[j]) ||
        one_of(toks[j].text, {"return", "delete", "throw", "goto", "case", "using", "typedef", "co_return",
                              "co_yield", "else", "do"})) {
      continue;
    }
    /* The type: a qualified name or several keywords, with template arguments. */
    ++j;
    while (j < n) {
      if (toks[j].kind == EDG_TOK_COLON_COLON && j + 1 < n) {
        j += 2;
      } else if (toks[j].kind == EDG_TOK_LT) {
        int depth = 0;
        for (; j < n && toks[j].kind != EDG_TOK_SEMI; ++j) {
          if (toks[j].kind == EDG_TOK_LT) ++depth;
          if (toks[j].kind == EDG_TOK_GT) --depth;
          if (toks[j].kind == EDG_TOK_GT_GT) depth -= 2;
          if (depth <= 0) break;
        }
        ++j;
      } else if (one_of(toks[j - 1].text, {"unsigned", "signed", "long", "short"}) && declarator(j) == npos) {
        ++j;
      } else {
        break;
      }
    }
    size_t after = declarator(j);
    if (after == npos) continue;
    bool several = false;
    for (int depth = 0; after < n; ++after) {
      const int a = toks[after].kind;
      if (a == EDG_TOK_LPAREN || a == EDG_TOK_LBRACKET || a == EDG_TOK_LBRACE) ++depth;
      if (a == EDG_TOK_RPAREN || a == EDG_TOK_RBRACKET || a == EDG_TOK_RBRACE) --depth;
      if (depth < 0 || (depth == 0 && a == EDG_TOK_SEMI)) break;
      if (depth == 0 && a == EDG_TOK_COMMA) {
        if (declarator(after + 1) == npos) {
          several = false;
          break;
        }
        several = true;
      }
    }
    if (several && !done.count((size_t)toks[start].line << 16 | toks[start].col)) {
      pass.report(toks[start], "readability-isolate-declaration",
                  "multiple declarations in a single statement reduces readability");
    }
  }
}

/* bugprone-branch-clone over an `if` / `else if` chain. */
void branch_chain(const TokenPass &pass) {
  if (!pass.filter.is_enabled("bugprone-branch-clone")) return;
  const std::vector<Tok> &toks = pass.toks;
  const size_t n = toks.size();
  for (size_t i = 0; i < n; ++i) {
    if (!toks[i].is_id("if") || (i > 0 && toks[i - 1].is_id("else"))) continue;
    std::vector<size_t> starts;
    std::vector<std::string> bodies;
    bool chained = false;
    for (size_t at = i; at < n;) {
      size_t p = at + 1;
      if (p < n && toks[p].is_id("constexpr")) ++p;
      if (p >= n || toks[p].kind != EDG_TOK_LPAREN) break;
      size_t body = find_matching(toks, p);
      if (body == std::string::npos) break;
      auto add = [&](size_t from) {
        const size_t end = find_statement_end(toks, from);
        if (end == std::string::npos) return end;
        std::string text;
        const bool braced = toks[from].kind == EDG_TOK_LBRACE;
        for (size_t k = from + braced; k + braced <= end; ++k) text += toks[k].text + ' ';
        starts.push_back(from);
        bodies.push_back(text);
        return end;
      };
      const size_t end = add(body + 1);
      if (end == std::string::npos || end + 2 >= n || !toks[end + 1].is_id("else")) break;
      if (toks[end + 2].is_id("if")) {
        chained = true;
        at = end + 2;
      } else {
        add(end + 2);
        break;
      }
    }
    if (!chained) continue;
    std::vector<bool> used(bodies.size());
    for (size_t a = 0; a < bodies.size(); ++a) {
      if (used[a]) continue;
      bool cloned = false;
      for (size_t b = a + 1; b < bodies.size(); ++b) {
        if (bodies[b] == bodies[a]) used[b] = cloned = true;
      }
      if (cloned) {
        pass.report(toks[starts[a]], "bugprone-branch-clone", "repeated branch body in conditional chain");
      }
    }
  }
}

/* The end of the operand starting at `from`: the `:`, `;`, `,` or closing bracket that is not its own. */
static size_t operand_end(const std::vector<Tok> &toks, size_t from) {
  int depth = 0, open_questions = 0;
  for (size_t i = from; i < toks.size(); ++i) {
    const int k = toks[i].kind;
    if (k == EDG_TOK_LPAREN || k == EDG_TOK_LBRACKET || k == EDG_TOK_LBRACE) ++depth;
    else if (k == EDG_TOK_RPAREN || k == EDG_TOK_RBRACKET || k == EDG_TOK_RBRACE) {
      if (depth-- == 0) return i;
    } else if (depth != 0) {
      continue;
    } else if (k == EDG_TOK_SEMI || k == EDG_TOK_COMMA) {
      return i;
    } else if (k == EDG_TOK_QUESTION) {
      ++open_questions;
    } else if (k == EDG_TOK_COLON && open_questions-- == 0) {
      return i;
    }
  }
  return std::string::npos;
}

static std::string spelled(const std::vector<Tok> &toks, size_t from, size_t to) {
  std::string text;
  for (size_t k = from; k < to; ++k) text += toks[k].text + ' ';
  return text;
}

/* bugprone-branch-clone: `c ? x : x`, and neighbouring cases of a switch with the same statements. */
void branch_operands(const TokenPass &pass) {
  if (!pass.filter.is_enabled("bugprone-branch-clone")) return;
  const std::vector<Tok> &toks = pass.toks;
  const size_t n = toks.size();
  for (size_t i = 0; i < n; ++i) {
    if (toks[i].kind == EDG_TOK_QUESTION) {
      const size_t colon = operand_end(toks, i + 1);
      if (colon >= n || toks[colon].kind != EDG_TOK_COLON) continue;
      const size_t end = operand_end(toks, colon + 1);
      if (end < n && spelled(toks, i + 1, colon) == spelled(toks, colon + 1, end)) {
        pass.report(toks[i], "bugprone-branch-clone",
                    "conditional operator with identical true and false expressions");
      }
      continue;
    }
    if (!toks[i].is_id("switch") || i + 1 >= n || toks[i + 1].kind != EDG_TOK_LPAREN) continue;
    const size_t cond = find_matching(toks, i + 1);
    if (cond == std::string::npos || cond + 1 >= n || toks[cond + 1].kind != EDG_TOK_LBRACE) continue;
    const size_t close = find_matching(toks, cond + 1);
    if (close == std::string::npos) continue;
    struct Case { size_t label; std::string body; };
    std::vector<Case> cases;
    size_t label = std::string::npos; /* the first of the labels that have no statement yet */
    int depth = 0;
    for (size_t k = cond + 2; k < close; ++k) {
      const int kind = toks[k].kind;
      if (depth == 0 && (toks[k].is_id("case") || toks[k].is_id("default"))) {
        const size_t colon = operand_end(toks, k + 1);
        if (colon >= close) break;
        if (label == std::string::npos) label = k;
        k = colon;
        if (k + 1 < close && !toks[k + 1].is_id("case") && !toks[k + 1].is_id("default")) {
          cases.push_back({label, ""});
          label = std::string::npos;
        }
        continue;
      }
      if (kind == EDG_TOK_LBRACE) ++depth;
      else if (kind == EDG_TOK_RBRACE) --depth;
      if (!cases.empty()) cases.back().body += toks[k].text + ' ';
    }
    for (size_t a = 0; a < cases.size();) {
      size_t b = a + 1;
      /* An attributed statement is equal to none. */
      while (b < cases.size() && cases[b].body == cases[a].body && cases[a].body.find("fallthrough") == std::string::npos) ++b;
      if (b - a > 1) {
        pass.report(toks[cases[a].label], "bugprone-branch-clone",
                    "switch has " + std::to_string(b - a) + " consecutive identical branches");
      }
      a = b;
    }
  }
}

void misses(const TokenPass &pass) {
  c_arrays(pass);
  de_morgan(pass);
  macro_uses(pass);
  isolate_declaration(pass);
  branch_chain(pass);
  branch_operands(pass);
}

RegisterExtension reg({{}, {}, {}, misses});

}  // namespace
}  // namespace edgtidy
