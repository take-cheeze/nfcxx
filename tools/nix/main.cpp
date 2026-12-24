// nfcnix: "nfcxx nix ...", a user-space Nix for flakes (docs/notes/nix.md).
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <climits>

#include "build.hpp"
#include "develop.hpp"
#include "flake.hpp"

extern char **environ;

namespace {
const char *usage = R"(usage: nfcxx nix [OPTIONS] COMMAND ...

  build [REF#ATTR[^OUTPUTS]]...     build packages; ./result links to them
  develop [REF#ATTR] [-c CMD...]    a shell with a package's or devShell's build environment
  run [REF#ATTR] [-- ARGS...]       run an app or a package's main program
  shell REF#ATTR... [-c CMD...]     a shell with packages on the PATH
  eval [REF#ATTR]                   print a value (--json, --raw, --apply F, --expr E, -f FILE)
  profile add REF#ATTR...           install packages; their commands go to STORE/bin, for your PATH
  profile remove|upgrade|list|history|rollback|wipe-history
  fmt [ARGS...]                     run the flake's formatter
  print-dev-env [REF#ATTR]          what develop would source (--json)
  flake show|metadata|lock|update|check|init|new|archive|prefetch
  derivation show, path-info, log, hash file|path|convert, store gc|add|prefetch-file
  enter [-- CMD...]                 a shell or command that sees the private store at /nix/store

The store is in $NFCXX_NIX_STORE, or --store DIR, or ~/.local/share/nfcxx/nix. No daemon and no root are needed.
)";

struct Args {
  Strs pos, command;
  bool haveCommand = false;
  bool json = false, raw = false, noLink = false, printPaths = false, dryRun = false, rebuild = false, ignoreEnv = false, derivation = false, allSystems = false,
       legacy = false, recursive = false, closureSize = false, size = false, noBuild = false;
  std::optional<Str> expr, file, apply;
  bool all = false;
  std::optional<int64_t> priority;
  std::optional<int> generation;
  Str olderThan;
  Str outLink = "result", templ, name, flakeRef, profile, hashType = "sha256", hashFormat = "sri";
  Strs keep, unset;
  LockFlags lock;
  std::vector<std::pair<Str, Str>> autoArgs;   // name, expression
};
Args A;

Strs attrPathOf(const Str &s) {
  Strs r{""};
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '.') r.push_back("");
    else if (s[i] == '"') {
      size_t e = s.find('"', i + 1);
      if (e == Str::npos) throw Error("missing closing quote in selection path '" + s + "'");
      r.back() += s.substr(i + 1, e - i - 1);
      i = e;
    } else r.back() += s[i];
  }
  if (s.empty()) r.clear();
  return r;
}
Value *findPath(Value *v, const Strs &path) {
  for (auto &p : path) {
    force(*v);
    if (v->tag() == tAttrs) {
      auto *a = v->at->find(intern(p));
      if (!a) return nullptr;
      v = a->v;
    } else if (v->tag() == tList && !p.empty() && p.find_first_not_of("0123456789") == Str::npos && std::stoul(p) < v->size()) v = v->l[std::stoul(p)];
    else return nullptr;
  }
  force(*v);
  return v;
}

struct Item {   // one installable
  Str text, attr;            // attr: the path that was found
  Value *v = nullptr;
  std::optional<Strs> outputs;   // after ^
  Str storePath;             // instead of a value
  std::shared_ptr<LockedFlake> flake;
};
std::shared_ptr<LockedFlake> openFlake(const Str &ref, Value *&v) {
  static std::map<Str, std::pair<std::shared_ptr<LockedFlake>, Value *>> cache;
  auto &e = cache[ref];
  if (!e.first) {
    e.first = std::make_shared<LockedFlake>(lockFlake(parseRef(ref, absPath("."), true), A.lock));
    callFlake(*e.first, *(e.second = newValue()));
  }
  v = e.second;
  return e.first;
}
// PREFIXES: where a flake keeps this kind of thing, "packages.@." with @ for the system; DEFAULTS: tried when no attribute is given
Item resolve(const Str &arg, const Strs &prefixes, const Strs &defaults) {
  Item r;
  r.text = arg;
  Str s = arg;
  size_t hash = s.find('#'), caret = s.rfind('^');
  if (caret != Str::npos && (hash == Str::npos || caret > hash)) {
    r.outputs = splitStr(s.substr(caret + 1), ',');
    s = s.substr(0, caret);
  }
  auto sys = [](const Str &x) { return replaceAll(x, "@", conf.system); };
  if (A.expr || A.file) {
    Value *v = newValue();
    if (A.expr) evalText(*A.expr, absPath("."), *v);
    else evalFile(*A.file == "-" ? "/dev/stdin" : absPath(*A.file), *v);
    force(*v);
    if (v->tag() == tLambda && v->lambda()->hasFormals) {   // called with the --arg values that it takes
      AttrsBuilder b;
      for (auto &[n, e] : A.autoArgs) evalText(e, absPath("."), b.add(n));
      Value a, o;
      b.into(a);
      Attrs *all = a.at;
      if (!v->lambda()->ellipsis) {
        AttrsBuilder c;
        for (auto &f : v->lambda()->formals)
          if (auto *x = all->find(f.name)) c.add(f.name, x->v);
        c.into(a);
      }
      callFn(*v, *new Value(a), o);
      v = new Value(o);
    }
    r.attr = s;
    r.v = findPath(v, attrPathOf(s));
    if (!r.v) throw Error("attribute '" + s + "' in selection path not found");
    return r;
  }
  if (hash == Str::npos && (inStore(s) || (exists(s) && !isDir(s + "/.") && !exists(s + "/flake.nix")))) {
    if (inStore(s)) return r.storePath = toStorePath(s), r;
  }
  if (hash == Str::npos && exists(s)) {   // ./result
    struct stat st;
    if (lstat(s.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
      Str t = readLink(s);
      if (startsWith(t, storeRoot + "/nix/store/")) t = t.substr(storeRoot.size());
      if (inStore(t)) return r.storePath = toStorePath(t), r;
    }
  }
  Str ref = hash == Str::npos ? s : s.substr(0, hash), frag = hash == Str::npos ? "" : percentDecode(s.substr(hash + 1));
  if (ref.empty()) ref = ".";
  Value *root;
  r.flake = openFlake(ref, root);
  Strs tried;
  if (frag.empty()) tried = defaults;
  else {
    if (frag[0] == '.') tried = {frag.substr(1)};
    else {
      for (auto &p : prefixes) tried.push_back(p + frag);
      tried.push_back(frag);
    }
  }
  for (auto &t : tried) {
    t = sys(t);
    if (Value *v = findPath(root, attrPathOf(t))) return r.v = v, r.attr = t, r;
  }
  throw Error("flake '" + showRef(r.flake->flake.original) + "' does not provide attribute '" + joinStr("' or '", tried) + "'");
}
const Strs pkgPrefixes{"packages.@.", "legacyPackages.@."}, pkgDefaults{"packages.@.default", "defaultPackage.@"};
const Strs shellPrefixes{"devShells.@.", "packages.@.", "legacyPackages.@."}, shellDefaults{"devShells.@.default", "devShell.@", "packages.@.default", "defaultPackage.@"};

Value *member(Value &v, const char *n) {
  force(v);
  if (v.tag() != tAttrs) return nullptr;
  auto *a = v.at->find(intern(n));
  if (!a) return nullptr;
  force(*a->v, a->pos);
  return a->v;
}
Str drvPathOf(Value &v) {
  Value *d = member(v, "drvPath");
  if (!d) throw Error("derivation lacks attribute 'drvPath'");
  CtxSet c;
  return coerceStr(*d, c, 0);
}
struct Built {
  Str drv;
  std::map<Str, Str> outs;   // the wanted outputs
  Str plain;                 // a store path that is not a derivation's output
};
StrSet wantOf(const Built &b) {
  StrSet r;
  for (auto &[k, p] : b.outs) r.insert(b.drv + "!" + k);
  if (!b.plain.empty()) r.insert(b.plain);
  return r;
}
Built target(const Item &i) {
  Built b;
  if (!i.storePath.empty()) {
    if (endsWith(i.storePath, ".drv") && i.outputs) {
      b.drv = i.storePath;
      for (auto &[k, o] : store.readDrv(b.drv).outputs)
        if (i.outputs->at(0) == "*" || std::count(i.outputs->begin(), i.outputs->end(), k)) b.outs[k] = o.path;
    } else b.plain = i.storePath;
    return b;
  }
  if (isDerivation(*i.v)) {
    b.drv = drvPathOf(*i.v);
    auto &d = store.readDrv(b.drv);
    Strs want;
    Value *spec = member(*i.v, "outputSpecified");
    if (i.outputs) want = *i.outputs;
    else if (spec && spec->tag() == tBool && spec->i) want = {Str(forceStr(*member(*i.v, "outputName"), 0))};
    else if (Value *m = member(*i.v, "meta"))
      if (Value *o = member(*m, "outputsToInstall"); o && o->tag() == tList)
        for (size_t k = 0; k < o->size(); k++) want.push_back(forceStrNoCtx(*o->l[k], 0));
    if (want.empty()) want = {d.outputs.count("out") ? "out" : d.outputs.begin()->first};
    for (auto &o : want) {
      if (o == "*") {
        for (auto &[k, x] : d.outputs) b.outs[k] = x.path;
        break;
      }
      if (!d.outputs.count(o)) throw Error("derivation '" + b.drv + "' does not have wanted output '" + o + "'");
      b.outs[o] = d.outputs.at(o).path;
    }
    return b;
  }
  if (i.v->tag() == tString || i.v->tag() == tPath) {
    CtxSet c;
    Str s = coerceStr(*i.v, c, 0);
    if (c.size() == 1) {
      Str out;
      char k;
      parseDrvCtx(*c.begin(), b.drv, out, k);
      if (k == 'b') b.outs[out] = store.readDrv(b.drv).outputs.at(out).path;
      else b.plain = b.drv, b.drv.clear();
      return b;
    }
  }
  throw Error("'" + i.text + "' (" + i.attr + ") is not a derivation or a store path but " + typeName(*i.v));
}
Strs argsOr(const Strs &def) { return A.pos.empty() ? def : A.pos; }

StrMap environment() {
  StrMap r;
  for (char **e = environ; *e; e++) {
    const char *q = strchr(*e, '=');
    if (q) r[Str(*e, (size_t)(q - *e))] = q + 1;
  }
  return r;
}
StrMap shellEnv() {
  StrMap all = environment(), r = A.ignoreEnv ? StrMap() : all;
  for (auto &k : A.keep)
    if (all.count(k)) r[k] = all[k];
  for (auto &k : A.unset) r.erase(k);
  return r;
}
Str hostProgram(const Str &name) {
  for (auto &d : splitStr(getEnv("PATH"), ':'))
    if (!d.empty() && access((d + "/" + name).c_str(), X_OK) == 0) return d + "/" + name;
  for (auto *d : {"/bin/", "/usr/bin/"})
    if (access((d + name).c_str(), X_OK) == 0) return d + name;
  return "";
}

// --- commands ---
int cmdBuild() {
  std::vector<Built> bs;
  StrSet want;
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    bs.push_back(target(resolve(a, pkgPrefixes, pkgDefaults)));
    want.merge(wantOf(bs.back()));
  }
  realise(want, {A.dryRun, A.rebuild});
  if (A.dryRun && !A.json) return 0;
  Json j = Json::array();
  int n = 0;
  for (auto &b : bs) {
    Str link = A.outLink + (n ? "-" + std::to_string(n) : "");
    if (!A.noLink && !A.dryRun) {
      for (auto &[k, p] : b.outs) store.addRoot(link + (k == "out" ? "" : "-" + k), p);
      if (!b.plain.empty()) store.addRoot(link, b.plain);
    }
    n++;
    if (A.json) {
      Json x = Json::object();
      if (!b.drv.empty()) {
        x["drvPath"] = b.drv, x["outputs"] = Json::object();
        for (auto &[k, p] : b.outs) x["outputs"][k] = p;
      } else x["path"] = b.plain;
      j.push(x);
    } else if (A.printPaths) {
      for (auto &[k, p] : b.outs) puts(p.c_str());
      if (!b.plain.empty()) puts(b.plain.c_str());
    }
  }
  if (A.json) puts(j.dump().c_str());
  return 0;
}

int cmdEval() {
  Item i = resolve(A.pos.empty() ? ((A.expr || A.file) ? "" : ".") : A.pos[0], pkgPrefixes, pkgDefaults);
  if (!i.storePath.empty()) throw Error("cannot evaluate the store path '" + i.storePath + "'");
  Value *v = i.v;
  if (A.apply) {
    Value f, r;
    evalText(*A.apply, absPath("."), f);
    callFn(f, *v, r);
    v = new Value(r);
  }
  CtxSet c;
  if (A.raw) {
    Str s = coerceStr(*v, c, 0);
    fwrite(s.data(), 1, s.size(), stdout);
  } else if (A.json) puts(toJson(*v, c, 0).dump().c_str());
  else {
    if (!isDerivation(*v)) {
      std::set<const void *> seen;
      std::function<void(Value &)> go = [&](Value &x) {   // all but the insides of derivations
        force(x);
        if (x.tag() == tList && x.size() && seen.insert(x.l).second) {
          for (size_t k = 0; k < x.size(); k++) go(*x.l[k]);
        } else if (x.tag() == tAttrs && !isDerivation(x) && seen.insert(x.at).second)
          for (uint32_t k = 0; k < x.at->n; k++) go(*x.at->a[k].v);
      };
      go(*v);
    }
    puts(printValue(*v).c_str());
  }
  return 0;
}

Str mainProgram(Value &v) {
  Value *m = member(v, "meta");
  if (Value *p = m ? member(*m, "mainProgram") : nullptr) return forceStrNoCtx(*p, 0);
  if (Value *p = member(v, "pname")) return forceStrNoCtx(*p, 0);
  Str n = forceStrNoCtx(*member(v, "name"), 0);
  for (size_t i = 0; i + 1 < n.size(); i++)
    if (n[i] == '-' && !isalpha((unsigned char)n[i + 1])) return n.substr(0, i);
  return n;
}
[[noreturn]] void runItem(const Item &i, const Strs &args) {
  Str prog;
  if (i.storePath.empty()) {
    Value *t = member(*i.v, "type");
    if (t && t->tag() == tString && t->sv() == "app") {
      Value *p = member(*i.v, "program");
      if (!p) throw Error("app '" + i.attr + "' lacks attribute 'program'");
      CtxSet c;
      prog = coerceStr(*p, c, 0);
      realiseCtx(c);
    } else if (isDerivation(*i.v)) {
      Built b;
      b.drv = drvPathOf(*i.v);
      Str o = Str(forceStr(*member(*i.v, "outputName"), 0));
      b.outs[o] = store.readDrv(b.drv).outputs.at(o).path;
      realise(wantOf(b));
      prog = b.outs[o] + "/bin/" + mainProgram(*i.v);
    } else throw Error("attribute '" + i.attr + "' is neither an app nor a package");
  } else throw Error("cannot run the store path '" + i.storePath + "'");
  if (access(prog.c_str(), X_OK) != 0) throw Error("unable to execute '" + prog + "': " + strerror(errno));
  Strs a{prog};
  a.insert(a.end(), args.begin(), args.end());
  execInStore(a, shellEnv());
}
int cmdRun() {
  Strs rest(A.pos.begin() + (A.pos.empty() ? 0 : 1), A.pos.end());
  rest.insert(rest.end(), A.command.begin(), A.command.end());
  runItem(resolve(A.pos.empty() ? "." : A.pos[0], {"apps.@.", "packages.@.", "legacyPackages.@."}, {"apps.@.default", "defaultApp.@", "packages.@.default", "defaultPackage.@"}), rest);
}
int cmdFmt() {
  Strs rest = A.pos;
  rest.insert(rest.end(), A.command.begin(), A.command.end());
  runItem(resolve(".", {}, {"formatter.@"}), rest);
}
int cmdShell() {
  StrSet want;
  Strs outs;
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    Built b = target(resolve(a, pkgPrefixes, pkgDefaults));
    want.merge(wantOf(b));
    for (auto &[k, p] : b.outs) outs.push_back(p);
    if (!b.plain.empty()) outs.push_back(b.plain);
  }
  realise(want);
  Strs path;
  StrSet seen;
  for (size_t i = 0; i < outs.size(); i++) {
    if (!seen.insert(outs[i]).second) continue;
    if (exists(outs[i] + "/bin")) path.push_back(outs[i] + "/bin");
    Str prop = outs[i] + "/nix-support/propagated-user-env-packages";
    if (exists(prop))
      for (auto &p : words(readFile(prop))) outs.push_back(p);
  }
  StrMap env = shellEnv();
  Str old = env.count("PATH") ? env["PATH"] : "";
  env["PATH"] = joinStr(":", path) + (old.empty() ? "" : ":" + old);
  Str sh = getEnv("SHELL", "/bin/sh");
  setenv("PATH", env["PATH"].c_str(), 1);
  execInStore(A.command.empty() ? Strs{sh} : A.command, env);
}

DevEnv devEnvOf() {
  Item i = resolve(A.pos.empty() ? ((A.expr || A.file) ? "" : ".") : A.pos[0], shellPrefixes, shellDefaults);
  if (!i.storePath.empty()) return devEnv(endsWith(i.storePath, ".drv") ? i.storePath : store.query(i.storePath)->deriver);
  if (!isDerivation(*i.v)) throw Error("'" + i.attr + "' is not a derivation");
  DevEnv e = devEnv(drvPathOf(*i.v));
  if (!A.profile.empty()) store.addRoot(A.profile, e.path);
  return e;
}
int cmdDevelop() {
  DevEnv e = devEnvOf();
  Str script = devScript(e, true);
  StrMap env = shellEnv();
  Str dir = "/nix/var/nix/tmp/rc.XXXXXX";
  int fd = mkstemp(dir.data());
  if (fd < 0) sysErr("creating the shell's start file");
  close(fd);
  Strs cmd;
  if (A.haveCommand) {
    script += "rm -f " + shellQuote(dir) + "\nexec";
    for (auto &a : A.command) script += " " + shellQuote(a);
    script += "\n";
    cmd = {e.bash, dir};
  } else {
    script = "[ -n \"$PS1\" ] && [ -e ~/.bashrc ] && source ~/.bashrc\nrm -f " + shellQuote(dir) + "\n" + script;
    // the interactive shell is the host's bash when there is one: stdenv's has no line editing
    Str bash = hostProgram("bash");
    if (bash.empty()) bash = e.bash;
    env["SHELL"] = bash;
    script += "SHELL=" + shellQuote(bash) + "\n";
    cmd = {bash, "--rcfile", dir};
  }
  writeFile(dir, script);
  execInStore(cmd, env);
}
int cmdPrintDevEnv() {
  DevEnv e = devEnvOf();
  Str s = A.json ? e.json.dump(2) + "\n" : devScript(e, true);
  fwrite(s.data(), 1, s.size(), stdout);
  return 0;
}
int cmdEnter() {
  Strs c = A.pos;
  c.insert(c.end(), A.command.begin(), A.command.end());
  if (c.empty()) c = {getEnv("SHELL", "/bin/sh")};
  execInStore(c, shellEnv());
}

// --- flake ... ---
Str refArg() { return !A.flakeRef.empty() ? A.flakeRef : A.pos.empty() ? "." : A.pos[0]; }
LockedFlake lockArg(const Str &r) { return lockFlake(parseRef(r, absPath("."), true), A.lock); }

int flakeMetadata() {
  Str r = refArg();
  LockedFlake f = lockArg(r);
  Input res = resolveRef(f.flake.original);
  auto &l = f.flake.src.locked;
  bool locked = l.get("rev") || l.strOr("type", "") == "path" || l.strOr("type", "") == "tarball";
  if (A.json) {
    Json j = Json::object();
    if (!f.flake.description.empty()) j["description"] = f.flake.description;
    j["original"] = f.flake.original, j["originalUrl"] = showRef(f.flake.original);
    j["resolved"] = res, j["resolvedUrl"] = showRef(res);
    if (locked) j["locked"] = l;
    j["url"] = showRef(l), j["path"] = f.flake.src.path;
    if (l.get("rev")) j["revision"] = l.str("rev");
    if (auto *d = f.flake.src.info.get("dirtyRev")) j["dirtyRevision"] = d->s;
    for (auto *k : {"revCount", "lastModified"})
      if (l.get(k)) j[k] = *l.get(k);
    j["locks"] = f.lock.toJson();
    puts(j.dump().c_str());
    return 0;
  }
  printf("Resolved URL:  %s\n", showRef(res).c_str());
  if (locked) printf("Locked URL:    %s\n", showRef(l).c_str());
  if (!f.flake.description.empty()) printf("Description:   %s\n", f.flake.description.c_str());
  printf("Path:          %s\n", f.flake.src.path.c_str());
  if (l.get("rev")) printf("Revision:      %s\n", l.str("rev").c_str());
  if (l.get("revCount")) printf("Revisions:     %s\n", l.get("revCount")->dump().c_str());
  auto date = [](const Json &x) {
    time_t t = x.i;
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&t));
    return Str(b);
  };
  if (auto *m = l.get("lastModified")) printf("Last modified: %s\n", date(*m).c_str());
  if (!f.lock.root->inputs.empty()) puts("Inputs:");
  std::function<void(const LockNode &, const Str &)> show = [&](const LockNode &n, const Str &pre) {
    size_t k = 0;
    for (auto &[id, e] : n.inputs) {
      bool last = ++k == n.inputs.size();
      Str line = pre + (last ? "└───" : "├───") + id;
      if (e.node) {
        auto *m = e.node->locked.get("lastModified");
        printf("%s: %s%s\n", line.c_str(), showRef(e.node->locked).c_str(), m ? (" (" + date(*m) + ")").c_str() : "");
      }
      else printf("%s follows input '%s'\n", line.c_str(), joinStr("/", e.follows).c_str());
      if (e.node) show(*e.node, pre + (last ? "    " : "│   "));
    }
  };
  show(*f.lock.root, "");
  return 0;
}

