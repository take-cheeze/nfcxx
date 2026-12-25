#include "storecmd.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <mutex>

#include "build.hpp"
#include "flake.hpp"
#include "side.hpp"

StoreOpts S;
std::vector<Realisation> topRealisations;
std::function<StrSet(const Strs &, bool, bool, bool)> installablePaths;
std::function<std::vector<std::pair<Strs, Value *>>(const Str &)> searchRoots;

// --- options ---
bool storeFlag(const Str &command, Strs &pos, const Str &a, const std::function<Str()> &val) {
  static const StrSet mine{"store", "copy", "path-info", "why-depends", "key", "search", "nar", "config", "realisation"};
  if (!mine.count(command)) return false;
  Str sub = command != "store" ? command : pos.empty() ? "" : pos[0];
  auto is = [&](std::initializer_list<const char *> l) { return std::find(l.begin(), l.end(), sub) != l.end(); };
  auto opt = [&](const char *x, const char *y = nullptr) { return a == x || (y && a == y); };
  bool many = is({"copy", "path-info", "verify", "sign", "delete", "repair", "make-content-addressed", "copy-sigs", "copy-log", "realisation"});
  bool files = is({"add", "add-path", "add-file", "prefetch-file"});
  if (many || is({"dump-path"})) {
    if (opt("--stdin")) {
      for (auto &w : words(readFile("/dev/stdin"))) pos.push_back(w);
      return S.fromStdin = true;
    }
    if (opt("--derivation")) return S.derivation = true;
  }
  if (many) {
    if (opt("--recursive", "-r")) return S.recursive = true;
    if (opt("--no-recursive")) return S.noRecursive = true;
    if (opt("--all")) return S.all = true;
  }
  if (is({"copy-log"})) {
    if (opt("--from")) return S.from = val(), true;
    if (opt("--to")) return S.to = val(), true;
  }
  if (is({"copy-sigs", "verify"}) && opt("--substituter", "-s")) return S.substituters.push_back(val()), true;
  if (is({"nar", "config", "realisation"}) && opt("--json")) return S.json = true;
  if (is({"nar"})) {
    if (opt("--long", "-l")) return S.longList = true;
    if (opt("--recursive", "-R")) return S.recursive = true;
    if (opt("--directory", "-d")) return S.directory = true;
  }
  if (is({"make-content-addressed"})) {
    if (opt("--from")) return S.from = val(), true;
    if (opt("--to")) return S.to = val(), true;
  }
  if (is({"copy"}) && opt("--profile")) return S.profile = absPath(val()), true;
  if (is({"make-content-addressed", "path-info", "ls", "info", "ping", "prefetch-file", "search"}) && opt("--json")) return S.json = true;
  if (is({"path-info"})) {
    if (opt("--size", "-s")) return S.size = true;
    if (opt("--closure-size", "-S")) return S.closureSize = true;
    if (opt("--sigs")) return S.sigs = true;
    if (opt("--human-readable", "-h")) return S.human = true;
    if (opt("--json-format")) {
      if (val() != "1") throw Error("only '--json-format 1' is supported");
      return true;
    }
  } else if (is({"why-depends"})) {
    if (opt("--all", "-a")) return S.all = true;
    if (opt("--precise")) return S.precise = true;
    if (opt("--derivation")) return S.derivation = true;
  } else if (is({"diff-closures"})) {
    if (opt("--derivation")) return S.derivation = true;
  } else if (is({"search"})) {
    if (opt("--exclude", "-e")) return S.exclude.push_back(val()), true;
  } else if (is({"key"})) {
    if (opt("--key-name")) return S.keyName = val(), true;
  } else if (is({"copy"})) {
    if (opt("--from")) return S.from = val(), true;
    if (opt("--to")) return S.to = val(), true;
    if (opt("--no-check-sigs")) return S.noCheckSigs = true;
    if (opt("--out-link", "-o")) return S.outLink = val(), true;
    if (opt("--substitute-on-destination", "-s")) return S.substituteThere = true;
  } else if (is({"verify"})) {
    if (opt("--no-contents")) return S.noContents = true;
    if (opt("--no-trust")) return S.noTrust = true;
    if (opt("--sigs-needed", "-n")) {
      Str v = val();
      if (v.empty() || v.size() > 6 || v.find_first_not_of("0123456789") != Str::npos) throw Error("flag '" + a + "' needs a number, not '" + v +
          "'");
      return S.sigsNeeded = std::stoi(v), true;
    }
  } else if (is({"sign"})) {
    if (opt("--key-file", "-k")) return S.keyFile = val(), true;
  } else if (is({"delete"})) {
    if (opt("--ignore-liveness")) return S.ignoreLiveness = true;
  } else if (is({"gc"})) {
    if (opt("--dry-run")) return S.dryRun = true;
    if (opt("--max")) {
      Str v = val(), n = v;
      int shift = 0;
      if (size_t k = n.empty() ? Str::npos : Str("KMGT").find((char)toupper(n.back())); k != Str::npos) shift = 10 * ((int)k + 1), n.pop_back();
      if (n.empty() || n.size() > 15 || n.find_first_not_of("0123456789") != Str::npos)
          throw Error("flag '--max' needs a size such as 500M or 2G, not '" + v + "'");
      uint64_t x = std::stoull(n);
      if (x > UINT64_MAX >> shift) throw Error("size '" + v + "' is too large");
      return S.max = x << shift, true;
    }
  } else if (is({"ls"})) {
    if (opt("--long", "-l")) return S.longList = true;
    if (opt("--recursive", "-R")) return S.recursive = true;
    if (opt("--directory", "-d")) return S.directory = true;
  } else if (files) {
    if (opt("--name", "-n")) return S.name = val(), true;
    if (is({"prefetch-file"})) {
      if (opt("--hash-type")) return S.hashType = val(), true;
      if (opt("--expected-hash")) return S.expectedHash = val(), true;
      if (opt("--executable")) return S.executable = true;
      if (opt("--unpack")) return S.unpack = true;
    } else {
      if (opt("--mode")) return S.mode = val(), true;
      if (opt("--hash-algo")) return S.hashType = val(), true;
      if (opt("--dry-run")) return S.dryRun = true;
    }
  }
  // options of other commands, which main.cpp would take
  static const StrSet evaluation{"--no-update-lock-file", "--no-write-lock-file", "--recreate-lock-file", "--commit-lock-file", "--update-input",
      "--override-input", "--expr",
                                 "--file", "-f", "--arg", "--argstr", "--arg-from-file", "--arg-from-stdin"};
  static const StrSet others{"--json", "--raw", "--apply", "--out-link", "-o", "--no-link", "--print-out-paths", "--dry-run", "--rebuild",
      "--ignore-environment", "--ignore-env", "-i",
                             "--keep", "--unset", "-u", "--derivation", "--json-format", "--all-systems", "--legacy", "--recursive", "-r",
                                 "--closure-size", "-S", "--size", "-s",
                             "--no-build", "--template", "-t", "--name", "-n", "--flake", "--profile", "--type", "--hash-algo", "--from", "--sri",
                                 "--base16", "--base32", "--base64",
                             "--format", "--to", "--write-to", "--read-only", "--command", "-c", "-h"};
  if (a == "-h" && sub != "path-info") return false;
  bool evaluates = many || is({"dump-path", "why-depends", "diff-closures", "search"});
  if (others.count(a) || (evaluation.count(a) && !evaluates)) throw Error("unrecognised flag '" + a + "' for 'nix " + (command == "store" &&
      !sub.empty() ? "store " : "") + sub + "'");
  return false;
}
UriParts parseStoreUri(const Str &uri) {
  UriParts r;
  size_t q = uri.find('?');
  r.base = uri.substr(0, q);
  if (q != Str::npos)
    for (auto &x : splitStr(std::string_view(uri).substr(q + 1), '&')) {
      if (x.empty()) continue;
      size_t e = x.find('=');
      if (e == Str::npos) throw Error("bad parameter '" + x + "' in the store '" + r.base + "'");
      r.params[percentDecode(std::string_view(x).substr(0, e))] = percentDecode(std::string_view(x).substr(e + 1));
    }
  return r;
}
Str storeDirArg(const Str &uri) {
  auto u = parseStoreUri(uri);
  bool local = u.base == "local" || u.base == "local://";
  if (!local && u.base.find("://") == Str::npos) return absPath(uri);
  if ((local || u.base == "auto") && u.params.empty()) return storeRoot;
  if (auto i = u.params.find("use-roots-daemon"); local && i != u.params.end()) {
    askRootsDaemon = i->second == "true" || i->second == "1", u.params.erase(i);
    if (u.params.empty()) return storeRoot;
  }
  if (local && u.params.size() == 1 && u.params.count("root")) return absPath(u.params["root"]);
  throw Error("the store '" + u.base +
      "' is not supported: '--store' takes a directory, 'local?root=DIR', another machine (ssh://, ssh-ng://), 'daemon', unix://SOCKET "
      "or a binary cache (file://, https://, http://, s3://)");
}

