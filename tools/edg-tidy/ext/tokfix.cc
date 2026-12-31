/* Checks filling gaps: see ext.h. */
#include "ext.h"
#include "tier1_checks.h"

namespace edgtidy {
namespace {

/* `cnd_wait` that is only guarded by an `if` (clang-tidy reports the C form). */
void spuriously_wake_up(const TokenPass &pass) {
  if (pass.is_cpp || !pass.filter.is_enabled("bugprone-spuriously-wake-up-functions")) return;
  const std::vector<Tok> &toks = pass.toks;
  std::vector<std::pair<size_t, size_t>> ifs, loops;
  for (size_t i = 0; i < toks.size(); ++i) {
    const bool is_if = toks[i].is_id("if");
    if (!is_if && !toks[i].is_id("while") && !toks[i].is_id("for") && !toks[i].is_id("do")) continue;
    const size_t end = find_statement_end(toks, i);
    if (end != std::string::npos) (is_if ? ifs : loops).emplace_back(i, end);
  }
  const auto inside = [](const std::vector<std::pair<size_t, size_t>> &spans, size_t i) {
    for (const auto &s : spans) {
      if (s.first < i && i <= s.second) return true;
    }
    return false;
  };
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if ((toks[i].is_id("cnd_wait") || toks[i].is_id("cnd_timedwait")) && toks[i + 1].kind == EDG_TOK_LPAREN &&
        inside(ifs, i) && !inside(loops, i)) {
      pass.report(toks[i], "bugprone-spuriously-wake-up-functions",
                  "'" + toks[i].text + "' should be placed inside a while statement ");
    }
  }
}

/* `ptr.reset()` / `ptr->reset()` where both the pointer and the pointee have one. */
void ambiguous_reset(const TokenPass &pass) {
  if (!pass.is_cpp || !pass.filter.is_enabled("readability-ambiguous-smartptr-reset-call")) return;
  const std::vector<Tok> &toks = pass.toks;
  const size_t n = toks.size();
  const auto is = [&](size_t i, std::string_view s) { return i < n && toks[i].text == s; };
  /* classes with a `reset` callable without arguments, and smart pointers to them */
  std::unordered_set<std::string> resettable;
  for (size_t i = 0; i + 2 < n; ++i) {
    if (!(is(i, "struct") || is(i, "class")) || !is(i + 2, "{")) continue;
    const size_t end = find_matching(toks, i + 2);
    for (size_t k = i + 3; end != std::string::npos && k + 2 < end; ++k) {
      if (is(k, "reset") && is(k + 1, "(") && !is(k - 1, ".") && !is(k - 1, "->") &&
          (is(k + 2, ")") || is(k + 3, "=") || is(k + 4, "="))) {
        resettable.insert(toks[i + 1].text);
      }
    }
  }
  if (resettable.empty()) return;
  std::unordered_map<std::string, bool> pointers; /* name -> is itself a raw pointer */
  const std::vector<std::string> smart = option_list("readability-ambiguous-smartptr-reset-call", "SmartPointers",
                                                     "::std::shared_ptr;::std::unique_ptr;::boost::shared_ptr");
  for (size_t i = 0; i + 4 < n; ++i) {
    if (!(toks[i].kind == EDG_TOK_IDENTIFIER && names_class(smart, toks[i].text)) || !is(i + 1, "<") || !resettable.count(toks[i + 2].text) ||
        !is(i + 3, ">")) {
      continue;
    }
    size_t k = i + 4;
    bool raw = false;
    while (is(k, "&") || is(k, "*")) raw |= is(k++, "*");
    if (k < n && toks[k].kind == EDG_TOK_IDENTIFIER) pointers[toks[k].text] = raw;
  }
  for (size_t i = 2; i + 2 < n; ++i) {
    if (!is(i, "reset") || !is(i + 1, "(") || !is(i + 2, ")")) continue;
    const bool arrow = is(i - 1, "->");
    if (!arrow && !is(i - 1, ".")) continue;
    size_t start = i - 2;
    bool dereferenced = false;
    if (is(start, ")") && start >= 3 && is(start - 2, "*") && is(start - 3, "(")) {
      dereferenced = true;
      start -= 3;
    }
    const std::string &name = toks[dereferenced ? start + 2 : start].text;
    const auto found = pointers.find(name);
    if (found == pointers.end() || (start > 0 && (is(start - 1, ".") || is(start - 1, "->")))) continue;
    const bool raw = found->second;
    if (raw != dereferenced) continue; /* `p->reset()` on `unique_ptr<R> *` is the pointer's own */
    pass.report(toks[start], "readability-ambiguous-smartptr-reset-call",
                arrow ? "ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach"
                      : "ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach");
  }
}

/* Braced lists for the aggregates this file declares, written without `.name =`. */
class Designated {
 public:
  explicit Designated(const TokenPass &pass) : pass_(pass), toks_(pass.toks) {
    for (size_t i = 0; i + 2 < toks_.size(); ++i) aggregate(i);
    if (classes_.empty()) return;
    for (size_t i = 1; i < toks_.size(); ++i) {
      if (is(i, "{")) braces(i);
    }
  }

