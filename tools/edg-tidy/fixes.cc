#include "fixes.h"
#include "tier1_checks.h"
#include "include_block.h"
#include "config.h"

#include <algorithm>
#include <numeric>
#include <cctype>
#include <cstring>
#include <functional>
#include <regex>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace edgtidy {
namespace {

const size_t npos = std::string::npos;

struct Source {
  const SourceBuffer &buf;
  const std::vector<Tok> &t;
  size_t n;

  const std::string &text(size_t i) const {
    static const std::string none;
    return i < n ? t[i].text : none;
  }
  bool is(size_t i, const char *s) const { return text(i) == s; }
  bool word(size_t i) const { return i < n && t[i].kind == EDG_TOK_IDENTIFIER; }
  size_t begin(size_t i) const { return t[i].offset; }
  size_t end(size_t i) const { return t[i].offset + t[i].len; }
  std::string slice(size_t i, size_t j) const { return buf.text.substr(begin(i), end(j) - begin(i)); }

  /* The token at byte `offset`, or npos: none is there in a directive. */
  size_t at(size_t offset) const {
    auto it = std::lower_bound(t.begin(), t.end(), offset, [](const Tok &a, size_t o) { return a.offset < o; });
    return it != t.end() && it->offset == offset ? static_cast<size_t>(it - t.begin()) : npos;
  }

  /* The bracket closing the one at `i`. */
  size_t close(size_t i) const { return i < n ? find_matching(t, i) : npos; }

  /* The `>` of template arguments opening at `i`, or npos where `<` compares. */
  size_t angle(size_t i) const {
    int depth = 0, parens = 0;
    for (size_t j = i; j < n; ++j) {
      const std::string &s = t[j].text;
      if (s == "(" || s == "[") ++parens;
      else if (s == ")" || s == "]") {
        if (--parens < 0) return npos;
      } else if (s == ";" || s == "{" || s == "}" || (parens == 0 && (s == "&&" || s == "||"))) {
        return npos;
      } else if (parens == 0 && s == "<") {
        ++depth;
      } else if (parens == 0 && (s == ">" || s == ">>")) {
        depth -= s == ">" ? 1 : 2;
        if (depth <= 0) return depth == 0 ? j : npos;
      }
    }
    return npos;
  }

  static int precedence(const std::string &s) {
    static const std::pair<const char *, int> table[] = {
        {"*", 10}, {"/", 10}, {"%", 10}, {"+", 9},  {"-", 9},  {"<<", 8}, {">>", 8}, {"<=>", 7},
        {"<", 6},  {">", 6},  {"<=", 6}, {">=", 6}, {"==", 5}, {"!=", 5}, {"&", 4},  {"^", 3},
        {"|", 2},  {"&&", 1}, {"||", 0}};
    for (const auto &e : table) {
      if (s == e.first) return e.second;
    }
    return -1;
  }

  /* `(T)` starting a cast: a type and nothing else, with an operand after it. */
  bool cast_at(size_t i) const {
    if (!is(i, "(")) return false;
    const size_t c = close(i);
    if (c == npos || c == i + 1 || c + 1 >= n) return false;
    for (size_t j = i + 1; j < c; ++j) {
      if (!(word(j) || is(j, "::") || is(j, "*") || is(j, "&") || is(j, "<") || is(j, ">") || is(j, ","))) return false;
    }
    const size_t a = c + 1;
    return word(a) || t[a].kind == EDG_TOK_NUMBER || t[a].kind == EDG_TOK_STRING || t[a].kind == EDG_TOK_CHAR ||
           is(a, "(") || is(a, "!") || is(a, "~");
  }

  /* Offsets of the casts reported, so an inner one is known to be a cast. */
  std::vector<size_t> casts;
  std::vector<size_t> converted; /* where a `bool` is found converted to a number */
  IncludeBlock block;
  mutable std::set<std::string> includes; /* added by a fix already */
  mutable std::set<size_t> lists = {};    /* constructor bodies given an initializer list */
  mutable bool google = false;            /* IncludeStyle of the finding being fixed */
  bool known_cast(size_t i) const { return std::binary_search(casts.begin(), casts.end(), begin(i)) && close(i) != npos; }

  /* The last token of the unary expression starting at `i`. */
  size_t unary_end(size_t i) const {
    while (i < n && (is(i, "!") || is(i, "~") || is(i, "-") || is(i, "+") || is(i, "*") || is(i, "&") ||
                     is(i, "++") || is(i, "--") || (is(i, "(") && (known_cast(i) || cast_at(i))))) {
      i = is(i, "(") ? close(i) + 1 : i + 1;
    }
    if (i >= n) return npos;
    size_t e = i;
    if (is(i, "(") || is(i, "[") || is(i, "{")) {
      e = close(i);
    } else if (is(i, "sizeof") || is(i, "alignof") || is(i, "new") || is(i, "delete")) {
      if (is(i, "new") || is(i, "delete")) return npos;
      e = unary_end(i + 1);
    } else if (is(i, "::")) {
      e = i + 1;
    }
    while (e != npos && e + 1 < n) {
      const size_t j = e + 1;
      if (is(j, "(") || is(j, "[") || (is(j, "{") && word(e))) {
        e = close(j);
      } else if ((is(j, ".") || is(j, "->") || is(j, "::")) && j + 1 < n) {
        e = is(j + 1, "template") || is(j + 1, "~") ? j + 2 : j + 1;
      } else if (is(j, "++") || is(j, "--")) {
        e = j;
      } else if (is(j, "<") && word(e)) {
        const size_t c = angle(j);
        const bool cast = text(e).size() > 5 && text(e).compare(text(e).size() - 5, 5, "_cast") == 0;
        if (c == npos || !(cast || is(c + 1, "(") || is(c + 1, "::") || is(c + 1, "{"))) break;
        e = c;
      } else {
        break;
      }
    }
    return e;
  }

  /* The last token of the expression from `i` over operators binding at least `least`. */
  size_t binary_end(size_t i, int least) const {
    size_t e = unary_end(i);
    while (e != npos && e + 2 < n && precedence(text(e + 1)) >= least && precedence(text(e + 1)) >= 0) {
      e = unary_end(e + 2);
    }
    return e;
  }

  /* The first token of the declaration whose name is at `i`. */
  size_t declaration_start(size_t i) const {
    size_t j = i;
    int angles = 0, parens = 0;
    while (j > 0) {
      const std::string &s = t[j - 1].text;
      if (s == ")" || s == "]") ++parens;
      else if (s == "(" || s == "[") --parens;
      if (parens == 0) {
        if (s == ";" || s == "{" || s == "}") break;
        if (s == ":" && j > 1 && (is(j - 2, "public") || is(j - 2, "private") || is(j - 2, "protected"))) break;
        if (s == ">" || s == ">>") {
          /* The end of `template <...>`, not of a type's arguments. */
          int depth = 0;
          size_t k = j - 1;
          for (;; --k) {
            if (t[k].text == ">") ++depth;
            else if (t[k].text == ">>") depth += 2;
            else if (t[k].text == "<") --depth;
            if (depth <= 0 || k == 0) break;
          }
          if (k > 0 && is(k - 1, "template")) break;
          j = k;
          continue;
        }
        if (j > 1 && t[j - 1].kind == EDG_TOK_STRING && is(j - 2, "extern")) break;
      }
      --j;
    }
    (void)angles;
    while (is(j, "[") && is(j + 1, "[")) {
      const size_t c = close(j);
      if (c == npos) break;
      j = c + 1;
    }
    return j;
  }

  /* The `(` of the parameter list after the name at `i`. */
  size_t parameters(size_t i) const {
    if (is(i, "~")) ++i;
    if (is(i, "operator")) {
      i += is(i + 1, "(") ? 3 : 1;
    }
    for (size_t j = i; j < n && j < i + 8; ++j) {
      if (is(j, "(")) return j;
      if (is(j, ";") || is(j, "{")) break;
    }
    return npos;
  }

  /* The first token after `)` at `c` and the qualifiers of the function type. */
  size_t after_qualifiers(size_t c) const {
    size_t j = c + 1;
    for (;;) {
      if (is(j, "const") || is(j, "volatile") || is(j, "&") || is(j, "&&")) {
        ++j;
      } else if (is(j, "noexcept") || is(j, "throw")) {
        ++j;
        if (is(j, "(")) {
          const size_t e = close(j);
          if (e == npos) return n;
          j = e + 1;
        }
      } else {
        return j;
      }
    }
  }
};

/* The quoted words of a message, `'a'` and `'b'`. */
std::vector<std::string> quoted(const std::string &msg) {
  std::vector<std::string> out;
  for (size_t p = msg.find('\''); p != npos; p = msg.find('\'', p)) {
    const size_t e = msg.find('\'', p + 1);
    if (e == npos) break;
    out.push_back(msg.substr(p + 1, e - p - 1));
    p = e + 1;
  }
  return out;
}

bool starts(const std::string &s, const char *p) { return s.compare(0, std::strlen(p), p) == 0; }
bool ends(const std::string &s, const char *p) {
  const size_t l = std::strlen(p);
  return s.size() >= l && s.compare(s.size() - l, l, p) == 0;
}

using Fixes = std::vector<FixIt>;

void explicit_constructor(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("should not be declared explicit") != npos) {
    for (size_t j = i; j-- > 0 && j + 4 > i;) {
      if (s.is(j, "explicit")) out.push_back({s.begin(j), s.begin(j + 1) - s.begin(j), ""});
    }
  } else if (!s.is(i, "explicit")) {
    out.push_back({s.begin(i), 0, "explicit "});
  }
}

void nodiscard(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  out.push_back({s.begin(i), 0, "[[nodiscard]] "});
}

void internal_linkage(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!starts(d.message, "function ") && !starts(d.message, "variable ")) return;
  if (option_string("misc-use-internal-linkage", "FixMode", "UseStatic") == "None") return;
  /* `int (*f)();` starts before the parenthesis. */
  const size_t from = s.declaration_start(i > 2 && s.is(i - 1, "*") && s.is(i - 2, "(") ? i - 2 : i);
  /* clang cannot insert in front of a macro such as `FORCE_INLINE bool`; one
     is taken to be in capitals with another word before the name. */
  const std::string &first = s.text(from);
  if (from + 1 < i && s.word(from + 1) && first.find('_') != npos &&
      std::none_of(first.begin(), first.end(), [](unsigned char c) { return std::islower(c); })) {
    return;
  }
  for (size_t j = from; j < i; ++j) {
    if (s.is(j, "<") && s.angle(j) != npos && s.angle(j) < i) j = s.angle(j);
    else if (s.is(j, "extern") || s.is(j, ",")) return;
  }
  out.push_back({s.begin(from), 0, "static "});
}

/* The elements between the brackets at `open` and `close`, as [first, last]. */
std::vector<std::pair<size_t, size_t>> elements(const Source &s, size_t open, size_t close) {
  std::vector<std::pair<size_t, size_t>> found;
  size_t from = open + 1;
  for (size_t j = from; j <= close; ++j) {
    if (j < close) {
      size_t e = j;
      if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) e = s.close(j);
      else if (s.is(j, "<") && s.angle(j) != npos) e = s.angle(j);
      if (e == npos) return {};
      if (e != j) {
        j = e;
        continue;
      }
      if (!s.is(j, ",")) continue;
    }
    if (j > from) found.emplace_back(from, j - 1);
    from = j + 1;
  }
  return found;
}

/* What the braces around a token open. */
struct Enclosing {
  bool function = false; /* inside a body */
  bool type = false;     /* inside a class */
  bool anonymous = false;
};

Enclosing enclosing(const Source &s, size_t i) {
  Enclosing found;
  int braces = 0;
  for (size_t j = i; j-- > 0;) {
    if (s.is(j, "}")) ++braces;
    else if (s.is(j, "{") && braces-- == 0) {
      braces = 0;
      if (j > 0 && s.is(j - 1, "namespace")) {
        found.anonymous = true;
        continue;
      }
      /* What heads the block says what it is. */
      size_t h = j;
      while (h > 0 && !(s.is(h - 1, ";") || s.is(h - 1, "{") || s.is(h - 1, "}"))) --h;
      bool space = false, type = false, call = false;
      for (size_t k = h; k < j; ++k) {
        if (s.is(k, "namespace") || (s.is(k, "extern") && k + 2 == j)) space = true;
        if (s.is(k, "(") || s.is(k, "=")) call = true;
        if (s.is(k, "class") || s.is(k, "struct") || s.is(k, "union")) type = true;
      }
      if (space) continue;
      if (type && !call) found.type = true;
      else found.function = true;
    }
  }
  return found;
}

/* Takes element `n` of a list, with the comma that joins it to the others. */
void drop_element(const Source &s, const std::vector<std::pair<size_t, size_t>> &list, size_t n, Fixes &out) {
  size_t from = s.begin(list[n].first), to = s.end(list[n].second);
  if (n > 0) from = s.end(list[n - 1].second);
  else if (list.size() > 1) to = s.begin(list[1].first);
  out.push_back({from, to - from, ""});
}

/* A function that only this file calls loses the parameter, and every call its
   argument; elsewhere the name becomes a comment. */
void unused_parameter(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !s.is(i, q[0].c_str())) return;
  int depth = 0;
  size_t open = npos;
  for (size_t j = i; j-- > 0 && open == npos;) {
    if (s.is(j, ")")) ++depth;
    else if (s.is(j, "(") && depth-- == 0) open = j;
  }
  if (open == npos || open == 0) return;
  /* A name the body still spells, unevaluated, has to stay. */
  const size_t c = s.close(open);
  const size_t body = c == npos ? npos : s.after_qualifiers(c);
  const size_t end = s.is(body, "{") ? s.close(body) : npos;
  for (size_t j = body; end != npos && j < end; ++j) {
    if (s.is(j, q[0].c_str()) && !s.is(j - 1, ".") && !s.is(j - 1, "->") && !s.is(j - 1, "::")) return;
  }
  const FixIt comment = {s.begin(i), s.t[i].len, " /*" + q[0] + "*/"};
  const size_t name = open - 1;
  if (s.is(name, "]")) { /* a lambda */
    out.push_back(comment);
    return;
  }
  bool internal = false;
  for (size_t j = s.declaration_start(name); j < name; ++j) internal |= s.is(j, "static");
  const Enclosing around = enclosing(s, open);
  if (around.type) {
    if (!around.anonymous) out.push_back(comment);
    return;
  }
  if (!internal && !around.anonymous) {
    out.push_back(comment);
    return;
  }
  if (!s.word(name) || s.is(name - 1, "::") || s.is(name, "operator")) return;
  const auto parameters = elements(s, open, c);
  size_t index = 0;
  while (index < parameters.size() && !(parameters[index].first <= i && i <= parameters[index].second)) ++index;
  if (index == parameters.size()) return;
  /* A macro may call it, which the tokens do not show. */
  const std::string &function = s.text(name);
  for (size_t at = s.buf.text.find("#define"); at != npos; at = s.buf.text.find("#define", at + 1)) {
    size_t e = at;
    while ((e = s.buf.text.find('\n', e)) != npos && s.buf.text[e - 1] == '\\') ++e;
    const size_t use = s.buf.text.find(function, at);
    if (use != npos && (e == npos || use < e)) return;
  }
  Fixes edits;
  size_t bodies = 0;
  for (size_t j = 0; j < s.n; ++j) {
    if (!s.is(j, function.c_str()) || s.is(j - 1, ".") || s.is(j - 1, "->") || (s.is(j - 1, "::") && s.is(j - 2, "std"))) {
      continue;
    }
    if (!s.is(j + 1, "(")) {
      out.push_back(comment); /* its address is used */
      return;
    }
    if (s.is(j - 1, "::")) return;
    const size_t close = s.close(j + 1);
    if (close == npos) return;
    const auto list = elements(s, j + 1, close);
    const bool declaration = !enclosing(s, j).function && j > 0 &&
                             (s.word(j - 1) || s.is(j - 1, "*") || s.is(j - 1, "&") || s.is(j - 1, ">") || s.is(j - 1, "&&") ||
                              s.text(j - 1) == "void" || s.text(j - 1) == "bool" || s.text(j - 1) == "int" || s.text(j - 1) == "auto");
    if (declaration) {
      if (list.size() != parameters.size()) return; /* an overload */
      bodies += s.is(s.after_qualifiers(close), "{") ? 1 : 0;
    }
    if (index < list.size()) drop_element(s, list, index, edits);
  }
  if (bodies != 1) return;
  out.insert(out.end(), edits.begin(), edits.end());
}

void return_void(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "return") || i == 0) return;
  size_t e = i + 1;
  while (e < s.n && !s.is(e, ";")) {
    e = s.is(e, "(") || s.is(e, "{") || s.is(e, "[") ? s.close(e) : e + 1;
    if (e == npos) return;
  }
  if (e >= s.n || e == i + 1) return;
  const size_t gap = s.begin(i + 1) - s.begin(i);
  /* A label's statement is the label's child, not the block's. */
  const bool in_block = s.is(i - 1, "{") || s.is(i - 1, ";") || s.is(i - 1, "}");
  if (!in_block) {
    out.push_back({s.begin(i), 6, " {"});
    out.push_back({s.end(e), 0, " return;\n}"});
    return;
  }
  out.push_back({s.begin(i), gap, ""});
  /* The last statement of the function needs no `return;`. */
  size_t open = npos;
  int depth = 0;
  for (size_t j = i; j-- > 0 && open == npos;) {
    if (s.is(j, "}")) ++depth;
    else if (s.is(j, "{") && depth-- == 0) open = j;
  }
  const bool function = open != npos && open > 0 &&
                        (s.is(open - 1, ")") || s.is(open - 1, "const") || s.is(open - 1, "noexcept") ||
                         s.is(open - 1, "override") || s.is(open - 1, "void"));
  size_t head = npos;
  if (function && s.is(open - 1, ")")) {
    int parens = 0;
    for (size_t j = open; j-- > 0;) {
      if (s.is(j, ")")) ++parens;
      else if (s.is(j, "(") && --parens == 0) {
        head = j;
        break;
      }
    }
  }
  const bool statement = head != npos && head > 0 &&
                         (s.is(head - 1, "if") || s.is(head - 1, "for") || s.is(head - 1, "while") ||
                          s.is(head - 1, "switch") || s.is(head - 1, "constexpr"));
  if (!(function && !statement && s.is(e + 1, "}"))) out.push_back({s.end(e), 0, " return;"});
}

void inconsistent_braces(const Source &s, size_t, const Diagnostic &d, Fixes &out) {
  /* The position is just past the `)` or `else` that the body follows. */
  const size_t at = s.buf.offset_of(d.line, d.col);
  auto it = std::lower_bound(s.t.begin(), s.t.end(), at, [](const Tok &a, size_t o) { return a.offset < o; });
  const size_t body = static_cast<size_t>(it - s.t.begin());
  const size_t e = find_statement_end(s.t, body);
  if (e == npos) return;
  out.push_back({at, 0, " {"});
  if (s.is(e + 1, "else")) {
    out.push_back({s.begin(e + 1), 0, "} "});
  } else {
    out.push_back({closing_brace_position(s.buf.text, s.end(e), s.is(e, ";") || s.is(e, "}")), 0, "\n}"});
  }
}

void trailing_comma(const Source &s, size_t, const Diagnostic &d, Fixes &out) {
  const size_t at = s.buf.offset_of(d.line, d.col);
  /* After an X macro's use the list may well end in a comma already. */
  auto it = std::lower_bound(s.t.begin(), s.t.end(), at, [](const Tok &a, size_t o) { return a.offset < o; });
  size_t j = static_cast<size_t>(it - s.t.begin());
  if (j > 0 && s.is(j - 1, ")")) {
    int depth = 0;
    while (j-- > 0) {
      if (s.is(j, ")")) ++depth;
      else if (s.is(j, "(") && --depth == 0) break;
    }
    if (j > 1 && j != npos && (s.is(j - 2, "{") || s.is(j - 2, ","))) {
      const std::string &name = s.text(j - 1);
      const bool upper = std::none_of(name.begin(), name.end(), [](unsigned char c) { return std::islower(c) != 0; });
      if (upper || s.buf.text.find("#define " + name + "(") != npos) return;
    }
  }
  if (d.message.find("should have") != npos) out.push_back({at, 0, ","});
}

void default_argument(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!starts(d.message, "declaring ")) return;
  size_t eq = npos;
  for (size_t j = i; j < s.n && eq == npos; ++j) {
    if (s.is(j, "=")) eq = j;
    else if (s.is(j, "<") && s.angle(j) != npos) j = s.angle(j);
    else if (s.is(j, ",") || s.is(j, ")") || s.is(j, ";")) return;
  }
  if (eq == npos || eq == 0) return;
  for (size_t j = eq, depth = 0; j-- > 0 && !s.is(j, ";");) { /* a lambda's init-capture */
    if (s.is(j, "]")) ++depth;
    else if (s.is(j, "[") && depth-- == 0) return;
  }
  size_t e = eq + 1;
  for (; e < s.n && !s.is(e, ",") && !s.is(e, ")") && !s.is(e, ";"); ++e) {
    if (s.is(e, "(") || s.is(e, "{") || s.is(e, "[")) e = s.close(e);
    else if (s.is(e, "<") && s.angle(e) != npos) e = s.angle(e);
    if (e == npos) return;
  }
  if (e >= s.n || e == eq + 1) return;
  out.push_back({s.end(eq - 1), s.end(e - 1) - s.end(eq - 1), ""});
}

/* `x.size() > 0`, `!x.length()`, `0 == x.size()`, `x == ""` -> `[!]x.empty()` */
void size_empty(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("check for emptiness") == npos) return;
  /* Reported at the container: a `!` or `0 !=` before it is part of the edit. */
  if (i >= 2 && (s.is(i - 1, "==") || s.is(i - 1, "!=") || s.is(i - 1, "<") || s.is(i - 1, ">")) &&
      s.t[i - 2].kind == EDG_TOK_NUMBER) {
    i -= 2;
  } else if (i > 0 && s.is(i - 1, "!")) {
    --i;
  }
  const bool negated = s.is(i, "!");
  if (negated) ++i;
  const size_t left = s.unary_end(i);
  if (left == npos) return;
  size_t from = i, to = left, end = left;
  std::string op, other;
  if (!negated && (s.is(left + 1, "==") || s.is(left + 1, "!=") || s.is(left + 1, ">") || s.is(left + 1, "<") ||
                   s.is(left + 1, ">=") || s.is(left + 1, "<="))) {
    const size_t right = s.unary_end(left + 2);
    if (right == npos) return;
    op = s.text(left + 1);
    end = right;
    auto measured = [&](size_t e) { return e >= 3 && s.is(e, ")") && s.is(e - 1, "(") &&
                                           (s.is(e - 2, "size") || s.is(e - 2, "length")); };
    if (measured(right) && !measured(left)) {
      from = left + 2;
      to = right;
      other = s.slice(i, left);
      op = op == "<" ? ">" : op == ">" ? "<" : op == "<=" ? ">=" : op == ">=" ? "<=" : op;
    } else {
      other = s.slice(left + 2, right);
    }
  }
  std::string object, member = ".";
  if (to >= 3 && s.is(to, ")") && s.is(to - 1, "(") && (s.is(to - 2, "size") || s.is(to - 2, "length")) &&
      (s.is(to - 3, ".") || s.is(to - 3, "->")) && to - 3 > from) {
    object = s.slice(from, to - 4);
    member = s.text(to - 3);
  } else if (!op.empty() && (other == "\"\"" || ends(other, "{}") || ends(other, "()"))) {
    object = s.slice(from, to);
  } else {
    return;
  }
  bool full; /* true where the expression says the container has elements */
  if (op.empty()) full = !negated;
  else if (op == "!=") full = true;
  else if (op == "==") full = other == "1";
  else if (op == ">") full = true;
  else if (op == ">=") full = true;
  else full = false;
  if (op == "==" && other == "1") return;
  const size_t start = negated ? i - 1 : i;
  /* The token pass rewrites the call alone, which leaves the comparison. */
  out.clear();
  out.push_back({s.begin(start), s.end(end) - s.begin(start), (full ? "!" : "") + object + member + "empty()"});
}