// --- shared ---
Str showSize(int64_t bytes) {
  const char *unit = "KMGTPE";
  double d = (double)bytes / 1024;
  while ((int64_t)std::abs(d) > 1024 && unit[1]) d /= 1024, unit++;
  char b[48];
  snprintf(b, sizeof b, "%.1f %ciB", d, *unit);
  return b;
}
Strs inOrder(const StrSet &paths) {
  Strs r;
  StrSet seen;
  std::function<void(const Str &)> visit = [&](const Str &p) {
    if (!paths.count(p) || !seen.insert(p).second) return;
    if (auto i = store.query(p))
      for (auto &x : i->refs) visit(x);
    r.push_back(p);
  };
  for (auto &p : paths) visit(p);
  return r;
}
StrSet selectedPaths(const Strs &pos, bool build) {
  if (S.all) {
    if (!pos.empty()) throw Error("'--all' does not expect arguments");
    return store.allPaths();
  }
  StrSet r = installablePaths(pos, build, S.derivation, !S.fromStdin);
  return S.recursive && !S.noRecursive ? store.closure(r) : r;
}
static const Str &only(const Strs &pos, const char *what) {
  if (pos.size() != 1) throw Error(Str("this command needs exactly one argument: ") + what);
  return pos[0];
}

// --- path-info ---
int showPathInfo(const StrSet &ps, const std::map<Str, PathInfo> *other) {
  auto query = [&](const Str &p) -> std::optional<PathInfo> {
    if (!other) return store.query(p);
    auto i = other->find(p);
    return i == other->end() ? std::nullopt : std::optional<PathInfo>(i->second);
  };
  auto closed = [&](const Str &p) {   // the closure, each after what it refers to
    Strs r;
    StrSet seen;
    std::function<void(const Str &)> visit = [&](const Str &x) {
      auto i = seen.insert(x).second ? query(x) : std::nullopt;
      if (!i) return;
      for (auto &y : i->refs) visit(y);
      r.push_back(x);
    };
    visit(p);
    return r;
  };
  auto closureSize = [&](const Str &p) {
    uint64_t c = 0;
    for (auto &x : closed(p)) c += query(x)->narSize;
    return c;
  };
  if (S.json) {
    Json j = Json::object();
    for (auto &p : ps) {
      auto i = query(p);
      if (!i) {
        j[p] = Json();
        continue;
      }
      Json x = Json::object();
      x["narHash"] = i->hash.sri(), x["narSize"] = Json(i->narSize), x["references"] = Json::array(), x["ultimate"] = Json(i->ultimate),
          x["signatures"] = Json::array();
      for (auto &r : i->refs) x["references"].push(Json(r));
      std::sort(i->sigs.begin(), i->sigs.end());
      for (auto &r : i->sigs) x["signatures"].push(Json(r));
      x["deriver"] = i->deriver.empty() ? Json() : Json(i->deriver), x["ca"] = i->ca.empty() ? Json() : Json(i->ca);
      x["registrationTime"] = i->time ? Json(i->time) : Json(), x["storeDir"] = storeDir, x["version"] = Json(1);
      if (S.closureSize) x["closureSize"] = Json(closureSize(p));
      if (other)
        if (Json file = inCacheAs(p); !file.o.empty()) {
          x.o.insert(file.o.begin(), file.o.end());
          int64_t n = 0;
          for (auto &c : closed(p)) n += inCacheAs(c).get("downloadSize")->i;
          if (S.closureSize) x["closureDownloadSize"] = Json(n);
        }
      j[p] = x;
    }
    puts(jsonText(j).c_str());
    return 0;
  }
  size_t width = 0;
  if (S.size || S.closureSize || S.sigs)
    for (auto &p : ps) width = std::max(width, p.size());
  Strs order;
  if (other && S.all) order.assign(ps.begin(), ps.end());
  else if (other) {
    StrSet done;
    for (auto &p : ps) {
      if (!query(p)) throw Error("path '" + p + "' is not valid");
      for (auto &x : closed(p))
        if (ps.count(x) && done.insert(x).second) order.push_back(x);
    }
  } else order = inOrder(ps);
  for (auto &p : order) {
    auto i = query(p);
    if (!i) throw Error("path '" + p + "' is not valid");
    printf("%-*s", (int)width, p.c_str());
    auto num = [&](uint64_t n) { S.human ? printf("\t%10s", showSize((int64_t)n).c_str()) : printf("\t%11llu", (unsigned long long)n); };
    if (S.size) num(i->narSize);
    if (S.closureSize) num(closureSize(p));
    if (S.sigs) {
      Strs l;
      if (i->ultimate) l.push_back("ultimate");
      if (!i->ca.empty()) l.push_back("ca:" + i->ca);
      std::sort(i->sigs.begin(), i->sigs.end());
      l.insert(l.end(), i->sigs.begin(), i->sigs.end());
      printf("\t%s", joinStr(" ", l).c_str());
    }
    puts("");
  }
  return 0;
}
static int cmdPathInfo(const Strs &pos) { return showPathInfo(selectedPaths(pos, false)); }