int flakeShow() {
  Value *root;
  auto fl = openFlake(refArg(), root);
  Value *outs = member(*root, "outputs");
  Json top = Json::object();
  struct Node {
    Str label;
    std::vector<std::pair<Str, Node>> kids;
  };
  std::function<bool(Value &, const Strs &, Json &, Node &)> walk = [&](Value &v, const Strs &p, Json &j, Node &n) -> bool {
    size_t d = p.size();
    const Str kind = d ? p[0] : "";
    static const StrSet perSystem{"packages", "devShells", "checks", "apps", "legacyPackages", "formatter", "devShell", "defaultPackage", "defaultApp", "bundlers", "hydraJobs"};
    auto recurse = [&] {
      j = Json::object();
      force(v);
      if (v.tag() != tAttrs) throw Error("'" + joinStr(".", p) + "' is not a set");
      for (auto *a : v.at->sorted()) {
        Strs q = p;
        q.push_back(symName(a->name));
        Node k;
        Json x;
        if (walk(*a->v, q, x, k)) n.kids.push_back({q.back(), std::move(k)}), j[q.back()] = x;
      }
      return true;
    };
    auto leaf = [&](const Str &type, const Str &label, const Str &name = "", const Str &desc = "") {
      j = Json::object();
      j["type"] = type;
      if (!name.empty()) j["name"] = name;
      if (type == "derivation" || !desc.empty()) j["description"] = desc;
      n.label = label;
      return true;
    };
    auto drv = [&] {
      force(v);
      if (!isDerivation(v)) throw Error("'" + joinStr(".", p) + "' is not a derivation");
      Str name = forceStrNoCtx(*member(v, "name"), 0), desc;
      if (Value *m = member(v, "meta"))
        if (Value *x = member(*m, "description"); x && x->tag() == tString) desc = Str(x->sv());
      return leaf("derivation", (startsWith(kind, "devShell") ? "development environment '" : kind == "checks" ? "derivation '" : "package '") + name + "'" + (desc.empty() || !isatty(1) ? "" : " - '" + desc.substr(0, 80) + "'"), name, desc);
    };
    if (!d) return recurse();
    if (d == 1 && !perSystem.count(kind) && kind != "templates" && kind != "nixosConfigurations" && kind != "nixosModules" && kind != "overlays") {
      if (kind == "overlay") return leaf("nixpkgs-overlay", "Nixpkgs overlay");
      if (kind == "nixosModule") return leaf("nixos-module", "NixOS module");
      if (kind == "defaultTemplate") return leaf("template", "template");
      return leaf("unknown", "unknown");
    }
    if (d == 1) return recurse();
    if (perSystem.count(kind) && d >= 2 && p[1] != conf.system && !A.allSystems) {
      if (d > 2 || kind == "formatter" || kind == "devShell" || startsWith(kind, "default")) {
        j = Json::object();
        n.label = "omitted (use '--all-systems' to show)";
        return true;
      }
      return recurse();
    }
    if (kind == "legacyPackages") {
      if (d == 2 && !A.legacy) {
        j = Json::object();
        n.label = "omitted (use '--legacy' to show)";
        return true;
      }
      force(v);
      if (isDerivation(v)) return drv();
      return v.tag() == tAttrs ? recurse() : false;
    }
    if (kind == "nixosConfigurations") return leaf("nixos-configuration", "NixOS configuration");
    if (kind == "nixosModules") return leaf("nixos-module", "NixOS module");
    if (kind == "overlays") return leaf("nixpkgs-overlay", "Nixpkgs overlay");
    if (kind == "templates") {
      Value *x = member(v, "description");
      Str desc = x ? forceStrNoCtx(*x, 0) : "";
      return leaf("template", "template: " + desc, "", desc);
    }
    if (d == 2 && kind != "formatter" && kind != "devShell" && !startsWith(kind, "default")) return recurse();
    if (kind == "apps" || kind == "defaultApp") {
      Str desc;
      if (Value *m = member(v, "meta"))
        if (Value *x = member(*m, "description")) desc = forceStrNoCtx(*x, 0);
      return leaf("app", "app: " + (desc.empty() ? "no description" : desc), "", desc);
    }
    if (kind == "hydraJobs") {
      force(v);
      return isDerivation(v) ? drv() : recurse();
    }
    return drv();
  };
  Node n;
  walk(*outs, {}, top, n);
  if (A.json) return puts(top.dump().c_str()), 0;
  printf("%s\n", showRef(fl->flake.src.locked).c_str());
  std::function<void(const Node &, const Str &)> print = [&](const Node &x, const Str &pre) {
    for (size_t i = 0; i < x.kids.size(); i++) {
      bool last = i + 1 == x.kids.size();
      auto &[k, c] = x.kids[i];
      printf("%s%s%s%s%s\n", pre.c_str(), last ? "└───" : "├───", k.c_str(), c.label.empty() ? "" : ": ", c.label.c_str());
      print(c, pre + (last ? "    " : "│   "));
    }
  };
  print(n, "");
  return 0;
}