void equals_default(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const size_t open = s.parameters(i);
  const size_t c = open == npos ? npos : s.close(open);
  if (c == npos) return;
  const size_t body = s.after_qualifiers(c);
  if (s.is(body, "{") && s.is(body + 1, "}")) {
    out.push_back({s.begin(body), s.end(body + 1) - s.begin(body), s.is(body + 2, ";") ? "= default" : "= default;"});
  }
}

void noexcept_move(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const size_t open = s.parameters(i);
  const size_t c = open == npos ? npos : s.close(open);
  if (c == npos) return;
  for (size_t j = c + 1; j < s.n && !s.is(j, "{") && !s.is(j, ";") && !s.is(j, ":"); ++j) {
    if (s.is(j, "noexcept") || s.is(j, "throw")) return;
  }
  const size_t at = s.after_qualifiers(c);
  if (at < s.n) out.push_back({s.begin(at), 0, " noexcept "});
}

void value_param(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  /* "only copied once": reported at the use, not at the declaration. */
  if (d.message.find("consider moving it") != npos) {
    const auto q = quoted(d.message);
    if (q.empty() || !s.is(i, q[0].c_str())) return;
    if (!s.block.has("<utility>") && s.includes.insert("utility").second) {
      const auto at = s.block.inserted("<utility>", s.google);
      out.push_back({at.first, 0, at.second});
    }
    out.push_back({s.begin(i), 0, "std::move("});
    out.push_back({s.end(i), 0, ")"});
    return;
  }
  if (d.hint == "std") return;
  size_t j = i;
  int depth = 0;
  bool is_const = false;
  for (; j > 0; --j) {
    const std::string &w = s.text(j - 1);
    if (w == ">" || w == ")" || w == "]") ++depth;
    else if (w == ">>") depth += 2;
    else if ((w == "<" || w == "[") && depth > 0) --depth;
    else if (w == "(") {
      if (depth == 0) break;
      --depth;
    } else if (depth == 0 && w == ",") {
      break;
    }
    if (depth == 0 && w == "const") is_const = true;
  }
  if (j == 0 || j == i) return;
  if (!is_const) out.push_back({s.begin(j), 0, "const "});
  /* The `&` goes with the type. */
  out.push_back({i > j ? s.end(i - 1) : s.begin(i), 0, "&"});
}

/* A declaration of one name at `i`: nothing is declared after it. */
bool sole_declarator(const Source &s, size_t i) {
  int depth = 0;
  /* A parameter: the commas around it separate other declarations. */
  for (size_t j = i; j-- > 0;) {
    const std::string &w = s.text(j);
    if (w == "{" || w == "}" || w == ";") break;
    if (w == ")" || w == "]") {
      ++depth;
    } else if (w == "(" || w == "[") {
      if (depth == 0) {
        if (w == "(" && !(j > 0 && s.is(j - 1, "for"))) return true;
        break;
      }
      --depth;
    }
  }
  depth = 0;
  for (size_t j = i + 1; j < s.n; ++j) {
    const std::string &w = s.text(j);
    /* `= std::chrono::duration<double, std::milli>(...)` */
    if (w == "<" && s.word(j - 1)) {
      const size_t c = s.angle(j);
      if (c != npos) {
        j = c;
        continue;
      }
    }
    if (w == "(" || w == "[" || w == "{") ++depth;
    else if (w == ")" || w == "]" || w == "}") {
      if (--depth < 0) return true;
    } else if (depth == 0 && w == ",") {
      return false;
    } else if (depth == 0 && w == ";") {
      break;
    }
  }
  for (size_t j = i; j-- > 0;) {
    const std::string &w = s.text(j);
    if (w == ">" || w == ")" || w == "]" || w == "}") ++depth;
    else if (w == ">>") depth += 2; /* `vector<pair<a, b>> v` */
    else if (w == "<" || w == "(" || w == "[" || w == "{") {
      if (--depth < 0) return true;
    } else if (depth == 0 && w == ",") {
      return false;
    } else if (depth == 0 && w == ";") {
      break;
    }
  }
  return true;
}

/* The name a message speaks of, at or after the diagnostic's position. */
size_t named(const Source &s, size_t i, const std::string &name) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    if (s.is(j, name.c_str())) return j;
  }
  return npos;
}

void const_correctness(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() < 2) return;
  const size_t at = named(s, i, q[0]);
  if (at == npos || at == 0 || !sole_declarator(s, at)) return;
  if (!(s.word(at - 1) || s.is(at - 1, "*") || s.is(at - 1, "&") || s.is(at - 1, "&&") || s.is(at - 1, ">") || s.is(at - 1, ">>"))) return;
  /* Reported before the body: a parameter a macro declares. */
  for (size_t k = i; k < at; ++k) {
    if (s.is(k, "{")) return;
  }
  /* `T (&name)(args)`: the edit would go inside the declarator's parentheses. */
  if (s.is(at + 1, ")") && s.is(at + 2, "(")) return;
  size_t j = at;
  const bool pointee = starts(d.message, "pointee ") || (!q[1].empty() && q[1].back() == '&');
  const char *transform = starts(d.message, "pointee ")          ? "TransformPointersAsPointers"
                          : !q[1].empty() && q[1].back() == '&' ? "TransformReferences"
                          : !q[1].empty() && q[1].back() == '*' ? "TransformPointersAsValues"
                                                                : "TransformValues";
  if (!option_bool(d.check, transform, std::strcmp(transform, "TransformPointersAsValues") != 0)) return;
  /* `static_cast<T *>(name)` further on: const would not survive it. */
  bool in_for = false;
  for (size_t k = at, depth = 0; pointee && k-- > 0 && !s.is(k, "{") && !s.is(k, "}");) {
    if (s.is(k, ")")) ++depth;
    else if (s.is(k, "(") && depth-- == 0) {
      in_for = k > 0 && s.is(k - 1, "for");
      break;
    }
  }
  for (size_t k = at + 1, depth = 0; pointee && k + 2 < s.n; ++k) {
    /* Only where the variable lives: another of its name may follow. */
    if (s.is(k, "{")) {
      ++depth;
    } else if (s.is(k, "}")) {
      if (depth == 0 || (--depth == 0 && in_for)) break;
    }
    if (!(s.is(k, ">") && s.is(k - 1, "*") && s.is(k + 1, "(") && s.is(k + 2, q[0].c_str()) && s.is(k + 3, ")"))) continue;
    size_t open = k;
    while (open > at && !s.is(open, "<")) --open;
    if (!s.is(open + 1, "const") && (s.is(open - 1, "static_cast") || s.is(open - 1, "reinterpret_cast"))) return;
  }
  if (pointee) {
    while (j > i && !s.is(j - 1, "*") && !s.is(j - 1, "&") && !s.is(j - 1, "&&")) --j;
    if (j == i) return;
    out.push_back({s.begin(j - 1), 0, " const"});
  } else {
    out.push_back({s.begin(at), 0, "const "});
  }
}

/* The name of the parameter that starts at `i`, npos where it has none. */
size_t parameter_name(const Source &s, size_t i) {
  int depth = 0;
  for (size_t j = i; j < s.n; ++j) {
    if (s.is(j, "<") || s.is(j, "(") || s.is(j, "[")) ++depth;
    else if (s.is(j, ">") || s.is(j, "]") || (s.is(j, ")") && depth > 0)) --depth;
    else if (s.is(j, ">>")) depth -= 2;
    else if (depth == 0 && (s.is(j, ",") || s.is(j, ")") || s.is(j, "="))) {
      return j > i + 1 && s.word(j - 1) && !s.is(j - 2, "::") ? j - 1 : npos;
    }
  }
  return npos;
}

/* `const T &p` -> `T p`, for the parameter at `i` named at `name`. */
void by_value_type(const Source &s, size_t i, size_t name, Fixes &out) {
  if (!s.is(name - 1, "&")) return;
  size_t from = i, to = name - 1;
  if (s.is(from, "const")) ++from;
  else if (s.is(to - 1, "const")) --to;
  else return;
  if (from < to) out.push_back({s.begin(i), s.begin(name) - s.begin(i), s.slice(from, to - 1) + " "});
}

/* A constructor's `const T &p` that only initializes a member: taken by value
   and moved.  An out-of-line definition needs its declaration here too. */
void pass_by_value(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const size_t name = parameter_name(s, i);
  if (name == npos || s.is(name - 1, "&&")) return;
  size_t open = i;
  for (int depth = 0; open > 0; --open) {
    if (s.is(open - 1, ")")) ++depth;
    else if (s.is(open - 1, "(") && depth-- == 0) break;
  }
  if (open < 2) return;
  --open;
  const size_t c = s.close(open);
  if (c == npos) return;
  size_t index = 0;
  {
    int depth = 0;
    for (size_t j = open + 1; j < i; ++j) {
      if (s.is(j, "<") || s.is(j, "(")) ++depth;
      else if (s.is(j, ">") || s.is(j, ")")) --depth;
      else if (s.is(j, ">>")) depth -= 2;
      else if (depth == 0 && s.is(j, ",")) ++index;
    }
  }
  size_t colon = c + 1;
  while (s.is(colon, "noexcept")) ++colon;
  if (!s.is(colon, ":")) return;
  size_t used = npos;
  for (size_t j = colon + 1; j + 1 < s.n && !s.is(j, ";"); ++j) {
    if (s.is(j, "(") || s.is(j, "{")) {
      const size_t e = s.close(j);
      if (e == npos) return;
      /* clang-tidy does not see a braced initializer as a copy. */
      if (s.is(j, "(") && e == j + 2 && s.is(j + 1, s.text(name).c_str())) used = j + 1;
      j = e;
      if (!s.is(j + 1, ",")) break;
    }
  }
  if (used == npos) return;
  Fixes edits;
  if (s.is(open - 2, "::")) {
    /* The declaration in the class: the same parameter of a `Class(` there. */
    const std::string cls = s.text(open - 1);
    size_t found = npos;
    for (size_t k = 0; k + 1 < s.n && found == npos; ++k) {
      if (!(s.is(k, "struct") || s.is(k, "class")) || !s.is(k + 1, cls.c_str())) continue;
      size_t brace = k + 2;
      while (brace < s.n && !s.is(brace, "{") && !s.is(brace, ";")) ++brace;
      const size_t end = s.is(brace, "{") ? s.close(brace) : npos;
      for (size_t m = brace + 1; end != npos && m + 1 < end; ++m) {
        if (!s.is(m, cls.c_str()) || !s.is(m + 1, "(") || s.is(m - 1, "~")) continue;
        size_t p = m + 2, n = 0;
        int depth = 0;
        const size_t stop = s.close(m + 1);
        for (; p < stop && n < index; ++p) {
          if (s.is(p, "<") || s.is(p, "(")) ++depth;
          else if (s.is(p, ">") || s.is(p, ")")) --depth;
          else if (s.is(p, ">>")) depth -= 2;
          else if (depth == 0 && s.is(p, ",")) ++n;
        }
        /* The same type, as the definition writes it. */
        size_t q = 0;
        while (i + q < name && p + q < stop && s.text(p + q) == s.text(i + q)) ++q;
        if (i + q == name) {
          found = p;
          break;
        }
      }
    }
    if (found == npos) return;
    by_value_type(s, found, found + (name - i), edits);
  }
  by_value_type(s, i, name, edits);
  out.insert(out.end(), edits.begin(), edits.end());
  out.push_back({s.begin(used), 0, "std::move("});
  out.push_back({s.end(used), 0, ")"});
  if (!s.block.has("<utility>") && s.includes.insert("utility").second) {
    const auto at = s.block.inserted("<utility>", s.google);
    out.push_back({at.first, 0, at.second});
  }
}

/* `T copy = f();` -> `const T &copy = f();` */
void copy_initialization(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty()) return;
  const size_t at = named(s, i, q[0]);
  if (at == npos || at == 0 || !sole_declarator(s, at)) return;
  if (!(s.word(at - 1) || s.is(at - 1, ">") || s.is(at - 1, ">>"))) return;
  size_t from = s.declaration_start(at);
  /* The declaration of an `if (...; ...)` or `for (...; ...)`. */
  for (size_t k = at, depth = 0; k-- > from;) {
    if (s.is(k, ")")) ++depth;
    else if (s.is(k, "(") && depth-- == 0) {
      from = k + 1;
      break;
    }
  }
  while (from < at && (s.is(from, "static") || s.is(from, "constexpr"))) ++from;
  if (from >= at) return;
  bool constant = starts(d.message, "the const qualified");
  int angles = 0;
  for (size_t k = from; k < at; ++k) {
    angles += s.is(k, "<") ? 1 : s.is(k, ">") ? -1 : s.is(k, ">>") ? -2 : 0;
    constant |= angles == 0 && s.is(k, "const");
  }
  /* A copy nothing reads goes altogether. */
  const size_t semi = find_statement_end(s.t, at);
  if (semi != npos && semi + 1 < s.n && d.message.find("unused") != npos) {
    out.push_back({s.begin(from), s.begin(semi + 1) - s.begin(from), ""});
    return;
  }
  bool used = false;
  int depth = 0;
  for (size_t k = semi; semi != npos && ++k < s.n && !used;) {
    if (s.is(k, "{")) ++depth;
    else if (s.is(k, "}") && depth-- == 0) break;
    else used = s.is(k, q[0].c_str());
  }
  if (!used && semi != npos && semi + 1 < s.n && (s.is(from - 1, "{") || s.is(from - 1, ";") || s.is(from - 1, "}"))) {
    out.push_back({s.begin(from), s.begin(semi + 1) - s.begin(from), ""});
    return;
  }
  if (!constant) out.push_back({s.begin(from), 0, "const "});
  out.push_back({s.end(at - 1), 0, "&"});
}
void include(const Source &s, const char *name, Fixes &out);

/* The semantic pass says what the variable's type takes. */
void init_variables(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !s.is(i, q[0].c_str()) || i == 0 || d.hint.empty()) return;
  if (d.hint == " = NAN") {
    std::string header = option_string(d.check, "MathHeader", "<math.h>");
    if (!header.empty()) {
      if (header[0] != '<') header = "\"" + header + "\"";
      include(s, header.c_str(), out);
    }
  }
  out.push_back({s.end(i), 0, d.hint});
}

void math_parentheses(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() < 2 || Source::precedence(q[0]) < 0) return;
  const size_t e = s.binary_end(i, Source::precedence(q[0]));
  if (e == npos) return;
  out.push_back({s.begin(i), 0, "("});
  out.push_back({s.end(e), 0, ")"});
}

/* The `(` of the functional cast `ns::T<U>(x)` starting at `i`. */
size_t paren_after_type(const Source &s, size_t i) {
  size_t j = i;
  while (j < s.n && j < i + 12 && (s.word(j) || s.is(j, "::"))) {
    ++j;
    if (s.is(j, "<")) {
      const size_t c = s.angle(j);
      if (c == npos) return npos;
      j = c + 1;
    }
  }
  return s.is(j, "(") ? j : npos;
}

/* The token check reads some declarators as casts: none of those is edited. */
bool declarator_here(const Source &s, size_t i) {
  if (i > 0 && (s.is(i - 1, "operator") || (i > 1 && s.is(i - 2, "operator")))) return true;
  const size_t open = s.is(i, "(") ? i : paren_after_type(s, i);
  const size_t c = s.close(open);
  if (c == npos) return true;
  if (s.is(open + 1, "void") && s.is(open + 2, ")")) return !s.is(open, "(") || open != i;
  if (open != i) return s.is(c + 1, "(") || s.is(c + 1, "[") || s.is(open + 1, "*") || s.is(open + 1, "&");
  if (i > 0 && s.word(i - 1) && !(s.is(i - 1, "return") || s.is(i - 1, "throw") || s.is(i - 1, "case") ||
                                   s.is(i - 1, "co_return") || s.is(i - 1, "sizeof"))) {
    return true;
  }
  return s.is(c + 1, "const") || s.is(c + 1, ")") || s.is(c + 1, ",") || s.is(c + 1, ";") || s.is(c + 1, "{");
}

/* Whether the name at `i` is a macro that writes its own parentheses: the
   limits of <cstdint>, or one of this file's. */
bool parenthesized_macro(const Source &s, size_t i) {
  static const std::regex limit("(U?INT(8|16|32|64|MAX|PTR)_(MAX|MIN))|SIZE_MAX");
  if (!s.word(i)) return false;
  if (std::regex_match(s.text(i), limit)) return true;
  return std::regex_search(s.buf.text, std::regex("#\\s*define\\s+" + s.text(i) + "[ \t]+\\(.*\\)[ \t]*\n"));
}

void google_casting(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (declarator_here(s, i)) return;
  const size_t use = d.message.find("; use ");
  const std::string named = use == npos ? "" : d.message.substr(use + 6);
  if (named == "static_cast" || named == "reinterpret_cast" || named == "const_cast") {
    if (s.is(i, "(")) {
      const size_t c = s.close(i);
      if (c == npos) return;
      const size_t e = s.unary_end(c + 1);
      if (e == npos) return;
      const std::string type = s.slice(i + 1, c - 1);
      /* Without the types: nearly always from a pointer, which takes reinterpret_cast. */
      if (named == "static_cast" && !d.typed && ends(type, "intptr_t")) return;
      /* A type-generic builtin's result is not what the front end says. */
      if (starts(s.text(c + 1), "__atomic_") || starts(s.text(c + 1), "__sync_")) return;
      const std::string cast = named + "<" + type + ">";
      if ((s.is(c + 1, "(") && s.close(c + 1) == e) || (e == c + 1 && parenthesized_macro(s, e))) {
        out.push_back({s.begin(i), s.begin(c + 1) - s.begin(i), cast});
      } else {
        out.push_back({s.begin(i), s.begin(c + 1) - s.begin(i), cast + "("});
        out.push_back({s.end(e), 0, ")"});
      }
    } else {
      const size_t open = paren_after_type(s, i);
      if (open != npos) out.push_back({s.begin(i), s.begin(open) - s.begin(i), named + "<" + s.slice(i, open - 1) + ">"});
    }
  } else if (d.message.find("redundant cast to the same type") != npos && s.is(i, "(")) {
    const size_t c = s.close(i);
    if (c != npos && c + 1 < s.n) out.push_back({s.begin(i), s.begin(c + 1) - s.begin(i), ""});
  }
}

/* Whether the token before an expression makes it an operand of an operator:
   assignment is one, an initializer's `=` is not. */
bool operator_before(const Source &s, size_t i) {
  if (i == 0) return false;
  const std::string &w = s.text(i - 1);
  if (Source::precedence(w) >= 0 || w == "!" || w == "~" || w == "?") return true;
  if (w.size() > 1 && w.back() == '=') return true;
  if (w != "=" || i < 3) return false;
  if (s.word(i - 2) && s.is(i - 3, ",")) {
    for (size_t j = i - 3; j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
      if (s.is(j, "bool") || s.is(j, "auto")) return false;
    }
  }
  return !(s.word(i - 2) && (s.word(i - 3) || s.is(i - 3, "*") || s.is(i - 3, "&") || s.is(i - 3, ">")));
}
bool operator_after(const Source &s, size_t j) {
  return j < s.n && (Source::precedence(s.text(j)) >= 0 || s.is(j, "?"));
}
bool assignment_at(const Source &s, size_t j) {
  const std::string &w = s.text(j);
  return w == "=" || (w.size() > 1 && w.back() == '=' && w != "==" && w != "!=" && w != "<=" && w != ">=");
}

bool unsigned_type(const std::string &t) {
  if (starts(t, "unsigned") || t == "char16_t" || t == "char32_t" || t == "char8_t") return true;
  return starts(t, "uint") && ends(t, "_t");
}

/* A type that is not unsigned by name: anything else named is an enum, whose
   underlying type clang gives no sign. */
bool signed_type(const std::string &t) {
  for (const char *w : {"int", "long", "short", "char", "signed char", "wchar_t", "long int", "long long", "short int",
                        "__int128"}) {
    if (t == w) return true;
  }
  return starts(t, "int") && ends(t, "_t");
}

/* The end of the `bool` expression converted at `i`: where the value is used
   as a whole (after `=`, `(`, `return`...), the comparisons, logical operators
   and `?:` that start here belong to it. */
size_t bool_expression_end(const Source &s, size_t i) {
  size_t e = s.unary_end(i);
  if (e == npos) return npos;
  const std::string prior = i > 0 ? s.text(i - 1) : std::string();
  const bool starts_value = prior == "=" || prior == "return" || prior == "(" || prior == "," || prior == "{" ||
                            prior == "?" || prior == ":" || prior == "+=" || prior == "-=";
  const size_t all = s.binary_end(i, 0);
  if (all == npos) return npos;
  bool boolean = s.is(all + 1, "?");
  size_t last_compare = npos; /* the first comparison's right side */
  for (size_t j = i; j < all && j != npos; ++j) {
    if (s.is(j, "(") || s.is(j, "[")) {
      j = s.close(j);
      continue;
    }
    const int p = Source::precedence(s.text(j));
    if (j == i || p < 0 || s.is(j, "<") || s.is(j, ">")) {
      /* `<` and `>` may close template arguments: only between operands. */
      if (!(j > i && (s.is(j, "<") || s.is(j, ">")) && j > e)) continue;
    }
    if (p == 5 || p == 6) {
      boolean = true;
      if (last_compare == npos) last_compare = s.binary_end(j + 1, 7);
    }
    boolean |= s.is(j, "&&") || s.is(j, "||");
  }
  if (!boolean) return e;
  /* `a + b > 2`: the comparison is not `b`'s.  `!x >= 0`: `!x` is what becomes a number. */
  if (Source::precedence(prior) >= 7 || (s.is(i, "!") && Source::precedence(s.text(e + 1)) >= 5 &&
                                         Source::precedence(s.text(e + 1)) <= 6 && e + 2 < s.n &&
                                         s.t[e + 2].kind == EDG_TOK_NUMBER)) {
    return e;
  }
  if (!starts_value) return last_compare != npos && last_compare > e ? last_compare : e;
  size_t end = all;
  while (s.is(end + 1, "?")) {
    size_t j = end + 2;
    int depth = 0;
    for (; j < s.n; ++j) {
      if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
        j = s.close(j);
        if (j == npos) return npos;
      } else if (s.is(j, "?")) {
        ++depth;
      } else if (s.is(j, ":") && depth-- == 0) {
        break;
      }
    }
    end = s.binary_end(j + 1, 0);
    if (end == npos) return npos;
  }
  return end;
}