// --- why-depends ---
static int cmdWhyDepends(const Strs &pos) {
  if (pos.size() != 2) throw Error("'nix why-depends' needs two arguments: a package and what it may depend on");
  auto one = [](const StrSet &s, const Str &what) {
    if (s.size() != 1) throw Error("'" + what + "' has " + std::to_string(s.size()) + " store paths; name one of its outputs (with ^OUTPUT)");
    return *s.begin();
  };
  const Str from = one(installablePaths({pos[0]}, true, S.derivation, false), pos[0]);
  StrSet all = store.closure({from});
  Str to = one(installablePaths({pos[1]}, false, S.derivation, false), pos[1]);
  if (!all.count(to)) {
    logMsg("'" + from + "' does not depend on '" + to + "'");
    return 0;
  }
  std::map<Str, StrSet> refs, users;
  for (auto &p : all)
    for (auto i = store.query(p); auto &r : i->refs) refs[p].insert(r), users[r].insert(p);
  std::map<Str, size_t> dist{{to, 0}};   // steps to the dependency
  for (Strs todo{to}; !todo.empty();) {
    Strs next;
    for (auto &p : todo)
      for (auto &u : users[p])
        if (dist.emplace(u, dist[p] + 1).second) next.push_back(u);
    todo = next;
  }
  const Str grey = "\x1b[38;5;244m", normal = "\x1b[0m";
  // where the files of P have the hash parts of WANT: the lines to show
  auto places = [&](const Str &p, const StrSet &want) {
    std::map<Str, Strs> hits;
    std::function<void(const Str &)> walk = [&](const Str &rel) {
      Str f = p + rel, name = rel.empty() ? "/" : rel.substr(1);
      struct stat st;
      if (lstat(f.c_str(), &st) < 0) sysErr("getting status of '" + f + "'");
      if (S_ISDIR(st.st_mode)) {
        for (auto &n : listDir(f)) walk(rel + "/" + n);
        return;
      }
      bool link = S_ISLNK(st.st_mode);
      Str text = link ? readLink(f) : readFile(f);
      for (auto &w : want) {
        Str h = w.substr(11, 32), colour = w == to ? "\x1b[32;1m" : "\x1b[34;1m";
        size_t at = text.find(h);
        if (at == Str::npos) continue;
        size_t b = link || at < 32 ? 0 : at - 32;
        auto clean = [&](Str s) {
          for (char &c : s)
            if (!link && (c < 32 || c > 126)) c = '.';
          return s;
        };
        Str s = clean(text.substr(b, at - b)) + colour + h + normal + clean(text.substr(at + 32, link ? Str::npos : 32));
        hits[w].push_back(name + (link ? " -> " + s : ": …" + s + "…"));
      }
    };
    walk("");
    return hits;
  };
  bool done = false, self = from == to;
  StrSet seen;
  std::function<void(const Str &, const Str &, const Str &, const Str &)> show = [&](const Str &p, const Str &above, const Str &first,
      const Str &pad) {
    bool root = pad.empty(), again = seen.count(p);
    if (S.precise) printf("%s%s%s%s%s\n", above.c_str(), again ? grey.c_str() : "", root ? "" : "→ ", p.c_str(), normal.c_str());
    else if (root) puts(p.c_str());
    else printf("%s%s%s%s%s\n", above.c_str(), again && p != to ? grey.c_str() : "", first.c_str(), p.c_str(), normal.c_str());
    if (p == to && !self && !S.all) done = true;
    if (done || again || (!S.precise && !root && p == to)) return;
    seen.insert(p);
    std::vector<std::pair<size_t, Str>> next;
    StrSet want;
    for (auto &r : refs[p])
      if (dist.count(r) && (r != p || self)) next.push_back({dist[r], r}), want.insert(r);
    std::sort(next.begin(), next.end());
    std::map<Str, Strs> hits;
    if (S.precise) hits = places(p, want);
    for (size_t i = 0; i < next.size() && !done; i++) {
      const Str &r = next[i].second;
      bool last = !S.all || i + 1 == next.size();
      Str in = pad + (last ? "    " : "│   "), branch = last ? "└───" : "├───";
      if (S.precise) {
        for (auto &h : hits[r]) {
          printf("%s%s\n", (&h == &hits[r][0] ? pad + branch : in).c_str(), h.c_str());
          if (!S.all) break;
        }
        show(r, in, "", in);
      } else show(r, pad, branch, in);
      if (!S.all) break;
    }
  };
  show(from, "", "", "");
  return 0;
}

