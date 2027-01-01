/* flow: see ext.h. The flow-sensitive checks (flow.inc) and the token checks
   for the things EDG does not parse: blocks and OpenCL. */
#include <cstdlib>
#include <set>
#include <unordered_map>

#include "ext.h"

namespace edgtidy {
namespace {

/* An access through an implicit `this->` is found at the operator; clang-tidy
   names the member after it. */
/* Moves `d`, found at `at`, to `to` in the same file. */
void move_back(const SourceBuffer &buf, size_t at, size_t to, Diagnostic &d) {
  size_t line_start = to == 0 ? 0 : buf.text.rfind('\n', to - 1);
  line_start = line_start == std::string::npos || to == 0 ? 0 : line_start + 1;
  for (size_t i = to; i < at; ++i) {
    if (buf.text[i] == '\n') --d.line;
  }
  d.col = static_cast<uint32_t>(to - line_start + 1);
}

/* Where the declaration that names something at `at` starts. */
size_t declaration_start(const std::string &t, size_t at) {
  int parens = 0;
  size_t p = at;
  for (; p > 0; --p) {
    const char c = t[p - 1];
    if (c == ')') ++parens;
    if (c == '(') {
      if (parens == 0) break;
      --parens;
    }
    if (parens == 0 && (c == ';' || c == '{' || c == '}')) break;
    if (parens == 0 && c == ':' && p > 1 && t[p - 2] != ':' && t[p] != ':') break;
  }
  while (p < at) {
    if (isspace(static_cast<unsigned char>(t[p]))) {
      ++p;
    } else if (t.compare(p, 2, "//") == 0 || t[p] == '#') {
      p = t.find('\n', p);
    } else if (t.compare(p, 2, "/*") == 0) {
      p = t.find("*/", p + 2) + 2;
    } else {
      break;
    }
  }
  return p < at ? p : at;
}

bool flow_post(const SourceBuffer &buf, size_t at, const char *entity, Diagnostic &d) {
  if (entity == nullptr) return true;
  if (d.check == "cppcoreguidelines-owning-memory") {
    if (std::string(entity) == "init") {
      /* `T *p{new T}` is not such an initialization. */
      size_t p = at;
      while (p < buf.text.size() && (isalnum(static_cast<unsigned char>(buf.text[p])) || buf.text[p] == '_')) ++p;
      while (p < buf.text.size() && isspace(static_cast<unsigned char>(buf.text[p]))) ++p;
      if (p < buf.text.size() && buf.text[p] == '{') return false;
      static const std::regex parenthesized("^=?\\s*\\(\\s*new\\b");
      if (p < buf.text.size() && buf.text[p] == '=' &&
          std::regex_search(buf.text.substr(p, 16), parenthesized)) {
        return false;
      }
    }
    move_back(buf, at, declaration_start(buf.text, at), d);
    return true;
  }
  if (d.check != "bugprone-unchecked-optional-access") return true;
  size_t p = at;
  while (p < buf.text.size() && (buf.text[p] == '*' || buf.text[p] == ' ' || buf.text[p] == '(')) ++p;
  d.col += static_cast<uint32_t>(p - at);
  return true;
}

/* ---- token checks: blocks and OpenCL, which the EDG front end lacks ---- */

bool is(const Tok &t, const char *s) { return t.text == s; }
bool is_id(const Tok &t) { return t.kind == EDG_TOK_IDENTIFIER; }

/* The `open` bracket of each file-scope function definition's parameter list
   and body. */
struct Definition {
  size_t name, params, body, body_end;
};

std::vector<Definition> definitions(const std::vector<Tok> &t) {
  std::vector<Definition> out;
  for (size_t i = 0; i < t.size(); ++i) {
    if (t[i].kind != EDG_TOK_LBRACE) continue;
    /* Back over qualifiers to the `)` of the parameters. */
    size_t p = i;
    while (p > 0 && is_id(t[p - 1])) --p;
    if (p == 0 || t[p - 1].kind != EDG_TOK_RPAREN) continue; /* a namespace, a class: look inside */
    const size_t end = find_matching(t, i);
    if (end == std::string::npos) break;
    int depth = 0;
    size_t open = p - 1;
    for (;; --open) {
      if (t[open].kind == EDG_TOK_RPAREN) ++depth;
      else if (t[open].kind == EDG_TOK_LPAREN && --depth == 0) break;
      if (open == 0) break;
    }
    if (open > 0 && is_id(t[open - 1])) out.push_back({open - 1, open, i, end});
    i = end;
  }
  return out;
}

/* The names of the file's object-like and function-like macros whose
   replacement mentions one of `words`. */
std::set<std::string> macros_mentioning(const std::string &text, const std::regex &words) {
  std::set<std::string> out;
  static const std::regex def("#[ \t]*define[ \t]+([A-Za-z_]\\w*)((?:[^\n]*\\\\\n)*[^\n]*)");
  for (std::sregex_iterator it(text.begin(), text.end(), def), end; it != end; ++it) {
    const std::string body = (*it)[2].str();
    if (std::regex_search(body, words)) out.insert((*it)[1].str());
  }
  return out;
}

void single_work_item_barrier(const TokenPass &pass) {
  const char *const check = "altera-single-work-item-barrier";
  const std::string &path = pass.buf.path;
  if (path.size() < 3 || path.compare(path.size() - 3, 3, ".cl") != 0 || !pass.filter.is_enabled(check)) return;
  /* An included file may hide an ID call behind a macro. */
  static const std::regex local_include("#[ \t]*include[ \t]*\"");
  if (std::regex_search(pass.buf.text, local_include)) return;
  static const std::regex id_words("\\bget_(global|local)_id\\b");
  const std::set<std::string> hiding = macros_mentioning(pass.buf.text, id_words);
  static const std::regex barrier_words("\\b(work_group_)?barrier[ \\t]*\\(");
  const std::set<std::string> barriers = macros_mentioning(pass.buf.text, barrier_words);
  const std::string *version = find_option(check, "AOCVersion");
  const bool old_aoc = version == nullptr || std::atoi(version->c_str()) < 1701;
  const std::vector<Tok> &t = pass.toks;
  for (const Definition &d : definitions(t)) {
    bool kernel = false, nd_range = false;
    for (size_t i = d.name; i > 0; --i) {
      const Tok &x = t[i - 1];
      if (x.kind == EDG_TOK_SEMI || x.kind == EDG_TOK_RBRACE) break;
      if (is(x, "kernel") || is(x, "__kernel")) kernel = true;
      if (is(x, "reqd_work_group_size") && i < d.name && t[i].kind == EDG_TOK_LPAREN) {
        for (size_t j = i + 1; j < d.name && t[j].kind != EDG_TOK_RPAREN; ++j) {
          if (t[j].kind == EDG_TOK_NUMBER && std::strtoul(t[j].text.c_str(), nullptr, 0) > 1) nd_range = true;
        }
      }
    }
    if (!kernel) continue;
    bool has_id = false, has_barrier = false;
    for (size_t i = d.body + 1; i < d.body_end; ++i) {
      if (!is_id(t[i])) continue;
      if (is(t[i], "get_global_id") || is(t[i], "get_local_id") || hiding.count(t[i].text)) has_id = true;
      if ((is(t[i], "barrier") || is(t[i], "work_group_barrier") || barriers.count(t[i].text)) &&
          t[i + 1].kind == EDG_TOK_LPAREN) {
        has_barrier = true;
      }
    }
    if (has_id || !has_barrier || (!old_aoc && nd_range)) continue;
    pass.report(t[d.name], check,
                "kernel function '" + t[d.name].text + "' does not call " +
                    (old_aoc ? "'get_global_id' or 'get_local_id' and will be treated as a single work-item"
                             : "an ID function and may be a viable single work-item, but will be forced to "
                               "execute as an NDRange"));
  }
}

/* The names of the parameters in (open, close) that are marked noescape. */
std::set<std::string> noescape_params(const std::vector<Tok> &t, size_t open, size_t close,
                                      const std::set<std::string> &macros) {
  std::set<std::string> out;
  bool marked = false;
  std::string name, declarator;
  int depth = 0;
  for (size_t i = open + 1; i <= close; ++i) {
    const Tok &x = t[i];
    if (i == close || (depth == 0 && x.kind == EDG_TOK_COMMA)) {
      const std::string &n = declarator.empty() ? name : declarator;
      if (marked && !n.empty()) out.insert(n);
      marked = false;
      name.clear();
      declarator.clear();
      continue;
    }
    if (x.kind == EDG_TOK_LPAREN || x.kind == EDG_TOK_LBRACKET) {
      /* `(^name)` and `(*name)` */
      if (x.kind == EDG_TOK_LPAREN && i + 2 < close && (is(t[i + 1], "^") || is(t[i + 1], "*")) &&
          is_id(t[i + 2])) {
        declarator = t[i + 2].text;
      }
      ++depth;
    } else if (x.kind == EDG_TOK_RPAREN || x.kind == EDG_TOK_RBRACKET) {
      --depth;
    } else if (is_id(x)) {
      if (is(x, "noescape") || is(x, "__noescape__") || is(x, "CF_NOESCAPE") || is(x, "NS_NOESCAPE") ||
          is(x, "DISPATCH_NOESCAPE") || macros.count(x.text)) {
        marked = true;
      } else if (depth == 0) {
        name = x.text;
      }
    }
  }
  return out;
}

void no_escape(const TokenPass &pass) {
  const char *const check = "bugprone-no-escape";
  if (!pass.filter.is_enabled(check) || pass.buf.text.find("dispatch_a") == std::string::npos) return;
  const std::vector<Tok> &t = pass.toks;
  static const std::regex words("\\b(__)?noescape(__)?\\b");
  const std::set<std::string> macros = macros_mentioning(pass.buf.text, words);
  for (const Definition &d : definitions(t)) {
    const size_t close = find_matching(t, d.params);
    if (close == std::string::npos) continue;
    const std::set<std::string> params = noescape_params(t, d.params, close, macros);
    if (params.empty()) continue;
    for (size_t i = d.body + 1; i + 1 < d.body_end; ++i) {
      const int which = is(t[i], "dispatch_async") ? 1 : is(t[i], "dispatch_after") ? 2 : 0;
      if (which == 0 || t[i + 1].kind != EDG_TOK_LPAREN || is(t[i - 1], ".") || is(t[i - 1], "->")) continue;
      const size_t end = find_matching(t, i + 1);
      if (end == std::string::npos) continue;
      size_t arg = i + 2;
      for (int depth = 0, seen = 0; arg < end && seen < which; ++arg) {
        if (t[arg].kind == EDG_TOK_LPAREN || t[arg].kind == EDG_TOK_LBRACE || t[arg].kind == EDG_TOK_LBRACKET) ++depth;
        if (t[arg].kind == EDG_TOK_RPAREN || t[arg].kind == EDG_TOK_RBRACE || t[arg].kind == EDG_TOK_RBRACKET) --depth;
        if (depth == 0 && t[arg].kind == EDG_TOK_COMMA) ++seen;
      }
      if (arg >= end || !is(t[arg], "^")) continue; /* the block literal itself */
      size_t body = arg + 1;
      while (body < end && t[body].kind != EDG_TOK_LBRACE) ++body;
      if (body >= end) continue;
      const size_t body_end = find_matching(t, body);
      if (body_end == std::string::npos) continue;
      std::vector<std::string> captured;
      std::set<std::string> seen, shadowed;
      for (size_t j = arg + 1; j < body_end; ++j) {
        if (is(t[j], "sizeof") && t[j + 1].kind == EDG_TOK_LPAREN) {
          const size_t skip = find_matching(t, j + 1);
          if (skip != std::string::npos) j = skip;
          continue;
        }
        if (!is_id(t[j]) || !params.count(t[j].text) || is(t[j - 1], ".") || is(t[j - 1], "->")) continue;
        /* `int p;`, `T *p = ...`: a name of the block's own. */
        const bool typed = (is_id(t[j - 1]) && !is(t[j - 1], "return") && !is(t[j - 1], "else")) ||
                           (is(t[j - 1], "*") && is_id(t[j - 2]));
        const Tok &next = t[j + 1];
        if (typed && (next.kind == EDG_TOK_SEMI || is(next, "=") || next.kind == EDG_TOK_COMMA ||
                      next.kind == EDG_TOK_RPAREN || next.kind == EDG_TOK_LBRACKET)) {
          shadowed.insert(t[j].text);
        }
        if (seen.insert(t[j].text).second) captured.push_back(t[j].text);
      }
      for (const std::string &name : captured) {
        if (shadowed.count(name)) continue;
        pass.report(t[arg], check,
                    "pointer '" + name + "' with attribute 'noescape' is captured by an asynchronously-executed block");
      }
    }
  }
}

/* ---- boost-use-ranges ---- */

/* The text of the tokens [from, to) if they only name an object: a, a.b, p->c. */
std::string object_name(const std::vector<Tok> &t, size_t from, size_t to) {
  std::string out;
  for (size_t i = from; i < to; ++i) {
    const bool id = is_id(t[i]) || is(t[i], "this");
    if (((i - from) % 2 == 0) != id) return "";
    if (!id && !is(t[i], ".") && !is(t[i], "->") && !is(t[i], "::")) return "";
    /* clang-tidy matches `p->v` for a pointer, not an iterator's `->`, so the
       file has to show `* p`. */
    if (is(t[i], "->") && !is(t[i - 1], "this")) {
      bool pointer = false;
      for (size_t j = 2; j < t.size() && !pointer; ++j) {
        pointer = t[j].text == t[i - 1].text && is(t[j - 1], "*") &&
                  (is_id(t[j - 2]) || is(t[j - 2], ">") || is(t[j - 2], "*"));
      }
      if (!pointer) return "";
    }
    out += t[i].text;
  }
  return (to - from) % 2 == 1 ? out : "";
}

/* `[from, to)` is x.begin(), std::begin(x) and the like (or with "end").
   Sets `object` to x and `reverse` for rbegin/rend. */
bool iterator_of(const std::vector<Tok> &t, size_t from, size_t to, const char *which, std::string &object,
                 bool &reverse) {
  if (to < from + 4 || t[to - 1].kind != EDG_TOK_RPAREN) return false;
  const auto name_is = [&](size_t i) {
    const std::string &n = t[i].text;
    if (n == which || n == std::string("c") + which) reverse = false;
    else if (n == std::string("r") + which || n == std::string("cr") + which) reverse = true;
    else return false;
    return true;
  };
  if (t[to - 2].kind == EDG_TOK_LPAREN) { /* x.begin() */
    if (to < from + 5 || !name_is(to - 3) || (!is(t[to - 4], ".") && !is(t[to - 4], "->"))) return false;
    object = object_name(t, from, to - 4);
    return !object.empty() && plain_range(t, from, is(t[to - 4], "->") ? to - 3 : to - 4);
  }
  size_t i = from; /* std::begin(x) */
  if (is(t[i], "std") && is(t[i + 1], "::")) i += 2;
  if (!name_is(i) || t[i + 1].kind != EDG_TOK_LPAREN) return false;
  object = object_name(t, i + 2, to - 1);
  return !object.empty();
}

void boost_use_ranges(const TokenPass &pass) {
  const char *const check = "boost-use-ranges";
  if (!pass.is_cpp || !pass.filter.is_enabled(check)) return;
  /* The number of iterator ranges an algorithm needs for Boost to have it. */
  static const std::unordered_map<std::string, int> algorithms = [] {
    std::unordered_map<std::string, int> m;
    for (const char *n :
         {"adjacent_find",  "all_of",         "any_of",           "none_of",          "binary_search",
          "copy",           "copy_backward",  "copy_if",          "count",            "count_if",
          "equal_range",    "fill",           "find",             "find_if",          "find_if_not",
          "for_each",       "generate",       "is_partitioned",   "is_permutation",   "is_sorted",
          "is_sorted_until", "lower_bound",   "max_element",      "min_element",      "next_permutation",
          "prev_permutation", "partition",    "partition_copy",   "partition_point",  "random_shuffle",
          "remove",         "remove_if",      "remove_copy",      "remove_copy_if",   "replace",
          "replace_if",     "replace_copy",   "replace_copy_if",  "reverse",          "reverse_copy",
          "sort",           "stable_sort",    "stable_partition", "transform",        "unique",
          "unique_copy",    "upper_bound",    "make_heap",        "push_heap",        "pop_heap",
          "sort_heap",      "iota",           "accumulate",       "partial_sum",      "adjacent_difference",
          "reduce",         "transform_reduce"}) {
      m[n] = 1;
    }
    for (const char *n : {"includes", "merge", "search", "find_end", "find_first_of", "set_difference",
                          "set_intersection", "set_union", "set_symmetric_difference",
                          "lexicographical_compare", "equal"}) {
      m[n] = 2;
    }
    return m;
  }();
  const std::vector<Tok> &t = pass.toks;
  std::set<std::string> used; /* using std::x */
  bool all_std = false;
  for (size_t i = 0; i + 1 < t.size(); ++i) {
    if (is(t[i], "using") && is(t[i + 1], "namespace") && i + 2 < t.size() && is(t[i + 2], "std")) all_std = true;
    if (is(t[i], "using") && is(t[i + 1], "std") && i + 3 < t.size()) used.insert(t[i + 3].text);
    if (!is_id(t[i]) || t[i + 1].kind != EDG_TOK_LPAREN) continue;
    const auto found = algorithms.find(t[i].text);
    if (found == algorithms.end()) continue;
    size_t start = i;
    if (i >= 2 && is(t[i - 1], "::")) {
      if (!is(t[i - 2], "std")) continue;
      start = i - 2;
      if (start > 0 && is(t[start - 1], "::")) --start;
    } else if (i == 0 || is(t[i - 1], ".") || is(t[i - 1], "->") || (!all_std && !used.count(t[i].text))) {
      continue;
    }
    const size_t close = find_matching(t, i + 1);
    if (close == std::string::npos) continue;
    std::vector<size_t> cuts = {i + 1}; /* the `(`, the commas, the `)` */
    for (size_t j = i + 2, depth = 0; j < close && cuts.size() < 5; ++j) {
      if (t[j].kind == EDG_TOK_LPAREN || t[j].kind == EDG_TOK_LBRACE || t[j].kind == EDG_TOK_LBRACKET) ++depth;
      else if (t[j].kind == EDG_TOK_RPAREN || t[j].kind == EDG_TOK_RBRACE || t[j].kind == EDG_TOK_RBRACKET) --depth;
      else if (depth == 0 && t[j].kind == EDG_TOK_COMMA) cuts.push_back(j);
    }
    cuts.push_back(close);
    bool ranges = true;
    for (int r = 0; r < found->second && ranges; ++r) {
      const size_t a = 2 * r, b = a + 1;
      std::string x, y;
      bool xr = false, yr = false;
      ranges = b + 1 < cuts.size() && iterator_of(t, cuts[a] + 1, cuts[a + 1], "begin", x, xr) &&
               iterator_of(t, cuts[b] + 1, cuts[b + 1], "end", y, yr) && x == y && xr == yr;
    }
    if (ranges) pass.report(t[start], check, "use a boost version of this algorithm");
  }
}

void flow_tokens(const TokenPass &pass) {
  boost_use_ranges(pass);
  single_work_item_barrier(pass);
  no_escape(pass);
}

static RegisterExtension reg({{{"bugprone-unchecked-optional-access", 2, false, nullptr},
                               {"abseil-unchecked-statusor-access", 2, false, nullptr},
                               {"altera-single-work-item-barrier", 1, false, nullptr},
                               {"bugprone-no-escape", 1, false, nullptr},
                               {"cppcoreguidelines-owning-memory", 2, false, nullptr},
                               {"openmp-exception-escape", 2, false, nullptr},
                               {"boost-use-ranges", 1, false, nullptr}},
                              {"abseil-unchecked-statusor-access", "altera-single-work-item-barrier", "boost-use-ranges"},
                              {},
                              flow_tokens,
                              flow_post});

}  // namespace
}  // namespace edgtidy