 private:
  const TokenPass &pass_;
  const std::vector<Tok> &toks_;
  std::unordered_map<std::string, std::vector<std::string>> classes_; /* -> the fields' types */
  std::unordered_set<size_t> done_;
  std::unordered_set<std::string> not_pod_;
  /* the fields' names, each ending in `{` where only a list initializes it */
  std::unordered_map<std::string, std::string> names_;

  bool is(size_t i, const char *s) const { return i < toks_.size() && toks_[i].text == s; }

  /* `struct S { T a, b; };` with nothing that stops aggregate initialization. */
  void aggregate(size_t i) {
    if (!is(i, "struct") || !is(i + 2, "{") || toks_[i + 1].kind != EDG_TOK_IDENTIFIER) return;
    const size_t end = find_matching(toks_, i + 2);
    if (end == std::string::npos) return;
    const std::string &name = toks_[i + 1].text;
    std::vector<std::string> fields;
    /* RestrictToPODTypes: a default member initializer, a standard class or
       such a member leaves the struct no POD. */
    bool pod = true;
    std::string names;
    for (size_t k = i + 3; k < end;) {
      size_t semi = k;
      std::string type;
      size_t commas = 0;
      int angle = 0;
      for (; semi < end && !is(semi, ";"); ++semi) {
        if (is(semi, "(") || is(semi, "private") || is(semi, "protected") || is(semi, "virtual") ||
            is(semi, "static") || is(semi, "using")) {
          return;
        }
        pod &= !is(semi, "=") && !is(semi, "{") && !is(semi, "std");
        if (is(semi, "{")) {
          semi = find_matching(toks_, semi);
          if (semi == std::string::npos) return;
          continue;
        }
        if (is(semi, "<")) ++angle;
        else if (is(semi, ">")) --angle;
        else if (is(semi, ",") && angle == 0) ++commas;
        if (type.empty() && toks_[semi].kind == EDG_TOK_IDENTIFIER && !is(semi, "const")) type = toks_[semi].text;
      }
      pod &= !not_pod_.count(type);
      /* Each declarator's name: the last identifier before what ends it. */
      std::string name;
      bool array = false, done = false;
      for (size_t j = k, depth = 0; j <= semi; ++j) {
        if (depth == 0 && (j == semi || is(j, ","))) {
          names += name + (array || classes_.count(type) ? "{," : ",");
          name.clear();
          array = done = false;
          continue;
        }
        if (is(j, "<") || is(j, "[") || is(j, "{")) {
          array |= is(j, "[");
          done |= !is(j, "<");
          ++depth;
        } else if (is(j, ">") || is(j, "]") || is(j, "}")) {
          --depth;
        } else if (is(j, "=") || is(j, ":")) {
          done = done || is(j, "=");
        } else if (depth == 0 && !done && toks_[j].kind == EDG_TOK_IDENTIFIER) {
          name = toks_[j].text;
        }
      }
      fields.insert(fields.end(), commas + 1, type);
      k = semi + 1;
    }
    if (!pod) not_pod_.insert(name);
    classes_[name] = std::move(fields);
    names_[name] = std::move(names);
  }