// --- the garbage collector ---
pid_t collectorClient = 0;
namespace {
struct Collector {
  StrSet live, busy;   // paths, closed; hash parts of paths that are being made
  std::map<Str, StrSet> links;   // the roots, with what has them there
  bool add(Str p, const Str &from) {
    if (startsWith(p, storeRoot + "/nix/store/")) p = p.substr(storeRoot.size());
    if (!inStore(p)) return false;
    Str s = p.substr(0, p.find('/', 11));
    if (isStorePath(s) && store.valid(s)) live.insert(s), links[s].insert(from);
    return true;
  }
  void roots(const Str &p, int depth = 0) {
    struct stat st;
    if (depth > 10 || lstat(p.c_str(), &st) < 0) return;
    if (S_ISDIR(st.st_mode)) {
      for (auto &n : listDir(p)) roots(p + "/" + n, depth + 1);
    } else if (S_ISLNK(st.st_mode)) {
      Str t = readLink(p);
      if (add(t, hostPath(p))) return;
      t = canonPath(t[0] == '/' ? t : dirName(p) + "/" + t);
      if (!exists(t)) {
        if (startsWith(p, "/nix/var/nix/gcroots/auto/")) unlink(p.c_str());   // its result link is gone
      } else roots(t, depth + 1);
    }
  }
  // what running programs use: their mappings, programs and environments
  void programs() {
    scan();
    if (!askRootsDaemon) return;
    for (auto &p : rootsOfDaemon()) add(p, "{roots-daemon}");
  }
  void scan() {
    std::set<pid_t> mine;   // this process and those that run it: their arguments name what "store delete" is to delete
    for (pid_t top : {getpid(), collectorClient}) for (pid_t p = top; p > 1 && mine.insert(p).second;) try {
        Str t = readFile("/proc/" + std::to_string(p) + "/stat");
        p = (pid_t)std::stol(t.substr(t.rfind(')') + 4));
      } catch (std::exception &) {
        break;
      }
    for (auto &n : listDir("/proc")) {
      if (n.find_first_not_of("0123456789") != Str::npos) continue;
      Str all;
      for (auto *f : {"/maps", "/environ", "/cmdline"}) try {
          if (f[1] == 'c' && mine.count((pid_t)std::stol(n))) continue;
          all += readFile("/proc/" + n + f) + "\n";
        } catch (Error &) {
        }
      for (size_t p = 0; (p = all.find("/nix/store/", p)) != Str::npos; p += 11) {
        size_t e = p + 11;
        while (e < all.size() && (isalnum((unsigned char)all[e]) || (all[e] && strchr("+-._?=", all[e])))) e++;
        add(all.substr(p, e - p), "/proc/" + n);
      }
    }
  }
  // what running processes of stock Nix use: each has a list of paths, locked while it lives. They add to it only while nobody
  // collects. A path can be one that is being made, with files beside it that have the same hash part in their names.
  void temporary() {
    for (auto &n : listDir("/nix/var/nix/temproots")) {
      Str f = "/nix/var/nix/temproots/" + n;
      int fd = open(f.c_str(), O_RDWR | O_CLOEXEC);
      if (fd < 0) continue;
      if (flock(fd, LOCK_EX | LOCK_NB) == 0) {   // its process is gone
        unlink(f.c_str());
        if (write(fd, "d", 1) < 0) {}
      } else {
        Str all = readFile(f);
        for (size_t p = 0, e; (e = all.find('\0', p)) != Str::npos; p = e + 1) {
          Str s = all.substr(p, e - p);
          if (isStorePath(s)) busy.insert(s.substr(11, 32)), add(s, "/nix/var/nix/temproots/" + n);
        }
      }
      close(fd);
    }
  }
  // keep-derivations and keep-outputs: what made a live path, and what a live derivation made
  void related() {
    Strs todo(live.begin(), live.end());
    auto keep = [&](const Str &p) {
      if (p.empty() || live.count(p) || !store.valid(p)) return;
      for (auto &x : store.closure({p}))
        if (live.insert(x).second) todo.push_back(x);
    };
    while (!todo.empty()) {
      const Str p = todo.back();
      todo.pop_back();
      if (!endsWith(p, ".drv")) {
        if (auto i = store.query(p); i && conf.keepDerivations) keep(i->deriver), keep(store.outputDeriver(p));
      } else if (conf.keepOutputs)
        for (auto &[k, o] : store.readDrv(p).outputs)
          if (auto x = store.outputPath(p, k)) keep(*x);
    }
  }
  struct Running {};
  explicit Collector(Running) { scan(); }   // only what running programs use
  Collector() { roots("/nix/var/nix/gcroots"), roots("/nix/var/nix/profiles"), programs(); }   // only the roots
  // takes the collector's lock alone. IGNORE: only what processes use now counts, not the roots
  Collector(int lockFd, bool ignore, bool closed = true, bool all = false) {
    if (flock(lockFd, LOCK_EX | LOCK_NB) < 0) {
      logMsg("waiting for other nix processes to end...");
      flock(lockFd, LOCK_EX);
    }
    if (!ignore) roots("/nix/var/nix/gcroots"), roots("/nix/var/nix/profiles"), programs();
    temporary();
    if (closed) live = store.closure(live);
    if (all) related();
  }
  static bool locked(const Str &p) {
    int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    bool r = fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) < 0;
    if (fd >= 0) close(fd);
    return r;
  }

  uint64_t freed = 0;
  size_t count = 0;
  static uint64_t bytes(const Str &p) {   // that go when P does: a file with other links stays
    struct stat st;
    if (lstat(p.c_str(), &st) < 0) return 0;
    uint64_t n = S_ISREG(st.st_mode) && st.st_nlink == 1 ? (uint64_t)st.st_size : 0;
    if (S_ISDIR(st.st_mode) && (st.st_mode & 0500) == 0500)
      for (auto &x : listDir(p)) n += bytes(p + "/" + x);
    return n;
  }
  // all that is not live, or until MAX is freed; what goes is put in GONE
  void collect(std::optional<uint64_t> max, StrSet *gone = nullptr);
  void remove(const Str &p) {
    if (verbosity) logMsg("deleting '" + p + "'");
    freed += bytes(p), count++;
    store.remove({p});
  }
  void unlinked() {
    if (exists("/nix/store/.links"))   // what "optimise" links to, and no path has any more
      for (auto &n : listDir("/nix/store/.links")) {
        Str f = "/nix/store/.links/" + n;
        struct stat st;
        if (lstat(f.c_str(), &st) == 0 && st.st_nlink == 1) freed += (uint64_t)st.st_size, unlink(f.c_str());
      }
  }
  int finish() {
    unlinked();
    printf("%zu store paths deleted, %s freed\n", count, showSize((int64_t)freed).c_str());
    return 0;
  }
};
}  // namespace
StrSet runningRoots() {
  StrSet r;
  for (auto &[p, from] : Collector(Collector::Running()).links) r.insert(p);
  return r;
}
bool askRootsDaemon = false;
std::map<Str, StrSet> gcRoots() { return Collector().links; }