int flakeCheck() {
  Value *root;
  auto fl = openFlake(refArg(), root);
  Value *outs = member(*root, "outputs");
  forceAttrs(*outs, 0);
  Strs errors;
  StrSet want;
  bool skipped = false;
  auto attempt = [&](const Str &what, const std::function<void()> &f) {
    if (verbosity) logMsg("checking " + what + "...");
    try {
      f();
    } catch (EvalError &e) {
      errors.push_back(e.full() + "\n       … while checking " + what);
    } catch (Error &e) {
      errors.push_back(Str(e.what()) + "\n       … while checking " + what);
    }
    if (!errors.empty() && !conf.keepGoing) throw Error(errors[0]);
  };
  auto drv = [&](Value &v) {
    force(v);
    if (!isDerivation(v)) throw Error("not a derivation but " + typeName(v));
    return drvPathOf(v);
  };
  auto each = [&](Value &v, const Str &name, const std::function<void(const Str &, Value &)> &f) {
    for (auto *a : forceAttrs(v, 0)->sorted()) {
      Str n = name + "." + symName(a->name);
      attempt("'" + n + "'", [&] { f(symName(a->name), *a->v); });
    }
  };
  for (auto *o : outs->at->sorted()) {
    Str k = symName(o->name);
    auto systems = [&](const std::function<void(const Str &, Value &)> &f) {
      each(*o->v, k, [&](const Str &sys, Value &v) {
        if (sys != conf.system && !A.allSystems) skipped = true;
        else f(sys, v);
      });
    };
    attempt("flake output '" + k + "'", [&] {
      if (k == "checks" || k == "packages" || k == "devShells")
        systems([&](const Str &sys, Value &v) {
          each(v, k + "." + sys, [&](const Str &, Value &x) {
            Str d = drv(x);
            if (k == "checks" && sys == conf.system) want.insert(d + "!" + Str(forceStr(*member(x, "outputName"), 0)));
          });
        });
      else if (k == "devShell" || k == "defaultPackage" || k == "formatter") systems([&](const Str &, Value &v) { drv(v); });
      else if (k == "apps")
        systems([&](const Str &sys, Value &v) {
          each(v, k + "." + sys, [&](const Str &, Value &x) {
            CtxSet c;
            Value *p = member(x, "program");
            if (!p) throw Error("app lacks attribute 'program'");
            coerceStr(*p, c, 0);
          });
        });
      else if (k == "nixosConfigurations")
        each(*o->v, k, [&](const Str &, Value &x) {
          Value *t = findPath(&x, {"config", "system", "build", "toplevel"});
          if (!t) throw Error("lacks 'config.system.build.toplevel'");
          drv(*t);
        });
      else if (k == "overlays") each(*o->v, k, [&](const Str &, Value &x) { forceFn(x, 0); });
      else if (k == "templates")
        each(*o->v, k, [&](const Str &, Value &x) {
          if (!member(x, "path")) throw Error("template lacks attribute 'path'");
        });
      else force(*o->v);
    });
  }
  if (!A.noBuild && !want.empty()) {
    logMsg("running " + std::to_string(want.size()) + " flake checks...");
    realise(want);
  }
  if (!errors.empty()) throw Error(joinStr("\nerror: ", errors));
  if (skipped) warnMsg("the outputs for other systems were not checked; use '--all-systems' to check all");
  return 0;
}

