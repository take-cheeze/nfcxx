// "nfcxx nix-store": its options, --query, --realise and the small operations; nixops.cpp has the others (docs/notes/nix.md, "The old commands")
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>

#include "build.hpp"
#include "old.hpp"
#include "shell.hpp"
#include "storecmd.hpp"

// Operations, and the options that each has. Options may come before the operation.
static const std::map<Str, StrSet> &operations() {
  static const std::map<Str, StrSet> all{
      {"query", {"--outputs", "--requisites", "-R", "--references", "--referrers", "--referers", "--referrers-closure", "--referers-closure", "--deriver",
                 "-d", "--valid-derivers", "--binding", "-b", "--hash", "--size", "--tree", "--graph", "--graphml", "--resolve", "--roots", "--use-output", "-u",
                 "--force-realise", "--force-realize", "-f", "--include-outputs"}},
      {"realise", {"--dry-run", "--check", "--repair", "--ignore-unknown"}},
      {"add", {}}, {"add-fixed", {"--recursive"}}, {"print-fixed-path", {"--recursive"}},
      {"delete", {"--ignore-liveness"}}, {"gc", {"--print-roots", "--print-live", "--print-dead", "--delete", "--max-freed"}},
      {"dump", {}}, {"restore", {}}, {"export", {}}, {"import", {}}, {"read-log", {}}, {"print-env", {}},
      {"dump-db", {}}, {"load-db", {}}, {"register-validity", {"--reregister", "--hash-given"}}, {"check-validity", {"--print-invalid"}},
      {"init", {}}, {"verify", {"--check-contents", "--repair"}}, {"verify-path", {}}, {"repair-path", {}}, {"optimise", {}},
      {"generate-binary-cache-key", {}}};
  return all;
}
bool nixStoreFlag(const Str &a, const std::function<Str(const Str &)> &val) {
  static const StrMap others{{"-q", "query"}, {"-r", "realise"}, {"--realize", "realise"}, {"-l", "read-log"}, {"--optimize", "optimise"}};
  auto i = others.find(a);
  const Str op = i != others.end() ? i->second : startsWith(a, "--") ? a.substr(2) : "";
  if (operations().count(op) && !(a == "--delete" && O.op == "gc")) {
    if (!O.op.empty() && O.op != op) throw Error("only one operation may be specified");
    return O.op = op, true;
  }
  if (a == "--add-root") return O.root = val(a), true;
  if (a == "--indirect") return true;   // all roots are
  if (a == "--stdin") return O.fromStdin = true;
  if (a == "--no-output") return O.noOutput = true;
  if (a == "--no-build-output" || a == "-Q") return true;   // no build output is shown without -L
  static const StrSet flags = [] {
    StrSet r;
    for (auto &[k, l] : operations()) r.insert(l.begin(), l.end());
    return r;
  }();
  if (!flags.count(a)) return false;
  if (a == "--max-freed") O.maxFreed = val(a);
  if (a == "--binding" || a == "-b") O.binding = val(a);
  return O.flags.push_back(a), true;
}

