/* flow: see ext.h. The flow-sensitive checks (flow.inc) and the token checks
   for the things EDG does not parse: blocks and OpenCL. */
#include <cstdlib>
#include <set>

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

void flow_tokens(const TokenPass &pass) {
  single_work_item_barrier(pass);
  no_escape(pass);
}

static RegisterExtension reg({{{"bugprone-unchecked-optional-access", 2, false, nullptr},
                               {"abseil-unchecked-statusor-access", 2, false, nullptr},
                               {"altera-single-work-item-barrier", 1, false, nullptr},
                               {"bugprone-no-escape", 1, false, nullptr},
                               {"cppcoreguidelines-owning-memory", 2, false, nullptr},
                               {"openmp-exception-escape", 2, false, nullptr}},
                              {"abseil-unchecked-statusor-access", "altera-single-work-item-barrier"},
                              {},
                              flow_tokens,
                              flow_post});

}  // namespace
}  // namespace edgtidy