/* `std::int64_t` where the file writes the typedef only that way. */
std::string std_spelling(const Source &s, const std::string &type) {
  if (!ends(type, "_t") || type.find(':') != npos || type.find(' ') != npos) return type;
  bool written = false;
  for (size_t k = 0; k < s.n; ++k) {
    if (!s.is(k, type.c_str())) continue;
    if (k < 2 || !s.is(k - 1, "::") || !s.is(k - 2, "std")) return type;
    written = true;
  }
  return written ? "std::" + type : type;
}

/* `0u` and `1.0f` as `UseUpperCaseLiteralSuffix` has them written. */
std::string literal_suffix(const Diagnostic &d, std::string literal) {
  if (option_bool(d.check, "UseUpperCaseLiteralSuffix", false) && !literal.empty() &&
      std::isalpha(static_cast<unsigned char>(literal.back()))) {
    literal.back() = static_cast<char>(std::toupper(static_cast<unsigned char>(literal.back())));
  }
  return literal;
}

void implicit_bool(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() < 2) return;
  std::string from = q[0];
  const std::string to = q[q.size() - 1];
  if (to == "bool") {
    /* `'T' (aka 'U')`: the canonical type says what zero is. */
    if (q.size() > 2) from = q[1];
    const bool pointer = ends(from, "*") || from.find("(*)") != npos || from.find("::*") != npos ||
                         from.find("nullptr_t") != npos || from == "?";
    const bool negated = i > 0 && s.is(i - 1, "!");
    size_t e = s.unary_end(i);
    if (e == npos) return;
    bool compound = !s.word(i) && !s.is(i, "(") && s.t[i].kind != EDG_TOK_NUMBER;
    compound |= s.is(e, "++") || s.is(e, "--");
    if (s.is(i, "::")) compound = false;
    compound |= s.is(i, "(") && (s.known_cast(i) || s.cast_at(i));
    /* The operand is the whole of an arithmetic or assignment expression that starts here. */
    const std::string prior = i > 0 ? s.text(i - 1) : std::string();
    const int before = Source::precedence(prior);
    const bool first = before < 0 && prior != "!" && prior != "~";
    const int p = Source::precedence(s.text(e + 1));
    /* `b.t == T ? x : y` converted: a compared value is no condition by itself. */
    const size_t whole = prior == "=" || prior == "return" || prior == "(" || prior == "," || prior == "{"
                             ? bool_expression_end(s, i)
                             : npos;
    size_t question = npos;
    for (size_t j = i; whole != npos && j < whole && j != npos; ++j) {
      if (s.is(j, "(") || s.is(j, "[")) j = s.close(j);
      else if (s.is(j, "?")) question = j;
      if (question != npos) break;
    }
    bool compared = false;
    for (size_t j = i; question != npos && j < question; ++j) {
      if (s.is(j, "[")) { /* what an index compares is not the value */
        j = s.close(j);
        if (j == npos) break;
        continue;
      }
      /* `static_cast<T>`: no comparison. */
      if (s.is(j, "<") && s.angle(j) != npos && s.angle(j) < question) {
        j = s.angle(j);
        continue;
      }
      const int level = Source::precedence(s.text(j));
      compared |= level == 5 || level == 6;
    }
    /* `p && x == y ? a : b`: `p` is the operand of the `&&`, not the value. */
    if (d.hint == "?" && !negated && whole != npos) compared = true; /* the conditional itself */
    if (!negated && compared && !s.is(e + 1, "&&") && !s.is(e + 1, "||")) {
      e = whole;
      compound = true;
    } else if (!negated && prior != "!" && prior != "~" && p > before && (p >= 7 || (p >= 2 && p <= 4))) {
      /* It binds tighter than what comes before it. */
      e = s.binary_end(i, before < 2 ? 2 : before + 1);
      compound = true;
    } else if (!negated && first && assignment_at(s, e + 1)) {
      while (e + 1 < s.n && !s.is(e + 1, ")") && !s.is(e + 1, ";")) {
        e = s.is(e + 1, "(") || s.is(e + 1, "[") ? s.close(e + 1) : e + 1;
        if (e == npos) return;
      }
      compound = true;
    }
    if (e == npos) return;
    const std::string &lead = s.text(i);
    if (e == i && s.t[i].kind == EDG_TOK_NUMBER && (lead == "0" || lead == "1") && !negated) {
      out.push_back({s.begin(i), s.t[i].len, lead == "0" ? "false" : "true"});
      return;
    }
    std::string zero = "0";
    if (pointer) zero = "nullptr";
    else if (from == "float") zero = "0.0f";
    else if (from == "double") zero = "0.0";
    else if (from == "long double") zero = "0.0l";
    else if (unsigned_type(from) || !signed_type(from)) zero = "0u";
    if (!pointer) zero = literal_suffix(d, zero);
    const size_t outer = negated ? i - 1 : i;
    const std::string lead_in = outer > 0 ? s.text(outer - 1) : std::string();
    bool arm = false; /* the last arm of a conditional */
    for (size_t j = outer; lead_in == ":" && !arm && j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
      arm = s.is(j, "?");
    }
    const bool updates = assignment_at(s, outer - 1) && lead_in != "=";
    /* A `static_cast` going around the whole `!x` stands in for parentheses. */
    const bool cast = negated && std::binary_search(s.converted.begin(), s.converted.end(), s.begin(outer));
    const bool wrap = !cast && (arm || (!updates && operator_before(s, outer)) || operator_after(s, e + 1));
    std::string open = wrap ? "(" : "", close = wrap ? ")" : "";
    if (compound) {
      open += "(";
      close = ")" + std::string(negated ? " == " : " != ") + zero + close;
    } else {
      close = std::string(negated ? " == " : " != ") + zero + close;
    }
    if (negated) out.push_back({s.begin(i - 1), 1, open});
    else if (!open.empty()) out.push_back({s.begin(i), 0, open});
    out.push_back({s.end(e), 0, close});
  } else if (from == "bool" || (q.size() > 2 && q[1] == "bool")) {
    /* A parenthesized operand is the whole of what is converted. */
    const size_t e = d.hint == "(" && s.is(i, "(") ? s.close(i) : bool_expression_end(s, i);
    if (e == npos) return;
    /* The type as the code names it, not what it stands for. */
    const size_t arrow = d.message.find(" -> '");
    std::string named = to;
    if (arrow != npos) {
      const size_t at = arrow + 5, end = d.message.find('\'', at);
      if (end != npos) named = d.message.substr(at, end - at);
    }
    /* A container's member typedef means nothing here (clang writes it). */
    if (named == "value_type" || named == "mapped_type" || named == "key_type") named = to;
    named = std_spelling(s, named);
    if (e == i && (s.is(i, "true") || s.is(i, "false"))) {
      std::string v = s.is(i, "true") ? "1" : "0";
      if (to == "float") v += ".0f";
      else if (to == "double") v += ".0";
      else if (to == "long double") v += ".0l";
      else if (unsigned_type(to)) v += "u";
      v = literal_suffix(d, v);
      out.push_back({s.begin(i), s.t[i].len, v});
      return;
    }
    if (s.is(i, "(") && s.close(i) == e) {
      out.push_back({s.begin(i), 0, "static_cast<" + named + ">"});
    } else {
      out.push_back({s.begin(i), 0, "static_cast<" + named + ">("});
      out.push_back({s.end(e), 0, ")"});
    }
  }
}

void use_using(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "typedef")) return;
  size_t e = i + 1, name = npos;
  int depth = 0, angles = 0;
  for (; e < s.n; ++e) {
    const std::string &w = s.text(e);
    if (w == "(" || w == "[" || w == "{") ++depth;
    else if (w == ")" || w == "]" || w == "}") --depth;
    else if (w == "<") ++angles;
    else if (w == ">") --angles;
    else if (w == ">>") angles -= 2;
    else if (depth == 0 && w == ";") break;
    else if (depth == 0 && angles == 0 && w == ",") return;
  }
  if (e >= s.n || e < i + 3) return;
  for (size_t j = i + 1; j + 2 < e && name == npos; ++j) {
    if (s.is(j, "(") && (s.is(j + 1, "*") || s.is(j + 1, "&")) && s.word(j + 2) && s.is(j + 3, ")")) name = j + 2;
  }
  if (name == npos) {
    size_t j = e - 1;
    while (j > i && s.is(j, "]")) {
      size_t k = j;
      while (k > i && !s.is(k, "[")) --k;
      j = k - 1;
    }
    if (s.word(j)) name = j;
  }
  if (name == npos || name <= i + 1) return;
  std::string type = s.buf.text.substr(s.begin(i + 1), s.begin(name) - s.begin(i + 1));
  while (!type.empty() && std::isspace(static_cast<unsigned char>(type.back()))) type.pop_back();
  type += s.buf.text.substr(s.end(name), s.end(e - 1) - s.end(name));
  out.push_back({s.begin(i), s.end(e - 1) - s.begin(i), "using " + s.text(name) + " = " + type});
}

void isolate_declaration(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  size_t first = npos, e = i;
  std::vector<size_t> commas;
  int depth = 0;
  for (; e < s.n; ++e) {
    const std::string &w = s.text(e);
    if (w == "(" || w == "[" || w == "{") ++depth;
    else if (w == ")" || w == "]" || w == "}") --depth;
    else if (depth == 0 && w == ";") break;
    /* `a.n < v.size()` compares. */
    else if (depth == 0 && w == "<" && s.word(e - 1) && !(e >= 2 && (s.is(e - 2, ".") || s.is(e - 2, "->"))) &&
             s.angle(e) != npos) e = s.angle(e);
    else if (depth == 0 && w == ",") commas.push_back(e);
    else if (depth == 0 && first == npos && e > i &&
             (w == "=" || w == "," )) first = e;
    if (depth == 0 && first == npos && (s.is(e + 1, "=") || s.is(e + 1, ",") || s.is(e + 1, "[") ||
                                        s.is(e + 1, "(") || s.is(e + 1, "{") || s.is(e + 1, ";"))) {
      first = e; /* the first declarator's name */
    }
  }
  if (e >= s.n || commas.empty() || first == npos || first <= i || !s.word(first)) return;
  size_t type_end = first;
  for (;;) {
    size_t k = type_end;
    while (k > i && (s.is(k - 1, "const") || s.is(k - 1, "volatile"))) --k;
    if (k > i && (s.is(k - 1, "*") || s.is(k - 1, "&") || s.is(k - 1, "&&"))) type_end = k - 1;
    else break;
  }
  if (type_end <= i) return;
  const std::string type = s.slice(i, type_end - 1);
  const std::string indent = s.buf.line_indent(s.t[i].line);
  std::string text;
  size_t from = type_end;
  commas.push_back(e);
  for (size_t c : commas) {
    if (from >= c) return;
    if (!text.empty()) text += "\n" + indent;
    text += type + " " + s.slice(from, c - 1) + ";";
    from = c + 1;
  }
  (void)d;
  out.push_back({s.begin(i), s.end(e) - s.begin(i), text});
}

void qualified_auto(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() < 2) return;
  /* A structured binding has no one name to stop at. */
  if ((ends(q[1], "&") || ends(q[1], "*")) && starts(q[1], "const ") && s.is(i, "auto")) {
    out.push_back({s.begin(i), 0, "const "});
    return;
  }
  size_t cut = q[1].size();
  while (cut > 0 && (std::isalnum(static_cast<unsigned char>(q[1][cut - 1])) || q[1][cut - 1] == '_')) --cut;
  const size_t at = named(s, i, q[1].substr(cut));
  if (at == npos || at <= i) return;
  /* Where only `const` is new, the `auto &` the code wrote stays. */
  auto squeezed = [](std::string t) {
    t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }), t.end());
    return t;
  };
  const std::string type = q[1].substr(0, cut);
  if (squeezed("const " + s.buf.text.substr(s.begin(i), s.begin(at) - s.begin(i))) == squeezed(type)) {
    out.push_back({s.begin(i), 0, "const "});
    return;
  }
  out.push_back({s.begin(i), s.begin(at) - s.begin(i), type});
}

void use_auto(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, "const")) ++i;
  size_t e = i;
  int angles = 0;
  for (size_t j = i; j < s.n && !s.is(j, ";") && !s.is(j, "="); ++j) {
    const std::string &w = s.text(j);
    if (w == "<") ++angles;
    else if (w == ">") --angles;
    else if (w == ">>") angles -= 2;
    else if (angles == 0 && (w == "*" || w == "&" || w == "const" || w == "(" || w == "{")) break;
    /* The declared name ends the type. */
    if (angles == 0 && (s.is(j + 1, "=") || s.is(j + 1, ";") || s.is(j + 1, "(") || s.is(j + 1, "{"))) break;
    e = j;
  }
  if (e < s.n && angles == 0) out.push_back({s.begin(i), s.end(e) - s.begin(i), "auto"});
  if (e >= s.n || angles != 0 || !option_bool("modernize-use-auto", "RemoveStars", false)) return;
  for (size_t j = e + 1; j < s.n && (s.is(j, "*") || s.is(j, "const")); ++j) {
    if (s.is(j, "*")) out.push_back({s.begin(j), 1, ""});
  }
}

/* The names of a type with the qualifiers the body from `open` writes them
   with: clang prints the type as the code spells it. */
std::string qualified_as_body(const Source &s, size_t open, std::string type) {
  const size_t body = s.close(open);
  if (body == npos) return type;
  auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
  for (size_t at = 0; at < type.size();) {
    if (!part(type[at])) {
      ++at;
      continue;
    }
    size_t end = at;
    while (end < type.size() && part(type[end])) ++end;
    const std::string name = type.substr(at, end - at);
    std::string qualifiers;
    if (at < 2 || type.compare(at - 2, 2, "::") != 0) {
      for (size_t k = open + 2; k < body && qualifiers.empty(); ++k) {
        if (!s.is(k, name.c_str()) || !s.is(k - 1, "::")) continue;
        for (size_t q = k; q >= 2 && s.is(q - 1, "::") && s.word(q - 2); q -= 2) {
          qualifiers = s.text(q - 2) + "::" + qualifiers;
        }
      }
    }
    type.insert(at, qualifiers);
    at = end + qualifiers.size();
  }
  return type;
}

/* The return type the front end does not deduce, in a generic lambda, where
   the text shows it: of the lambda at `i` with its body at `open`, `void`, or
   the written type of the parameter every `return` gives back. */
std::string returned_as_written(const Source &s, size_t i, size_t open) {
  const size_t body = s.close(open);
  if (body == npos) return std::string();
  std::string name;
  bool none = false;
  for (size_t k = open + 1; k < body; ++k) {
    if (s.is(k, "[") && !s.word(k - 1) && !s.is(k - 1, ")") && !s.is(k - 1, "]")) {
      /* A lambda in the body returns for itself. */
      size_t j = k;
      while (j < body && !s.is(j, "{")) ++j;
      if (j < body && s.close(j) != npos) k = s.close(j);
    } else if (s.is(k, "return")) {
      if (s.is(k + 1, ";")) none = true;
      else if (s.word(k + 1) && s.is(k + 2, ";") && (name.empty() || name == s.text(k + 1))) name = s.text(k + 1);
      else return std::string();
    }
  }
  if (name.empty()) return "void";
  const size_t bracket = s.close(i);
  if (none || bracket == npos || !s.is(bracket + 1, "(")) return std::string();
  const size_t c = s.close(bracket + 1);
  for (size_t k = bracket + 3; c != npos && k <= c; ++k) {
    if (!s.is(k, name.c_str()) || !(s.is(k + 1, ",") || k + 1 == c)) continue;
    size_t from = k;
    while (from > bracket + 2 && !s.is(from - 1, ",")) --from;
    if (s.is(from, "const")) ++from; /* deduction drops it */
    if (from >= k || s.is(k - 1, "&") || s.is(k - 1, "*") || s.is(k - 1, "auto")) return std::string();
    return s.slice(from, k - 1);
  }
  return std::string();
}

/* `[c](p) mutable noexcept -> T`: after the last thing before the body. */
void lambda_return(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  size_t last = s.close(i);
  if (last == npos) return;
  size_t j = last + 1;
  if (s.is(j, "<")) {
    int depth = 0;
    for (; j < s.n; ++j) {
      depth += s.is(j, "<") ? 1 : s.is(j, ">") ? -1 : s.is(j, ">>") ? -2 : 0;
      if (depth <= 0) break;
    }
    last = j++;
  }
  if (s.is(j, "(")) {
    last = s.close(j);
    if (last == npos) return;
    j = last + 1;
  }
  while (s.is(j, "mutable") || s.is(j, "constexpr") || s.is(j, "consteval") || s.is(j, "static") ||
         s.is(j, "noexcept")) {
    last = j++;
    if (s.is(last, "noexcept") && s.is(j, "(")) {
      last = s.close(j);
      if (last == npos) return;
      j = last + 1;
    }
  }
  if (!s.is(j, "{")) return; /* a return type, attribute or constraint is written */
  std::string hint = d.hint;
  if (hint.empty()) hint = returned_as_written(s, i, j);
  if (hint.empty()) return;
  const std::string type = qualified_as_body(s, j, hint);
  out.push_back({s.end(last), 0, " -> " + type});
}

void trailing_return(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (s.is(i, "[")) {
    lambda_return(s, i, d, out);
    return;
  }
  const size_t open = s.parameters(i);
  const size_t c = open == npos ? npos : s.close(open);
  if (c == npos) return;
  size_t name = open - 1;
  /* `operator==`, `operator new[]`, `operator bool` */
  for (size_t j = name; j > i && j + 4 > open; --j) {
    if (s.is(j - 1, "operator")) {
      name = j - 1;
      break;
    }
  }
  while (name >= 2 && s.is(name - 1, "::")) name -= 2;
  size_t from = s.declaration_start(name);
  while (from < name && (s.is(from, "static") || s.is(from, "inline") || s.is(from, "virtual") ||
                         s.is(from, "constexpr") || s.is(from, "explicit") || s.is(from, "friend") ||
                         s.is(from, "extern") || (from > 0 && s.t[from].kind == EDG_TOK_STRING))) {
    ++from;
  }
  while (s.is(from, "__attribute__") && s.is(from + 1, "(")) {
    const size_t c = s.close(from + 1);
    if (c == npos) return;
    from = c + 1;
  }
  /* A macro that stands for specifiers stays in front. */
  auto macro_like = [](const std::string &w) {
    return std::all_of(w.begin(), w.end(), [](char c) { return std::isupper(static_cast<unsigned char>(c)) || c == '_'; });
  };
  while (from + 1 < name && s.word(from) && macro_like(s.text(from)) &&
         s.word(from + 1)) {
    ++from;
    while (s.is(from, "static") || s.is(from, "inline") || s.is(from, "constexpr")) ++from;
  }
  for (size_t j = from; j < name; ++j) {
    if (s.is(j, "{")) return;
  }
  if (from >= name || s.is(name - 1, "(") || s.is(from, "auto")) return;
  for (size_t j = from; j < name; ++j) {
    if (s.is(j, ",") && !s.is(from, "std")) {
      int angles = 0;
      for (size_t k = from; k < j; ++k) angles += s.is(k, "<") ? 1 : s.is(k, ">") ? -1 : 0;
      if (angles <= 0) return;
    }
  }
  const std::string type = s.slice(from, name - 1);
  const bool glued = s.is(name - 1, "*") || s.is(name - 1, "&") || s.is(name - 1, "&&");
  const size_t at = s.after_qualifiers(c);
  if (at >= s.n) return;
  if (glued) out.push_back({s.begin(from), s.begin(name) - s.begin(from), "auto "});
  else out.push_back({s.begin(from), s.end(name - 1) - s.begin(from), "auto"});
  out.push_back({s.end(at - 1), 0, " -> " + type});
}

/* The binary operators of the expression in [l, r], outermost level only:
   each token index, and whether an operand could not be told. */
std::vector<size_t> operators_in(const Source &s, size_t l, size_t r) {
  std::vector<size_t> out;
  for (size_t j = l; j <= r;) {
    const size_t e = s.unary_end(j);
    if (e == npos || e > r) return {};
    if (e == r) break;
    if (Source::precedence(s.text(e + 1)) < 0) return {};
    out.push_back(e + 1);
    j = e + 2;
  }
  return out;
}

/* Edits that negate [l, r] by De Morgan's laws.  `parent` is the `&&` or `||`
   the result is an operand of, or "". */
bool negate_range(const Source &s, size_t l, size_t r, const std::string &parent, Fixes &out) {
  if (l > r) return false;
  const std::vector<size_t> ops = operators_in(s, l, r);
  if (ops.empty() && s.unary_end(l) != r) return false; /* `?:`, an assignment */
  for (const char *split : {"||", "&&"}) {
    std::vector<size_t> at;
    for (size_t j : ops) {
      if (s.is(j, split)) at.push_back(j);
    }
    if (at.empty()) continue;
    const std::string result = std::string(split) == "||" ? "&&" : "||";
    const bool wrap = !parent.empty() && parent != result;
    if (wrap) out.push_back({s.begin(l), 0, "("});
    size_t from = l;
    at.push_back(r + 1);
    for (size_t j : at) {
      if (!negate_range(s, from, j - 1, result, out)) return false;
      if (j <= r) out.push_back({s.begin(j), s.t[j].len, result});
      from = j + 1;
    }
    if (wrap) out.push_back({s.end(r), 0, ")"});
    return true;
  }
  static const std::pair<const char *, const char *> opposite[] = {{"==", "!="}, {"!=", "=="}, {"<", ">="},
                                                                  {">=", "<"},  {">", "<="},  {"<=", ">"}};
  size_t compared = npos, comparisons = 0;
  const char *other = nullptr;
  for (size_t j : ops) {
    for (const auto &o : opposite) {
      if (s.is(j, o.first)) compared = j, other = o.second, ++comparisons;
    }
  }
  bool loose = false; /* an operator that binds looser than the comparison */
  for (size_t j : ops) loose |= Source::precedence(s.text(j)) < 5;
  if (comparisons == 1 && !loose) {
    out.push_back({s.begin(compared), s.t[compared].len, other});
  } else if (!ops.empty()) {
    out.push_back({s.begin(l), 0, "!("});
    out.push_back({s.end(r), 0, ")"});
  } else if (s.is(l, "!")) {
    out.push_back({s.begin(l), s.t[l].len, ""});
  } else if (s.is(l, "(") && s.close(l) == r && !s.cast_at(l)) {
    const size_t before = out.size();
    if (!negate_range(s, l + 1, r - 1, "", out)) {
      /* `(c ? x : y)` takes the `!` whole. */
      out.resize(before);
      out.push_back({s.begin(l), 0, "!"});
    }
  } else if (l == r && (s.is(l, "true") || s.is(l, "false"))) {
    out.push_back({s.begin(l), s.t[l].len, s.is(l, "true") ? "false" : "true"});
  } else {
    out.push_back({s.begin(l), 0, "!"});
  }
  return true;
}

/* The condition in [l, r] as a `bool`, negated if `negated`: a comparison or a
   logical expression as it stands, else by how the file declares the name it
   ends in.  Empty where that does not show. */