int flakeInit(bool isNew) {
  Str t = A.templ.empty() ? "templates" : A.templ, dest = absPath(isNew ? (A.pos.empty() ? throw Error("'nix flake new' needs a directory") : A.pos[0]) : ".");
  Item i = resolve(t, {"templates."}, {"templates.default", "defaultTemplate"});
  Value *p = member(*i.v, "path");
  if (!p) throw Error("template '" + i.attr + "' lacks attribute 'path'");
  CtxSet c;
  Str src = coercePath(*p, c, 0);
  mkdirs(dest);
  Strs added, conflicts;
  std::function<void(const Str &, const Str &)> copy = [&](const Str &a, const Str &b) {
    struct stat st;
    if (lstat(a.c_str(), &st) < 0) sysErr(a);
    if (S_ISDIR(st.st_mode)) {
      mkdirs(b);
      for (auto &n : listDir(a)) copy(a + "/" + n, b + "/" + n);
    } else if (exists(b)) {
      bool same = S_ISREG(st.st_mode) ? !isDir(b) && readFile(a) == readFile(b) : false;
      if (!same) conflicts.push_back(b);
    } else {
      copyTree(a, b);
      added.push_back(b);
      logMsg("wrote: \"" + b + "\"");
    }
  };
  copy(src, dest);
  if (!added.empty() && hostTry({"git", "-C", dest, "rev-parse", "--git-dir"}).status == 0) {
    Strs g{"git", "-C", dest, "add", "--intent-to-add", "--force", "--"};
    g.insert(g.end(), added.begin(), added.end());
    hostRun(g);
  }
  if (Value *w = member(*i.v, "welcomeText")) logMsg("\n" + Str(forceStr(*w, 0)));
  if (!conflicts.empty()) throw Error("refusing to overwrite existing files that differ from the template: " + joinStr(", ", conflicts));
  return 0;
}
int flakeArchive() {
  LockedFlake f = lockArg(refArg());
  std::function<Json(const LockNode &)> go = [&](const LockNode &n) {
    Json j = Json::object();
    for (auto &[id, e] : n.inputs)
      if (e.node && !(e.node->locked.strOr("type", "") == "path" && e.node->locked.strOr("path", "/")[0] != '/')) {
        Json x = Json::object();
        x["path"] = fetchInput(e.node->locked).path;
        x["inputs"] = go(*e.node);
        j[id] = x;
      }
    return j;
  };
  Json j = Json::object();
  j["path"] = f.flake.src.path, j["inputs"] = go(*f.lock.root);
  if (A.json) puts(j.dump().c_str());
  return 0;
}
int cmdFlake() {
  if (A.pos.empty()) throw Error("'nix flake' needs a subcommand: show, metadata, lock, update, check, init, new, archive or prefetch");
  Str s = A.pos[0];
  A.pos.erase(A.pos.begin());
  if (s == "show") return flakeShow();
  if (s == "metadata" || s == "info") return flakeMetadata();
  if (s == "lock") return lockArg(refArg()), 0;
  if (s == "update") {
    if (A.pos.empty()) A.lock.recreate = true;
    for (auto &p : A.pos) {
      if (p.find(':') != Str::npos || p[0] == '.') throw Error("'" + p + "' is not an input name; use '--flake' to name the flake");
      Strs path;
      for (auto &x : splitStr(p, '/'))
        if (!x.empty()) path.push_back(x);
      A.lock.updates.insert(path);
    }
    conf.refresh = true;
    return lockArg(A.flakeRef.empty() ? "." : A.flakeRef), 0;
  }
  if (s == "check") return flakeCheck();
  if (s == "init") return flakeInit(false);
  if (s == "new") return flakeInit(true);
  if (s == "archive") return flakeArchive();
  if (s == "prefetch") {
    Input in = parseRef(refArg(), absPath("."), true);
    Fetched f = fetchInput(resolveRef(in));
    Json j = Json::object();
    j["storePath"] = f.path, j["hash"] = store.query(f.path)->hash.sri(), j["locked"] = f.locked, j["original"] = in;
    j["locked"].o.erase("narHash");
    if (A.json) puts(j.dump().c_str());
    else logMsg("Downloaded '" + showRef(f.locked) + "' to '" + f.path + "' (hash '" + j.str("hash") + "').");
    return 0;
  }
  throw Error("'" + s + "' is not a supported 'nix flake' subcommand");
}