void Collector::collect(std::optional<uint64_t> max, StrSet *gone) {
  StrSet dead;
  for (auto &p : store.allPaths())
    if (!live.count(p)) dead.insert(p);
  Strs order = inOrder(dead);
  std::reverse(order.begin(), order.end());   // nothing may refer to what is gone, should this stop
  for (auto &p : order) {
    if (live.count(p)) continue;
    if (max && freed >= *max) return logMsg("freed " + showSize((int64_t)freed) + " as asked; stopping");
    if (locked(p + ".lock")) live.merge(store.closure({p}));   // a process is at work on it
    else if (remove(p); gone) gone->insert(p);
  }
  for (auto &n : listDir(storeDir))   // left by interrupted runs
    if (n != ".links" && !live.count(storeDir + "/" + n) && !busy.count(n.substr(0, 32)) && !locked(storeDir + "/" + n) &&
        !store.valid(storeDir + "/" + n))
      removeAll(storeDir + "/" + n);
  for (Str d : {"/nix/var/nix/tmp/", "/nix/var/nix/builds/nfcxx-"})   // stock Nix has its own folders in builds
    if (exists(dirName(d + "x")))
      for (auto &n : listDir(dirName(d + "x")))
        if (Str f = dirName(d + "x") + "/" + n; startsWith(f, d)) removeAll(f);
}
static int storeGc(int lockFd) {
  if (S.max && S.dryRun) throw Error("options --max and --dry-run cannot be combined");
  if (!S.show.empty() && (S.max || S.dryRun)) throw Error("the roots, or what is live or dead, are shown without a limit for what to delete");
  if (S.show == "roots") {
    std::set<std::pair<Str, Str>> all;
    for (auto &[p, from] : gcRoots())
      for (auto &l : from) all.insert({l, p});
    for (auto &[l, p] : all) printf("\"%s\" -> %s\n", l.c_str(), p.c_str());
    return 0;
  }
  Collector c(lockFd, false, true, true);
  if (S.show == "live") {
    for (auto &p : c.live) puts(p.c_str());
    return 0;
  }
  if (S.dryRun || !S.show.empty()) {
    size_t n = 0;
    for (auto &p : store.allPaths())
      if (!c.live.count(p)) puts(p.c_str()), n++;
    if (S.show.empty()) printf("%zu store paths would be deleted\n", n);
    return 0;
  }
  c.collect(S.max);
  return c.finish();
}
static void deletePaths(Collector &c, const StrSet &want, bool ignore) {
  auto no = [](const Str &p, const Str &why) { throw Error("cannot delete path '" + p + "' since " + why); };
  for (auto &p : want) {   // all of them can go, or none goes
    if (c.live.count(p) || c.busy.count(p.substr(11, 32)))
      no(p, ignore ? "a running nix process uses it" : "it is still alive: a root of the garbage collector or a running program needs it");
    if (c.locked(p + ".lock")) no(p, "a running nix process has it locked");
    for (auto &r : store.referrers(p))
      if (!want.count(r)) no(p, "'" + r + "' refers to it");
  }
  Strs order = inOrder(want);
  std::reverse(order.begin(), order.end());
  for (auto &p : order)
    if (store.valid(p) || exists(p)) c.remove(p);   // not valid: left by an interrupted run
}
static int storeDelete(const Strs &pos, int lockFd) {
  StrSet want = selectedPaths(pos, false);
  Collector c(lockFd, S.ignoreLiveness);
  deletePaths(c, want, S.ignoreLiveness);
  return c.finish();
}
// collects when the disk has less than min-free, until it has max-free; not when another process uses the store
void makeRoom(int lockFd) {
  const uint64_t least = conf.num("min-free"), most = conf.num("max-free");
  struct statvfs s;
  if (!least || statvfs(storeDir.c_str(), &s) < 0) return;
  const uint64_t have = (uint64_t)s.f_bavail * s.f_frsize;
  if (have >= least || have >= most || flock(lockFd, LOCK_EX | LOCK_NB) < 0) return;
  logMsg("the disk has only " + showSize((int64_t)have) + " left; collecting garbage...");
  Collector c(lockFd, false, true, true);
  c.collect(most - have);
  c.unlinked();
  logMsg(std::to_string(c.count) + " store paths deleted, " + showSize((int64_t)c.freed) + " freed");
  flock(lockFd, LOCK_UN);
}
std::map<Str, Str> collectorRoots(int lockFd) {
  std::map<Str, Str> r;
  for (auto &[p, from] : Collector(lockFd, false, false).links)
    for (auto &l : from) r[startsWith(l, storeRoot + "/nix/") ? l.substr(storeRoot.size()) : l] = p;
  return r;
}
Collected collectFor(Collect what, const StrSet &paths, std::optional<uint64_t> max, int lockFd) {
  Collector c(lockFd, false, true, what != Collect::these);
  Collected r;
  if (what == Collect::live) r.paths = c.live;
  else if (what == Collect::dead) {
    for (auto &p : store.allPaths())
      if (!c.live.count(p)) r.paths.insert(p);
  } else {
    if (what == Collect::these) deletePaths(c, paths, false), r.paths = paths;
    else c.collect(max, &r.paths);
    c.unlinked();
  }
  r.freed = c.freed;
  return r;
}