  /* The class the list opening at `open` initializes, by what precedes it. */
  void braces(size_t open) {
    const std::string &before = toks_[open - 1].text;
    std::string type;
    bool array = false;
    if (classes_.count(before) && !(open > 1 && (is(open - 2, "struct") || is(open - 2, "class")))) {
      type = before; /* `S{...}` */
    } else if (toks_[open - 1].kind == EDG_TOK_IDENTIFIER && open > 1 && classes_.count(toks_[open - 2].text)) {
      if (!(open > 2 && is(open - 3, "struct"))) type = toks_[open - 2].text; /* `S x{...}` */
    } else if (before == "=" && open > 3) {
      size_t k = open - 2;
      while (k > 0 && is(k, "]")) {
        while (k > 0 && !is(k, "[")) --k;
        if (k > 0) --k;
        array = true;
      }
      if (k > 0 && classes_.count(toks_[k - 1].text)) type = toks_[k - 1].text; /* `S x = {...}` */
    } else if (before == "return") {
      type = result_of(open);
    } else if (before == "(" && open > 1) {
      type = parameter_of(toks_[open - 2].text);
    }
    if (type.empty()) return;
    if (!array) {
      list(open, type);
      return;
    }
    const size_t close = find_matching(toks_, open);
    for (size_t k = open + 1; close != std::string::npos && k < close; ++k) {
      if (!is(k, "{")) continue;
      list(k, type);
      k = find_matching(toks_, k);
      if (k == std::string::npos) return;
    }
  }

  std::string result_of(size_t at) const {
    int depth = 0;
    for (size_t k = at; k-- > 1;) {
      if (is(k, "}")) ++depth;
      else if (is(k, "{") && depth-- == 0) {
        if (is(k - 1, ")")) {
          size_t p = k - 1;
          while (p > 1 && !is(p, "(")) --p;
          if (p > 1 && classes_.count(toks_[p - 2].text)) return toks_[p - 2].text;
          return "";
        }
        depth = 0;
      }
    }
    return "";
  }

  std::string parameter_of(const std::string &function) const {
    for (size_t k = 0; k + 3 < toks_.size(); ++k) {
      if (toks_[k].text == function && is(k + 1, "(") && classes_.count(toks_[k + 2].text) &&
          (is(k + 3, ")") || (is(k + 4, ")") && toks_[k + 3].kind == EDG_TOK_IDENTIFIER))) {
        return toks_[k + 2].text;
      }
    }
    return "";
  }

  void list(size_t open, const std::string &type) {
    const auto found = classes_.find(type);
    if (found == classes_.end() || !done_.insert(open).second) return;
    const std::vector<std::string> &fields = found->second;
    const size_t close = find_matching(toks_, open);
    if (close == std::string::npos || close == open + 1) return;
    const size_t least =
        option_bool("modernize-use-designated-initializers", "IgnoreSingleElementAggregates", true) ? 2 : 1;
    if (fields.size() >= least && !is(open + 1, ".") &&
        !(not_pod_.count(type) && option_bool("modernize-use-designated-initializers", "RestrictToPODTypes", false))) {
      pass_.report(toks_[open], "modernize-use-designated-initializers",
                   "use designated initializer list to initialize '" + type + "'");
      pass_.out.back().hint = names_[type];
    }
    size_t field = 0;
    for (size_t k = open + 1; k < close && field < fields.size(); ++field) {
      if (is(k, "{")) list(k, fields[field]);
      for (int depth = 0; k < close && !(depth == 0 && is(k, ",")); ++k) {
        if (is(k, "{") || is(k, "(")) ++depth;
        else if (is(k, "}") || is(k, ")")) --depth;
      }
      ++k;
    }
  }
};

void tokfix_tokens(const TokenPass &pass) {
  spuriously_wake_up(pass);
  ambiguous_reset(pass);
  if (pass.is_cpp && pass.filter.is_enabled("modernize-use-designated-initializers") &&
      (edg_tidy_cxx_year == 0 || edg_tidy_cxx_year >= 2020 ||
       !option_bool("modernize-use-designated-initializers", "StrictCppStandardCompliance", true))) {
    Designated{pass};
  }
}

static RegisterExtension reg({{{"readability-ambiguous-smartptr-reset-call", 1, false, nullptr},
                               {"modernize-use-designated-initializers", 1, false, nullptr},
                               {"bugprone-spuriously-wake-up-functions", 1, false, nullptr},
                               {"bugprone-copy-constructor-init", 2, false, nullptr},
                               {"bugprone-exception-copy-constructor-throws", 2, false, nullptr},
                               {"cert-con54-cpp", 1, false, "bugprone-spuriously-wake-up-functions"},
                               {"cert-con36-c", 1, false, "bugprone-spuriously-wake-up-functions"},
                               {"cert-err60-cpp", 2, false, "bugprone-exception-copy-constructor-throws"}},
                              {},
                              {},
                              tokfix_tokens,
                              nullptr});

}  // namespace
}  // namespace edgtidy