// --- the store ---
Json drvJson(const Derivation &d) {   // version 4 of Nix's format: store paths without the directory
  Json j = Json::object();
  j["name"] = d.name, j["system"] = d.system, j["builder"] = d.builder, j["version"] = Json(4);
  j["args"] = Json::array(), j["env"] = Json::object(), j["outputs"] = Json::object(), j["inputs"] = Json::object();
  Json srcs = Json::array(), drvs = Json::object();
  for (auto &a : d.args) j["args"].push(Json(a));
  for (auto &a : d.inputSrcs) srcs.push(Json(baseName(a)));
  for (auto &[k, v] : d.inputDrvs) {
    Json o = Json::array(), x = Json::object();
    for (auto &n : v) o.push(Json(n));
    x["dynamicOutputs"] = Json::object(), x["outputs"] = o;
    drvs[baseName(k)] = x;
  }
  j["inputs"]["srcs"] = srcs, j["inputs"]["drvs"] = drvs;
  for (auto &[k, v] : d.env)
    if (k == "__json") j["structuredAttrs"] = Json::parse(v);
    else j["env"][k] = v;
  for (auto &[k, o] : d.outputs) {
    Json x = Json::object();
    if (o.hash.empty()) x["path"] = baseName(o.path);
    else {
      bool rec = startsWith(o.hashAlgo, "r:");
      x["method"] = Str(rec ? "nar" : "flat"), x["hash"] = parseHash(o.hash, o.hashAlgo.substr(rec ? 2 : 0)).sri();
    }
    j["outputs"][k] = x;
  }
  return j;
}
int cmdDerivation() {
  if (A.pos.empty() || A.pos[0] != "show") throw Error("only 'nix derivation show' is supported");
  A.pos.erase(A.pos.begin());
  Json j = Json::object();
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    Item i = resolve(a, pkgPrefixes, pkgDefaults);
    StrSet d{!i.storePath.empty() ? (endsWith(i.storePath, ".drv") ? i.storePath : store.query(i.storePath)->deriver) : drvPathOf(*i.v)};
    if (A.recursive) d = store.closure(d);
    for (auto &p : d)
      if (endsWith(p, ".drv")) j[baseName(p)] = drvJson(store.readDrv(p));
  }
  Json r = Json::object();
  r["derivations"] = j, r["version"] = Json(4);
  puts(r.dump(isatty(1) ? 2 : -1).c_str());
  return 0;
}
int cmdPathInfo() {
  StrSet ps;
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    Item i = resolve(a, pkgPrefixes, pkgDefaults);
    if (A.derivation && i.v) ps.insert(drvPathOf(*i.v));
    else {
      Built b = target(i);
      for (auto &[k, p] : b.outs) ps.insert(p);
      if (!b.plain.empty()) ps.insert(b.plain);
    }
  }
  if (A.recursive) ps = store.closure(ps);
  Json j = Json::object();
  for (auto &p : ps) {
    auto i = store.query(p);
    if (!i && A.json) {
      j[p] = Json();
      continue;
    }
    if (!i) throw Error("path '" + p + "' is not valid");
    uint64_t c = 0;
    if (A.closureSize)
      for (auto &x : store.closure({p})) c += store.query(x)->narSize;
    if (A.json) {
      Json x = Json::object();
      x["narHash"] = i->hash.sri(), x["narSize"] = Json(i->narSize), x["references"] = Json::array(), x["ultimate"] = Json(i->ultimate), x["signatures"] = Json::array();
      for (auto &r : i->refs) x["references"].push(Json(r));
      for (auto &r : i->sigs) x["signatures"].push(Json(r));
      x["deriver"] = i->deriver.empty() ? Json() : Json(i->deriver), x["ca"] = i->ca.empty() ? Json() : Json(i->ca);
      x["registrationTime"] = Json(i->time), x["storeDir"] = storeDir, x["version"] = Json(1);
      if (A.closureSize) x["closureSize"] = Json(c);
      j[p] = x;
    } else printf("%s%s%s\n", p.c_str(), A.size ? ("\t" + std::to_string(i->narSize)).c_str() : "", A.closureSize ? ("\t" + std::to_string(c)).c_str() : "");
  }
  if (A.json) puts(j.dump().c_str());
  return 0;
}
int cmdLog() {
  Item i = resolve(A.pos.empty() ? "." : A.pos[0], pkgPrefixes, pkgDefaults);
  Str d = !i.storePath.empty() ? (endsWith(i.storePath, ".drv") ? i.storePath : store.query(i.storePath) ? store.query(i.storePath)->deriver : store.outputDeriver(i.storePath)) : drvPathOf(*i.v);
  Str l = d.empty() ? "" : buildLog(d);
  if (l.empty()) throw Error("build log of '" + i.text + "' is not available");
  fwrite(l.data(), 1, l.size(), stdout);
  return 0;
}
void printHash(const Hash &h, const Str &f) {
  if (f == "sri") puts(h.sri().c_str());
  else if (f == "base16") puts(h.hex().c_str());
  else if (f == "nix32" || f == "base32") puts(h.base32().c_str());
  else if (f == "base64") puts(h.base64().c_str());
  else throw Error("unknown hash format '" + f + "'");
}
int cmdHash() {
  Str s = A.pos.empty() ? "" : A.pos[0];
  if (A.pos.size() < 2) throw Error("usage: nix hash file|path|convert ARG...");
  for (size_t k = 1; k < A.pos.size(); k++) {
    Str p = A.pos[k];
    if (s == "file") printHash(hashFile(A.hashType, absPath(p)), A.hashFormat);
    else if (s == "path") {
      Hasher h(A.hashType);
      narDump(absPath(p), [&](const char *q, size_t n) { h.update(q, n); });
      printHash(h.finish(), A.hashFormat);
    } else if (s == "convert" || s == "to-sri") printHash(parseHash(p, p.find('-') == Str::npos && p.find(':') == Str::npos ? A.hashType : ""), A.hashFormat);
    else throw Error("'" + s + "' is not a supported 'nix hash' subcommand");
  }
  return 0;
}

int storeGc(int lockFd) {
  if (flock(lockFd, LOCK_EX | LOCK_NB) < 0) {
    logMsg("waiting for other nfcxx nix processes to end...");
    flock(lockFd, LOCK_EX);
  }
  StrSet live;
  auto add = [&](Str p) {
    if (startsWith(p, storeRoot + "/nix/store/")) p = p.substr(storeRoot.size());
    if (!inStore(p)) return false;
    Str s = p.substr(0, p.find('/', 11));
    if (isStorePath(s) && store.valid(s)) live.insert(s);
    return true;
  };
  std::function<void(const Str &, int)> roots = [&](const Str &p, int depth) {
    struct stat st;
    if (depth > 10 || lstat(p.c_str(), &st) < 0) return;
    if (S_ISDIR(st.st_mode)) {
      for (auto &n : listDir(p)) roots(p + "/" + n, depth + 1);
    } else if (S_ISLNK(st.st_mode)) {
      Str t = readLink(p);
      if (add(t)) return;
      t = canonPath(t[0] == '/' ? t : dirName(p) + "/" + t);
      if (!exists(t)) {
        if (startsWith(p, "/nix/var/nix/gcroots/auto/")) unlink(p.c_str());   // its result link is gone
      } else roots(t, depth + 1);
    }
  };
  roots("/nix/var/nix/gcroots", 0);
  roots("/nix/var/nix/profiles", 0);
  // what running programs use: their mappings, programs and environments
  for (auto &n : listDir("/proc")) {
    if (n.find_first_not_of("0123456789") != Str::npos) continue;
    Str all;
    for (auto *f : {"/maps", "/environ", "/cmdline"}) try {
        all += readFile("/proc/" + n + f) + "\n";
      } catch (Error &) {
      }
    for (size_t p = 0; (p = all.find("/nix/store/", p)) != Str::npos; p += 11) {
      size_t e = p + 11;
      while (e < all.size() && (isalnum((unsigned char)all[e]) || (all[e] && strchr("+-._?=", all[e])))) e++;
      add(all.substr(p, e - p));
    }
  }
  live = store.closure(live);
  StrSet dead;
  uint64_t bytes = 0;
  for (auto &p : store.allPaths())
    if (!live.count(p)) dead.insert(p), bytes += store.query(p)->narSize;
  if (A.dryRun) {
    for (auto &p : dead) puts(p.c_str());
  } else {
    store.remove(dead);
    for (auto &n : listDir(storeDir))   // left by interrupted runs
      if (n != ".links" && !live.count(storeDir + "/" + n)) removeAll(storeDir + "/" + n);
    for (auto *d : {"/nix/var/nix/tmp", "/nix/var/nix/builds"})
      if (exists(d))
        for (auto &n : listDir(d)) removeAll(Str(d) + "/" + n);
  }
  printf("%zu store paths %s, %.1f MiB\n", dead.size(), A.dryRun ? "would be deleted" : "deleted", (double)bytes / 1048576);
  return 0;
}
int cmdStore(int lockFd) {
  Str s = A.pos.empty() ? "" : A.pos[0];
  if (!A.pos.empty()) A.pos.erase(A.pos.begin());
  if (s == "gc") return storeGc(lockFd);
  if (s == "add" || s == "add-path" || s == "add-file") {
    for (auto &p : A.pos) puts(store.addPath(A.name.empty() ? baseName(absPath(p)) : A.name, absPath(p), s != "add-file").c_str());
    return 0;
  }
  if (s == "prefetch-file" && !A.pos.empty()) {
    TmpDir t;
    downloadFile(A.pos[0], t.path + "/a");
    Str p = store.addPath(A.name.empty() ? baseName(A.pos[0]) : A.name, t.path + "/a", false);
    Str h = hashFile("sha256", p).sri();
    if (A.json) {
      Json j = Json::object();
      j["hash"] = h, j["storePath"] = p;
      puts(j.dump().c_str());
    } else logMsg("Downloaded '" + A.pos[0] + "' to '" + p + "' (hash '" + h + "').");
    return 0;
  }
  throw Error("supported 'nix store' subcommands: gc, add, add-file, prefetch-file");
}
// --- nix profile: a store path of links with a manifest in Nix's format, and its commands as scripts for the host's PATH ---
const Str profDir = "/nix/var/nix/profiles", profLink = profDir + "/profile";
Str toolPath;   // this program, on the host