std::string as_bool(const Source &s, size_t l, size_t r, bool negated) {
  const std::string text = s.slice(l, r);
  const std::vector<size_t> ops = operators_in(s, l, r);
  int loosest = 99;
  size_t at = npos;
  for (size_t j : ops) {
    const int p = Source::precedence(s.text(j));
    if (p < loosest) loosest = p, at = j;
  }
  if (ops.empty() && s.unary_end(l) != r) return std::string();
  if (loosest <= 1) return negated ? "!(" + text + ")" : text;
  if (loosest == 5 || loosest == 6) {
    if (!negated) return text;
    static const std::pair<const char *, const char *> opposite[] = {{"==", "!="}, {"!=", "=="}, {"<", ">="},
                                                                    {">=", "<"},  {">", "<="},  {"<=", ">"}};
    for (const auto &o : opposite) {
      if (s.is(at, o.first)) return s.buf.text.substr(s.begin(l), s.begin(at) - s.begin(l)) + o.second +
                                    s.buf.text.substr(s.end(at), s.end(r) - s.end(at));
    }
    return std::string();
  }
  if (at != npos) return "(" + text + (negated ? ") == 0" : ") != 0");
  const bool inverted = s.is(l, "!");
  const size_t from = inverted ? l + 1 : l;
  /* The name the operand's value is that of: a variable, or what is called. */
  size_t name = r;
  if (s.is(r, ")")) {
    for (name = from; name < r && !s.is(name, "("); ++name) {}
    if (name == from || name >= r || s.close(name) != r) return std::string();
    --name;
  }
  if (!s.word(name)) return std::string();
  const bool call = name != r;
  std::string zero;
  bool boolean = false;
  /* The nearest declaration above, or, for a function, the first one. */
  auto declares = [&](size_t k) {
    if (k == 0 || k + 1 >= s.n || !s.is(k, s.text(name).c_str()) || s.is(k + 1, "(") != call) return false;
    if (s.is(k - 1, "bool")) boolean = true;
    else if (s.is(k - 1, "int") || s.is(k - 1, "long") || s.is(k - 1, "unsigned") || s.is(k - 1, "size_t")) zero = "0";
    else if (s.is(k - 1, "*")) zero = "nullptr";
    return boolean || !zero.empty();
  };
  bool found = false;
  for (size_t k = name; k-- > 0 && !found;) found = declares(k);
  for (size_t k = r + 1; k < s.n && !found && call; ++k) found = declares(k);
  if (boolean && zero.empty()) return negated == inverted ? s.slice(from, r) : "!" + s.slice(from, r);
  if (!boolean && !zero.empty()) return s.slice(from, r) + (negated == inverted ? " != " : " == ") + zero;
  return std::string();
}

/* `if (c) return true; return false;` -> `return c;`, the same for one
   assigned variable, and `c ? true : false` -> `c`.  `i` is the first literal. */
void conditional_literal(const Source &s, size_t i, Fixes &out) {
  const auto replace = [&](size_t from, size_t to, const std::string &with) {
    const std::string old = s.slice(from, to);
    if (old.find("//") != npos || old.find("/*") != npos || old.find('#') != npos) return;
    out.push_back({s.begin(from), s.end(to) - s.begin(from), with});
  };
  const bool negated = s.is(i, "false");
  if (s.is(i - 1, "?")) {
    size_t from = i - 1;
    for (int depth = 0; from > 0; --from) {
      const std::string &w = s.text(from - 1);
      if (w == ")" || w == "]") ++depth;
      else if (w == "(" || w == "[") { if (depth-- == 0) break; }
      else if (depth == 0 && (w == "=" || w == "return" || w == "," || w == "{" || w == ";")) break;
    }
    const std::string c = from < i - 1 ? as_bool(s, from, i - 2, negated) : std::string();
    if (!c.empty()) replace(from, i + 2, c);
    return;
  }
  std::string head;
  size_t j = i - 1; /* before the branch */
  if (s.is(j, "return")) head = "return ";
  else if (s.is(j, "=") && s.word(j - 1)) head = s.text(j - 1) + " = ", --j;
  else return;
  const bool braced = s.is(j - 1, "{");
  const size_t close = j - (braced ? 2 : 1);
  if (!s.is(close, ")")) return;
  size_t open = close;
  for (int depth = 0; open > 0; --open) {
    if (s.is(open, ")")) ++depth;
    else if (s.is(open, "(") && --depth == 0) break;
  }
  if (open == 0 || !s.is(open - 1, "if") || open + 1 >= close) return;
  size_t end = i + 1; /* the `;` */
  if (braced) ++end;
  size_t k = end + 1;
  if (s.is(k, "else")) ++k;
  const bool block = s.is(k, "{");
  if (block) ++k;
  if (head == "return ") {
    if (!s.is(k, "return")) return;
    k += 1;
  } else {
    if (s.text(k) != s.text(j) || !s.is(k + 1, "=")) return;
    k += 2;
  }
  size_t last = k + 1;
  if (block) ++last;
  const std::string c = as_bool(s, open + 1, close - 1, negated);
  if (!c.empty()) replace(open - 1, last, head + c + ";");
}

/* `x && true` -> `x`, `x || true` -> `true`: the literal at `i` ends the
   expression or begins it. */
void literal_operand(const Source &s, size_t i, Fixes &out) {
  const bool truth = s.is(i, "true");
  const std::string &before = s.text(i - 1);
  if (before == "&&" || before == "||") {
    if (Source::precedence(s.text(i + 1)) > Source::precedence(before)) return;
    size_t from = i - 1;
    for (int depth = 0; from > 0; --from) {
      const std::string &w = s.text(from - 1);
      if (w == ")" || w == "]") ++depth;
      else if (w == "(" || w == "[") { if (depth-- == 0) break; }
      else if (depth == 0 && (w == "=" || w == "return" || w == "," || w == "{" || w == ";" || w == "?" || w == ":" ||
                              (before == "&&" && w == "||"))) break;
    }
    if (truth == (before == "&&")) out.push_back({s.end(i - 2), s.end(i) - s.end(i - 2), ""});
    else out.push_back({s.begin(from), s.end(i) - s.begin(from), s.text(i)});
  }
}

/* `!(a != 1 || !b)` -> `a == 1 && b`, and `b == true` -> `b`. */
void redundant_boolean_if(const Source &s, size_t i, Fixes &out);

void simplify_boolean(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("in if statement condition") != npos) return redundant_boolean_if(s, i, out);
  if (d.message.find("in conditional ") != npos || d.message.find("in ternary ") != npos) {
    if (i > 2) conditional_literal(s, i, out);
    return;
  }
  if (d.message.find("supplied to boolean operator") != npos) {
    if (i > 1 && (s.is(i - 1, "&&") || s.is(i - 1, "||"))) return literal_operand(s, i, out);
    /* At the literal of `b == true`, `b != false` (keeps b) and the like. */
    if (i < 2 || !(s.is(i - 1, "==") || s.is(i - 1, "!=")) || s.unary_end(i - 2) != i - 2) return;
    if (i >= 3 && (s.is(i - 3, "!") || s.is(i - 3, ".") || s.is(i - 3, "->") || s.is(i - 3, "::"))) return;
    if (s.is(i, "true") != s.is(i - 1, "==")) out.push_back({s.begin(i - 2), 0, "!"});
    out.push_back({s.end(i - 2), s.end(i) - s.end(i - 2), ""});
    return;
  }
  if (d.message.find("DeMorgan") == npos || !s.is(i, "!") || !s.is(i + 1, "(")) return;
  const size_t c = s.close(i + 1);
  if (c == npos || c < i + 3) return;
  /* The literal's own fix goes first. */
  for (size_t j = i + 2; j < c; ++j) {
    if (!(s.is(j, "true") || s.is(j, "false"))) continue;
    for (size_t k : {j - 1, j + 1}) {
      if (s.is(k, "==") || s.is(k, "!=") || s.is(k, "&&") || s.is(k, "||") || s.is(k, "!")) return;
    }
  }
  /* Within another such negation, only the outer one is rewritten. */
  for (size_t k = i; k-- > 1 && !s.is(k, ";") && !s.is(k, "{") && !s.is(k, "}");) {
    if (!s.is(k, "(") || !s.is(k - 1, "!") || s.close(k) == npos || s.close(k) < c) continue;
    for (size_t j : operators_in(s, k + 1, s.close(k) - 1)) {
      if (s.is(j, "&&") || s.is(j, "||")) return;
    }
  }
  const std::vector<size_t> ops = operators_in(s, i + 2, c - 1);
  std::string result;
  for (size_t j : ops) {
    if (s.is(j, "||")) result = "&&";
    else if (s.is(j, "&&") && result.empty()) result = "||";
  }
  if (result.empty()) return;
  /* The parentheses stay where an operator next to them would split the result. */
  const std::string before = i > 0 ? s.text(i - 1) : std::string();
  const std::string after = c + 1 < s.n ? s.text(c + 1) : std::string();
  bool wrap = before == "!";
  for (const std::string &n : {before, after}) {
    if (Source::precedence(n) >= 0 && n != result) wrap = true;
  }
  Fixes edits;
  if (!negate_range(s, i + 2, c - 1, "", edits)) return;
  if (wrap) {
    out.push_back({s.begin(i), s.t[i].len, ""});
  } else {
    out.push_back({s.begin(i), s.begin(i + 2) - s.begin(i), ""});
    out.push_back({s.end(c - 1), s.end(c) - s.end(c - 1), ""});
  }
  out.insert(out.end(), edits.begin(), edits.end());
}

/* `s = 5` -> `s = '5'`, `s = 65` -> `s = "65"`, `s = x` -> `s = std::to_string(x)`. */
void string_integer(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.hint != "c" && d.hint != "w") return;
  const bool wide = d.hint == "w";
  size_t e = i;
  for (; e < s.n && !s.is(e, ";") && !s.is(e, ",") && !s.is(e, ")") && !s.is(e, "}"); ++e) {
    if (s.is(e, "(") || s.is(e, "[") || s.is(e, "{")) e = s.close(e);
    if (e == npos) return;
  }
  if (e >= s.n || e == i) return;
  const std::string value = s.slice(i, e - 1);
  const bool literal = e == i + 1 && !value.empty() && std::isdigit(static_cast<unsigned char>(value[0]));
  std::string before = wide ? "std::to_wstring(" : "std::to_string(", after = ")";
  if (literal) {
    const bool digit = value.size() == 1;
    before = std::string(wide ? "L" : "") + (digit ? "'" : "\"");
    after = digit ? "'" : "\"";
  }
  out.push_back({s.begin(i), 0, before});
  out.push_back({s.end(e - 1), 0, after});
}

/* The names one declaration statement at `i` declares, and its `;`. */
size_t declared_names(const Source &s, size_t i, std::vector<std::string> &names) {
  bool named = false; /* this declarator has its name */
  int angles = 0;
  for (size_t j = i; j < s.n; ++j) {
    if (angles <= 0 && !named && (s.is(j, "=") || s.is(j, "{") || s.is(j, ";") || s.is(j, ","))) {
      if (j == i || !s.word(j - 1)) return npos;
      names.push_back(s.text(j - 1));
      named = !s.is(j, ",");
    }
    if (s.is(j, ";")) return j;
    if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      j = s.close(j);
      if (j == npos) return npos;
    } else if (!named && s.is(j, "<")) {
      ++angles;
    } else if (!named && s.is(j, ">")) {
      --angles;
    } else if (!named && s.is(j, ">>")) {
      angles -= 2;
    } else if (named && s.is(j, ",")) {
      named = false;
    }
  }
  return npos;
}

/* A lambda in the block around `i` naming one of `names`: C++17 cannot
   capture a structured binding. */
bool captured_later(const Source &s, size_t i, const std::vector<std::string> &names) {
  int depth = 0;
  for (size_t j = i; j < s.n; ++j) {
    if (s.is(j, "{")) ++depth;
    else if (s.is(j, "}") && depth-- == 0) break;
    if (!s.is(j, "[") || s.word(j - 1) || s.is(j - 1, ")") || s.is(j - 1, "]")) continue;
    size_t body = s.close(j);
    while (body != npos && body < s.n && !s.is(body, "{") && !s.is(body, ";")) {
      body = s.is(body, "(") ? s.close(body) : body + 1;
    }
    if (body == npos || !s.is(body, "{")) continue;
    const size_t end = s.close(body);
    for (size_t k = j; end != npos && k < end; ++k) {
      if (std::find(names.begin(), names.end(), s.text(k)) != names.end()) return true;
    }
  }
  return false;
}

/* `auto p = f(); auto a = p.first; auto b = p.second;` -> `auto [a, b] = f();`,
   in a range-for too, and `std::tie(a, b) = f();` after `T a; U b;`. */
void structured_binding(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.hint.empty()) return;
  std::vector<std::string> names;
  std::vector<std::pair<size_t, size_t>> removed; /* first and `;` of each */
  size_t from = i, to = npos, rest = npos;
  bool range_for = false;
  if (d.hint == "tie") {
    size_t open = i;
    while (open < i + 4 && !s.is(open, "(")) ++open;
    const size_t close = s.is(open, "(") ? s.close(open) : npos;
    if (close == npos || !s.is(close + 1, "=")) return;
    to = close;
    rest = close + 1;
    /* The declarations before it. */
    size_t semi = i - 1;
    while (names.size() < 2) {
      if (semi == 0 || !s.is(semi, ";")) return;
      size_t first = semi;
      while (first > 0 && !s.is(first - 1, ";") && !s.is(first - 1, "{") && !s.is(first - 1, "}")) --first;
      /* `T x{};` */
      while (first > 1 && s.is(first - 1, "}") && !s.is(first - 2, ";")) {
        size_t k = first - 1;
        for (int depth = 0; k > 0; --k) {
          if (s.is(k, "}")) ++depth;
          else if (s.is(k, "{") && --depth == 0) break;
        }
        for (first = k; first > 0 && !s.is(first - 1, ";") && !s.is(first - 1, "{") && !s.is(first - 1, "}");) --first;
      }
      std::vector<std::string> here;
      if (declared_names(s, first, here) != semi) return;
      names.insert(names.begin(), here.begin(), here.end());
      removed.insert(removed.begin(), {first, semi});
      semi = first - 1;
    }
    if (names.size() != 2 || s.text(open + 1) != names[0] || s.text(open + 3) != names[1]) return;
  } else {
    int angles = 0;
    for (size_t j = i; j < s.n && to == npos; ++j) {
      if (s.is(j, "<")) ++angles;
      else if (s.is(j, ">")) --angles;
      else if (s.is(j, ">>")) angles -= 2;
      else if (angles <= 0 && s.is(j, ":")) to = j, range_for = true;
      else if (angles <= 0 && s.is(j, "=")) to = j - 1;
      else if (s.is(j, ";") || s.is(j, "{")) return;
      else if (s.is(j, "(")) j = s.close(j);
      if (j == npos) return;
    }
    if (to == npos || to <= i) return;
    size_t next = to;
    while (next < s.n && !s.is(next, range_for ? ")" : ";")) {
      if (s.is(next, "(") || s.is(next, "{") || s.is(next, "[")) next = s.close(next);
      if (next == npos) return;
      ++next;
    }
    ++next;
    if (range_for) {
      if (!s.is(next, "{")) return;
      ++next;
    }
    rest = next;
    while (names.size() < 2) {
      const size_t semi = declared_names(s, next, names);
      if (semi == npos) return;
      removed.emplace_back(next, semi);
      next = semi + 1;
    }
    if (names.size() != 2) return;
  }
  if (captured_later(s, removed.back().second + 1, names)) return;
  const std::string binding = (d.hint == "tie" ? std::string("auto") : d.hint) + " [" + names[0] + ", " + names[1] +
                              "]" + (range_for ? " :" : "");
  out.push_back({s.begin(from), s.end(to) - s.begin(from), binding});
  out.push_back({s.begin(removed.front().first), s.end(removed.back().second) - s.begin(removed.front().first), ""});
}

/* The bytes an ordinary string literal spells, escapes undone, appended to `out`. */
bool literal_bytes(const std::string &t, std::string &out) {
  if (t.size() < 2 || t.front() != '"' || t.back() != '"') return false;
  for (size_t i = 1; i + 1 < t.size(); ++i) {
    char c = t[i];
    if (c != '\\') {
      out += c;
      continue;
    }
    c = t[++i];
    static const char *const from = "abfnrtv\\\"'?", *const to = "\a\b\f\n\r\t\v\\\"'?";
    if (const char *at = std::strchr(from, c)) {
      out += to[at - from];
    } else if (c == 'x' || (c >= '0' && c <= '7')) {
      const int base = c == 'x' ? 16 : 8;
      unsigned value = 0;
      size_t k = c == 'x' ? i + 1 : i;
      for (; k + 1 < t.size() && (base == 8 ? k < i + 3 : true); ++k) {
        const int d = std::isdigit(static_cast<unsigned char>(t[k]))    ? t[k] - '0'
                      : std::isxdigit(static_cast<unsigned char>(t[k])) ? (std::tolower(t[k]) - 'a') + 10
                                                                        : 99;
        if (d >= base) break;
        value = value * base + d;
      }
      if (value > 255) return false;
      out += static_cast<char>(value);
      i = k - 1;
    } else {
      return false;
    }
  }
  return true;
}

/* Literal text as std::print's format string spells it. */
void format_text(char c, std::string &out) {
  static const char *const from = "\a\b\f\n\r\t\v\\\"", *const to = "abfnrtv\\\"";
  const unsigned char u = static_cast<unsigned char>(c);
  if (const char *at = c != 0 ? std::strchr(from, c) : nullptr) {
    out += '\\';
    out += to[at - from];
  } else if (c == '{' || c == '}') {
    out += std::string(2, c);
  } else if (u < 32) {
    out += "\\x";
    out += "0123456789abcdef"[u >> 4];
    out += "0123456789abcdef"[u & 15];
  } else {
    out += c;
  }
}

/* clang-tidy's FormatStringConverter: `printf("%d\n", i)` -> `std::println("{}", i)`. The hint says what each
   argument of the call is. */
void std_print(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (d.hint.empty() || q.size() < 2) return;
  const bool strict = option_bool(d.check, "StrictMode", false);
  std::vector<std::string> kinds;
  for (size_t at = 0, semi; (semi = d.hint.find(';', at)) != npos; at = semi + 1) {
    kinds.push_back(d.hint.substr(at, semi - at));
  }
  size_t name = i;
  while (name < s.n && !s.is(name, "(")) ++name;
  if (name >= s.n || name == i || !s.is(name - 1, q[1].c_str())) return;
  const size_t close = s.close(name);
  if (close == npos) return;
  std::vector<std::pair<size_t, size_t>> args; /* first and last token */
  for (size_t j = name + 1, first = name + 1; j <= close; ++j) {
    if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      j = s.close(j);
      if (j == npos) return;
    } else if (s.is(j, "<") && s.angle(j) != npos && s.angle(j) < close &&
               (s.is(s.angle(j) + 1, "(") || s.is(s.angle(j) + 1, "{") || s.is(s.angle(j) + 1, "::"))) {
      j = s.angle(j);
    } else if (j == close || s.is(j, ",")) {
      if (j == first) return;
      args.emplace_back(first, j - 1);
      first = j + 1;
    }
  }
  if (args.size() != kinds.size()) return;
  /* std-format keeps the format's last newline: there is no std::formatln. */
  const bool formats = d.check == "modernize-use-std-format";
  const size_t format = !formats && q[1] == "fprintf" ? 1 : 0;
  if (format >= args.size()) return;
  /* The format: literals, with <inttypes.h>'s macros among them. */
  std::string text;
  for (size_t j = args[format].first; j <= args[format].second; ++j) {
    const std::string &t = s.text(j);
    if (literal_bytes(t, text)) continue;
    size_t at = 3;
    if (t.compare(0, 3, "PRI") != 0 || t.size() < 5 || !std::strchr("diouxX", t[at])) return;
    text += t[at];
  }
  std::vector<std::string> values(args.size());
  for (size_t k = 0; k < args.size(); ++k) values[k] = s.slice(args[k].first, args[k].second);
  const std::vector<std::string> original = values;
  std::vector<std::string> casts(args.size());
  std::vector<bool> unwrap(args.size(), false);
  std::string result = "\"";
  bool rewrite = false;
  size_t next = format + 1;
  for (size_t p = 0; p < text.size(); ++p) {
    if (text[p] != '%') {
      rewrite |= text[p] == '{' || text[p] == '}';
      format_text(text[p], result);
      continue;
    }
    rewrite = true;
    if (++p >= text.size()) return;
    if (text[p] == '%') {
      result += '%';
      continue;
    }
    bool left = false, plus = false, space = false, alt = false, zero = false;
    for (; p < text.size() && std::strchr("-+ #0'", text[p]); ++p) {
      left |= text[p] == '-';
      plus |= text[p] == '+';
      space |= text[p] == ' ';
      alt |= text[p] == '#';
      zero |= text[p] == '0';
    }
    size_t stars = 0;
    auto amount = [&]() {
      std::string a;
      if (p < text.size() && text[p] == '*') {
        ++p, ++stars;
        return std::string("{}");
      }
      while (p < text.size() && std::isdigit(static_cast<unsigned char>(text[p]))) a += text[p++];
      return a;
    };
    const std::string width = amount();
    std::string precision;
    if (p < text.size() && text[p] == '.') {
      ++p;
      precision = amount();
      if (precision.empty()) precision = "0";
      precision = "." + precision;
    }
    while (p < text.size() && std::strchr("hlLjztq", text[p])) ++p;
    if (p >= text.size() || !std::strchr("diouxXfFeEgGaAcsp", text[p])) return; /* `%n`, `%m`, `%1$d` */
    const char c = text[p];
    const size_t at = next + stars;
    if (at >= args.size()) return;
    const std::string &kind = kinds[at];
    std::string spec;
    if (!width.empty()) {
      if (c == 's' && !left) spec += '>';
      if (c != 's' && left) spec += '<';
    }
    if (std::strchr("diouxXfFeEgGaA", c) && (plus || space)) spec += plus ? '+' : ' ';
    if (alt && std::strchr("aAeEfFgGxXo", c)) spec += '#';
    if (zero) spec += '0';
    spec += width + precision;
    /* An integer's kind is `i:signed/unsigned:sign`. */
    const bool integer = kind.size() > 1 && kind[1] == ':';
    if (c == 's') {
      if (kind == "S") unwrap[at] = true;
      else if (kind == "u") casts[at] = "reinterpret_cast<const char *>(";
    } else if (c == 'c') {
      if (kind[0] != 'c') spec += 'c';
    } else if (c == 'd' || c == 'i' || c == 'u') {
      if (kind[0] == 'e') {
        const size_t slash = kind.find('/');
        casts[at] = "static_cast<" + (c == 'u' ? kind.substr(slash + 1) : kind.substr(1, slash - 1)) + ">(";
      } else if (strict && integer && kind.back() != (c == 'u' ? 'u' : 's')) {
        const size_t slash = kind.find('/');
        casts[at] = "static_cast<" +
                    (c == 'u' ? kind.substr(slash + 1, kind.rfind(':') - slash - 1) : kind.substr(2, slash - 2)) + ">(";
      } else if (!integer || kind[0] != 'i') {
        spec += 'd';
      }
    } else if (c == 'p') {
      if (kind != "v") casts[at] = "static_cast<const void *>(";
    } else {
      spec += c;
    }
    result += spec.empty() ? "{}" : "{:" + spec + "}";
    if (stars != 0) {
      /* The value goes before its width and precision. */
      values[next] = original[at];
      for (size_t k = 1; k <= stars; ++k) values[next + k] = original[next + k - 1];
      std::swap(casts[next], casts[at]);
      const bool was = unwrap[at];
      unwrap[at] = false;
      unwrap[next] = was;
    }
    next = at + 1;
  }
  bool line = false;
  const auto ends_with = [&](const char *x) {
    const size_t n = std::strlen(x);
    return result.size() >= n && result.compare(result.size() - n, n, x) == 0;
  };
  if (!formats && ends_with("\\n") && !ends_with("\\\\n") && !ends_with("\\r\\n")) {
    result.resize(result.size() - 2);
    line = rewrite = true;
  }
  result += '"';
  const std::string function = formats ? option_string(d.check, "ReplacementFormatFunction", "std::format")
                               : line ? option_string(d.check, "ReplacementPrintlnFunction", "std::println")
                                    : option_string(d.check, "ReplacementPrintFunction", "std::print");
  out.push_back({s.begin(i), s.end(name - 1) - s.begin(i), function});
  for (size_t k = 0; k < args.size(); ++k) {
    std::string value = values[k];
    if (unwrap[k]) {
      /* `x.c_str()` -> `x`, `p->data()` -> `*p`. */
      size_t dot = value.rfind('.'), arrow = value.rfind("->");
      if (arrow != npos && (dot == npos || arrow > dot)) value = "*" + value.substr(0, arrow);
      else if (dot != npos) value.resize(dot);
    }
    if (!casts[k].empty()) value = casts[k] + value + ")";
    if (k == format) {
      if (!rewrite) continue;
      value = result;
    } else if (value == original[k]) {
      continue;
    }
    out.push_back({s.begin(args[k].first), s.end(args[k].second) - s.begin(args[k].first), value});
  }
  /* The standard header goes with the standard names only. */
  const bool standard = formats ? function == "std::format"
                                : option_string(d.check, "ReplacementPrintFunction", "std::print") == "std::print" ||
                                      option_string(d.check, "ReplacementPrintlnFunction", "std::println") == "std::println";
  std::string header = option_string(d.check, formats ? "FormatHeader" : "PrintHeader",
                                     !standard ? "" : formats ? "<format>" : "<print>");
  if (header.empty()) return;
  if (header[0] != '<') header = "\"" + header + "\"";
  include(s, header.c_str(), out);
}

