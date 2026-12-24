// "nfcxx nix-store": queries, --realise and a few more (docs/notes/nix.md, "The old commands")
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>

#include "build.hpp"
#include "old.hpp"
#include "shell.hpp"
#include "storecmd.hpp"

bool nixStoreFlag(const Str &a, const std::function<Str(const Str &)> &val) {
  static const StrMap ops{
      {"--query", "query"}, {"-q", "query"}, {"--realise", "realise"}, {"--realize", "realise"}, {"-r", "realise"}, {"--add", "add"},
                          {"--dump", "dump"}, {"--gc", "gc"}, {"--delete", "delete"}, {"--read-log", "log"}, {"-l", "log"}};
  static const StrMap queries{{"--outputs", "outputs"}, {"--requisites", "requisites"}, {"-R", "requisites"}, {"--references", "references"},
                              {"--referrers", "referrers"}, {"--referers", "referrers"}, {"--referrers-closure", "referrers-closure"},
                              {"--deriver", "deriver"}, {"-d", "deriver"}, {"--binding", "binding"}, {"-b", "binding"}, {"--hash", "hash"},
                              {"--size", "size"}};
  if (auto i = ops.find(a); i != ops.end()) {
    if (!O.op.empty() && O.op != i->second) throw Error("only one operation may be specified");
    return O.op = i->second, true;
  }
  if (O.op == "query") {
    if (auto i = queries.find(a); i != queries.end()) {
      if (!O.query.empty() && O.query != i->second) throw Error("query type '" + a + "' conflicts with earlier flag");
      O.query = i->second;
      if (O.query == "binding") O.binding = val(a);
      return true;
    }
    if (a == "--use-output" || a == "-u") return O.useOutput = true;
    if (a == "--force-realise" || a == "--force-realize" || a == "-f") return O.forceRealise = true;
    if (a == "--include-outputs") return O.includeOutputs = true;
  }
  if (O.op == "realise") {
    if (a == "--dry-run") return O.dryRun = true;
    if (a == "--check") return O.check = true;
    if (a == "--no-build-output" || a == "-Q") return true;   // no build output is shown without -L
    if (a == "--add-root") return O.root = val(a), true;
    if (a == "--indirect") return true;   // all roots are
  }
  if (O.op == "gc" && a == "--max-freed") return O.maxFreed = val(a), true;
  if (commonFlag(a)) return false;
  throw Error("'" + a + "' is not supported by nfcxx's nix-store" + (O.op.empty() ? "" : " --" + O.op) +
              ": it has --query (--outputs, --references, --requisites, --referrers, --referrers-closure, --deriver, --binding, --hash, --size), "
              "--realise, --add, --dump, --read-log, --gc and --delete");
}

namespace {
Str storePathOf(const Str &arg) {   // of a path in the store, or of a link to one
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
PathInfo info(const Str &p) {
  auto i = store.query(p);
  if (!i) throw Error("path '" + p + "' is not valid");
  return *i;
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
StrSet wanted(const Str &p) {   // for realise
  if (!endsWith(p, ".drv")) return {p};
  StrSet r;
  for (auto &[k, o] : store.readDrv(p).outputs) r.insert(p + "!" + k);
  return r;
}

int query(const Strs &pos) {
  auto show = [](const Str &s) { puts(s.c_str()); };
  const Str q = O.query.empty() ? "outputs" : O.query;
  if (O.includeOutputs && q != "requisites") throw Error("'--include-outputs' is for '--requisites'");
  Strs args;
  for (auto &a : pos) args.push_back(storePathOf(a));
  if (O.forceRealise) {
    StrSet want;
    for (auto &p : args) want.merge(wanted(p));
    realise(want);
  }
  if (q == "binding") {
    for (auto &p : args) {
      auto &env = store.readDrv(p).env;
      if (!env.count(O.binding)) throw Error("derivation '" + p + "' has no environment binding named '" + O.binding + "'");
      show(env.at(O.binding));
    }
    return 0;
  }
  Strs from;
  for (auto &p : args) {
    if (q == "outputs") info(p);
    if (!O.useOutput || q == "outputs") from.push_back(p);
    else
      for (auto &o : outputsOf(p)) from.push_back(o);
  }
  if (q == "hash" || q == "size" || q == "deriver") {
    for (auto &p : from) {
      auto i = info(p);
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
    auto i = info(p);
    if (q == "references") r.merge(i.refs);
    else if (q == "referrers") r.merge(store.referrers(p));
    else r.insert(p);
  }
  if (q == "references" || q == "referrers") {
    for (auto &p : r) show(p);
    return 0;
  }
  if (q == "requisites") {
    r = store.closure(r);
    StrSet outs;
    if (O.includeOutputs)
      for (auto &p : r)
        if (endsWith(p, ".drv"))
          for (auto &o : outputsOf(p))
            if (store.valid(o)) outs.insert(o);
    r.merge(store.closure(outs));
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
  if (want.empty()) return 0;
  realise(want, {O.dryRun, O.check});
  if (O.dryRun) return 0;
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

int runNixStore(const Strs &pos, int lockFd) {
  if (O.op.empty()) throw Error("no operation specified");
  auto front = [&](Strs args) {   // "nix store ..."
    args.insert(args.end(), pos.begin(), pos.end());
    return *storeCommand("store", args, lockFd);
  };
  if (O.op == "gc") {
    Strs gc{"gc"};
    if (!O.maxFreed.empty()) storeFlag("store", gc, "--max", [] { return O.maxFreed; });
    return front(gc);
  }
  flock(lockFd, LOCK_SH);
  if (O.op == "delete" && pos.empty()) throw Error("'nix-store --delete' needs store paths");
  if (O.op == "add" || O.op == "delete") return front({O.op});
  if (O.op == "dump") {
    if (pos.size() != 1) throw Error("only one argument allowed");
    narDump(absPath(pos[0]), [](const char *p, size_t n) {
      if (fwrite(p, 1, n, stdout) != n) throw Error("writing the output failed");
    });
    return 0;
  }
  if (O.op == "log") {
    for (auto &a : pos) {
      const Str p = storePathOf(a), drv = endsWith(p, ".drv") ? p : info(p).deriver, log = drv.empty() ? "" : buildLog(drv);
      if (log.empty()) throw Error("build log of derivation '" + (drv.empty() ? p : drv) + "' is not available");
      fwrite(log.data(), 1, log.size(), stdout);
    }
    return 0;
  }
  return O.op == "query" ? query(pos) : realiseAll(pos);
}
