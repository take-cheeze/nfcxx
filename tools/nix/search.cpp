// "nix search": all packages under some attributes whose attribute path, name or description match every regular expression.
#include <algorithm>
#include <regex>

#include "storecmd.hpp"

namespace {
const Str green = "\x1b[32;1m", bold = "\x1b[0;1m", normal = "\x1b[0m";
using Spans = std::vector<std::pair<size_t, size_t>>;

// S with SPANS (overlapping ones as one) in green; AFTER sets the colour of the rest
Str paint(const Str &s, Spans spans, const Str &after) {
  std::sort(spans.begin(), spans.end());
  Str r;
  size_t at = 0;
  for (size_t i = 0; i < spans.size();) {
    auto [b, e] = spans[i];
    for (i++; i < spans.size() && spans[i].first <= e; i++) e = std::max(e, spans[i].second);
    r += s.substr(at, b - at) + green + s.substr(b, e - b) + after;
    at = e;
  }
  return r + s.substr(at);
}
Value *member(Value &v, const char *n) {
  force(v);
  if (v.tag() != tAttrs) return nullptr;
  auto *a = v.at->find(intern(n));
  if (!a) return nullptr;
  force(*a->v, a->pos);
  return a->v;
}

struct Search {
  std::vector<std::regex> want, hide;
  Json found = Json::object();
  size_t n = 0;

  static bool any(const std::regex &re, const Str &s, Spans &to) {
    bool r = false;
    for (std::sregex_iterator i(s.begin(), s.end(), re), end; i != end; ++i) to.push_back({(size_t)i->position(), (size_t)(i->position() +
        i->length())}), r = true;
    return r;
  }
  void package(Value &v, const Strs &path) {
    Str full = forceStrNoCtx(*member(v, "name"), 0), name = full, version, desc, attr = joinStr(".", path);
    for (size_t i = 0; i + 1 < full.size(); i++)
      if (full[i] == '-' && !isalpha((unsigned char)full[i + 1])) {
        name = full.substr(0, i), version = full.substr(i + 1);
        break;
      }
    if (Value *m = member(v, "meta"))
      if (Value *d = member(*m, "description")) desc = forceStrNoCtx(*d, 0);
    std::replace(desc.begin(), desc.end(), '\n', ' ');
    for (auto &re : hide)
      if (std::regex_search(attr, re) || std::regex_search(name, re) || std::regex_search(desc, re)) return;
    Spans a, d, ignored;
    for (auto &re : want) {
      bool x = any(re, attr, a), y = any(re, desc, d);
      if (!x && !y && !any(re, name, ignored)) return;
    }
    n++;
    if (S.json) {
      Json j = Json::object();
      j["pname"] = name, j["version"] = version, j["description"] = desc;
      found[attr] = j;
      return;
    }
    if (n > 1) puts("");
    printf("* %s%s%s%s\n", bold.c_str(), paint(attr, a, bold).c_str(), normal.c_str(), version.empty() ? "" : (" (" + version + ")").c_str());
    if (!desc.empty()) printf("  %s\n", paint(desc, d, normal).c_str());
    fflush(stdout);
  }
  void visit(Value &v, const Strs &path, bool first) {
    bool legacy = !path.empty() && path[0] == "legacyPackages";
    try {
      force(v);
      if (v.tag() != tAttrs) return;
      if (isDerivation(v)) return package(v, path);
      bool in = first || path.empty() || (path.size() <= 2 && (legacy || path[0] == "packages"));
      if (!in && legacy)
        if (Value *r = member(v, "recurseForDerivations")) in = forceBool(*r, 0);
      if (!in) return;
      for (auto *a : v.at->sorted()) {
        Strs p = path;
        p.push_back(symName(a->name));
        visit(*a->v, p, false);
      }
    } catch (EvalError &) {   // nixpkgs has many packages that cannot be evaluated: unfree, broken, for other systems
      if (!legacy) throw;
    }
  }
};
std::regex regexOf(const Str &s) {
  try {
    return std::regex(s, std::regex::extended | std::regex::icase | std::regex::optimize);
  } catch (std::regex_error &e) {
    throw Error("invalid regular expression '" + s + "': " + e.what());
  }
}
}  // namespace

int cmdSearch(const Strs &pos) {
  if (pos.size() < 2) throw Error("'nix search' needs an installable and at least one regular expression; to match all packages, "
                                    "use 'nix search INSTALLABLE ^'");
  Search s;
  for (size_t i = 1; i < pos.size(); i++) s.want.push_back(regexOf(pos[i]));
  for (auto &x : S.exclude) s.hide.push_back(regexOf(x));
  for (auto &[path, v] : searchRoots(pos[0])) s.visit(*v, path, true);
  if (S.json) puts(jsonText(s.found).c_str());
  else if (!s.n) throw Error("no results for the given search term(s)!");
  return 0;
}