// --- verify, sign, repair, optimise ---
static int storeVerify(const Strs &pos) {
  StrSet want = selectedPaths(pos, false);
  Strs ps(want.begin(), want.end());
  std::vector<Strs> said(ps.size());
  std::vector<int> bad(ps.size());
  std::map<Str, Strs> more;   // signatures from elsewhere
  for (auto &uri : S.substituters)
    for (auto &[p, l] : signaturesFrom(uri, want)) more[p].insert(more[p].end(), l.begin(), l.end());
  parallelFor(ps.size(), 4, [&](size_t n) {
    const Str &p = ps[n];
    if (verbosity) logMsg("checking '" + p + "'...");
    try {
      auto i = store.query(p);
      if (!i) throw Error("path '" + p + "' is not valid");
      if (!S.noContents)
        if (Hash h = narHash(p); !(h == i->hash)) {
          bad[n] |= 1;
          said[n].push_back("path '" + p + "' was modified! expected hash 'sha256:" + i->hash.base32() + "', got 'sha256:" + h.base32() + "'");
        }
      if (auto m = more.find(p); m != more.end())
        for (auto &s : m->second)
          if (std::find(i->sigs.begin(), i->sigs.end(), s) == i->sigs.end()) i->sigs.push_back(s);
      if (!S.noTrust && !(i->ultimate && !S.sigsNeeded) && i->trustedSigs() < (size_t)std::max(1, S.sigsNeeded)) bad[n] |= 2,
          said[n].push_back("path '" + p + "' is untrusted");
    } catch (std::exception &e) {
      bad[n] |= 4, said[n].push_back(Str("error: ") + e.what());
    }
  });
  int rc = 0;
  for (size_t n = 0; n < ps.size(); n++) {
    rc |= bad[n];
    for (auto &s : said[n]) logMsg(s);
  }
  return rc;
}
static int storeSign(const Strs &pos) {
  if (S.keyFile.empty()) throw Error("required argument '--key-file' is missing");
  auto key = SecretKey::parse(readFile(absPath(S.keyFile)));
  size_t n = 0;
  for (auto &p : selectedPaths(pos, false)) {
    auto i = store.query(p);
    if (!i) throw Error("path '" + p + "' is not valid");
    n += store.addSigs(p, {key.sign(i->fingerprint())});
  }
  logMsg("added " + std::to_string(n) + " signatures");
  return 0;
}
// copies of paths and of all that they refer to, whose names are those of their contents
StrMap makeContentAddressed(const std::map<Str, PathInfo> &infos, const std::function<Str(const PathInfo &, const TmpDir &)> &tree) {
  StrMap made;
  std::function<void(const Str &)> visit = [&](const Str &p) {
    if (!made.emplace(p, "").second) return;
    PathInfo i = infos.at(p);
    const bool self = i.refs.erase(p);
    const Str was = hashPart(p);
    StrMap to;
    PathInfo n;
    for (auto &r : i.refs) {
      visit(r);
      const Str &x = made.at(r);
      if (x.empty()) throw Error("the references of '" + p + "' form a cycle");
      n.refs.insert(x);
      if (x != r) to[hashPart(r)] = hashPart(x);
    }
    TmpDir t;
    const Str from = tree(i, t);
    Hash h = hashModulo("nar", "sha256", from, self ? was : "", to);
    n.path = makeCaPath("nar", h, storeName(p), n.refs, self), n.ca = caText("nar", h);
    made[p] = n.path;
    logMsg("rewriting '" + p + "' to '" + n.path + "'");
    PathLock l(n.path);
    if (store.valid(n.path)) return;
    if (self) to[was] = hashPart(n.path), n.refs.insert(n.path);
    rewriteTree(from, t.path + "/x", to);
    n.hash = narHash(t.path + "/x", &n.narSize);
    installPath(t.path + "/x", n.path);
    store.registerPaths({n});
  };
  for (auto &[p, i] : infos) visit(p);
  return made;
}
static int storeMakeContentAddressed(const Strs &pos) {
  StrSet top;
  std::map<Str, PathInfo> infos;
  std::unique_ptr<Side> from, to;
  if (!S.to.empty()) to = sideOf(S.to, true);
  if (S.from.empty()) {
    top = selectedPaths(pos, true);
    for (auto &p : store.closure(top)) infos[p] = *store.query(p);
  } else {
    from = sideOf(S.from, false);
    top = installablePaths(pos, false, false, false);
    conf.requireSigs = false;   // what gets a new name by its contents needs nobody's word for them
    infos = from->infos(top, true, false);
    for (auto &p : top)
      if (!infos.count(p)) throw Error("path '" + p + "' is not valid in '" + from->name + "'");
  }
  StrMap made = makeContentAddressed(infos, [&](const PathInfo &i, const TmpDir &t) {
    if (from) {
      const Str at = t.path + "/from";
      from->get(i, [&](const Source &s) { narRestore(s, at); });
      if (!(narHash(at) == i.hash)) throw Error("path '" + i.path + "' has other contents in '" + from->name + "' than it is registered with");
      return at;
    }
    if (!(narHash(i.path) == i.hash))
      throw Error("the contents of path '" + i.path + "' have changed since it was registered; see 'nix store verify' and 'repair'");
    return i.path;
  });
  if (to) {
    StrSet all;
    for (auto &[p, n] : made) all.insert(n);
    std::map<Str, PathInfo> now;
    for (auto &p : all) now[p] = *store.query(p);
    auto here = sideOf("", false);
    copyBetween(*here, *to, now, "to '" + to->name + "'");
  }
  Json j = Json::object();
  j["rewrites"] = Json::object();
  for (auto &p : top) {
    if (S.json) j["rewrites"][p] = made.at(p);
    else logMsg("rewrote '" + p + "' to '" + made.at(p) + "'");
  }
  if (S.json) puts(jsonText(j).c_str());
  return 0;
}
// those in PATHS only, or in all of the store
static std::pair<uint64_t, size_t> optimise(const Strs *paths) {
  const Str links = "/nix/store/.links";
  mkdirs(links);
  size_t files = 0;
  uint64_t saved = 0;
  std::set<ino_t> known;
  struct stat st;
  if (!paths)
    for (auto &n : listDir(links))
      if (lstat((links + "/" + n).c_str(), &st) == 0) known.insert(st.st_ino);
  TmpDir tmp;
  auto file = [&](const Str &f, const struct stat &s) {
    if (known.count(s.st_ino) || s.st_mode & 0222) return;   // a writable one is not as the store made it
    Hash h = narHash(f);
    Str l = links + "/" + h.base32();
    struct stat ls;
    if (lstat(l.c_str(), &ls) == 0 && (ls.st_size != s.st_size || !(narHash(l) == h))) unlink(l.c_str());   // damaged: not to spread
    if (link(f.c_str(), l.c_str()) == 0) return (void)known.insert(s.st_ino);
    if (errno == EMLINK || errno == ENOSPC) return;
    if (errno != EEXIST) sysErr("linking '" + l + "' to '" + f + "'");
    if (lstat(l.c_str(), &ls) < 0 || ls.st_ino == s.st_ino) return;
    Str t = tmp.path + "/link", dir = dirName(f);
    if (link(l.c_str(), t.c_str()) < 0) {
      if (errno == EMLINK) return;   // ext4 has at most 65000 for a file
      sysErr("linking '" + t + "' to '" + l + "'");
    }
    if (dir != storeDir) chmod(dir.c_str(), 0755);
    if (rename(t.c_str(), f.c_str()) < 0) sysErr("replacing '" + f + "'");
    if (dir != storeDir) {
      chmod(dir.c_str(), 0555);
      timespec m[2] = {{1, 0}, {1, 0}};
      utimensat(AT_FDCWD, dir.c_str(), m, AT_SYMLINK_NOFOLLOW);
    }
    files++;
    if (s.st_nlink == 1) saved += (uint64_t)s.st_size;
  };
  std::function<void(const Str &)> walk = [&](const Str &p) {
    struct stat s;
    if (lstat(p.c_str(), &s) < 0) sysErr("getting status of '" + p + "'");
    if (S_ISREG(s.st_mode)) file(p, s);
    else if (S_ISDIR(s.st_mode))
      for (auto &n : listDir(p)) walk(p + "/" + n);
  };
  for (auto &p : paths ? StrSet(paths->begin(), paths->end()) : store.allPaths())
    if (exists(p)) walk(p);
  return {saved, files};
}
std::pair<uint64_t, size_t> optimiseStore() { return optimise(nullptr); }
void optimisePaths(const Strs &paths) { optimise(&paths); }
static int storeOptimise() {
  auto [saved, files] = optimiseStore();
  printf("%s freed by hard-linking %zu files\n", showSize((int64_t)saved).c_str(), files);
  return 0;
}