/* `std::bind(f, _1, x)` -> `[x](auto && PH1) { return f(std::forward<decltype(PH1)>(PH1), x); }`. The hint says
   what is bound: the callable's kind, whether it returns, its parameters, and each argument. */
void avoid_bind(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const size_t semi = d.hint.find(';');
  if (semi == npos || semi < 3) return;
  const char kind = d.hint[0];
  const bool returns = d.hint[1] == '1';
  const size_t params = std::strtoul(d.hint.c_str() + 2, nullptr, 10);
  const std::string how = d.hint.substr(semi + 1);
  size_t open = i;
  while (open < s.n && !s.is(open, "(")) ++open;
  const size_t close = open < s.n ? s.close(open) : npos;
  if (close == npos || open == i || !s.is(open - 1, "bind")) return;
  std::vector<std::pair<size_t, size_t>> args;
  for (size_t j = open + 1, first = open + 1; j <= close; ++j) {
    if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      j = s.close(j);
      if (j == npos) return;
    } else if (s.is(j, "<") && s.angle(j) != npos && s.angle(j) < close &&
               (s.is(s.angle(j) + 1, "(") || s.is(s.angle(j) + 1, "{") || s.is(s.angle(j) + 1, "::"))) {
      j = s.angle(j);
    } else if (j == close || s.is(j, ",")) {
      if (j == first) return;
      args.emplace_back(first, j - 1);
      first = j + 1;
    }
  }
  if (args.size() != how.size() + 1) return;
  std::vector<std::string> captures, call, placeholders;
  std::set<std::string> captured;
  const auto capture = [&](const std::string &name, const std::string &text) {
    if (captured.insert(name).second) captures.push_back(text);
  };
  const std::string callee = s.slice(args[0].first, args[0].second);
  if (kind == 'v') capture(callee, callee);
  std::string object;
  int made = 0;
  for (size_t k = 0; k < how.size(); ++k) {
    const size_t a = args[k + 1].first, b = args[k + 1].second;
    const std::string text = s.slice(a, b);
    const bool is_object = kind == 'm' && k == 0;
    const bool used = is_object || (kind == 'm' ? k - 1 : k) < params;
    std::string value = text;
    const std::string &last = s.text(b);
    if (a <= b && last.size() > 1 && last[0] == '_' && last.find_first_not_of("0123456789", 1) == npos &&
        (a == b || s.is(b - 1, "::"))) {
      const size_t n = std::strtoul(last.c_str() + 1, nullptr, 10);
      if (n == 0 || n > 29) return;
      if (placeholders.size() < n) placeholders.resize(n);
      if (!placeholders[n - 1].empty()) return; /* used twice */
      const std::string name = "PH" + std::to_string(n);
      placeholders[n - 1] = used ? "auto && " + name : "auto &&";
      value = "std::forward<decltype(" + name + ")>(" + name + ")";
    } else if (s.is(a, "std") && s.is(a + 2, "bind")) {
      return;
    } else if (how[k] == '?') {
      return;
    } else if (how[k] == 'R') {
      /* `std::ref(x)` */
      size_t r = a;
      while (r < b && !s.is(r, "(")) ++r;
      if (r + 1 >= b) return;
      value = s.slice(r + 1, b - 1);
      if (used) capture(value, "&" + value);
    } else if (how[k] == 'T') {
      if (used) capture("this", "this");
    } else if (how[k] == 'M') {
      if (used) capture("this", "this");
    } else if (how[k] == 'L') {
      if (used) capture(text, text);
    } else if (how[k] == 'C' || how[k] == 'X') {
      value = is_object ? "ObjectPtr" : "capture" + std::to_string(made++);
      if (used) capture(value, value + " = " + text);
    }
    if (is_object) object = how[k] == 'T' ? "" : value + "->";
    else call.push_back(value);
  }
  std::string lambda = "[";
  for (size_t k = 0; k < captures.size(); ++k) lambda += (k ? ", " : "") + captures[k];
  lambda += "]";
  /* PermissiveParameterList takes, and drops, whatever else is passed. */
  const bool permissive = option_bool(d.check, "PermissiveParameterList", false);
  if (permissive) placeholders.push_back("auto && ...");
  if (!placeholders.empty()) {
    lambda += "(";
    for (size_t k = 0; k < placeholders.size(); ++k) {
      lambda += (k ? ", " : "") + (placeholders[k].empty() ? std::string("auto &&") : placeholders[k]);
    }
    lambda += ")";
  }
  lambda += returns ? " { return " : " { ";
  if (kind == 'm') {
    const size_t at = callee.rfind("::");
    if (at == npos) return;
    lambda += object + callee.substr(at + 2);
  } else {
    lambda += callee[0] == '&' ? callee.substr(1) : callee;
  }
  lambda += "(";
  for (size_t k = 0; k < call.size(); ++k) lambda += (k ? ", " : "") + call[k];
  lambda += "); }";
  out.push_back({s.begin(i), s.end(close) - s.begin(i), lambda});
}

/* The end of the operand of a comparison starting at `i`. */
size_t compared_end(const Source &s, size_t i) {
  size_t j = i;
  for (; j < s.n; ++j) {
    if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      j = s.close(j);
      if (j == npos) return npos;
      continue;
    }
    const std::string &t = s.text(j);
    if (t == "<" && s.angle(j) != npos && j > 0 &&
        (s.text(j - 1).find("_cast") != npos || s.is(s.angle(j) + 1, "(") || s.is(s.angle(j) + 1, "::"))) {
      j = s.angle(j);
      continue;
    }
    if (t == ")" || t == "]" || t == "}" || t == ";" || t == "," || t == "?" || t == ":" || t == "=") break;
    const int p = Source::precedence(t);
    /* `*&a`: an operator after an operand is the binary one. */
    if (p >= 0 && p <= 6 && j > i && (s.word(j - 1) || s.t[j - 1].kind == EDG_TOK_NUMBER || s.is(j - 1, ")") || s.is(j - 1, "]"))) break;
  }
  return j > i ? j - 1 : npos;
}

/* Where the operand [a, b] is a cast, the tokens it casts. */
bool cast_operand(const Source &s, size_t a, size_t b, size_t &from, size_t &to) {
  size_t open = npos;
  if (s.is(a, "static_cast") && s.is(a + 1, "<")) {
    const size_t g = s.angle(a + 1);
    if (g != npos) open = g + 1;
  } else if (s.cast_at(a)) {
    from = s.close(a) + 1, to = b;
    return from <= b;
  } else {
    static const std::unordered_set<std::string> words = {"int",     "unsigned", "signed",   "long",     "short",
                                                          "size_t",  "std",      "::",       "int8_t",   "int16_t",
                                                          "int32_t", "int64_t",  "uint8_t",  "uint16_t", "uint32_t",
                                                          "uint64_t"};
    open = a;
    while (open < b && words.count(s.text(open))) ++open;
    if (open == a) return false;
  }
  if (open == npos || !s.is(open, "(") || s.close(open) != b || b <= open + 1) return false;
  from = open + 1, to = b - 1;
  return true;
}

/* `a == b` of a signed and an unsigned -> `std::cmp_equal(a , b)`. */
void integer_sign_comparison(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const size_t left_end = compared_end(s, i);
  if (left_end == npos) return;
  const size_t op = left_end + 1;
  static const std::pair<const char *, const char *> names[] = {{"<", "less"},        {">", "greater"},
                                                                {"<=", "less_equal"}, {">=", "greater_equal"},
                                                                {"==", "equal"},      {"!=", "not_equal"}};
  const char *how = nullptr;
  for (const auto &n : names) {
    if (s.is(op, n.first)) how = n.second;
  }
  const size_t right_end = how != nullptr ? compared_end(s, op + 1) : npos;
  if (right_end == npos) return;
  const bool qt = d.hint == "q20";
  const std::string call = std::string(qt ? "q20" : "std") + "::cmp_" + how + "(";
  size_t from = 0, to = 0;
  if (cast_operand(s, i, left_end, from, to)) {
    out.push_back({s.begin(i), s.begin(from) - s.begin(i), call});
  } else {
    out.push_back({s.begin(i), 0, call});
    to = npos;
  }
  const size_t comma = to == npos ? s.begin(op) : s.end(to);
  if (cast_operand(s, op + 1, right_end, from, to)) {
    out.push_back({comma, s.begin(from) - comma, ","});
    out.push_back({s.end(to), s.end(right_end) - s.end(to), ")"});
  } else {
    out.push_back({comma, s.end(op) - comma, ","});
    out.push_back({s.end(right_end), 0, ")"});
  }
  include(s, qt ? "<QtCore/q20utility.h>" : "<utility>", out);
}

/* `[] () {` -> `[] {` */
void lambda_parameters(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, "(") && s.is(i + 1, ")")) out.push_back({s.begin(i), s.end(i + 1) - s.begin(i), ""});
}

/* `static` and the space after it, before the name it says nothing about. */
void anonymous_static(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
    if (!s.is(j, "static")) continue;
    size_t e = s.end(j);
    while (e < s.buf.text.size() && (s.buf.text[e] == ' ' || s.buf.text[e] == '\t')) ++e;
    out.push_back({s.begin(j), e - s.begin(j), ""});
    return;
  }
}

void dynamic_downcast(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (s.is(i, "static_cast") && d.hint == "virtual") {
    out.push_back({s.begin(i), s.t[i].len, "dynamic_cast"});
  }
}

/* `std::string s = "";` -> `std::string s;` */
void string_init(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t e = npos;
  if (i == 0 || !(s.is(i - 1, "string") || s.is(i - 1, "wstring"))) return;
  /* A parameter's default is not the variable's initializer. */
  int depth = 0;
  for (size_t j = i; j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
    if (s.is(j, ")")) ++depth;
    else if (s.is(j, "(") && depth-- == 0) return;
  }
  if (s.is(i + 1, "=") && s.is(i + 2, "\"\"")) e = i + 2;
  else if ((s.is(i + 1, "(") && s.is(i + 2, "\"\"") && s.is(i + 3, ")")) ||
           (s.is(i + 1, "{") && s.is(i + 2, "\"\"") && s.is(i + 3, "}"))) e = i + 3;
  if (e != npos) out.push_back({s.begin(i), s.end(e) - s.begin(i), s.text(i)});
}

/* `std::lock_guard<M> l(m);` -> `std::scoped_lock l(m);` */
void scoped_lock(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("single") != npos) return;
  size_t e = i;
  /* `using L = std::lock_guard<M>;` keeps its arguments. */
  if (i > 0 && (s.is(i - 1, "=") || s.is(i - 1, "typedef")) && s.is(i + 2, "lock_guard")) {
    out.push_back({s.begin(i + 2), s.t[i + 2].len, "scoped_lock"});
    return;
  }
  if (s.is(i, "std") && s.is(i + 2, "lock_guard")) {
    e = i + 2;
    if (s.is(e + 1, "<")) e = s.angle(e + 1);
  }
  if (e != npos) out.push_back({s.begin(i), s.end(e) - s.begin(i), "std::scoped_lock"});
}

/* `namespace a { namespace b {` ... `}}` -> `namespace a::b {` ... `}` */
void concat_namespace(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const std::string &text = s.buf.text;
  /* The end of the closing brace at `j`, with the comment after it. */
  auto closing_end = [&](size_t j) {
    size_t e = s.end(j), k = e;
    while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
    if (text.compare(k, 2, "//") == 0) {
      k = text.find('\n', k);
      return k == npos ? text.size() : k;
    }
    if (text.compare(k, 2, "/*") == 0) {
      const size_t c = text.find("*/", k + 2);
      if (c != npos) return c + 2;
    }
    return e;
  };
  std::string name;
  std::vector<size_t> words, braces;
  for (size_t at = i; s.is(at, "namespace");) {
    size_t open = at + 1;
    while (s.word(open) || s.is(open, "::")) ++open;
    if (open == at + 1 || !s.is(open, "{")) break;
    name += (name.empty() ? "" : "::") + s.slice(at + 1, open - 1);
    words.push_back(at);
    braces.push_back(open);
    const size_t c = s.close(open);
    const size_t inner = open + 1;
    size_t after = inner + 1;
    while (s.word(after) || s.is(after, "::")) ++after;
    if (c == npos || !s.is(inner, "namespace") || !s.is(after, "{") || s.close(after) + 1 != c) break;
    at = inner;
  }
  if (words.size() < 2) return;
  for (size_t k = 0; k + 1 < words.size(); ++k) {
    out.push_back({s.begin(words[k]), s.end(braces[k]) - s.begin(words[k]), ""});
  }
  const size_t last = words.size() - 1;
  out.push_back({s.begin(words[last]), s.end(braces[last] - 1) - s.begin(words[last]), "namespace " + name});
  for (size_t k = words.size(); k-- > 0;) {
    const size_t c = s.close(braces[k]);
    /* With no comment at any brace, none is written. */
    const bool commented = closing_end(s.close(braces[0])) != s.end(s.close(braces[0]));
    out.push_back({s.begin(c), closing_end(c) - s.begin(c),
                   k != last ? std::string() : commented ? "} // namespace " + name : std::string("}")});
  }
}

/* `#if !defined(X)` -> `#ifndef X`, the diagnostic at the `if`. */
void concise_directive(const SourceBuffer &buf, Diagnostic &d) {
  const size_t at = buf.offset_of(d.line, d.col);
  const std::string &text = buf.text;
  if (text.compare(at, 2, "if") != 0) return;
  size_t eol = text.find('\n', at);
  eol = eol == npos ? text.size() : eol;
  const size_t key = text.find("defined", at);
  if (key == npos || key > eol) return;
  auto word = [&](size_t k) { return std::isalnum(static_cast<unsigned char>(text[k])) || text[k] == '_'; };
  size_t a = key + 7;
  while (a < eol && !word(a)) ++a;
  size_t b = a;
  while (b < eol && word(b)) ++b;
  size_t end = b;
  if (text.find('(', key) < a) {
    end = text.find(')', b);
    if (end >= eol) return;
    ++end;
  }
  if (a == b) return;
  const bool negated = text.find('!', at) < key;
  d.fixes.push_back({at, end - at, (negated ? "ifndef " : "ifdef ") + text.substr(a, b - a)});
}

/* `std::find(v.begin(), v.end(), x)` -> `boost::range::find(v, x)`, and the
   header that declares it. */
void boost_ranges(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "std") || !s.is(i + 1, "::") || !s.is(i + 3, "(")) return;
  const std::string &name = s.text(i + 2);
  const size_t close = s.close(i + 3);
  if (close == npos) return;
  /* The first two arguments: `x.begin()` or `std::begin(x)`, and the end of the same. */
  auto argument = [&](size_t from, size_t &to) {
    for (to = from; to < close && !s.is(to, ","); ++to) {
      if (s.is(to, "(") || s.is(to, "[") || s.is(to, "{")) to = s.close(to);
      if (to == npos) return false;
    }
    return to > from;
  };
  auto range_of = [&](size_t from, size_t to, const char *which) -> std::string {
    const std::string plain = which, constant = "c" + plain;
    if (s.is(to - 1, ")") && s.is(to - 2, "(") && (s.text(to - 3) == plain || s.text(to - 3) == constant) &&
        (s.is(to - 4, ".") || s.is(to - 4, "->")) && to >= from + 5) {
      return s.is(to - 4, "->") ? "*" + s.slice(from, to - 5) : s.slice(from, to - 5);
    }
    if (s.is(to - 1, ")") && s.is(from, "std") && (s.text(from + 2) == plain || s.text(from + 2) == constant) &&
        s.is(from + 3, "(") && to >= from + 6) {
      return s.slice(from + 4, to - 2);
    }
    return std::string();
  };
  size_t first = 0, second = 0;
  if (!argument(i + 4, first) || !s.is(first, ",") || !argument(first + 1, second)) return;
  const std::string range = range_of(i + 4, first, "begin");
  if (range.empty() || range != range_of(first + 1, second, "end")) return;
  static const std::unordered_set<std::string> cxx11 = {
      "all_of",     "any_of",          "none_of",       "one_of",         "iota",           "copy_if",
      "find_if_not", "is_sorted",      "is_sorted_until", "is_partitioned", "is_permutation", "partition_copy",
      "partition_point", "copy_n"};
  static const std::unordered_set<std::string> numeric = {"accumulate", "partial_sum", "adjacent_difference",
                                                          "inner_product"};
  std::string space = "boost::range::", header = "boost/range/algorithm/" + name + ".hpp";
  if (cxx11.count(name)) space = "boost::algorithm::", header = "boost/algorithm/cxx11/" + name + ".hpp";
  if (numeric.count(name)) space = "boost::", header = "boost/range/numeric.hpp";
  if (name.size() > 5 && name.compare(name.size() - 5, 5, "_heap") == 0) header = "boost/range/algorithm/heap_algorithm.hpp";
  if (s.includes.insert(header).second) {
    const auto at = s.block.inserted("<" + header + ">", s.google);
    out.push_back({at.first, 0, at.second});
  }
  out.push_back({s.begin(i), s.end(i + 2) - s.begin(i), space + name});
  out.push_back({s.begin(i + 4), s.end(second - 1) - s.begin(i + 4), range});
  /* `merge` and the like take a second range. */
  for (size_t from = second + 1; s.is(second, ",") && from < close;) {
    size_t mid = 0, to = 0;
    if (!argument(from, mid) || !s.is(mid, ",") || !argument(mid + 1, to)) break;
    const std::string other = range_of(from, mid, "begin");
    if (!other.empty() && other == range_of(mid + 1, to, "end")) {
      out.push_back({s.begin(from), s.end(to - 1) - s.begin(from), other});
      from = to + 1;
      second = to;
    } else {
      from = mid + 1;
      second = mid;
    }
  }
}

/* `v.push_back(T(a, b))` -> `v.emplace_back(a, b)`, `{a, b}` and make_pair alike. */
void use_emplace(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  /* Reported at the temporary of `emplace_back(T(...))`. */
  if (i > 2 && s.is(i - 1, "(") && starts(s.text(i - 2), "emplace")) {
    size_t open = i;
    while (s.word(open) || s.is(open, "::")) {
      if (s.is(open + 1, "<") && s.angle(open + 1) != npos) open = s.angle(open + 1);
      ++open;
    }
    const size_t c = s.is(open, "(") ? s.close(open) : npos;
    if (c == npos || !s.is(c + 1, ")")) return;
    out.push_back({s.begin(i), s.begin(open + 1) - s.begin(i), ""});
    out.push_back({s.begin(c), s.t[c].len, ""});
    return;
  }
  if (!s.is(i + 1, "(")) return;
  const size_t close = s.close(i + 1);
  if (close == npos || close < i + 3) return;
  const std::string &name = s.text(i);
  const std::string emplace = name == "push"         ? "emplace"
                              : name == "push_back"  ? "emplace_back"
                              : name == "push_front" ? "emplace_front"
                                                     : name;
  /* The temporary the argument spells: `open` is where its own arguments start. */
  size_t open = i + 2;
  while (s.word(open) || s.is(open, "::")) {
    if (s.is(open + 1, "<") && s.angle(open + 1) != npos) open = s.angle(open + 1);
    ++open;
  }
  const bool built = (s.is(open, "(") || s.is(open, "{")) && s.close(open) == close - 1 &&
                     !(open > i + 2 && (s.is(open - 1, "move") || s.is(open - 1, "forward")));
  /* `(x)` is no temporary. */
  if (!built || (open == i + 2 && !s.is(open, "{"))) {
    if (name != emplace) out.push_back({s.begin(i), s.t[i].len, emplace});
    return;
  }
  /* A list inside has no type to forward, and `T{...}` may be an aggregate. */
  for (size_t j = open + 1; j + 1 < close; ++j) {
    if (s.is(j, "{") && (s.is(j - 1, "{") || s.is(j - 1, ",") || s.is(j - 1, "("))) return;
  }
  if (open > i + 2) {
    /* `make(x)` calls a function, and `T{x}` keeps the braces an aggregate
       needs: as far as this file says. */
    size_t last = open - 1;
    if (s.is(last, ">") || s.is(last, ">>")) {
      while (last > i + 2 && !s.is(last, "<")) --last;
      --last;
    }
    const std::string &callee = s.text(last);
    bool constructor = false, function = false;
    for (size_t k = 1; k + 1 < s.n; ++k) {
      if (!s.is(k, callee.c_str()) || !s.is(k + 1, "(")) continue;
      constructor |= s.is(k - 1, "explicit") || s.is(k - 1, "{") || s.is(k - 1, ";") || s.is(k - 1, ":") ||
                     s.is(k - 1, "}");
      function |= (s.word(k - 1) && !s.is(k - 1, "return") && !s.is(k - 1, "explicit")) || s.is(k - 1, "&") ||
                  s.is(k - 1, "*") || s.is(k - 1, ">");
    }
    if (s.is(open, "{") ? !constructor : function) {
      if (name != emplace) out.push_back({s.begin(i), s.t[i].len, emplace});
      return;
    }
  }
  out.push_back({s.begin(i), s.end(open) - s.begin(i), emplace + "("});
  out.push_back({s.begin(close - 1), s.end(close - 1) - s.begin(close - 1), ""});
}

/* `return T(a, b);` -> `return {a, b};` */
void return_braced(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t open = i;
  while (s.word(open) || s.is(open, "::")) {
    if (s.is(open + 1, "<") && s.angle(open + 1) != npos) open = s.angle(open + 1);
    ++open;
  }
  if (!s.is(open, "(") && !s.is(open, "{")) return;
  const size_t close = s.close(open);
  if (close == npos || !s.is(close + 1, ";")) return;
  out.push_back({s.begin(i), s.end(open) - s.begin(i), "{"});
  out.push_back({s.begin(close), s.t[close].len, "}"});
}