Str storePathOf(const Str &arg) {
  Str p = arg;
  for (int n = 0; n < 40; n++) {
    if (startsWith(p, storeRoot + "/nix/store/")) p = p.substr(storeRoot.size());
    if (inStore(p)) return toStorePath(p);
    p = absPath(p);
    struct stat st;
    if (lstat(p.c_str(), &st) < 0 || !S_ISLNK(st.st_mode)) break;
    Str t = readLink(p);
    p = canonPath(t[0] == '/' ? t : dirName(p) + "/" + t);
  }
  throw Error("path '" + arg + "' is not in the Nix store");
}
namespace {
bool flag(const char *a, const char *b = nullptr) {
  return std::any_of(O.flags.begin(), O.flags.end(), [&](const Str &f) { return f == a || (b && f == b); });
}
StrSet outputsOf(const Str &p) {
  if (!endsWith(p, ".drv")) return {p};
  StrSet r;
  for (auto &[k, o] : store.readDrv(p).outputs) {
    auto x = store.outputPath(p, k);
    if (!x) throw Error("the output '" + k + "' of the content-addressed derivation '" + p + "' has no path before it is built");
    r.insert(*x);
  }
  return r;
}
}  // namespace
StrSet withOutputs(const StrSet &closure) {
  StrSet outs, r = closure;
  for (auto &p : closure)
    if (endsWith(p, ".drv"))
      for (auto &[k, o] : store.readDrv(p).outputs)
        if (auto x = store.outputPath(p, k); x && store.valid(*x)) outs.insert(*x);
  r.merge(store.closure(outs));
  return r;
}
namespace {
StrSet wanted(const Str &p) {   // for realise
  if (!endsWith(p, ".drv")) return {p};
  StrSet r;
  for (auto &[k, o] : store.readDrv(p).outputs) r.insert(p + "!" + k);
  return r;
}

int query(const Strs &pos) {
  static const StrMap kinds{{"-R", "--requisites"}, {"--referers", "--referrers"}, {"--referers-closure", "--referrers-closure"}, {"-d", "--deriver"}, {"-b", "--binding"}};
  static const StrSet options{"--use-output", "-u", "--force-realise", "--force-realize", "-f", "--include-outputs"};
  auto show = [](const Str &s) { puts(s.c_str()); };
  Str q;
  for (auto &f : O.flags) {
    if (options.count(f)) continue;
    auto i = kinds.find(f);
    const Str k = (i == kinds.end() ? f : i->second).substr(2);
    if (!q.empty() && q != k) throw Error("query type '" + f + "' conflicts with earlier flag");
    q = k;
  }
  if (q.empty()) q = "outputs";
  const bool useOutput = flag("--use-output", "-u");
  Strs args;
  for (auto &a : pos) args.push_back(storePathOf(a));
  if (flag("--force-realise", "-f") || flag("--force-realize")) {
    StrSet want;
    for (auto &p : args) want.merge(wanted(p));
    realise(want);
  }
  if (q == "binding") {
    for (auto &a : args) {
      const Str p = endsWith(a, ".drv") ? a : validInfo(a).deriver;
      if (p.empty()) throw Error("the derivation that made '" + a + "' is not known");
      auto &env = store.readDrv(p).env;
      if (!env.count(O.binding)) throw Error("derivation '" + p + "' has no environment binding named '" + O.binding + "'");
      show(env.at(O.binding));
    }
    return 0;
  }
  if (q == "resolve" || q == "tree") {
    for (auto &p : args)
      if (q == "tree") showTree(p);
      else show(p);
    return 0;
  }
  if (q == "valid-derivers") {
    StrSet r;
    for (auto &p : args) validInfo(p), r.merge(store.derivers(p));
    for (auto &p : inOrder(r)) show(p);
    return 0;
  }
  Strs from;
  for (auto &p : args) {
    if (q == "outputs") validInfo(p);
    if (!useOutput || q == "outputs") from.push_back(p);
    else
      for (auto &o : outputsOf(p)) from.push_back(o);
  }
  if (q == "hash" || q == "size" || q == "deriver") {
    for (auto &p : from) {
      auto i = validInfo(p);
      show(q == "hash" ? "sha256:" + i.hash.base32() : q == "size" ? std::to_string(i.narSize) : i.deriver.empty() ? "unknown-deriver" : i.deriver);
    }
    return 0;
  }
  StrSet r;
  for (auto &p : from) {
    if (q == "outputs") {
      for (auto &o : outputsOf(p)) show(o);
      continue;
    }
    auto i = validInfo(p);
    if (q == "references") r.merge(i.refs);
    else if (q == "referrers") r.merge(store.referrers(p));
    else r.insert(p);
  }
  if (q == "references" || q == "referrers") {
    for (auto &p : r) show(p);
    return 0;
  }
  if (q == "graph" || q == "graphml") return showGraph(r, q == "graphml"), 0;
  if (q == "roots") {
    std::set<std::pair<Str, Str>> all;
    for (auto &[p, links] : gcRoots()) {
      const StrSet c = store.closure({p});
      if (std::any_of(r.begin(), r.end(), [&](const Str &x) { return c.count(x); }))
        for (auto &l : links) all.insert({l, p});
    }
    for (auto &[l, p] : all) show(l + " -> " + p);
    return 0;
  }
  if (q == "requisites") {
    r = store.closure(r);
    if (flag("--include-outputs")) r = withOutputs(r);
  } else if (q == "referrers-closure") {
    for (Strs todo(r.begin(), r.end()); !todo.empty();) {
      Str p = todo.back();
      todo.pop_back();
      for (auto &x : store.referrers(p))
        if (r.insert(x).second) todo.push_back(x);
    }
  }
  for (auto &p : inOrder(r)) show(p);
  return 0;
}

int realiseAll(const Strs &pos) {
  struct Want {
    Str path, output;   // OUTPUT: of the derivation that makes PATH, else ""
  };
  std::vector<std::vector<Want>> all;
  StrSet want;
  for (auto &a : pos) {
    size_t e = a.find('!');
    const Str p = storePathOf(a.substr(0, e));
    all.push_back({});
    if (!endsWith(p, ".drv")) {
      if (e != Str::npos) throw Error("'" + p + "' is not a derivation: it has no outputs");
      all.back().push_back({p, ""}), want.insert(p);
      continue;
    }
    auto &d = store.readDrv(p);
    std::set<Str> names;
    if (e == Str::npos)
      for (auto &[k, o] : d.outputs) names.insert(k);
    else
      for (auto &n : splitStr(a.substr(e + 1), ',')) names.insert(n);
    for (auto &n : names) {
      if (!d.outputs.count(n)) throw Error("derivation '" + p + "' does not have output '" + n + "'");
      all.back().push_back({p + "!" + n, n}), want.insert(p + "!" + n);
    }
  }
  if (flag("--ignore-unknown")) {   // paths that neither the store nor a cache has
    const bool dry = flag("--dry-run");
    std::erase_if(all, [&](auto &l) {
      const Str &p = l[0].path;
      if (!l[0].output.empty() || store.valid(p)) return false;
      if (!dry) substitutePaths({p});
      return !store.valid(p) && want.erase(p);
    });
  }
  if (want.empty()) return 0;
  const bool dry = flag("--dry-run");
  if (flag("--repair") && !dry)
    for (auto &w : want) {
      const size_t e = w.find('!');
      if (auto p = e == Str::npos ? std::optional(w) : store.outputPath(w.substr(0, e), w.substr(e + 1)); p && store.valid(*p)) repairPath(*p);
    }
  realise(want, {dry, flag("--check")});
  if (dry || O.noOutput) return 0;
  if (O.root.empty()) warnMsg("you did not specify '--add-root'; the result might be removed by the garbage collector");
  size_t n = 0;
  for (auto &l : all) {
    const Str link = O.root.empty() ? "" : absPath(O.root) + (n++ ? "-" + std::to_string(n) : "");
    std::vector<Want> list = l;
    for (auto &w : list)
      if (size_t e = w.path.find('!'); e != Str::npos) w.path = store.builtPath(w.path.substr(0, e), w.output);
    std::sort(list.begin(), list.end(), [&](auto &x, auto &y) {   // what is printed in order: the links' names, or the paths
      return link.empty() ? x.path < y.path : (x.output == "out" ? "" : x.output) < (y.output == "out" ? "" : y.output);
    });
    for (auto &w : list) {
      if (link.empty()) {
        puts(w.path.c_str());
        continue;
      }
      const Str name = link + (w.output.empty() || w.output == "out" ? "" : "-" + w.output);
      store.addRoot(name, w.path);
      puts(name.c_str());
    }
  }
  return 0;
}
}  // namespace