int generationOf(const Str &link) {   // of "profile-N-link", or 0
  if (!startsWith(link, "profile-") || !endsWith(link, "-link")) return 0;
  Str n = link.substr(8, link.size() - 13);
  return !n.empty() && n.size() < 9 && n.find_first_not_of("0123456789") == Str::npos ? std::stoi(n) : 0;
}
Str genLink(int n) { return profDir + "/profile-" + std::to_string(n) + "-link"; }
std::map<int, Str> generations() {
  std::map<int, Str> r;
  if (isDir(profDir))
    for (auto &n : listDir(profDir))
      if (int g = generationOf(n)) r[g] = readLink(profDir + "/" + n);
  return r;
}
struct stat linkStat(const Str &p) {
  struct stat st{};
  lstat(p.c_str(), &st);
  return st;
}
int currentGeneration() { return S_ISLNK(linkStat(profLink).st_mode) ? generationOf(readLink(profLink)) : 0; }
Json manifestOf(const Str &path) {
  Json m = path.empty() ? Json() : Json::parse(readFile(path + "/manifest.json"));
  if (m.kind != Json::Object) {
    m = Json::object();
    m["version"] = Json(3), m["elements"] = Json::object();
  }
  if (!m.get("version") || m.get("version")->i != 3) throw Error("the profile '" + path + "' has a manifest of an unsupported version");
  return m;
}
Json currentManifest() { return manifestOf(currentGeneration() ? readLink(genLink(currentGeneration())) : ""); }

Str realPath(const Str &p) {
  char b[PATH_MAX];
  return realpath(p.c_str(), b) ? b : p;
}
struct Tree {
  Str path;
  int64_t prio;   // the lowest wins
};
// links DST to what the trees have in common places: a directory of one tree is one link
void mergeTrees(const std::vector<Tree> &from, const Str &dst, const Str &rel) {
  std::map<Str, std::vector<Tree>> names;
  for (auto &t : from)
    for (auto &n : listDir(t.path)) {
      Str r = rel + "/" + n;
      if (r == "/nix-support" || r == "/propagated-build-inputs" || r == "/log" || r == "/manifest.json" || r == "/manifest.nix" || endsWith(r, "/info/dir") || endsWith(r, "/perllocal.pod")) continue;
      names[n].push_back({t.path + "/" + n, t.prio});
    }
  mkdirs(dst);
  for (auto &[n, l] : names) {
    std::stable_sort(l.begin(), l.end(), [](auto &a, auto &b) { return a.prio < b.prio; });
    bool dir = isDir(l[0].path + "/.");
    std::vector<Tree> same;   // what is of another kind loses, as a file of lower priority does
    for (auto &t : l) {
      bool d = isDir(t.path + "/.");
      if (d && dir) same.push_back(t);
      else if (t.path != l[0].path && t.prio == l[0].prio && realPath(t.path) != realPath(l[0].path))
        throw Error("two packages of the profile have the file '" + (rel + "/" + n).substr(1) + "':\n         " + l[0].path + "\n         " + t.path +
                    "\n       Install one of them with another '--priority' (the lowest number wins; the default is 5), or remove one.");
    }
    if (dir && (same.size() > 1 || rel.empty())) mergeTrees(same, dst + "/" + n, rel + "/" + n);
    else if (symlink(l[0].path.c_str(), (dst + "/" + n).c_str()) < 0) sysErr("creating a link in the profile");
  }
}
Str buildProfile(const Json &m) {
  std::vector<Tree> trees;
  StrSet refs;
  int64_t extra = 1000;
  for (auto &[k, e] : m.get("elements")->o)
    if (e.get("active")->b)
      for (auto &p : e.get("storePaths")->a)
        if (refs.insert(p.s).second) trees.push_back({p.s, e.get("priority")->i});
  for (size_t i = 0; i < trees.size(); i++)
    if (Str f = trees[i].path + "/nix-support/propagated-user-env-packages"; exists(f))
      for (auto &p : words(readFile(f)))
        if (refs.insert(toStorePath(p)).second) trees.push_back({toStorePath(p), extra++});
  std::erase_if(trees, [](auto &t) { return !isDir(t.path); });
  for (auto &[k, e] : m.get("elements")->o)
    for (auto &p : e.get("storePaths")->a) refs.insert(p.s);
  TmpDir t;
  Str x = t.path + "/x";
  mergeTrees(trees, x, "");
  writeFile(x + "/manifest.json", m.dump());
  canonicalise(x);
  // content-addressed, as Nix's profiles are
  PathInfo i;
  i.hash = narHash(x, &i.narSize), i.refs = refs, i.ultimate = true;
  Str type = "source";
  for (auto &r : refs) type += ":" + r;
  i.path = makeStorePath(type, i.hash, "profile"), i.ca = "fixed:r:sha256:" + i.hash.base32();
  if (!store.valid(i.path)) installPath(x, i.path), store.registerPaths({i});
  return i.path;
}

// The programs of the profile name /nix/store, which only the namespace has: each gets a script that enters it.
void writeCommands() {
  const Str dir = storeRoot + "/bin", mark = "# Written by \"nfcxx nix profile\", which also removes it.\n";
  mkdirs(dir);
  StrMap want;
  Str bin = profLink + "/bin";
  if (currentGeneration() && isDir(bin + "/."))
    for (auto &n : listDir(bin)) {
      struct stat st;
      if (stat((bin + "/" + n).c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111))
        want[n] = "#!/bin/sh\n" + mark + "exec " + shellQuote(toolPath) + " --store " + shellQuote(storeRoot) + " enter -- " + shellQuote(bin + "/" + n) + " \"$@\"\n";
    }
  for (auto &n : listDir(dir)) {
    Str f = dir + "/" + n;
    if (!S_ISREG(linkStat(f).st_mode) || readFile(f).find(mark) == Str::npos) {
      if (want.erase(n)) warnMsg("'" + f + "' is not a file of 'nfcxx nix profile'; it is left as it is");
    } else if (!want.count(n)) unlink(f.c_str());
  }
  for (auto &[n, text] : want) {
    Str f = dir + "/" + n, tmp = dir + "/.tmp-" + std::to_string(getpid());
    if (exists(f) && readFile(f) == text) continue;
    writeFile(tmp, text);
    if (chmod(tmp.c_str(), 0755) < 0 || rename(tmp.c_str(), f.c_str()) < 0) sysErr("writing '" + f + "'");
  }
}
void switchTo(int gen) {
  Str tmp = profDir + "/.tmp-" + std::to_string(getpid());
  unlink(tmp.c_str());
  if (symlink(baseName(genLink(gen)).c_str(), tmp.c_str()) < 0 || rename(tmp.c_str(), profLink.c_str()) < 0) sysErr("switching the profile");
  writeCommands();
}
void newGeneration(const Json &m) {
  Str p = buildProfile(m);
  auto g = generations();
  int cur = currentGeneration();
  if (cur && g[cur] == p) return switchTo(cur);
  int n = g.empty() ? 1 : g.rbegin()->first + 1;
  if (symlink(p.c_str(), genLink(n).c_str()) < 0) sysErr("creating a generation of the profile");
  switchTo(n);
}

Str elementName(const Json &e, const Str &attr, const Input *ref, const Json &all) {
  Str n;
  if (!attr.empty()) n = attrPathOf(attr).back();
  if ((n.empty() || n == "default" || n == conf.system) && ref) {   // the flake's name
    Str u = ref->strOr("repo", ref->strOr("id", ref->strOr("dir", ref->strOr("path", ref->strOr("url", "")))));
    n = baseName(u.substr(0, u.find('?')));
    if (endsWith(n, ".git")) n = n.substr(0, n.size() - 4);
  }
  if (n.empty() || n == "default") n = e.get("storePaths")->a.empty() ? "package" : baseName(e.get("storePaths")->a[0].s).substr(33);
  Str r = n;
  for (int i = 1; all.get(r); i++) r = n + "-" + std::to_string(i);
  return r;
}
// evaluates and builds one element: its store paths and locked URL
void fillElement(Json &e, const Item &i, const Built &b) {
  Json ps = Json::array();
  StrSet s;
  for (auto &[k, p] : b.outs) s.insert(p);
  if (!b.plain.empty()) s.insert(b.plain);
  for (auto &p : s) ps.push(Json(p));
  e["storePaths"] = ps;
  if (i.flake) e["originalUrl"] = showRef(i.flake->flake.original), e["url"] = showRef(i.flake->flake.src.locked), e["attrPath"] = i.attr;
}
Str describe(const Str &name, const Json &e) { return e.get("originalUrl") ? e.str("originalUrl") + "#" + e.str("attrPath") : name; }
Str versionsOf(const Json *e) {
  if (!e) return "∅";
  StrSet v;
  for (auto &p : e->get("storePaths")->a) {
    Str n = baseName(p.s).substr(33);
    size_t i = 0;
    while (i + 1 < n.size() && !(n[i] == '-' && isdigit((unsigned char)n[i + 1]))) i++;
    v.insert(i + 1 < n.size() ? n.substr(i + 1) : n);
  }
  return joinStr(", ", Strs(v.begin(), v.end()));
}