/* The name token of every declaration in this file of the member function
   defined or declared at `i`: its own, and for `A::f` the one in `class A`. */
std::vector<size_t> member_declarations(const Source &s, size_t i) {
  std::vector<size_t> found = {i};
  if (i < 2 || !s.is(i - 1, "::") || !s.word(i - 2) || !s.is(i + 1, "(")) return found;
  const size_t close = s.close(i + 1);
  if (close == npos) return found;
  auto parameters = [&](size_t open, size_t end) {
    std::vector<std::string> types;
    size_t from = open + 1;
    for (size_t j = open + 1; j <= end; ++j) {
      if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) j = s.close(j);
      else if (s.is(j, "<") && s.angle(j) != npos) j = s.angle(j);
      if (j == npos) break;
      if (j != end && !s.is(j, ",")) continue;
      /* The type as written, without a name or a default value. */
      size_t to = from;
      while (to < j && !s.is(to, "=")) ++to;
      if (to > from + 1 && s.word(to - 1) && !s.is(to - 2, "::") && !s.is(to - 2, "const")) --to;
      std::string type;
      for (size_t k = from; k < to; ++k) type += s.text(k) + " ";
      types.push_back(type);
      from = j + 1;
    }
    return types;
  };
  const auto wanted = parameters(i + 1, close);
  const std::string &owner = s.text(i - 2), &name = s.text(i);
  for (size_t k = 0; k + 2 < s.n; ++k) {
    if (!(s.is(k, "class") || s.is(k, "struct")) || !s.is(k + 1, owner.c_str())) continue;
    size_t open = k + 2;
    while (open < s.n && !s.is(open, "{") && !s.is(open, ";")) ++open;
    if (!s.is(open, "{")) continue;
    const size_t end = s.close(open);
    for (size_t j = open + 1; end != npos && j < end; ++j) {
      if (s.is(j, "{")) {
        if ((j = s.close(j)) == npos) break;
        continue;
      }
      if (!s.is(j, name.c_str()) || !s.is(j + 1, "(")) continue;
      const size_t last = s.close(j + 1);
      if (last != npos && parameters(j + 1, last) == wanted) found.push_back(j);
    }
  }
  return found;
}

/* The in-class declaration in the header that `hint` names, as
   `path<TAB>line<TAB>name`; `then` edits it.  False where the hint names one
   that is not found, so that the definition is left as it is. */
template <class Edit>
bool declaration_elsewhere(const Diagnostic &d, Fixes &out, Edit then) {
  const size_t a = d.hint.find('\t'), b = a == npos ? a : d.hint.find('\t', a + 1);
  if (b == npos) return true;
  SourceBuffer header;
  if (!header.load(d.hint.substr(0, a))) return false;
  const uint32_t line = static_cast<uint32_t>(std::strtoul(d.hint.c_str() + a + 1, nullptr, 10));
  const std::string name = d.hint.substr(b + 1);
  const std::vector<Tok> code = code_tokens(header, true);
  const Source h{header, code, code.size(), {}, {}, IncludeBlock(header.path, header.text), {}};
  size_t found = npos;
  for (size_t j = 0; j < h.n; ++j) {
    if (!h.is(j, name.c_str()) || !h.is(j + 1, "(") || header.offset_of(line, 1) > h.begin(j) ||
        h.begin(j) >= header.offset_of(line + 1, 1)) {
      continue;
    }
    if (found != npos) return false;
    found = j;
  }
  if (found == npos || h.close(found + 1) == npos) return false;
  const size_t first = out.size();
  then(h, found);
  for (size_t k = first; k < out.size(); ++k) out[k].file = header.path;
  return true;
}

void add_const(const Source &s, size_t d, Fixes &out) {
  const size_t close = s.close(d + 1);
  if (close != npos && !s.is(close + 1, "const")) out.push_back({s.end(close), 0, " const"});
}

void drop_const(const Source &s, size_t d, Fixes &out) {
  const size_t close = s.close(d + 1);
  if (close == npos || !s.is(close + 1, "const")) return;
  size_t to = s.end(close + 1);
  while (to < s.buf.text.size() && (s.buf.text[to] == ' ' || s.buf.text[to] == '\t')) ++to;
  out.push_back({s.begin(close + 1), to - s.begin(close + 1), ""});
}

/* `static` goes on the declaration inside the class. */
void add_static(const Source &s, size_t d, Fixes &out) {
  size_t from = s.declaration_start(d);
  while (from > 1 && s.is(from - 1, "]") && s.is(from - 2, "]")) {
    while (from > 1 && !(s.is(from - 2, "[") && s.is(from - 1, "["))) --from;
    from = from > 1 ? from - 2 : 0;
  }
  if (from < s.n) out.push_back({s.begin(from), 0, "static "});
}

/* The declaration in the class is in a header. */
bool declared_elsewhere(const Source &s, size_t i, const std::vector<size_t> &found) {
  return found.size() == 1 && i > 0 && s.is(i - 1, "::");
}

/* `member = value;` in a constructor's body becomes `member(value)` in its
   initializer list, among the others in the order of the fields. */
void prefer_initializer(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || d.hint.empty()) return;
  std::vector<std::string> order;
  for (size_t at = 0, comma; (comma = d.hint.find(',', at)) != npos; at = comma + 1) {
    order.push_back(d.hint.substr(at, comma - at));
  }
  const auto rank = [&](const std::string &name) {
    return static_cast<size_t>(std::find(order.begin(), order.end(), name) - order.begin());
  };
  const size_t field = rank(q[0]);
  if (field == order.size()) return;
  size_t name = i;
  if (s.is(name, "this") && s.is(name + 1, "->")) name += 2;
  if (!s.is(name, q[0].c_str()) || !s.is(name + 1, "=") || s.is(name + 2, "{")) return;
  size_t semi = name + 2;
  while (semi < s.n && !s.is(semi, ";")) {
    if (s.is(semi, "(") || s.is(semi, "[") || s.is(semi, "{")) semi = s.close(semi);
    if (semi != npos) ++semi;
  }
  if (semi >= s.n || semi == name + 2) return;
  /* The `{` of the body the statement is directly in. */
  size_t body = i;
  for (int depth = 0; body > 0;) {
    --body;
    if (s.is(body, "}")) ++depth;
    else if (s.is(body, "{") && depth-- == 0) break;
  }
  if (body == 0 || !s.is(body, "{")) return;
  /* The initializers as written, last first: (name, opening bracket). */
  std::vector<std::pair<size_t, size_t>> written;
  size_t j = body - 1;
  while (j > 0 && (s.is(j, ")") || s.is(j, "}"))) {
    size_t open = j;
    for (int depth = 0;; --open) {
      if (s.is(open, ")") || s.is(open, "}")) ++depth;
      else if ((s.is(open, "(") || s.is(open, "{")) && --depth == 0) break;
      if (open == 0) return;
    }
    if (open < 2 || !s.word(open - 1) || !(s.is(open - 2, ",") || s.is(open - 2, ":"))) break;
    written.emplace_back(open - 1, open);
    if (s.is(open - 2, ":")) break;
    j = open - 3;
  }
  if (!written.empty() && !s.is(written.back().first - 1, ":")) return;
  /* Where there is no list, `{` follows the parameters or their qualifiers. */
  if (written.empty() && !(s.is(body - 1, ")") || s.is(body - 1, "noexcept"))) return;
  const std::string value = s.slice(name + 2, semi - 1);
  const std::string init = q[0] + "(" + value + ")";
  FixIt add;
  if (written.empty()) {
    add = {s.end(body - 1), 0, (s.lists.insert(body).second ? " : " : ", ") + init};
  } else {
    const auto same = std::find_if(written.begin(), written.end(),
                                   [&](const auto &w) { return s.is(w.first, q[0].c_str()); });
    if (same != written.end()) {
      const size_t end = s.close(same->second);
      if (end == npos) return;
      add = {s.end(same->second), s.begin(end) - s.end(same->second), value};
    } else {
      /* Before the first of a later field. */
      auto later = written.rbegin();
      while (later != written.rend() && rank(s.text(later->first)) <= field) ++later;
      if (later != written.rend() && rank(s.text(later->first)) < order.size()) {
        add = {s.begin(later->first), 0, init + ", "};
      } else {
        const size_t end = s.close(written.front().second);
        if (end == npos) return;
        add = {s.end(end), 0, ", " + init};
      }
    }
  }
  out.push_back(add);
  out.push_back({s.begin(i), s.end(semi) - s.begin(i), ""});
}

/* `for (i = 0; i < v.size(); ++i) v[i]` becomes `for (T x : v) x`, where the
   front end saw every `v[i]` and said how to declare `x`. */
void loop_convert(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const size_t bar = d.hint.find('|');
  if (bar == npos || bar == 0 || !s.is(i, "for") || !s.is(i + 1, "(")) return;
  const std::string type = d.hint.substr(0, bar);
  const size_t accesses = std::strtoul(d.hint.c_str() + bar + 1, nullptr, 10);
  const size_t close = s.close(i + 1);
  if (close == npos) return;
  std::vector<size_t> semis;
  for (size_t j = i + 2; j < close; ++j) {
    if (s.is(j, ";")) semis.push_back(j);
  }
  if (semis.size() != 2) return;
  size_t eq = i + 2;
  while (eq < semis[0] && !s.is(eq, "=")) ++eq;
  /* The index is the loop's own: one variable, declared here. */
  if (eq >= semis[0] || eq < i + 4 || !s.word(eq - 1)) return;
  for (size_t j = i + 2; j < eq; ++j) {
    if (s.is(j, ",")) return;
  }
  const std::string &index = s.text(eq - 1);
  /* `i < c.size()`, `i != c.size()` or `i < N` */
  const size_t first = semis[0] + 3, last = semis[1] - 1;
  if (first > last) return;
  size_t from = npos, to = npos; /* the container's tokens */
  std::string container, size;
  if (last >= first + 3 && s.is(last, ")") && s.is(last - 1, "(") && s.is(last - 2, "size") && s.is(last - 3, ".")) {
    from = first, to = last - 4;
    container = s.slice(from, to);
  } else if (first == last) {
    size = s.text(first);
  } else {
    return;
  }
  const size_t open = close + 1;
  size_t end = s.is(open, "{") ? s.close(open) : open;
  if (!s.is(open, "{")) {
    while (end < s.n && !s.is(end, ";")) {
      if (s.is(end, "{")) return;
      if (s.is(end, "(") || s.is(end, "[")) end = s.close(end);
      if (end != npos) ++end;
    }
  }
  if (end >= s.n) return;
  std::vector<std::pair<size_t, size_t>> uses; /* first and last token of each `c[i]` */
  for (size_t j = open; j <= end; ++j) {
    if (!s.is(j, index.c_str()) || s.is(j - 1, ".") || s.is(j - 1, "->") || s.is(j - 1, "::")) continue;
    if (!s.is(j - 1, "[") || !s.is(j + 1, "]")) return;
    size_t b = j - 2;
    if (b < open) return;
    while (b >= 2 && (s.is(b - 1, ".") || s.is(b - 1, "->") || s.is(b - 1, "::"))) b -= 2;
    const std::string base = s.slice(b, j - 2);
    if (container.empty()) {
      container = base;
      from = b, to = j - 2;
    } else if (base != container) {
      return;
    }
    uses.emplace_back(b, j + 1);
  }
  if (uses.empty() || uses.size() != accesses || container.empty()) return;
  /* A first statement that only names the element: clang-tidy takes its name. */
  std::string alias;
  if (s.is(open, "{") && uses.front().first >= open + 3) {
    const size_t at = uses.front().first;
    bool declares = s.is(at - 1, "=") && s.is(uses.front().second + 1, ";") && s.word(at - 2);
    for (size_t j = open + 1; declares && j < at - 2; ++j) declares = !(s.is(j, ";") || s.is(j, "(") || s.is(j, "="));
    if (declares && at - 2 > open + 1) alias = s.text(at - 2);
  }
  /* The name: the singular of the container's, else the index's. */
  const std::string &last_word = s.text(size.empty() ? to : from);
  std::string name = index;
  size_t head = i;
  while (head > 0 && !(enclosing(s, head).function && !enclosing(s, head - 1).function)) --head;
  const size_t top = head > 0 ? s.declaration_start(head > 1 ? head - 2 : 0) : 0;
  size_t stop = i;
  while (stop < s.n && enclosing(s, stop + 1).function) ++stop;
  const auto taken = [&](const std::string &candidate) {
    static const std::set<std::string> keywords = {"int", "char", "bool", "auto", "this", "case", "class", "new", "for",
                                                   "do", "if", "long", "short", "float", "double", "default", "operator"};
    if (keywords.count(candidate) != 0) return true;
    for (size_t j = top; j <= stop && j < s.n; ++j) {
      if (s.is(j, candidate.c_str()) && !s.is(j - 1, ".") && !s.is(j - 1, "->")) return true;
    }
    return false;
  };
  for (const std::string suffix : {"s", "s_"}) {
    if (last_word.size() > suffix.size() && ends(last_word, suffix.c_str())) {
      const std::string one = last_word.substr(0, last_word.size() - suffix.size());
      if (one == index || !taken(one)) {
        name = one;
        break;
      }
    }
  }
  std::string declared = type;
  if (!alias.empty()) {
    name = alias;
    if (!s.is(uses.front().first - 3, "&") && !s.is(uses.front().first - 3, "&&")) { /* a copy of the element */
      if (declared == "const auto & ") declared = "auto ";
      else if (declared.find('&') != npos) return;
    }
    if (!s.is(uses.front().first - 3, "&") && !s.is(uses.front().first - 3, "&&") && declared.find("auto") == npos) {
      declared = s.slice(open + 1, uses.front().first - 3) + " "; /* as the variable had it */
    }
    size_t rest = s.end(uses.front().second + 1);
    while (rest < s.buf.text.size() && std::isspace(static_cast<unsigned char>(s.buf.text[rest]))) ++rest;
    out.push_back({s.begin(open + 1), rest - s.begin(open + 1), ""});
    uses.erase(uses.begin());
  }
  out.push_back({s.begin(i + 1), s.end(close) - s.begin(i + 1), "(" + declared + name + " : " + container + ")"});
  for (const auto &use : uses) out.push_back({s.begin(use.first), s.end(use.second) - s.begin(use.first), name});
}

void member_const(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto found = member_declarations(s, i);
  for (size_t f : found) {
    if (!s.is(f + 1, "(")) return;
  }
  if (declared_elsewhere(s, i, found) &&
      (d.hint.find('\t') == npos ||
       !declaration_elsewhere(d, out, [&](const Source &h, size_t j) { add_const(h, j, out); }))) {
    return;
  }
  for (size_t f : found) add_const(s, f, out);
}

void member_static(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto found = member_declarations(s, i);
  for (size_t f : found) {
    if (!s.is(f + 1, "(")) return;
  }
  if (declared_elsewhere(s, i, found)) {
    if (d.hint.find('\t') == npos || !declaration_elsewhere(d, out, [&](const Source &h, size_t j) {
          drop_const(h, j, out);
          add_static(h, j, out);
        })) {
      return;
    }
    for (size_t f : found) drop_const(s, f, out);
    return;
  }
  for (size_t f : found) drop_const(s, f, out);
  add_static(s, found.back(), out);
}

std::string literal_type(const std::string &text);

/* The `(` of the `std::min` or `std::max` call written from `i`, its name, and
   whether it has template arguments; npos where there is none. */
size_t min_max_call(const Source &s, size_t i, std::string &name, bool &typed) {
  if (s.is(i, "::")) ++i;
  if (!s.is(i, "std") || !s.is(i + 1, "::") || !(s.is(i + 2, "min") || s.is(i + 2, "max"))) return npos;
  name = s.text(i + 2);
  size_t j = i + 3;
  typed = s.is(j, "<");
  if (typed) {
    j = s.angle(j);
    if (j == npos) return npos;
    ++j;
  }
  return s.is(j, "(") ? j : npos;
}

/* `std::max(a, std::max(b, c))` becomes `std::max({a, b, c})`; a value that is
   not of the type the calls compare in is cast to it. */
void min_max_list(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  std::string name;
  bool typed = false;
  const size_t open = min_max_call(s, i, name, typed);
  const size_t close = open == npos ? npos : s.close(open);
  if (close == npos) return;
  Fixes edits;
  std::vector<std::pair<size_t, size_t>> leaves;
  bool casts = typed, sound = true;
  const auto drop = [&](size_t from, size_t to) { edits.push_back({s.begin(from), s.end(to) - s.begin(from), ""}); };
  std::function<void(size_t, size_t, int)> flatten = [&](size_t from, size_t to, int depth) {
    std::string inner;
    bool explicit_type = false;
    const size_t at = min_max_call(s, from, inner, explicit_type);
    if (at == npos || inner != name || s.close(at) != to || depth > 8) {
      leaves.emplace_back(from, to);
      return;
    }
    const auto args = elements(s, at, to);
    const bool list = args.size() == 1 && s.is(args[0].first, "{") && s.close(args[0].first) == args[0].second;
    if (!list && args.size() != 2) {
      sound = false; /* a comparator */
      return;
    }
    casts |= explicit_type;
    drop(from, at);
    drop(to, to);
    if (list) {
      drop(args[0].first, args[0].first);
      drop(args[0].second, args[0].second);
      for (const auto &e : elements(s, args[0].first, args[0].second)) flatten(e.first, e.second, depth + 1);
    } else {
      for (const auto &a : args) flatten(a.first, a.second, depth + 1);
    }
  };
  auto args = elements(s, open, close);
  const bool list = args.size() == 1 && s.is(args[0].first, "{") && s.close(args[0].first) == args[0].second;
  if (list) {
    args = elements(s, args[0].first, args[0].second);
  } else if (args.size() != 2) {
    return;
  }
  for (const auto &a : args) flatten(a.first, a.second, 0);
  if (!sound || leaves.empty()) return;
  if (casts) {
    const size_t bar = d.hint.find('|');
    if (bar == npos || d.hint.size() - bar - 1 != leaves.size()) return;
    const std::string type = d.hint.substr(0, bar);
    for (size_t k = 0; k < leaves.size(); ++k) {
      const auto [from, to] = leaves[k];
      const bool number = from == to && s.t[from].kind == EDG_TOK_NUMBER;
      if (number ? literal_type(s.text(from)) == type : d.hint[bar + 1 + k] == '0') continue;
      edits.push_back({s.begin(from), 0, "static_cast<" + type + ">("});
      edits.push_back({s.end(to), 0, ")"});
    }
  }
  if (!list) {
    out.push_back({s.begin(args.front().first), 0, "{"});
    out.push_back({s.begin(close), 0, "}"});
  }
  out.insert(out.end(), edits.begin(), edits.end());
  include(s, "<algorithm>", out);
}

/* The canonical type of the number written as `text`. */
std::string literal_type(const std::string &text) {
  const bool hex = text.size() > 1 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
  const char last = static_cast<char>(std::tolower(static_cast<unsigned char>(text.back())));
  if (text.find('.') != npos || (!hex && text.find_first_of("eE") != npos)) {
    return last == 'f' ? "float" : last == 'l' ? "long double" : "double";
  }
  std::string suffix;
  for (size_t j = text.size(); j > 0 && std::strchr("uUlLzZ", text[j - 1]) != nullptr; --j) {
    suffix += static_cast<char>(std::tolower(static_cast<unsigned char>(text[j - 1])));
  }
  if (suffix.empty()) return "int";
  const size_t longs = std::count(suffix.begin(), suffix.end(), 'l');
  const std::string base = suffix.find('z') != npos || longs == 1 ? "long" : longs == 2 ? "long long" : "int";
  return suffix.find('u') != npos ? "unsigned " + base : base;
}

/* The template argument `std::min` needs for the operands [i + 2, op) and
   (op, close); false where it cannot be told. */
bool min_max_type(const Source &s, size_t i, size_t op, size_t close, const std::string &hint, std::string &type) {
  type.clear();
  if (hint == "=") return true;
  const size_t bar = hint.find('|');
  if (bar == npos) {
    type = hint;
    return true;
  }
  const bool first = hint[bar + 1] == '1';
  size_t k = first ? i + 2 : op + 1;
  const size_t end = first ? op : close;
  if (s.is(k, "-")) ++k;
  if (k + 1 != end) return false;
  if (s.t[k].kind == EDG_TOK_NUMBER) {
    if (literal_type(s.text(k)) != hint.substr(bar + 3)) type = hint.substr(0, bar);
    return true;
  }
  if (!s.word(k)) return false;
  /* A named constant: no argument where its declaration writes the other
     operand's type, `const std::size_t n = 45;`. */
  type = hint.substr(0, bar);
  std::string other = type.substr(1, type.size() - 2);
  other = other.substr(other.find_last_of(": ") + 1);
  for (size_t d = i; d-- > 1;) {
    if (s.text(d) != s.text(k) || !(s.is(d + 1, "=") || s.is(d + 1, "{"))) continue;
    if (s.text(d - 1) == other) type.clear();
    break;
  }
  return true;
}

void std_min_max(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.hint.empty() || !s.is(i + 1, "(")) return;
  const size_t close = s.close(i + 1);
  if (close == npos) return;
  const bool braced = s.is(close + 1, "{");
  const size_t body = close + (braced ? 2 : 1);
  const auto spells = [&](size_t at, size_t from, size_t to) {
    for (size_t k = 0; k < to - from; ++k) {
      if (s.text(at + k) != s.text(from + k)) return false;
    }
    return true;
  };
  for (size_t op = i + 3; op + 1 < close; ++op) {
    if (!(s.is(op, "<") || s.is(op, ">") || s.is(op, "<=") || s.is(op, ">="))) continue;
    for (int side = 1; side <= 2; ++side) {
      const size_t lf = side == 1 ? i + 2 : op + 1, lt = side == 1 ? op : close;
      const size_t rf = side == 1 ? op + 1 : i + 2, rt = side == 1 ? close : op;
      const size_t eq = body + (lt - lf), semi = eq + 1 + (rt - rf);
      if (!(spells(body, lf, lt) && s.is(eq, "=") && spells(eq + 1, rf, rt) && s.is(semi, ";"))) continue;
      if (braced && !s.is(semi + 1, "}")) return;
      const size_t end = semi + (braced ? 1 : 0);
      const std::string left = s.slice(i + 2, op - 1), right = s.slice(op + 1, close - 1);
      const bool max = (s.text(op)[0] == '<') == (side == 1);
      std::string type;
      if (!min_max_type(s, i, op, close, d.hint, type)) return;
      if (!type.empty()) type = "<" + std_spelling(s, type.substr(1, type.size() - 2)) + ">";
      out.push_back({s.begin(i), s.end(end) - s.begin(i),
                     (side == 1 ? left : right) + " = std::" + (max ? "max" : "min") + type + "(" + left + ", " + right +
                         ");"});
      if (!s.block.has("<algorithm>") && s.includes.insert("algorithm").second) {
        const auto at = s.block.inserted("<algorithm>", s.google);
        out.push_back({at.first, 0, at.second});
      }
      return;
    }
  }
}

/* The opening bracket the closing one at `c` matches. */
size_t opening(const Source &s, size_t c) {
  int depth = 0;
  for (size_t j = c + 1; j-- > 0;) {
    if (s.is(j, ")") || s.is(j, "]") || s.is(j, "}")) {
      ++depth;
    } else if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      if (--depth == 0) return j;
    }
  }
  return npos;
}