int runNixStore(Strs pos, int lockFd) {
  if (O.op.empty()) throw Error("no operation specified");
  for (auto &f : O.flags)
    if (!operations().at(O.op).count(f)) throw Error("unknown flag '" + f + "' for 'nix-store --" + O.op + "'");
  if (O.fromStdin)
    for (auto &w : words(readFile("/dev/stdin"))) pos.push_back(w);
  const Str &op = O.op;
  auto front = [&](Strs args) {   // "nix store ..."
    args.insert(args.end(), pos.begin(), pos.end());
    return *storeCommand("store", args, lockFd);
  };
  static const StrSet none{"gc", "import", "init", "verify", "optimise", "load-db", "register-validity"};
  if (none.count(op) && !pos.empty()) throw Error("no arguments expected");
  if (op == "gc") {
    Strs gc{"gc"};
    for (auto *k : {"roots", "live", "dead"})
      if (flag((Str("--print-") + k).c_str())) {
        if (!S.show.empty() && S.show != k) throw Error("only one of '--print-roots', '--print-live' and '--print-dead' is possible");
        S.show = k;
      }
    if (!O.maxFreed.empty()) storeFlag("store", gc, "--max", [] { return O.maxFreed; });
    return front(gc);
  }
  flock(lockFd, LOCK_SH);
  auto paths = [&] {
    StrSet r;
    for (auto &a : pos) r.insert(storePathOf(a));
    return r;
  };
  auto write = [](const char *p, size_t n) {
    if (fwrite(p, 1, n, stdout) != n) throw Error("writing the output failed");
  };
  if (op == "query") return query(pos);
  if (op == "realise") return realiseAll(pos);
  if (op == "delete") {
    if (pos.empty()) throw Error("'nix-store --delete' needs store paths");
    S.ignoreLiveness = flag("--ignore-liveness");
    return front({"delete"});
  }
  if (op == "add") return front({"add"});
  if (op == "optimise") return front({"optimise"});
  if (op == "init") return 0;   // it was made on the way here
  if (op == "add-fixed" || op == "print-fixed-path") {
    const bool print = op == "print-fixed-path", rec = flag("--recursive");
    if (print ? pos.size() != 3 : pos.empty()) throw Error(print ? "'--print-fixed-path' needs three arguments: the hash's type, the hash and a name"
                                                                 : "first argument must be hash algorithm");
    const Str algo = pos[0];
    hashSize(algo);
    if (print) return puts(makeFixedPath(rec, parseHash(pos[1], algo), pos[2]).c_str()), 0;
    for (size_t i = 1; i < pos.size(); i++) {
      const Str f = absPath(pos[i]);
      if (!exists(f)) throw Error("path '" + f + "' does not exist");
      if (struct stat st; !rec && (lstat(f.c_str(), &st) < 0 || !S_ISREG(st.st_mode))) throw Error("'" + f + "' is not a file: it needs '--recursive'");
      puts(store.addPath(baseName(f), f, rec, algo).c_str());
    }
    return 0;
  }
  if (op == "dump" || op == "restore") {
    if (pos.size() != 1) throw Error("only one argument allowed");
    const Str f = absPath(pos[0]);
    if (op == "dump") return narDump(f, write), 0;
    if (exists(f)) throw Error("path '" + f + "' already exists");
    Wire w;
    w.in = 0, w.ended = [] { return Str("unexpected end-of-file"); };
    narRestore([&](char *p, size_t n) { w.read(p, n); }, f);
    return 0;
  }
  if (op == "export") return exportPaths(paths()), 0;
  if (op == "import") {
    for (auto &p : importPaths(0)) puts(p.c_str());
    return 0;
  }
  if (op == "read-log") {
    for (auto &a : pos) {
      const Str p = storePathOf(a), drv = endsWith(p, ".drv") ? p : validInfo(p).deriver, log = drv.empty() ? "" : buildLog(drv);
      if (log.empty()) throw Error("build log of derivation '" + (drv.empty() ? p : drv) + "' is not available");
      write(log.data(), log.size());
    }
    return 0;
  }
  if (op == "print-env") {
    if (pos.size() != 1) throw Error("'nix-store --print-env' requires one derivation store path");
    auto &d = store.readDrv(storePathOf(pos[0]));
    auto quoted = [](const Str &s) { return replaceAll(s, "'", "'\\''"); };
    for (auto &[k, v] : d.env)
      if (k != "__json") printf("export %s; %s='%s'\n\n", k.c_str(), k.c_str(), quoted(v).c_str());
    printf("export _args; _args='%s'\n", quoted(joinStr(" ", d.args)).c_str());
    return 0;
  }
  if (op == "dump-db") {
    Strs l;
    for (auto &a : pos) l.push_back(storePathOf(a));
    if (pos.empty())
      for (auto &p : store.allPaths()) l.push_back(p);
    return dumpDb(l), 0;
  }
  if (op == "load-db") return registerFrom(readFile("/dev/stdin"), true, true, false), 0;
  if (op == "register-validity") return registerFrom(readFile("/dev/stdin"), flag("--hash-given"), flag("--reregister"), true), 0;
  if (op == "check-validity") {
    for (auto &p : pos)
      if (const Str x = storePathOf(p); !store.valid(x)) {
        if (!flag("--print-invalid")) throw Error("path '" + x + "' is not valid");
        puts(x.c_str());
      }
    return 0;
  }
  if (op == "verify") return verifyStore(flag("--check-contents"), flag("--repair"));
  if (op == "verify-path" || op == "repair-path") {
    int bad = 0;
    for (auto &p : paths()) {
      if (op == "repair-path") repairPath(p);
      else {
        logMsg("checking path '" + p + "'...");
        bad |= !verifyPath(p);
      }
    }
    return bad;
  }
  // generate-binary-cache-key
  if (pos.size() != 3) throw Error("'nix-store --generate-binary-cache-key' needs three arguments: the key's name, a file for the secret key and one for the public key");
  const SecretKey k = SecretKey::generate(pos[0]);
  writeFile(absPath(pos[2]), k.publicText());
  const Str f = absPath(pos[1]);
  if (exists(f) && chmod(f.c_str(), 0600) < 0) sysErr("changing the mode of '" + f + "'");
  writeFile(f, k.text(), 0600);
  return 0;
}