int cmdProfile() {
  Str s = A.pos.empty() ? "" : A.pos[0];
  if (!A.pos.empty()) A.pos.erase(A.pos.begin());
  if (!A.profile.empty()) throw Error("'nfcxx nix profile' has one profile for each store: '--profile' is not supported (use '--store')");
  mkdirs(profDir);
  FileLock lock(profDir + "/profile.lock");
  if (s == "add" || s == "install") {
    Json m = currentManifest();
    Json &els = m["elements"];
    std::vector<std::pair<Item, Built>> add;
    StrSet want;
    for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
      Item i = resolve(a, pkgPrefixes, pkgDefaults);
      Built b = target(i);
      want.merge(wantOf(b));
      add.push_back({i, b});
    }
    realise(want);
    bool changed = false;
    for (auto &[i, b] : add) {
      Json e = Json::object();
      int64_t prio = 5;
      if (i.v)
        if (Value *x = member(*i.v, "meta"))
          if (Value *q = member(*x, "priority"); q && q->tag() == tInt) prio = q->i;
      e["active"] = Json(true), e["priority"] = Json(A.priority ? *A.priority : prio), e["outputs"] = Json();
      if (i.outputs) {
        e["outputs"] = Json::array();
        for (auto &o : *i.outputs) e["outputs"].push(Json(o));
      }
      fillElement(e, i, b);
      Str dup;
      for (auto &[n, x] : els.o)
        if (e.get("originalUrl") ? describe("", x) == describe("", e) && x["outputs"].dump() == e["outputs"].dump() : x["storePaths"].dump() == e["storePaths"].dump()) dup = n;
      if (!dup.empty()) {
        warnMsg("'" + dup + "' is already added");
        continue;
      }
      els[elementName(e, i.attr, i.flake ? &i.flake->flake.original : nullptr, els)] = e;
      changed = true;
    }
    if (changed) newGeneration(m);
    else writeCommands();
    bool onPath = false;
    for (auto &d : splitStr(getEnv("PATH"), ':')) onPath |= d == storeRoot + "/bin";
    if (!onPath) logMsg("the commands of the profile are in '" + storeRoot + "/bin'; to have them on your PATH, add this to your shell's start file:\n  export PATH=" + shellQuote(storeRoot + "/bin") + ":$PATH");
    return 0;
  }
  if (s == "remove" || s == "upgrade") {
    Json m = currentManifest();
    Json &els = m["elements"];
    if (A.pos.empty() && !A.all) throw Error("'nix profile " + s + "' needs the names of packages (see 'nix profile list') or '--all'");
    Strs names;
    if (A.all)
      for (auto &[n, e] : els.o) names.push_back(n);
    for (auto &n : A.pos)
      if (els.get(n)) names.push_back(n);
      else warnMsg("Package name '" + n + "' does not match any packages in the profile.");
    if (names.empty()) return warnMsg("No packages to " + s + ". Use 'nix profile list' to see the current profile."), 0;
    if (s == "remove") {
      for (auto &n : names) {
        if (auto *e = els.get(n)) logMsg("removing '" + describe(n, *e) + "'");
        els.o.erase(n);
      }
      newGeneration(m);
      return 0;
    }
    conf.refresh = true;
    std::vector<std::tuple<Str, Item, Built>> up;
    StrSet want;
    for (auto &n : names) {
      Json &e = els[n];
      if (!e.get("originalUrl")) {
        warnMsg("'" + n + "' was not installed from a flake and cannot be upgraded");
        continue;
      }
      Str q = e.str("originalUrl") + "#." + percentEncode(e.str("attrPath"));
      if (e["outputs"].kind == Json::Array) {
        Strs o;
        for (auto &x : e["outputs"].a) o.push_back(x.s);
        q += "^" + joinStr(",", o);
      }
      Item i = resolve(q, {}, {});
      Built b = target(i);
      want.merge(wantOf(b));
      up.push_back({n, i, b});
    }
    realise(want);
    for (auto &[n, i, b] : up) {
      Json before = els[n];
      fillElement(els[n], i, b);
      if (before["storePaths"].dump() != els[n]["storePaths"].dump()) logMsg("upgrading '" + describe(n, before) + "': " + versionsOf(&before) + " -> " + versionsOf(&els[n]));
    }
    newGeneration(m);
    return 0;
  }
  if (s == "list") {
    Json m = currentManifest();
    if (A.json) return puts(m.dump().c_str()), 0;
    bool first = true;
    for (auto &[n, e] : m.get("elements")->o) {
      printf("%sName:               %s\n", first ? "" : "\n", n.c_str());
      first = false;
      if (e.get("originalUrl")) printf("Flake attribute:    %s\nOriginal flake URL: %s\nLocked flake URL:   %s\n", e.str("attrPath").c_str(), e.str("originalUrl").c_str(), e.str("url").c_str());
      Str ps;
      for (auto &p : e.get("storePaths")->a) ps += " " + p.s;
      printf("Store paths:       %s\n", ps.c_str());
    }
    return 0;
  }
  if (s == "history") {
    Json prev = manifestOf("");
    int last = 0;
    for (auto &[g, p] : generations()) {
      Json m = manifestOf(p);
      time_t t = linkStat(genLink(g)).st_mtime;
      char d[32];
      strftime(d, sizeof d, "%Y-%m-%d", localtime(&t));
      printf("%sVersion %d (%s)%s%s:\n", last ? "\n" : "", g, d, last ? (" <- " + std::to_string(last)).c_str() : "", g == currentGeneration() ? " (current)" : "");
      StrSet names;
      for (auto *x : {&prev, &m})
        for (auto &[n, e] : x->get("elements")->o) names.insert(n);
      bool any = false;
      for (auto &n : names) {
        auto *a = prev.get("elements")->get(n), *b = m.get("elements")->get(n);
        if (a && b && a->get("storePaths")->dump() == b->get("storePaths")->dump()) continue;
        any = true;
        printf("  %s: %s -> %s\n", describe(n, b ? *b : *a).c_str(), versionsOf(a).c_str(), versionsOf(b).c_str());
      }
      if (!any) puts("  No changes.");
      prev = m, last = g;
    }
    return 0;
  }
  if (s == "rollback") {
    auto g = generations();
    int cur = currentGeneration(), to = 0;
    if (A.generation) to = g.count(*A.generation) ? *A.generation : throw Error("the profile has no version " + std::to_string(*A.generation));
    else
      for (auto &[n, p] : g)
        if (n < cur) to = n;
    if (!to) throw Error("the profile has no version before the current one (" + std::to_string(cur) + ")");
    logMsg("switching profile from version " + std::to_string(cur) + " to " + std::to_string(to));
    switchTo(to);
    return 0;
  }
  if (s == "wipe-history") {
    int64_t limit = INT64_MAX;
    if (!A.olderThan.empty()) {
      Str n = A.olderThan.substr(0, A.olderThan.size() - 1);
      if (A.olderThan.back() != 'd' || n.empty() || n.size() > 6 || n.find_first_not_of("0123456789") != Str::npos) throw Error("invalid number of days '" + A.olderThan + "': expected a form such as '30d'");
      limit = time(nullptr) - std::stoll(n) * 86400;
    }
    for (auto &[g, p] : generations())
      if (g != currentGeneration() && linkStat(genLink(g)).st_mtime <= limit) {
        logMsg(Str(A.dryRun ? "would remove" : "removing") + " profile version " + std::to_string(g));
        if (!A.dryRun) unlink(genLink(g).c_str());
      }
    return 0;
  }
  throw Error("supported 'nix profile' subcommands: add (install), remove, upgrade, list, history, rollback, wipe-history");
}