/* `reserve` before the loop that fills the vector named at `i`. */
void reserve_vector(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (i == 0) return;
  const size_t close = s.is(i - 1, "{") && i > 1 ? i - 2 : i - 1;
  if (!s.is(close, ")")) return;
  const size_t open = opening(s, close);
  if (open == npos || open == 0 || !s.is(open - 1, "for")) return;
  const size_t loop = open - 1;
  if (loop == 0 || !(s.is(loop - 1, ";") || s.is(loop - 1, "{") || s.is(loop - 1, "}"))) return;
  size_t first = npos, second = npos, colon = npos;
  int depth = 0;
  for (size_t k = open + 1; k < close; ++k) {
    if (s.is(k, "(") || s.is(k, "{") || s.is(k, "[")) ++depth;
    else if (s.is(k, ")") || s.is(k, "}") || s.is(k, "]")) --depth;
    else if (depth == 0 && s.is(k, ";")) (first == npos ? first : second) = k;
    else if (depth == 0 && s.is(k, ":")) colon = k;
  }
  std::string size;
  if (second != npos) {
    if (!(s.is(first + 2, "<") && first + 3 < second)) return;
    /* `v < n && ...` has no one bound. */
    int nested = 0;
    for (size_t k = first + 3; k < second; ++k) {
      if (s.is(k, "(") || s.is(k, "[")) ++nested;
      else if (s.is(k, ")") || s.is(k, "]")) --nested;
      if (nested == 0 && (s.is(k, "&&") || s.is(k, "||") || s.is(k, "?") || s.is(k, ","))) return;
      if (s.is(k, s.text(first + 1).c_str())) return;
    }
    size = s.slice(first + 3, second - 1);
  } else {
    /* Only a range that is a name: a call's result may have no `size`. */
    if (colon == npos) return;
    for (size_t k = colon + 1; k < close; k += 2) {
      if (!s.word(k) || !(k + 1 == close || s.is(k + 1, ".") || s.is(k + 1, "->") || s.is(k + 1, "::"))) return;
    }
    size = s.slice(colon + 1, close - 1) + ".size()";
  }
  out.push_back({s.begin(loop), 0, s.text(i) + ".reserve(" + size + ");\n"});
}

/* `if (a) { if (b) x; }` as one `if ((a) && (b)) x;`. */
void merge_nested_if(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i + 1, "(")) return;
  /* A condition that declares, or has an init-statement, cannot be joined. */
  const auto plain = [&](size_t open, size_t close) {
    int depth = 0;
    for (size_t k = open + 1; k < close; ++k) {
      if (s.is(k, "(") || s.is(k, "[")) ++depth;
      else if (s.is(k, ")") || s.is(k, "]")) --depth;
      else if (s.is(k, ";") || (depth == 0 && (s.is(k, "=") || s.is(k, "{") || (s.word(k) && s.word(k + 1))))) return false;
    }
    return true;
  };
  const size_t first = s.close(i + 1);
  if (first == npos) return;
  /* `if (T v = x) if (y)` keeps the declaration and tests `v` after it. */
  std::string declared;
  if (!plain(i + 1, first)) {
    int depth = 0;
    for (size_t k = i + 2; k < first; ++k) {
      if (s.is(k, "(") || s.is(k, "[") || s.is(k, "{")) ++depth;
      else if (s.is(k, ")") || s.is(k, "]") || s.is(k, "}")) --depth;
      else if (depth == 0 && s.is(k, ";")) return;
      else if (depth == 0 && declared.empty() && s.is(k, "=") && k > i + 3 && s.word(k - 1)) declared = s.text(k - 1);
    }
    if (declared.empty()) return;
  }
  std::string joined = declared.empty() ? "(" + s.slice(i + 2, first - 1) + ")"
                                        : s.slice(i + 2, first - 1) + "; " + declared + " && ";
  Fixes removed;
  size_t close = first;
  for (;;) {
    const bool braced = s.is(close + 1, "{");
    const size_t inner = close + (braced ? 2 : 1);
    if (!s.is(inner, "if") || !s.is(inner + 1, "(")) break;
    const size_t c = s.close(inner + 1);
    if (c == npos || c + 1 >= s.n || !plain(inner + 1, c)) break;
    const size_t end = s.is(c + 1, "{") ? s.close(c + 1) : find_statement_end(s.t, c + 1);
    if (end == npos || s.is(end + 1, "else")) break;
    if (braced) {
      const size_t brace = s.close(close + 1);
      if (brace == npos || brace != end + 1) break;
      removed.push_back({s.begin(close + 1), 1, ""});
      removed.push_back({s.begin(brace), 1, ""});
    }
    removed.push_back({s.begin(inner), s.begin(c + 1) - s.begin(inner), ""});
    joined += (declared.empty() || close != first ? " && (" : "(") + s.slice(inner + 2, c - 1) + ")";
    close = c;
  }
  if (close == first) return;
  out.push_back({s.begin(i + 2), s.begin(first) - s.begin(i + 2), joined});
  out.insert(out.end(), removed.begin(), removed.end());
}

/* `using V = ns::V;` -> `using ns::V;` */
void qualified_alias(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i + 1, "=")) return;
  out.push_back({s.begin(i), s.begin(i + 1) - s.begin(i), ""});
  out.push_back({s.begin(i + 1), s.begin(i + 2) - s.begin(i + 1), ""});
}

/* `T x{};` for a record, `{}` on the members a constructor leaves out. */
bool enclosing_class(const Source &s, size_t i, size_t &keyword, size_t &open);

/* A literal zero that only the types show to be a pointer: the token pass had no fix for it. */
void null_literal(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const std::string &zero = s.text(i);
  if (!zero.empty() && zero[0] == '0' && zero.find_first_not_of("uUlL", 1) == std::string::npos) {
    out.push_back({s.begin(i), s.t[i].len, "nullptr"});
  }
}

void member_init(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const bool assign = option_bool(d.check, "UseAssignment", false);
  /* The initializer goes behind the declarator that names `at`: `{}`, or with
     UseAssignment `= zero` for a scalar. */
  const auto initialize = [&](size_t at, const std::string &zero) {
    size_t e = at;
    while (s.is(e + 1, "[")) {
      e = s.close(e + 1);
      if (e == npos) return;
    }
    const bool array = e != at;
    if (s.is(e + 1, ":") && e + 2 < s.n) e += 2; /* a bit-field's width */
    if (s.is(e + 1, ";") || s.is(e + 1, ",")) {
      out.push_back({s.end(e), 0, assign && !array && zero != "{}" && !zero.empty() ? " = " + zero : "{}"});
    }
  };
  if (starts(d.message, "uninitialized record type: ")) {
    const auto q = quoted(d.message);
    const size_t at = q.empty() ? npos : named(s, i, q[0]);
    if (at != npos) initialize(at, "{}");
    return;
  }
  const size_t list = d.message.find("these fields: ");
  size_t keyword = i;
  while (keyword > 1 && s.is(keyword - 1, "::")) keyword -= 2;
  if (list == npos || keyword == 0) return;
  const bool head = s.is(keyword - 1, "struct") || s.is(keyword - 1, "class");
  /* Reported at a constructor: the class is the one around it, or the one it names. */
  size_t body = npos, around;
  if (!head) {
    size_t k;
    if (!s.is(i - 1, "::") && s.is(i + 1, "(") && enclosing_class(s, i, around, k)) {
      body = k;
    } else {
      for (size_t c = 0; c + 2 < s.n && body == npos; ++c) {
        if (!(s.is(c, "struct") || s.is(c, "class")) || !s.is(c + 1, s.text(i).c_str())) continue;
        for (size_t j = c + 2; j < s.n && !s.is(j, ";"); ++j) {
          if (s.is(j, "{")) {
            body = j;
            break;
          }
        }
      }
    }
    if (body == npos) return;
  }
  /* clang-tidy leaves an enumeration as it is. */
  std::unordered_set<std::string> enums;
  for (size_t k = 0; k + 2 < s.n; ++k) {
    if (s.is(k, "enum")) enums.insert(s.text(s.is(k + 1, "class") || s.is(k + 1, "struct") ? k + 2 : k + 1));
  }
  size_t open = body == npos ? i + 1 : body;
  while (open < s.n && !s.is(open, "{") && !s.is(open, ";")) ++open;
  const size_t close = s.is(open, "{") ? s.close(open) : npos;
  if (close == npos) return;
  /* The fields of the message, and the zeros of the hint in the same order. */
  std::unordered_map<std::string, std::string> fields;
  for (size_t from = list + 14, hint = 0; from < d.message.size();) {
    const size_t to = std::min(d.message.find(", ", from), d.message.size());
    const size_t semi = d.hint.find(';', hint);
    fields[d.message.substr(from, to - from)] = semi == npos ? "" : d.hint.substr(hint, semi - hint);
    hint = semi == npos ? d.hint.size() : semi + 1;
    from = to + 2;
  }
  int parens = 0;
  for (size_t k = open + 1; k < close; ++k) {
    if (s.is(k, "{")) {
      /* A function's body, or a class declared inside. */
      const size_t e = s.close(k);
      if (e == npos) return;
      k = e;
    } else if (parens == 0 && s.is(k, "(") && s.is(k + 1, "*") && s.word(k + 2) && fields.count(s.text(k + 2)) &&
               s.is(k + 3, ")") && s.is(k + 4, "(")) {
      const size_t e = s.close(k + 4);
      const std::string zero = fields[s.text(k + 2)];
      if (e != npos && s.is(e + 1, ";")) out.push_back({s.end(e), 0, assign && zero == "nullptr" ? " = nullptr" : "{}"});
      k = k + 3;
    } else if (s.is(k, "(")) {
      ++parens;
    } else if (s.is(k, ")")) {
      --parens;
    } else if (parens == 0 && s.word(k) && fields.count(s.text(k)) &&
               (s.is(k + 1, ";") || s.is(k + 1, ",") || s.is(k + 1, "[") || s.is(k + 1, ":"))) {
      /* The type heads the declaration. */
      size_t from = k;
      while (from > open + 1 && !(s.is(from - 1, ";") || s.is(from - 1, "{") || s.is(from - 1, "}") || s.is(from - 1, ":"))) --from;
      if (!enums.count(s.text(from))) initialize(k, fields[s.text(k)]);
    }
  }
}

/* `obj.member` as `Class::member`. */
void static_through_instance(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const size_t bar = d.hint.find('|');
  if (bar == std::string::npos) return;
  const std::string member = d.hint.substr(bar + 1);
  /* A longer qualifier than NameSpecifierNestingThreshold is not written. */
  long long levels = 0;
  for (size_t k = 0, angles = 0; k + 1 < bar; ++k) {
    if (d.hint[k] == '<') ++angles;
    else if (d.hint[k] == '>' && angles > 0) --angles;
    else if (angles == 0 && d.hint[k] == ':' && d.hint[k + 1] == ':') ++levels, ++k;
  }
  if (levels > option_int("readability-static-accessed-through-instance", "NameSpecifierNestingThreshold", 3)) return;
  int depth = 0;
  for (size_t k = i; k + 1 < s.n; ++k) {
    if (s.is(k, "(") || s.is(k, "[")) {
      /* A call may do something: that object is not dropped. */
      if (s.is(k, "(") && k > i && (s.word(k - 1) || s.is(k - 1, ">") || s.is(k - 1, ")"))) return;
      ++depth;
    } else if (s.is(k, ")") || s.is(k, "]")) {
      --depth;
    } else if (s.is(k, "++") || s.is(k, "--") || s.is(k, "=") || s.is(k, ";")) {
      return;
    } else if ((s.is(k, ".") || s.is(k, "->")) && s.is(k + 1, member.c_str())) {
      out.push_back({s.begin(i), s.begin(k + 1) - s.begin(i), d.hint.substr(0, bar)});
      return;
    }
  }
}

/* The identifiers of `text` outside comments and literals, directives included. */
std::vector<std::pair<size_t, size_t>> identifiers(const std::string &text) {
  std::vector<std::pair<size_t, size_t>> out;
  const size_t n = text.size();
  const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
  for (size_t p = 0; p < n;) {
    const char c = text[p];
    if (text.compare(p, 2, "//") == 0) {
      p = std::min(text.find('\n', p), n);
    } else if (text.compare(p, 2, "/*") == 0) {
      const size_t e = text.find("*/", p + 2);
      p = e == npos ? n : e + 2;
    } else if (c == '"' && p > 0 && text[p - 1] == 'R') {
      const size_t open = text.find('(', p);
      if (open == npos) break;
      const size_t e = text.find(")" + text.substr(p + 1, open - p - 1) + "\"", open);
      p = e == npos ? n : e + (open - p) + 1;
    } else if (c == '"' || c == '\'') {
      for (++p; p < n && text[p] != c && text[p] != '\n'; ++p) {
        if (text[p] == '\\') ++p;
      }
      ++p;
    } else if (std::isdigit(static_cast<unsigned char>(c))) {
      while (p < n && (part(text[p]) || text[p] == '.' || text[p] == '\'')) ++p;
    } else if (part(c)) {
      const size_t from = p;
      while (p < n && part(text[p])) ++p;
      out.push_back({from, p - from});
    } else {
      ++p;
    }
  }
  return out;
}

/* Renames a reserved identifier the way clang-tidy does, where every use of the
   name can be taken for the declaration's. */
void reserved_name(const Source &s, size_t, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || d.message.find("cannot be fixed") != npos) return;
  const std::string &old = q[0];
  const size_t at = s.buf.offset_of(d.line, d.col);
  std::string name;
  for (char c : old) {
    if (c != '_' || name.empty() || name.back() != '_') name += c;
  }
  const auto strip = [&]() { name.erase(0, name.find_first_not_of('_')); };
  if (name.size() > 1 && name[0] == '_' && std::isupper(static_cast<unsigned char>(name[1]))) strip();
  /* Where it is declared: a macro's name, and what no brace encloses, is global. */
  const size_t i = s.at(at);
  bool global = true, member = false;
  if (i != npos) {
    if (i > 0 && s.is(i - 1, "::")) return; /* declared elsewhere too */
    std::vector<size_t> open;
    int parens = 0;
    for (size_t k = 0; k < i; ++k) {
      if (s.is(k, "{")) open.push_back(k);
      else if (s.is(k, "}") && !open.empty()) open.pop_back();
      else if (s.is(k, "(")) ++parens;
      else if (s.is(k, ")")) --parens;
    }
    global = open.empty() && parens == 0;
    /* What `std` declares is the library's, and so its users'. */
    for (size_t k : open) {
      if (k > 1 && s.is(k - 1, "std") && s.is(k - 2, "namespace")) return;
    }
    for (size_t k = open.empty() ? 0 : open.back(); !open.empty() && k-- > 0;) {
      if (s.is(k, ";") || s.is(k, "{") || s.is(k, "}")) break;
      if (s.is(k, "class") || s.is(k, "struct") || s.is(k, "union")) member = true;
    }
    /* A use before the declaration names one a header made. */
    for (size_t k = 0; !member && k < i; ++k) {
      if (s.is(k, old.c_str())) return;
    }
  }
  if (global && !name.empty() && name[0] == '_') strip();
  if (name.empty() || name == old || std::isdigit(static_cast<unsigned char>(name[0]))) return;
  static const std::unordered_set<std::string> keywords = {
      "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch", "char", "class", "compl", "concept",
      "const", "continue", "decltype", "default", "delete", "do", "double", "else", "enum", "explicit", "export",
      "extern", "false", "float", "for", "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new",
      "noexcept", "not", "nullptr", "operator", "or", "private", "protected", "public", "register", "requires",
      "restrict", "return", "short", "signed", "sizeof", "static", "struct", "switch", "template", "this", "throw",
      "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void", "volatile",
      "while", "xor", "NULL", "EOF", "errno", "assert", "offsetof", "stdin", "stdout", "stderr"};
  if (keywords.count(name)) return;
  Fixes renamed;
  for (const auto &id : identifiers(s.buf.text)) {
    if (s.buf.text.compare(id.first, id.second, name) == 0) return; /* taken */
    if (s.buf.text.compare(id.first, id.second, old) != 0) continue;
    /* `x.name` is some class's member. */
    const size_t k = s.at(id.first);
    if (!member && k != npos && k > 0 && (s.is(k - 1, ".") || s.is(k - 1, "->"))) continue;
    renamed.push_back({id.first, id.second, name});
  }
  out.insert(out.end(), renamed.begin(), renamed.end());
}

/* `#include <name>` once, unless the file has it. */
void include(const Source &s, const char *name, Fixes &out) {
  if (s.block.has(name) || !s.includes.insert(name).second) return;
  const auto at = s.block.inserted(name, s.google);
  out.push_back({at.first, 0, at.second});
}

/* `fopen(p, "r")` with the close-on-exec mode. */
void cloexec_mode(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.t[i].kind != EDG_TOK_STRING) return;
  const std::string &mode = s.text(i);
  if (mode.size() < 2 || mode.back() != '"') return;
  out.push_back({s.begin(i), mode.size(), mode.substr(0, mode.size() - 1) + "e\""});
}

/* The finding is just past the flags. */
void cloexec_flag(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, ",") || s.is(i, ")")) out.push_back({s.begin(i), 0, " | O_CLOEXEC"});
}

void cloexec_pipe(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "pipe") || !s.is(i + 1, "(")) return;
  const size_t c = s.close(i + 1);
  if (c == npos || c == i + 2) return;
  out.push_back({s.begin(i), s.end(c) - s.begin(i), "pipe2(" + s.slice(i + 2, c - 1) + ", O_CLOEXEC)"});
}

void string_compare(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("without explicitly comparing") == npos) return;
  size_t open = i;
  while (open < s.n && open < i + 3 && !s.is(open, "(")) ++open;
  const size_t c = s.is(open, "(") ? s.close(open) : npos;
  if (c == npos) return;
  if (i > 0 && s.is(i - 1, "!")) {
    out.push_back({s.begin(i - 1), 1, ""});
    out.push_back({s.end(c), 0, " == 0"});
  } else {
    out.push_back({s.end(c), 0, " != 0"});
  }
}

/* A declaration of its own that only repeats an earlier one. */
void redundant_declaration(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const size_t from = s.declaration_start(i);
  if (from >= s.n || (from > 0 && !(s.is(from - 1, ";") || s.is(from - 1, "{") || s.is(from - 1, "}")))) return;
  int depth = 0;
  for (size_t k = from; k < s.n; ++k) {
    if (s.is(k, "(") || s.is(k, "[") || s.is(k, "<")) ++depth;
    else if (s.is(k, ")") || s.is(k, "]") || s.is(k, ">")) --depth;
    else if (s.is(k, ">>")) depth -= 2;
    else if (s.is(k, "{") || (depth == 0 && s.is(k, ","))) return;
    else if (s.is(k, ";")) {
      out.push_back({s.begin(from), s.end(k) - s.begin(from), ""});
      return;
    }
  }
}

/* FixMode: `v[i]`, `p->operator[](i)` as `v.at(i)` or `gsl::at(v, i)`. */
size_t opening(const Source &s, size_t c);

void unchecked_access(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const bool at = d.message.find("alternative 'at()'") != npos;
  const bool function = d.message.find("use safe function '") != npos;
  if (!at && !function) return;
  std::string name;
  if (function) {
    const size_t from = d.message.find("use safe function '") + 19;
    name = d.message.substr(from, d.message.find("()", from) - from);
  }
  size_t first = i, open = i, close = npos; /* the object, the bracket or parenthesis, its match */
  std::string object;
  if (s.is(i, "[")) {
    /* Back over the object: names, members, and the brackets after them. */
    while (first > 0) {
      const size_t j = first - 1;
      if (s.is(j, "]") || s.is(j, ")")) {
        const size_t o = opening(s, j);
        if (o == npos) return;
        first = o;
        /* `(*p)` is the whole object; a call or a subscript goes on. */
        if (first == 0 || !(s.word(first - 1) || s.is(first - 1, "]") || s.is(first - 1, ")"))) break;
      } else if (s.word(j)) {
        first = j;
        if (first == 0 || !(s.is(first - 1, ".") || s.is(first - 1, "->") || s.is(first - 1, "::"))) break;
        --first;
      } else {
        break;
      }
    }
    if (first == i) return;
    close = s.close(i);
    if (close == npos) return;
    if (at) {
      out.push_back({s.begin(i), 1, ".at("});
    } else {
      out.push_back({s.begin(first), 0, name + "("});
      out.push_back({s.begin(i), 1, close == i + 1 ? "" : ", "});
    }
  } else {
    size_t word = i;
    while (word + 3 < s.n && !(s.is(word, "operator") && s.is(word + 1, "[") && s.is(word + 2, "]"))) ++word;
    if (word + 3 >= s.n || word < i + 2 || !s.is(word + 3, "(") || (!s.is(word - 1, ".") && !s.is(word - 1, "->"))) return;
    open = word + 3;
    close = s.close(open);
    if (close == npos) return;
    if (at) {
      out.push_back({s.begin(word), s.end(word + 2) - s.begin(word), "at"});
      return;
    }
    out.push_back({s.begin(i), 0, name + "(" + (s.is(word - 1, "->") ? "*" : "")});
    out.push_back({s.begin(word - 1), s.end(open) - s.begin(word - 1), close == open + 1 ? "" : ", "});
  }
  /* More than one argument is left as it is. */
  for (size_t j = open + 1; j < close; ++j) {
    if (s.is(j, "(") || s.is(j, "[") || s.is(j, "{")) {
      j = s.close(j);
      if (j == npos) break;
    } else if (s.is(j, ",")) {
      out.clear();
      return;
    }
  }
  out.push_back({s.begin(close), 1, ")"});
}

/* The variable at `i` handed on for the last time. */
void use_std_move(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !s.is(i, q[0].c_str()) || s.is(i + 1, ".") || s.is(i + 1, "->") || s.is(i + 1, "[") ||
      s.is(i + 1, "(")) {
    return;
  }
  out.push_back({s.begin(i), s.t[i].len, "std::move(" + s.text(i) + ")"});
}

/* `unique_ptr<T> p(new T(args))`, `p.reset(new T(args))` and the temporary
   `unique_ptr<T>(new T(args))`; make_shared's the same. */