// --- files: ls, cat, dump-path, add, prefetch-file ---
static Str storeFile(const Strs &pos) {   // a path in the store, in a valid store path, that exists
  Str p = only(pos, "a path in the store");
  if (startsWith(p, storeRoot + "/nix/store/")) p = p.substr(storeRoot.size());
  p = canonPath(p[0] == '/' ? p : throw Error("path '" + p + "' is not in the Nix store"));
  Str s = toStorePath(p);
  if (!store.valid(s)) throw Error("path '" + s + "' is not a valid store path");
  // a link on the way would lead out of the store path
  for (size_t e = p.find('/', s.size() + 1); s.size() < p.size() && e != Str::npos; e = p.find('/', e + 1)) {
    struct stat st;
    if (lstat(p.substr(0, e).c_str(), &st) < 0 || !S_ISDIR(st.st_mode)) throw Error("path '" + p + "' does not exist");
  }
  if (!exists(p)) throw Error("path '" + p + "' does not exist");
  return p;
}
static int storeLs(const Strs &pos) {
  Str top = storeFile(pos);
  if (S.json) {
    if (S.directory) throw Error("'--directory' is useless with '--json'");
    std::function<Json(const Str &, bool)> tree = [&](const Str &p, bool in) {
      struct stat st;
      if (lstat(p.c_str(), &st) < 0) sysErr("getting status of '" + p + "'");
      Json j = Json::object();
      j["type"] = Str(S_ISDIR(st.st_mode) ? "directory" : S_ISLNK(st.st_mode) ? "symlink" : "regular");
      if (S_ISREG(st.st_mode)) {
        j["size"] = Json((uint64_t)st.st_size);
        if (st.st_mode & S_IXUSR) j["executable"] = Json(true);
      } else if (S_ISLNK(st.st_mode)) j["target"] = readLink(p);
      else {
        j["entries"] = Json::object();
        for (auto &n : listDir(p)) j["entries"][n] = in ? tree(p + "/" + n, true) : Json::object();
      }
      return j;
    };
    puts(tree(top, S.recursive).dump().c_str());
    return 0;
  }
  std::function<void(const Str &, const Str &, bool)> list = [&](const Str &p, const Str &name, bool in) {
    struct stat st;
    if (lstat(p.c_str(), &st) < 0) sysErr("getting status of '" + p + "'");
    bool dir = S_ISDIR(st.st_mode), link = S_ISLNK(st.st_mode);
    if (in && dir) {
      for (auto &n : listDir(p)) list(p + "/" + n, name + "/" + n, false);
      return;
    }
    if (S.longList) printf("%s %20llu ", dir ? "dr-xr-xr-x" : link ? "lrwxrwxrwx" : st.st_mode & S_IXUSR ? "-r-xr-xr-x" : "-r--r--r--",
        S_ISREG(st.st_mode) ? (unsigned long long)st.st_size : 0ull);
    printf("%s%s\n", name.c_str(), S.longList && link ? (" -> " + readLink(p)).c_str() : "");
    if (dir && S.recursive && !S.directory)
      for (auto &n : listDir(p)) list(p + "/" + n, name + "/" + n, false);
  };
  struct stat st;
  bool dir = lstat(top.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  list(top, dir ? "." : baseName(top), !S.directory);
  return 0;
}
static void out(const char *p, size_t n) {
  if (fwrite(p, 1, n, stdout) != n) throw Error(Str("writing the output: ") + strerror(errno));
}
static int storeCat(const Strs &pos) {
  Str p = storeFile(pos);
  struct stat st;
  if (lstat(p.c_str(), &st) < 0 || !S_ISREG(st.st_mode)) throw Error("path '" + p + "' is not a regular file");
  Str s = readFile(p);
  out(s.data(), s.size());
  return 0;
}
static int storeDump(const Strs &pos) {
  StrSet ps = selectedPaths(pos, false);
  if (ps.size() != 1) throw Error("this command requires exactly one store path");
  if (!store.valid(*ps.begin())) throw Error("path '" + *ps.begin() + "' is not valid");
  narDump(*ps.begin(), out);
  return 0;
}
static int storeAdd(const Str &sub, const Strs &pos) {
  if (pos.empty()) throw Error("'nix store " + sub + "' needs a path");
  Str mode = !S.mode.empty() ? S.mode : sub == "add-file" ? "flat" : "nar", algo = S.hashType.empty() ? "sha256" : S.hashType;
  hashSize(algo);
  if (mode != "nar" && mode != "flat" && mode != "text" && mode != "git") throw Error("unknown mode '" + mode + "', expect 'nar', 'flat', 'text' or 'git'");
  if (mode == "text" && algo != "sha256") throw Error("the mode 'text' needs the hash algorithm sha256");
  if (mode == "git") needFeature("git-hashing");
  for (auto &a : pos) {
    Str p = absPath(a), name = S.name.empty() ? baseName(p) : S.name;
    if (!exists(p)) throw Error("path '" + p + "' does not exist");
    if (mode != "nar" && mode != "git" && isDir(p)) throw Error("'" + p + "' is a directory: the mode '" + mode + "' is for files");
    checkName(name);
    puts((S.dryRun ? makeCaPath(mode, hashPathBy(mode, algo, p), name, {}, false) : mode == "text" ? store.addText(name, readFile(p), {})
        : store.addPathBy(mode, name, p, algo)).c_str());
  }
  return 0;
}
std::pair<Str, Hash> prefetchFile(const Str &url) {
  bool nar = S.unpack || S.executable;
  Str name = S.name;
  if (name.empty()) {
    name = percentDecode(baseName(std::string_view(url).substr(0, url.find_first_of("?#"))));
    try {
      checkName(name);
    } catch (Error &e) {
      throw Error("the file name in the URL '" + url + "' cannot be a store path's: " + e.what() + "; use '--name'");
    }
  }
  std::optional<Hash> want;
  if (!S.expectedHash.empty()) {
    bool typed = S.expectedHash.find_first_of(":-") != Str::npos;
    want = parseHash(S.expectedHash, !S.hashType.empty() ? S.hashType : typed ? "" : "sha256");
  }
  Str algo = want ? want->algo : S.hashType.empty() ? "sha256" : S.hashType, p;
  hashSize(algo);
  std::optional<Hash> got;
  if (want && store.valid(p = makeFixedPath(nar, *want, name))) got = want;
  else {
    TmpDir t;
    Str f = t.path + "/a";
    downloadFile(url, f);
    if (S.unpack) {
      f = unpackArchive(f, t.path + "/x", nullptr);
      if (auto l = listDir(f); f == t.path + "/x" && l.size() == 1) f += "/" + l[0];
    } else chmod(f.c_str(), S.executable ? 0755 : 0644);
    if (nar) {
      Hasher h(algo);
      narDump(f, [&](const char *q, size_t n) { h.update(q, n); });
      got = h.finish();
    } else got = hashFile(algo, f);
    if (want && !(*got == *want)) throw Error("hash mismatch for '" + url + "':\n         specified: " + want->sri() + "\n            got:    " +
        got->sri());
    p = store.addPath(name, f, nar, algo);
  }
  return {p, *got};
}
static int storePrefetch(const Strs &pos) {
  const Str &url = only(pos, "a URL");
  auto [p, got] = prefetchFile(url);
  if (S.json) {
    Json j = Json::object();
    j["hash"] = got.sri(), j["storePath"] = p;
    puts(jsonText(j).c_str());
  } else logMsg("Downloaded '" + url + "' to '" + p + "' (hash '" + got.sri() + "').");
  return 0;
}

// --- the rest ---
static int storeDiff(const Strs &pos) {
  if (pos.size() != 2) throw Error("'nix store diff-closures' needs two arguments: before and after");
  struct Package {
    StrSet versions;
    int64_t size = 0;
  };
  auto packages = [&](const Str &arg) {
    std::map<Str, Package> r;
    for (auto &p : store.closure(installablePaths({arg}, true, S.derivation, false))) {
      Str n = storeName(p), version;
      size_t d = n.rfind('-');   // the output's name; "-unstable" looks the same
      if (d != Str::npos && d + 1 < n.size()) {
        Str o = n.substr(d + 1);
        if (o == "lib32" || o == "lib64" || std::all_of(o.begin(), o.end(), [](char c) { return c >= 'a' && c <= 'z'; })) n.resize(d);
      }
      for (size_t i = 0; i + 1 < n.size(); i++)
        if (n[i] == '-' && !isalpha((unsigned char)n[i + 1])) {
          version = n.substr(i + 1), n.resize(i);
          break;
        }
      r[n].versions.insert(version), r[n].size += (int64_t)store.query(p)->narSize;
    }
    return r;
  };
  auto before = packages(pos[0]), after = packages(pos[1]);
  StrSet names;
  for (auto *m : {&before, &after})
    for (auto &[n, x] : *m) names.insert(n);
  for (auto &n : names) {
    auto &a = before[n], &b = after[n];
    auto less = [](const StrSet &x, const StrSet &y) {
      Strs r;
      for (auto &v : x)
        if (!y.count(v)) r.push_back(v.empty() ? "ε" : v);
      return r;
    };
    auto text = [](const Strs &l) { return l.empty() ? Str("∅") : joinStr(", ", l); };
    Strs gone = less(a.versions, b.versions), came = less(b.versions, a.versions), l;
    int64_t delta = b.size - a.size;
    if (!gone.empty() || !came.empty()) l.push_back(text(gone) + " → " + text(came));
    if (std::abs(delta) >= 8 * 1024) l.push_back((delta > 0 ? "\x1b[31;1m" : "\x1b[32;1m") + showSize(delta) + "\x1b[0m");
    if (!l.empty()) printf("%s: %s\n", n.c_str(), joinStr(", ", l).c_str());
  }
  return 0;
}
static int storeInfo() {
  Str url = "local://?root=" + storeRoot;
  if (S.json) {
    Json j = Json::object();
    j["url"] = url, j["version"] = "2.34.6", j["trusted"] = Json(true);
    puts(jsonText(j).c_str());
  } else logMsg("Store URL: " + url + "\nVersion: 2.34.6\nTrusted: 1");
  return 0;
}
static int storeHashPart(const Strs &pos) {
  const Str &h = only(pos, "the hash part of a store path");
  if (h.size() != 32 || !isStorePath("/nix/store/" + h + "-x")) throw Error("invalid hash part");
  auto all = store.allPaths();
  auto it = all.lower_bound("/nix/store/" + h);
  if (it == all.end() || !startsWith(*it, "/nix/store/" + h)) throw Error("there is no store path corresponding to '" + h + "'");
  puts(it->c_str());
  return 0;
}
static int cmdKey(const Strs &pos) {
  Str s = pos.empty() ? "" : pos[0];
  if (pos.size() > 1) throw Error("unexpected argument '" + pos[1] + "'");
  Str r;
  if (s == "generate-secret") {
    if (S.keyName.empty()) throw Error("required argument '--key-name' is missing");
    r = SecretKey::generate(S.keyName).text();
  } else if (s == "convert-secret-to-public") r = SecretKey::parse(readFile("/dev/stdin")).publicText();
  else throw Error("supported 'nix key' subcommands: generate-secret, convert-secret-to-public");
  out(r.data(), r.size());
  return 0;
}

std::optional<int> storeCommand(const Str &command, const Strs &args, int lockFd) {
  Strs pos = args;
  Str s = command;
  if (command == "store") {
    s = pos.empty() ? "" : pos[0];
    if (!pos.empty()) pos.erase(pos.begin());
  } else if (command != "path-info" && command != "why-depends" && command != "copy" && command != "key" && command != "search" && command != "nar" && command != "config" &&
      command != "realisation") return {};
  auto none = [&] {
    if (!pos.empty()) throw Error("unexpected argument '" + pos[0] + "'");
  };
  if (s == "gc") return none(), storeGc(lockFd);
  flock(lockFd, LOCK_SH);
  if (command == "nar") return cmdNar(pos);
  if (command == "config") return cmdConfig(pos);
  if (command == "realisation") return cmdRealisation(pos);
  if (!elsewhere.empty())
    if (auto r = elsewhereCommand(command == "store" ? "store " + s : command, pos)) return r;
  if (command != "store")
    return s == "path-info" ? cmdPathInfo(pos) : s == "why-depends" ? cmdWhyDepends(pos) : s == "copy" ? cmdCopy(pos) : s == "key" ? cmdKey(pos)
        : cmdSearch(pos);
  if (s == "delete") return storeDelete(pos, lockFd);
  if (s == "add" || s == "add-path" || s == "add-file") return storeAdd(s, pos);
  if (s == "prefetch-file") return storePrefetch(pos);
  if (s == "verify") return storeVerify(pos);
  if (s == "sign") return storeSign(pos);
  if (s == "copy-sigs") return copySigs(pos);
  if (s == "copy-log") return copyLog(pos);
  if (s == "make-content-addressed") return storeMakeContentAddressed(pos);
  if (s == "repair") {
    for (auto &p : selectedPaths(pos, false)) repairPath(p);
    return 0;
  }
  if (s == "optimise" || s == "optimize") return none(), storeOptimise();
  if (s == "ls") return storeLs(pos);
  if (s == "cat") return storeCat(pos);
  if (s == "dump-path") return storeDump(pos);
  if (s == "info" || s == "ping") return none(), storeInfo();
  if (s == "diff-closures") return storeDiff(pos);
  if (s == "path-from-hash-part") return storeHashPart(pos);
  if (s == "__copy-peer") return copyPeer();
  if (s == "__serve") return serveStore(pos == Strs{"write"});
  throw Error("supported 'nix store' subcommands: add, add-file, add-path, cat, copy-log, copy-sigs, delete, diff-closures, dump-path, gc, "
              "info, ls, make-content-addressed, optimise, path-from-hash-part, prefetch-file, repair, roots-daemon, sign, verify");
}