// --- the command line ---
Str command;
void parseArgs(Strs in) {
  size_t i = 0;
  auto val = [&](const Str &f) -> Str {
    if (i + 1 >= in.size()) throw Error("flag '" + f + "' requires an argument");
    return in[++i];
  };
  for (; i < in.size(); i++) {
    const Str a = in[i];
    if (a == "--") {
      A.command.insert(A.command.end(), in.begin() + (long)i + 1, in.end());
      break;
    }
    if (a.empty() || a[0] != '-' || a == "-") {
      if (command.empty()) command = a;
      else {
        A.pos.push_back(a);
      }
      continue;
    }
    if (a == "--command" || a == "-c") {
      A.haveCommand = true;
      A.command.assign(in.begin() + (long)i + 1, in.end());
      if (A.command.empty()) throw Error("flag '" + a + "' requires an argument");
      break;
    }
    auto inputPath = [&](const Str &s) {
      Strs r;
      for (auto &x : splitStr(s, '/'))
        if (!x.empty()) r.push_back(x);
      return r;
    };
    if (a == "--help" || a == "-h") fputs(usage, stdout), exit(0);
    else if (a == "--version") printf("nix (nfcxx) 2.34.6\n"), exit(0);
    else if (a == "--store") storeRoot = absPath(val(a));
    else if (a == "--option") {
      Str k = val(a);
      conf.set(k, val(a));
    } else if (a == "--extra-experimental-features" || a == "--experimental-features") val(a);
    else if (a == "--impure") conf.pure = false;
    else if (a == "--pure-eval") conf.pure = true;
    else if (a == "--offline") conf.offline = true;
    else if (a == "--refresh") conf.refresh = true;
    else if (a == "--print-build-logs" || a == "-L") conf.printLogs = true;
    else if (a == "--show-trace") conf.showTrace = true;
    else if (a == "--verbose" || a == "-v" || a == "-vv" || a == "-vvv") verbosity++;
    else if (a == "--quiet") verbosity--;
    else if (a == "--system") conf.system = val(a);
    else if (a == "--max-jobs" || a == "-j") conf.set("max-jobs", val(a));
    else if (a == "--cores") conf.set("cores", val(a));
    else if (a == "--keep-going" || (a == "-k" && command != "develop" && command != "shell")) conf.keepGoing = true;
    else if (a == "--keep-failed" || a == "-K") conf.keepFailed = true;
    else if (a == "--fallback") conf.fallback = true;
    else if (a == "--accept-flake-config") conf.acceptFlakeConfig = true;
    else if (a == "--no-warn-dirty") conf.warnDirty = false;
    else if (a == "--no-substitute") conf.substitute = false;
    else if (a == "--substituters" || a == "--extra-substituters" || a == "--trusted-public-keys" || a == "--extra-trusted-public-keys") conf.set(a.substr(2), val(a));
    else if (a == "--no-update-lock-file") A.lock.update = false;
    else if (a == "--no-write-lock-file") A.lock.write = false;
    else if (a == "--recreate-lock-file") A.lock.recreate = true;
    else if (a == "--commit-lock-file") A.lock.commit = true;
    else if (a == "--update-input") A.lock.updates.insert(inputPath(val(a)));
    else if (a == "--override-input") {
      Strs p = inputPath(val(a));
      A.lock.overrides[p] = parseRef(val(a), absPath("."), true);
      A.lock.write = false;
    } else if (a == "--json") A.json = true;
    else if (a == "--raw") A.raw = true;
    else if (a == "--apply") A.apply = val(a);
    else if (a == "--expr") A.expr = val(a);
    else if (a == "--file" || a == "-f") A.file = val(a);
    else if (a == "--arg") {
      Str k = val(a);
      A.autoArgs.push_back({k, val(a)});
    } else if (a == "--argstr") {
      Str k = val(a), v;
      jsonQuote(v, val(a));
      A.autoArgs.push_back({k, replaceAll(v, "${", "\\${")});
    } else if (a == "--out-link" || a == "-o") A.outLink = val(a);
    else if (a == "--no-link") A.noLink = true;
    else if (a == "--print-out-paths") A.printPaths = true;
    else if (a == "--dry-run") A.dryRun = true;
    else if (a == "--rebuild") A.rebuild = true;
    else if (a == "--ignore-environment" || a == "--ignore-env" || a == "-i") A.ignoreEnv = true;
    else if (a == "--keep" || a == "-k") A.keep.push_back(val(a));
    else if (a == "--unset" || a == "-u") A.unset.push_back(val(a));
    else if (a == "--derivation") A.derivation = true;
    else if (a == "--json-format") {
      if (val(a) != "1") throw Error("only '--json-format 1' is supported");
    } else if (a == "--all-systems") A.allSystems = true;
    else if (a == "--legacy") A.legacy = true;
    else if (a == "--recursive" || a == "-r") A.recursive = true;
    else if (a == "--closure-size" || a == "-S") A.closureSize = true;
    else if (a == "--size" || a == "-s") A.size = true;
    else if (a == "--no-build") A.noBuild = true;
    else if (a == "--template" || a == "-t") A.templ = val(a);
    else if (a == "--name" || a == "-n") A.name = val(a);
    else if (a == "--flake") A.flakeRef = val(a);
    else if (a == "--profile") A.profile = val(a);
    else if (command == "profile" && a == "--all") A.all = true;
    else if (command == "profile" && (a == "--priority" || a == "--to")) {
      Str v = val(a);
      if (v.empty() || v.size() > 9 || v.find_first_not_of("0123456789", v[0] == '-' && v.size() > 1 ? 1 : 0) != Str::npos) throw Error("flag '" + a + "' needs a number, not '" + v + "'");
      if (a == "--to") A.generation = std::stoi(v);
      else A.priority = std::stoi(v);
    } else if (command == "profile" && a == "--older-than") A.olderThan = val(a);
    else if (a == "--type" || a == "--hash-algo" || a == "--from") A.hashType = val(a);
    else if (a == "--sri") A.hashFormat = "sri";
    else if (a == "--base16" || a == "--base32" || a == "--base64") A.hashFormat = a.substr(2);
    else if (a == "--format" || a == "--to") A.hashFormat = val(a);
    else throw Error("unrecognised flag '" + a + "'");
  }
}

int dispatch() {
  store.open();
  int lock = open("/nix/var/nix/gc.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (lock < 0) sysErr("opening the garbage collector's lock");
  if (command != "store") flock(lock, LOCK_SH);
  buildPaths = [](const StrSet &w) { realise(w); };
  if (!conf.pure || A.file || A.expr) {
    if (A.file) conf.pure = false;   // as in Nix, --file reads the file system
  }
  makeBuiltins();
  static const std::map<Str, int (*)()> cmds{{"build", cmdBuild}, {"develop", cmdDevelop}, {"run", cmdRun}, {"shell", cmdShell}, {"env", cmdShell}, {"eval", cmdEval}, {"fmt", cmdFmt},
                                             {"formatter", cmdFmt}, {"print-dev-env", cmdPrintDevEnv}, {"flake", cmdFlake}, {"derivation", cmdDerivation}, {"path-info", cmdPathInfo},
                                             {"log", cmdLog}, {"hash", cmdHash}, {"enter", cmdEnter}, {"profile", cmdProfile}};
  if (command == "store") return cmdStore(lock);
  auto it = cmds.find(command);
  static const StrSet known{"registry", "upgrade-nix", "daemon", "repl", "search", "copy", "why-depends", "bundle", "key", "nar", "realisation", "edit", "config", "doctor", "channel"};
  if (known.count(command)) throw Error("'nix " + command + "' is not implemented in nfcxx nix (docs/notes/nix.md)");
  if (it == cmds.end()) throw Error("'" + command + "' is not a recognised command. See 'nfcxx nix --help'");
  return it->second();
}
int guarded(int (*f)()) {
  try {
    return f();
  } catch (EvalError &e) {
    fflush(stdout);
    logMsg("error: " + e.full());
  } catch (std::exception &e) {
    fflush(stdout);
    logMsg(Str("error: ") + e.what());
  }
  return 1;
}
}  // namespace

int main(int argc, char **argv) {
  Strs in(argv + 1, argv + argc);
  if (in.empty()) return fputs(usage, stderr), 1;
  signal(SIGPIPE, SIG_IGN);
  storeRoot = getEnv("NFCXX_NIX_STORE");
  if (storeRoot.empty()) {
    Str home = getEnv("XDG_DATA_HOME", getEnv("HOME").empty() ? "" : getEnv("HOME") + "/.local/share");
    storeRoot = home + "/nfcxx/nix";
  }
  try {
    conf.load();
    parseArgs(in);
    storeRoot = absPath(storeRoot);
    if (inStore(storeRoot) || startsWith(storeRoot, "/nix/")) throw Error("the store directory may not be inside /nix");
    toolPath = readLink("/proc/self/exe");
    enterNamespace(argc, argv);
  } catch (std::exception &e) {
    logMsg(Str("error: ") + e.what());
    return 1;
  }
  // the evaluator recurses deeply: it gets a stack of its own
  void *stack = mmap(nullptr, evalStackSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
  pthread_attr_t at;
  pthread_attr_init(&at);
  if (stack == MAP_FAILED || pthread_attr_setstack(&at, stack, evalStackSize)) return logMsg("error: cannot allocate the evaluator's stack"), 1;
  static int rc;
  pthread_t t;
  if (pthread_create(&t, &at, [](void *) -> void * {
        rc = guarded(dispatch);
        return nullptr;
      }, nullptr)) return logMsg("error: cannot start the evaluator"), 1;
  pthread_join(t, nullptr);
  fflush(stdout);
  _exit(rc);
}