void make_unique(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const bool shared = d.check == "modernize-make-shared";
  if (!shared && d.check != "modernize-make-unique") return;
  /* The finding is at `reset`, or at the declared name. */
  const bool reset = i > 0 && s.is(i, "reset") && s.is(i - 1, ".");
  size_t open = i + 1;
  /* A temporary: the finding is at the pointer's type. */
  bool temporary = false;
  if (!reset && !s.is(open, "(")) {
    size_t j = i;
    while (j < s.n && (s.word(j) || s.is(j, "::"))) ++j;
    if (j > i && s.is(j, "<") && s.angle(j) != npos) {
      open = s.angle(j) + 1;
      temporary = s.is(open, "(") && s.is(open + 1, "new") && s.is(open + 2, s.text(j + 1).c_str());
    }
  }
  if (!s.is(open, "(") || !s.is(open + 1, "new")) return;
  const size_t end = s.close(open);
  /* The type `new` makes: a name, with its template arguments. */
  size_t k = open + 2;
  while (k < s.n && (s.word(k) || s.is(k, "::"))) {
    ++k;
    if (s.is(k, "<")) {
      const size_t c = s.angle(k);
      if (c == npos) return;
      k = c + 1;
    }
  }
  if (end == npos || k == open + 2 || !(k == end || (s.is(k, "(") && s.close(k) == end - 1))) return;
  const std::string type = s.slice(open + 2, k - 1);
  if (!reset && !temporary) {
    /* The pointer's own type has to be the one made. */
    if (!(i > 2 && (s.is(i - 1, ">") || s.is(i - 1, ">>")))) return;
    size_t less = i - 1;
    for (int depth = 0; less > 0; --less) {
      if (s.is(less, ">")) ++depth;
      else if (s.is(less, ">>")) depth += 2;
      else if (s.is(less, "<") && --depth == 0) break;
    }
    if (less == 0 || !s.is(less - 1, shared ? "shared_ptr" : "unique_ptr")) return;
    std::string held = s.slice(less + 1, i - 1);
    held.pop_back(); /* the pointer's own `>`, alone or half of `>>` */
    while (!held.empty() && held.back() == ' ') held.pop_back();
    if (held != type) return;
  }
  const std::string made = option_string(d.check, "MakeSmartPtrFunction", shared ? "std::make_shared" : "std::make_unique") + "<" + type + ">";
  if (reset) {
    out.push_back({s.begin(i - 1), s.end(i) - s.begin(i - 1), " = " + made});
  } else if (temporary) {
    out.push_back({s.begin(i), s.begin(open) - s.begin(i), made});
  } else {
    out.push_back({s.begin(i), s.t[i].len, s.text(i) + " = " + made});
  }
  if (k == end || k + 1 == s.close(k)) {
    /* `new T` and `new T()` leave nothing between the parentheses. */
    out.push_back({s.begin(open + 1), s.end(end - 1) - s.begin(open + 1), ""});
  } else {
    out.push_back({s.begin(open + 1), s.end(k) - s.begin(open + 1), ""});
    out.push_back({s.begin(end - 1), s.t[end - 1].len, ""});
  }
  std::string header = option_string(d.check, "MakeSmartPtrFunctionHeader", "<memory>");
  if (header.empty()) return;
  if (header[0] != '<') header = "\"" + header + "\"";
  include(s, header.c_str(), out);
}

/* `} else if` after a branch that leaves: the `else` goes. */
void else_after_return(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "else") || i == 0) return;
  /* `if (c) continue; else x++;` in a block: the word goes. */
  if (s.is(i - 1, ";") && !s.is(i + 1, "{") && !s.is(i + 1, "if")) {
    for (size_t k = i - 1; k-- > 1;) {
      if (!s.is(k, "if")) continue;
      if ((s.is(k - 1, "{") || s.is(k - 1, ";") || s.is(k - 1, "}")) && find_statement_end(s.t, i + 1) != npos &&
          !(s.word(i + 1) && s.word(i + 2))) {
        out.push_back({s.begin(i), s.begin(i + 1) - s.begin(i), ""});
      }
      return;
    }
    return;
  }
  if (!s.is(i + 1, "if") || !s.is(i - 1, "}")) return;
  /* A condition may declare a name the later branches use. */
  int depth = 0;
  for (size_t k = i; k-- > 0;) {
    if (s.is(k, "}")) {
      ++depth;
    } else if (s.is(k, "{")) {
      if (depth-- == 0) break;
    } else if (depth == 0 && s.is(k, "if") && s.is(k + 1, "(")) {
      const size_t c = s.close(k + 1);
      for (size_t j = k + 2; c != npos && j < c; ++j) {
        if (s.is(j, "=") || s.is(j, ";") || s.is(j, "{") || (s.word(j) && s.word(j + 1))) return;
      }
    }
  }
  out.push_back({s.begin(i), s.begin(i + 1) - s.begin(i), ""});
}

/* `s.find(x) == 0` as `absl::StartsWith(s, x)`, `!= npos` as StrContains. */
void abseil_find(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const size_t e = s.binary_end(i, Source::precedence("=="));
  if (e == npos) return;
  /* The two sides of the comparison. */
  size_t op = npos;
  for (size_t k = i; k <= e && op == npos; ++k) {
    if (s.is(k, "(") || s.is(k, "[") || s.is(k, "{")) {
      k = s.close(k);
      if (k == npos) return;
    } else if (s.is(k, "==") || s.is(k, "!=")) {
      op = k;
    }
  }
  if (op == npos || op == i || op == e) return;
  for (std::pair<size_t, size_t> side : {std::make_pair(i, op - 1), std::make_pair(op + 1, e)}) {
    size_t a = side.first, b = side.second;
    while (a < b && s.is(a, "(") && s.close(a) == b) ++a, --b;
    if (!s.is(b, ")")) continue;
    for (size_t open = a + 2; open < b; ++open) {
      if (!s.is(open, "(") || s.close(open) != b || !(s.is(open - 1, "find") || s.is(open - 1, "rfind")) ||
          !s.is(open - 2, ".") || open < a + 3) {
        continue;
      }
      size_t first = open + 1, last = first;
      while (last < b && !s.is(last, ",")) {
        if (s.is(last, "(") || s.is(last, "[") || s.is(last, "{")) {
          last = s.close(last);
          if (last == npos) return;
        }
        ++last;
      }
      if (last == first) return;
      --last;
      while (first < last && s.is(first, "(") && s.close(first) == last) ++first, --last;
      std::string text = starts(d.message, "use !") ? "!" : "";
      text += d.check == "abseil-string-find-startswith" ? "absl::StartsWith(" : "absl::StrContains(";
      text += s.slice(a, open - 3) + ", " + s.slice(first, last) + ")";
      out.push_back({s.begin(i), s.end(e) - s.begin(i), text});
      std::string header = option_string(d.check, "AbseilStringsMatchHeader", "absl/strings/match.h");
      if (header.empty() || header[0] != '<') header = "\"" + header + "\"";
      include(s, header.c_str(), out);
      return;
    }
  }
}

/* An auto_ptr copied from: `std::move` around it. */
void move_from_auto_ptr(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!starts(d.message, "use std::move")) return;
  const size_t e = s.unary_end(i);
  if (e == npos) return;
  out.push_back({s.begin(i), 0, "std::move("});
  out.push_back({s.end(e), 0, ")"});
  include(s, "<utility>", out);
}

/* `std::random_shuffle(a, b[, rng])` as std::shuffle with a std::mt19937. */
void random_shuffle(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t name = i;
  while (name < s.n && name < i + 4 && !s.is(name, "random_shuffle")) ++name;
  if (!s.is(name, "random_shuffle") || !s.is(name + 1, "(")) return;
  const size_t close = s.close(name + 1);
  if (close == npos) return;
  std::vector<size_t> commas;
  for (size_t k = name + 2; k < close; ++k) {
    if (s.is(k, "(") || s.is(k, "[") || s.is(k, "{")) {
      k = s.close(k);
      if (k == npos) return;
    } else if (s.is(k, "<") && s.angle(k) != npos && s.angle(k) < close) {
      k = s.angle(k);
    } else if (s.is(k, ",")) {
      commas.push_back(k);
    }
  }
  if (commas.empty() || commas.size() > 2) return;
  const std::string engine = "std::mt19937(std::random_device()())";
  out.push_back({s.begin(name), s.t[name].len, "shuffle"});
  if (commas.size() == 1) {
    out.push_back({s.begin(close), 0, ", " + engine});
  } else {
    const size_t from = s.begin(commas[1] + 1);
    out.push_back({from, s.end(close - 1) - from, engine});
  }
  include(s, "<random>", out);
}

/* `a.reset(b.release())` as `a = std::move(b)`. */
void reset_release(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!s.is(i, "reset") || !s.is(i + 1, "(") || i < 2 || !(s.is(i - 1, ".") || s.is(i - 1, "->"))) return;
  const size_t close = s.close(i + 1);
  if (close == npos || close < i + 6 || !s.is(close - 1, ")") || !s.is(close - 2, "(") || !s.is(close - 3, "release") ||
      !(s.is(close - 4, ".") || s.is(close - 4, "->"))) {
    return;
  }
  /* The object before the `.` or `->`, back over its subscripts, calls and members. */
  size_t from = i - 2;
  for (;;) {
    if (s.is(from, ")") || s.is(from, "]")) {
      size_t open = from;
      while (open > 0 && s.close(--open) != from) {
      }
      if (s.close(open) != from) return;
      from = open;
      if (from > 0 && (s.word(from - 1) || s.is(from - 1, "]") || s.is(from - 1, ")"))) {
        --from;
        continue;
      }
    }
    if (from > 1 && (s.is(from - 1, ".") || s.is(from - 1, "->") || s.is(from - 1, "::"))) {
      from -= 2;
      continue;
    }
    break;
  }
  const size_t first = i + 2, last = close - 5;
  if (last < first) return;
  std::string target = s.slice(from, i - 2), source = s.slice(first, last);
  if (s.is(i - 1, "->")) target = "*" + target;
  const bool arrow = s.is(close - 4, "->");
  if (arrow) source = "*" + source;
  /* A call's result is moved from as it is. */
  bool temporary = false;
  if (!arrow && s.is(last, ")")) {
    for (size_t open = first + 1; open < last; ++open) temporary |= s.is(open, "(") && s.close(open) == last && s.word(open - 1);
  }
  if (!temporary) {
    source = "std::move(" + source + ")";
    include(s, "<utility>", out);
  }
  out.push_back({s.begin(from), s.end(close) - s.begin(from), target + " = " + source});
}

/* `a[i]` as `gsl::at(a, i)`, where a GslHeader is named. */
void constant_index(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  std::string header = option_string(d.check, "GslHeader", "");
  if (header.empty()) return;
  const size_t e = s.unary_end(i);
  size_t open = i;
  while (open < s.n && e != npos && open <= e && !s.is(open, "[")) {
    if (s.is(open, "(") && s.close(open) != npos) open = s.close(open);
    ++open;
  }
  if (e == npos || !s.is(open, "[") || open == i) return;
  size_t close = s.close(open);
  while (close != npos && s.is(close + 1, "[")) {
    open = close + 1;
    close = s.close(open);
  }
  if (close == npos) return;
  out.push_back({s.begin(i), 0, "gsl::at("});
  out.push_back({s.begin(open), s.begin(open + 1) - s.begin(open), ", "});
  out.push_back({s.begin(close), s.t[close].len, ")"});
  if (header[0] != '<') header = "\"" + header + "\"";
  include(s, header.c_str(), out);
}

/* A constant's literal or formula as the std::numbers name the message gives. */
void std_numbers(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !starts(q[0], "std::numbers::")) return;
  size_t e = i;
  /* 1/sqrt(3) is replaced as a whole, so its root is not. */
  if (q[0] == "std::numbers::sqrt3" && i >= 2 && s.is(i - 1, "/") && s.is(i - 2, "1")) return;
  if (d.message.find("to this formula") != npos) {
    e = s.is(i + 1, "/") ? s.unary_end(i + 2) : s.unary_end(i);
    if (e == npos) return;
  }
  out.push_back({s.begin(i), s.end(e) - s.begin(i), q[0]});
  include(s, "<numbers>", out);
}
#include "fixes_more.inc"

struct Rule {
  const char *check;
  void (*make)(const Source &, size_t, const Diagnostic &, Fixes &);
};

const Rule rules[] = {
    {"modernize-use-std-numbers", std_numbers},
    {"modernize-replace-auto-ptr", move_from_auto_ptr},
    {"modernize-replace-random-shuffle", random_shuffle},
    {"misc-uniqueptr-reset-release", reset_release},
    {"cppcoreguidelines-pro-bounds-constant-array-index", constant_index},
    {"abseil-string-find-startswith", abseil_find},
    {"abseil-string-find-str-contains", abseil_find},
    {"modernize-use-override", needless_virtual},
    {"android-cloexec-accept", cloexec_variant},
    {"android-cloexec-accept4", cloexec_or},
    {"android-cloexec-creat", cloexec_variant},
    {"android-cloexec-dup", cloexec_variant},
    {"android-cloexec-epoll-create", cloexec_variant},
    {"android-cloexec-epoll-create1", cloexec_or},
    {"android-cloexec-inotify-init", cloexec_variant},
    {"android-cloexec-inotify-init1", cloexec_or},
    {"android-cloexec-memfd-create", cloexec_or},
    {"android-cloexec-pipe2", cloexec_or},
    {"bugprone-bool-pointer-implicit-conversion", bool_pointer},
    {"bugprone-copy-constructor-init", base_copy},
    {"bugprone-crtp-constructor-accessibility", crtp_constructor},
    {"bugprone-inaccurate-erase", inaccurate_erase},
    {"bugprone-incorrect-enable-shared-from-this", public_shared_from_this},
    {"bugprone-misplaced-operator-in-strlen-in-alloc", strlen_operator},
    {"bugprone-misplaced-pointer-arithmetic-in-alloc", pointer_arithmetic_alloc},
    {"bugprone-move-forwarding-reference", forward_instead},
    {"bugprone-parent-virtual-call", parent_virtual_call},
    {"bugprone-posix-return", posix_compare},
    {"bugprone-redundant-branch-condition", redundant_condition},
    {"bugprone-shared-ptr-array-mismatch", array_pointer},
    {"bugprone-unique-ptr-array-mismatch", array_pointer},
    {"bugprone-string-constructor", string_arguments},
    {"bugprone-stringview-nullptr", null_view},
    {"bugprone-suspicious-memset-usage", memset_arguments},
    {"bugprone-suspicious-semicolon", stray_semicolon},
    {"bugprone-swapped-arguments", swapped_arguments},
    {"bugprone-unused-raii", name_the_object},
    {"bugprone-virtual-near-miss", near_miss},
    {"cppcoreguidelines-misleading-capture-default-by-value", capture_this},
    {"llvm-prefer-isa-or-dyn-cast-in-conditionals", prefer_isa},
    {"llvm-redundant-casting", redundant_llvm_cast},
    {"llvm-twine-local", twine_local},
    {"misc-static-assert", static_assertion},
    {"misc-unused-alias-decls", unused_alias},
    {"modernize-shrink-to-fit", shrink_to_fit},
    {"modernize-type-traits", type_trait},
    {"modernize-use-constraints", use_requires},
    {"modernize-use-designated-initializers", designators},
    {"modernize-use-equals-delete", defaulted_delete},
    {"modernize-use-transparent-functors", transparent_functor},
    {"performance-for-range-copy", range_copy},
    {"performance-inefficient-algorithm", container_method},
    {"performance-move-const-arg", useless_move},
    {"performance-noexcept-swap", noexcept_move},
    {"performance-string-view-conversions", useless_conversion},
    {"performance-trivially-destructible", trivial_destructor},
    {"performance-type-promotion-in-math-fn", std_math},
    {"readability-avoid-const-params-in-decls", parameter_const},
    {"readability-container-contains", container_contains},
    {"readability-delete-null-pointer", null_delete},
    {"readability-enum-initial-value", enum_values},
    {"readability-misplaced-array-index", array_index},
    {"readability-non-const-parameter", pointer_to_const},
    {"readability-redundant-access-specifiers", repeated_access},
    {"readability-redundant-casting", redundant_cast},
    {"readability-redundant-control-flow", redundant_jump},
    {"readability-redundant-function-ptr-dereference", repeated_dereference},
    {"readability-redundant-inline-specifier", redundant_inline},
    {"readability-redundant-parentheses", redundant_parentheses},
    {"readability-redundant-typename", redundant_typename},
    {"readability-simplify-subscript-expr", subscript_data},
    {"readability-string-compare", string_equality},
    {"readability-uniqueptr-delete-release", delete_release},
    {"cppcoreguidelines-init-variables", init_variables},
    {"cppcoreguidelines-prefer-member-initializer", prefer_initializer},
    {"google-explicit-constructor", explicit_constructor},
    {"google-readability-casting", google_casting},
    {"misc-const-correctness", const_correctness},
    {"performance-unnecessary-copy-initialization", copy_initialization},
    {"modernize-pass-by-value", pass_by_value},
    {"misc-unused-parameters", unused_parameter},
    {"misc-use-internal-linkage", internal_linkage},
    {"modernize-use-auto", use_auto},
    {"modernize-use-equals-default", equals_default},
    {"modernize-use-nodiscard", nodiscard},
    {"modernize-use-trailing-return-type", trailing_return},
    {"modernize-use-using", use_using},
    {"fuchsia-default-arguments-declarations", default_argument},
    {"readability-avoid-return-with-void-value", return_void},
    {"readability-container-size-empty", size_empty},
    {"readability-inconsistent-ifelse-braces", inconsistent_braces},
    {"readability-trailing-comma", trailing_comma},
    {"performance-noexcept-move-constructor", noexcept_move},
    {"performance-unnecessary-value-param", value_param},
    {"readability-implicit-bool-conversion", implicit_bool},
    {"readability-isolate-declaration", isolate_declaration},
    {"readability-math-missing-parentheses", math_parentheses},
    {"readability-qualified-auto", qualified_auto},
    {"readability-simplify-boolean-expr", simplify_boolean},
    {"boost-use-ranges", boost_ranges},
    {"modernize-use-emplace", use_emplace},
    {"modernize-loop-convert", loop_convert},
    {"modernize-min-max-use-initializer-list", min_max_list},
    {"modernize-return-braced-init-list", return_braced},
    {"readability-make-member-function-const", member_const},
    {"readability-convert-member-functions-to-static", member_static},
    {"readability-redundant-lambda-parameter-list", lambda_parameters},
    {"readability-static-definition-in-anonymous-namespace", anonymous_static},
    {"cppcoreguidelines-pro-type-static-cast-downcast", dynamic_downcast},
    {"readability-redundant-string-init", string_init},
    {"modernize-use-scoped-lock", scoped_lock},
    {"modernize-concat-nested-namespaces", concat_namespace},
    {"bugprone-reserved-identifier", reserved_name},
    {"android-cloexec-fopen", cloexec_mode},
    {"android-cloexec-open", cloexec_flag},
    {"android-cloexec-pipe", cloexec_pipe},
    {"bugprone-suspicious-string-compare", string_compare},
    {"bugprone-string-integer-assignment", string_integer},
    {"modernize-use-std-print", std_print},
    {"modernize-use-std-format", std_print},
    {"modernize-avoid-bind", avoid_bind},
    {"modernize-use-integer-sign-comparison", integer_sign_comparison},
    {"modernize-use-structured-binding", structured_binding},
    {"readability-redundant-declaration", redundant_declaration},
    {"performance-use-std-move", use_std_move},
    {"modernize-make-unique", make_unique},
    {"modernize-make-shared", make_unique},
    {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", unchecked_access},
    {"readability-else-after-return", else_after_return},
    {"readability-use-std-min-max", std_min_max},
    {"performance-inefficient-vector-operation", reserve_vector},
    {"readability-redundant-nested-if", merge_nested_if},
    {"readability-redundant-qualified-alias", qualified_alias},
    {"modernize-use-nullptr", null_literal},
    {"cppcoreguidelines-pro-type-member-init", member_init},
    {"readability-static-accessed-through-instance", static_through_instance},
};

/* A TODO that names nobody gets `unknown`, written as Style says. */
void todo_owner(const SourceBuffer &buf, Diagnostic &d) {
  const size_t at = buf.offset_of(d.line, d.col);
  if (at >= buf.text.size() || buf.text.compare(at, 2, "//") != 0) return;
  size_t eol = buf.text.find('\n', at);
  eol = eol == std::string::npos ? buf.text.size() : eol;
  size_t i = buf.text.find("TODO", at);
  if (i == std::string::npos || i >= eol) return;
  for (i += 4; i < eol && (buf.text[i] == ' ' || buf.text[i] == ':'); ++i) {}
  const bool parentheses = option_string("google-readability-todo", "Style", "Hyphen") == "Parentheses";
  d.fixes.push_back({at, eol - at, std::string(parentheses ? "// TODO(unknown): " : "// TODO: unknown - ") +
                                       buf.text.substr(i, eol - i)});
}

}  // namespace

bool wants_synthesized_fix(const std::string &check) {
  return check == "misc-include-cleaner" || check == "readability-use-concise-preprocessor-directives" ||
         check == "readability-duplicate-include" || check == "readability-redundant-member-init" ||
         check == "modernize-macro-to-enum" ||
         check == "google-readability-todo" || std::any_of(std::begin(rules), std::end(rules), [&](const Rule &r) { return check == r.check; });
}

void synthesize_fixes(const SourceBuffer &buf, const std::vector<Tok> &code, std::vector<Diagnostic> &diags) {
  Source s{buf, code, code.size(), {}, {}, IncludeBlock(buf.path, buf.text), {}};
  for (const Diagnostic &d : diags) {
    if (d.check == "readability-implicit-bool-conversion" && starts(d.message, "implicit conversion 'bool' -> ")) {
      s.converted.push_back(buf.offset_of(d.line, d.col));
    }
    if (d.check == "google-readability-casting") s.casts.push_back(buf.offset_of(d.line, d.col));
  }
  std::sort(s.casts.begin(), s.casts.end());
  std::sort(s.converted.begin(), s.converted.end());
  /* What these write is C++. */
  const bool c_file = ends(buf.path, ".c");
  /* In source order: an added `#include` goes with the first that needs it. */
  std::vector<size_t> order(diags.size());
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    return std::make_pair(diags[a].line, diags[a].col) < std::make_pair(diags[b].line, diags[b].col);
  });
  for (const size_t index : order) {
    Diagnostic &d = diags[index];
    if (d.is_error) continue;
    s.google = starts(option_string(d.check, "IncludeStyle", "llvm"), "google");
    if (!d.fixes.empty() && d.check != "readability-container-size-empty" && d.check != "modernize-use-override") continue;
    /* An unused include goes with its line. */
    if (d.check == "misc-include-cleaner" && starts(d.message, "included header ")) {
      const size_t at = buf.offset_of(d.line, 1);
      const size_t eol = buf.text.find('\n', at);
      /* <inttypes.h> hands on <stdint.h>, which the check does not see: kept. */
      if (at < buf.text.size() && buf.text[at] == '#' && eol != npos && d.message.find("inttypes") == npos) {
        d.fixes.push_back({at, eol + 1 - at, ""});
      }
    }
    if (d.check == "readability-use-concise-preprocessor-directives") concise_directive(buf, d);
    if (d.check == "google-readability-todo") todo_owner(buf, d);
    if (d.check == "readability-duplicate-include") duplicate_include(buf, d);
    for (const Rule &r : rules) {
      if (d.check != r.check) continue;
      size_t i = s.at(buf.offset_of(d.line, d.col));
      /* Reported between tokens. */
      if (i == npos && (d.check == "readability-trailing-comma" ||
                        d.check == "readability-inconsistent-ifelse-braces" ||
                        d.check == "bugprone-reserved-identifier")) {
        i = 0;
      }
      if (i != npos && !(c_file && (starts(r.check, "modernize-") || starts(r.check, "google-")))) {
        r.make(s, i, d, d.fixes);
      }
      break;
    }
  }
  drop_initializers(s, diags);
  for (const size_t index : order) {
    Diagnostic &d = diags[index];
    if (d.check != "modernize-macro-to-enum" || d.message != "replace macro with enum" || !d.fixes.empty()) continue;
    std::vector<uint32_t> lines;
    bool in = false;
    for (const size_t other : order) {
      if (other == index) in = true;
      else if (in && diags[other].check == d.check) {
        if (diags[other].message == d.message) break;
        lines.push_back(diags[other].line);
      }
    }
    macro_enum(buf, lines, d);
  }
}

}  // namespace edgtidy
