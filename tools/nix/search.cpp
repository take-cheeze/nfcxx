// "nix search": all packages under some attributes whose attribute path, name or description match every regular expression.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <deque>
#include <regex>
#include <thread>
#include <utility>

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
  FILE *tell = nullptr;   // in a child: what it finds, a line of JSON for each
  bool divide = true;     // large sets among children, or tell the parent of them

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
    if (tell) {
      Json j = Json::object(), l = Json::array(), at = Json::array(), dt = Json::array();
      for (auto &[b, e] : a) at.push(Json((int64_t)b)), at.push(Json((int64_t)e));
      for (auto &[b, e] : d) dt.push(Json((int64_t)b)), dt.push(Json((int64_t)e));
      l.push(Json(attr)), l.push(Json(name)), l.push(Json(version)), l.push(Json(desc)), l.push(at), l.push(dt);
      j["found"] = l;
      fprintf(tell, "%s\n", j.dump().c_str());
    } else show(attr, name, version, desc, a, d);
  }
  void show(const Str &attr, const Str &name, const Str &version, const Str &desc, const Spans &a, const Spans &d) {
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
  void visit(const Attr &a, Strs path) {
    path.push_back(symName(a.name));
    visit(*a.v, path, false);
  }

  // Large sets are evaluated in child processes, some attributes in each, and with that on several cores: the evaluator frees nothing,
  // and all packages of nixpkgs would take 8 GB in one process. A child has what the parent evaluated before. One that would
  // write to the store, or needs the host or the Ruby part, or has an error, gives up, and the parent does its part.
  static constexpr size_t batch = 512, samples = 300;
  struct Child {
    pid_t pid;
    int out, err;
    size_t from = 0, to = 0;
  };
  std::set<Str> said;
  template <class F> Child start(const F &work) {
    Child c{-1, memfd_create("found", MFD_CLOEXEC), memfd_create("messages", MFD_CLOEXEC)};
    if (c.out < 0 || c.err < 0) sysErr("creating a file in memory");
    fflush(stdout);
    pid_t parent = getpid();
    if ((c.pid = fork()) < 0) sysErr("starting a process");
    if (c.pid) return c;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) _exit(1);
    inChild = true;
    dup2(c.err, 2);
    tell = fdopen(c.out, "w");
    try {
      store.reopen();
      work();
    } catch (...) {
      _exit(1);
    }
    _exit(fflush(tell) ? 1 : 0);
  }
  // waits for C and passes on what it says, or does WORK here
  template <class F, class G> void finish(const Child &c, const F &work, const G &into) {
    int st = 0;
    while (waitpid(c.pid, &st, 0) < 0 && errno == EINTR) {}
    Str out = contents(c.out), err = contents(c.err);
    if (st) return work();
    messages(err);
    for (auto &l : splitStr(out, '\n')) {
      if (l.empty()) continue;
      Json j = Json::parse(l);
      if (auto *p = j.get("into")) into(p->a);
      else if (tell) fprintf(tell, "%s\n", l.c_str());
      else {
        auto &f = j.get("found")->a;
        show(f[0].s, f[1].s, f[2].s, f[3].s, spans(f[4]), spans(f[5]));
      }
    }
  }
  static Spans spans(const Json &x) {
    Spans r;
    for (size_t i = 0; i < x.a.size(); i += 2) r.push_back({(size_t)x.a[i].i, (size_t)x.a[i + 1].i});
    return r;
  }
  static Str contents(int fd) {
    Str r;
    char b[65536];
    for (ssize_t k; (k = pread(fd, b, sizeof b, (off_t)r.size())) > 0;) r.append(b, (size_t)k);
    close(fd);
    return r;
  }
  // the children's messages; several can evaluate what warns
  void messages(const Str &text) {
    Str one;
    auto end = [&] {
      if (!one.empty() && said.insert(one).second) logMsg(one.substr(0, one.size() - 1));
      one.clear();
    };
    for (auto &l : splitStr(text, '\n')) {
      if (startsWith(l, "evaluation warning: ") || startsWith(l, "warning: ") || startsWith(l, "trace: ")) end();
      one += l + "\n";
    }
    if (one != "\n") end();
  }
  void batches(const std::vector<const Attr *> &all, const Strs &path) {
    const size_t jobs = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    std::deque<Child> running;
    size_t next = 0;
    // a sample first, in this process: what many packages use is then evaluated once
    static FILE *nowhere = fopen("/dev/null", "w");
    if (all.size() > 4 * batch && nowhere) {
      FILE *to = std::exchange(tell, nowhere);
      divide = false;
      for (size_t i = 0; i < all.size(); i += all.size() / samples) try {
          visit(*all[i], path);
        } catch (Error &) {   // it comes again
        }
      tell = to, divide = true;
    }
    while (next < all.size() || !running.empty()) {
      for (; next < all.size() && running.size() < jobs; next = running.back().to) {
        size_t to = std::min(all.size(), next + batch);
        running.push_back(start([&] {
          divide = false;
          for (size_t i = next; i < to; i++) visit(*all[i], path);
        }));
        running.back().from = next, running.back().to = to;
      }
      Child c = running.front();
      running.pop_front();
      auto part = [&] {
        for (size_t i = c.from; i < c.to; i++) visit(*all[i], path);
      };
      finish(c, part, [&](const std::vector<Json> &names) {   // a large set in it: in a process of its own, which divides it further
        auto work = [&] {
          Value *v = nullptr;
          for (size_t i = c.from; i < c.to && !v; i++)
            if (symName(all[i]->name) == names[path.size()].s) v = all[i]->v;
          Strs p = path;
          p.push_back(names[path.size()].s);
          for (size_t i = p.size(); i < names.size(); i++) p.push_back(names[i].s), v = member(*v, p.back().c_str());
          visit(*v, p, false);
        };
        finish(start(work), work, [](auto &) {});
      });
    }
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
      auto all = v.at->sorted();
      if (all.size() > batch) {
        if (divide) return batches(all, path);
        Json j = Json::object(), l = Json::array();   // too much for one child: the parent divides it
        for (auto &x : path) l.push(Json(x));
        j["into"] = l;
        fprintf(tell, "%s\n", j.dump().c_str());
        return;
      }
      for (auto *a : all) visit(*a, path);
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
