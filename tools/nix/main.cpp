// nfcnix: "nfcxx nix ...", a user-space Nix for flakes (docs/notes/nix.md).
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <regex>

#include "build.hpp"
#include "flake.hpp"
#include "helper.hpp"
#include "old.hpp"
#include "profile.hpp"
#include "repl.hpp"
#include "shell.hpp"
#include "side.hpp"
#include "storecmd.hpp"

extern char **environ;

namespace {
const char *usage = R"(usage: nfcxx nix [OPTIONS] COMMAND ...

  search REF REGEX...               find packages by name and description (--exclude RE)
  build [REF#ATTR[^OUTPUTS]]...     build packages; ./result links to them
  develop [REF#ATTR] [-c CMD...]    a shell with a package's or devShell's build environment
    --phase NAME, or --unpack --configure --build --check --install --installcheck: run a phase of the build there
    --redirect REF#ATTR DIR         DIR in place of the package's store path
  run [REF#ATTR] [-- ARGS...]       run an app or a package's main program
  bundle [--bundler REF] [REF#ATTR] make one file or folder of an app or package that runs without Nix
  shell REF#ATTR... [-c CMD...]     a shell with packages on the PATH
  eval [REF#ATTR]                   print a value (--json, --raw, --apply F, --expr E, -f FILE)
  profile add REF#ATTR...           install packages; their commands go to STORE/bin, for your PATH
  profile remove|upgrade|list|history|rollback|wipe-history
  repl [REF#ATTR]...                evaluate expressions as they are typed (-f FILE, --expr E)
  edit [REF#ATTR]                   open the source of a package in $EDITOR
  fmt [ARGS...]                     run the flake's formatter
  print-dev-env [REF#ATTR]          what develop would source (--json)
  flake show|metadata|lock|update|check|init|new|archive|prefetch|prefetch-inputs|clone
  registry list|add|remove|pin|resolve
  nix-shell -p PKG... [--run CMD] [--pure]   a shell with packages of <nixpkgs>; also: nix-shell [FILE|URL] [-A ATTR]
  nix-build, nix-instantiate, nix-prefetch-url, nix-collect-garbage, nix-store, nix-hash, nix-copy-closure   the old commands
  nix-env -i|-u|-e|-q ..., nix-channel --add|--update ...   packages by their names, and what they come from
  derivation show, path-info, log, hash file|path|convert, why-depends REF#ATTR REF#ATTR
  copy --to|--from STORE [REF#ATTR]...   a binary cache (file://, https://, s3://), another machine (ssh://) or another store's directory
  store gc|delete|verify|repair|optimise|sign|make-content-addressed|add|prefetch-file|ls|cat|dump-path|diff-closures|path-from-hash-part|info
  key generate-secret|convert-secret-to-public
  daemon [--stdio]                  let stock Nix or another nfcxx use this store by its daemon protocol: on a socket, or for ssh-ng://
  enter [-- CMD...]                 a shell or command that sees the private store at /nix/store

The store is in $NFCXX_NIX_STORE, or --store DIR, or ~/.local/share/nfcxx/nix. No daemon and no root are needed.
)";

struct Args {
  Strs pos, command, include;
  Str logFormat;
  bool haveCommand = false;
  bool json = false, raw = false, noLink = false, printPaths = false, dryRun = false, rebuild = false, ignoreEnv = false, derivation = false, allSystems = false,
       legacy = false, recursive = false, closureSize = false, size = false, noBuild = false;
  std::optional<Str> expr, file, apply;
  bool all = false;
  std::optional<int64_t> priority;
  std::optional<int> generation;
  Str olderThan;
  Str bundler = "github:NixOS/bundlers";
  Str outLink = "result", templ, name, flakeRef, profile, hashType = "sha256", hashFormat = "sri", hashMode = "nar";
  Strs keep, unset;
  StrMap set;
  Str phase;
  std::vector<std::pair<Str, Str>> redirects;   // installable, directory
  NixShell nixShell;
  LockFlags lock;
  bool noWriteLock = false;
  std::vector<std::pair<Str, Str>> registry;   // --override-flake FROM TO and, with FROM "", --inputs-from TO
  Str registryFile, dest;
  std::vector<std::pair<Str, Str>> autoArgs;   // name, expression
  bool fromStdin = false;
  Str writeTo;
  Strs regex;
};
Args A;
Str command;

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
  Str drv;                   // P.drv^out^dev: the derivation "P.drv!out", whose outputs are asked for
  std::shared_ptr<LockedFlake> flake;
};
std::map<Str, std::pair<std::shared_ptr<LockedFlake>, Root>> openFlakes;
std::shared_ptr<LockedFlake> openFlake(const Str &ref, Value *&v) {
  auto &e = openFlakes[ref];
  if (!e.first) {
    e.first = std::make_shared<LockedFlake>(lockFlake(parseRef(ref, absPath("."), true), A.lock));
    callFlake(*e.first, *(e.second = newValue()).v);
  }
  v = e.second;
  return e.first;
}
// PREFIXES: where a flake keeps this kind of thing, "packages.@." with @ for the system; DEFAULTS: tried when no attribute is given
Value *autoCall(Value *v) {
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
    callFn(*v, *newValue(a), o);
    v = newValue(o);
  }
  return v;
}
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
    v = autoCall(v);
    r.attr = s;
    r.v = findPath(v, attrPathOf(s));
    if (!r.v) throw Error("attribute '" + s + "' in selection path not found");
    return r;
  }
  if (hash == Str::npos && (inStore(s) || (exists(s) && !isDir(s + "/.") && !exists(s + "/flake.nix")))) {
    if (inStore(s)) {
      if (Strs l = splitStr(s, '^'); l.size() > 1 && r.outputs) {   // /nix/store/P.drv^OUTPUT^...
        needFeature("dynamic-derivations");
        for (auto &x : l)
          if (x.empty() || x == "*" || x.find(',') != Str::npos) throw Error("'" + arg + "': all but the last '^' need the name of one output");
        r.drv = joinStr("!", l), s = l[0];
      }
      return r.storePath = toStorePath(s), r;
    }
  }
  if (hash == Str::npos && exists(s))   // ./result, or a profile
    if (const Str t = followToStore(s); !t.empty()) return r.storePath = t, r;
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
  throw Error("flake '" + showRef(r.flake->original) + "' does not provide attribute '" + joinStr("' or '", tried) + "'");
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
  Str drv;                   // or "DRV!OUTPUT" for one that is itself built
  std::map<Str, Str> outs;   // the wanted outputs; no path: only the build will show it
  Str plain;                 // a store path that is not a derivation's output
};
StrSet wantOf(const Built &b) {
  StrSet r;
  for (auto &[k, p] : b.outs) r.insert(b.drv + "!" + k);
  if (!b.plain.empty()) r.insert(b.plain);
  return r;
}
Built &paths(Built &b) {   // of a build that is done
  for (auto &[k, p] : b.outs) p = store.builtPath(b.drv, k);
  return b;
}
Json drvRefJson(const Str &ref) {   // the path, or how to get it
  size_t e = ref.rfind('!');
  if (e == Str::npos) return Json(ref);
  Json j = Json::object();
  Str d = ref.substr(0, e), o = ref.substr(e + 1);
  auto p = store.outputPath(d, o);
  j["drvPath"] = drvRefJson(d), j["output"] = o, j["outputPath"] = p ? Json(*p) : Json();
  return j;
}
Built target(const Item &i) {
  Built b;
  auto want = [&](const Str &o) { b.outs[o] = store.outputPath(b.drv, o).value_or(""); };
  if (!i.storePath.empty()) {
    if (!i.drv.empty()) {
      b.drv = i.drv;
      size_t e = b.drv.rfind('!');
      Str from = b.drv.substr(0, e), out = b.drv.substr(e + 1);
      for (auto &o : *i.outputs)
        if (o != "*") want(o);
        else {   // its outputs are only known when it is there
          if (auto p = store.outputPath(from, out); !p || !store.valid(*p)) realise({from + "!" + out});
          for (auto &[k, x] : store.readDrv(store.builtPath(from, out)).outputs) want(k);
        }
    } else if (endsWith(i.storePath, ".drv") && i.outputs) {
      b.drv = i.storePath;
      auto &all = store.readDrv(b.drv).outputs;
      for (auto &o : *i.outputs)
        if (o != "*") want(o);
        else
          for (auto &[k, x] : all) want(k);
    } else b.plain = i.storePath;
    return b;
  }
  if (isDerivation(*i.v)) {
    b.drv = drvPathOf(*i.v);
    auto &d = store.readDrv(b.drv);
    Strs names;
    Value *spec = member(*i.v, "outputSpecified");
    if (i.outputs) names = *i.outputs;
    else if (spec && spec->tag() == tBool && spec->i) names = {Str(forceStr(*member(*i.v, "outputName"), 0))};
    else if (Value *m = member(*i.v, "meta"))
      if (Value *o = member(*m, "outputsToInstall"); o && o->tag() == tList)
        for (size_t k = 0; k < o->size(); k++) names.push_back(forceStrNoCtx(*o->l[k], 0));
    if (names.empty()) names = {d.outputs.count("out") ? "out" : d.outputs.begin()->first};
    for (auto &o : names) {
      if (o == "*") {
        for (auto &[k, x] : d.outputs) want(k);
        break;
      }
      want(o);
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
      if (k == 'b') want(out);
      else b.plain = b.drv, b.drv.clear();
      return b;
    }
  }
  throw Error("'" + i.text + "' (" + i.attr + ") is not a derivation or a store path but " + typeName(*i.v));
}
Strs argsOr(const Strs &def) { return A.pos.empty() && !A.fromStdin ? def : A.pos; }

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
  for (auto &[k, v] : A.set) r[k] = v;
  return r;
}
Str hostProgram(const Str &name) {
  for (auto &d : splitStr(getEnv("PATH"), ':'))
    if (!d.empty() && access((d + "/" + name).c_str(), X_OK) == 0) return d + "/" + name;
  for (auto *d : {"/bin/", "/usr/bin/"})
    if (access((d + name).c_str(), X_OK) == 0) return d + name;
  return "";
}

Str evalStore;           // --eval-store
bool buildDir = false;   // then "elsewhere" is a directory

// --- commands ---
// With --eval-store this process has the store of the evaluation. What runs a program goes on in the other: the same command there, for ARGS,
// which are store paths, with the options that are about the environment.
[[noreturn]] void thereInstead(const Str &cmd, const Strs &args, const Strs &last = {}) {
  Strs a = toolIn(elsewhere);
  a.push_back(cmd);
  a.insert(a.end(), args.begin(), args.end());
  if (A.ignoreEnv) a.push_back("--ignore-env");
  for (auto &k : A.keep) a.insert(a.end(), {"--keep-env-var", k});
  for (auto &k : A.unset) a.insert(a.end(), {"--unset-env-var", k});
  for (auto &[k, v] : A.set) a.insert(a.end(), {"--set-env-var", k, v});
  a.insert(a.end(), last.begin(), last.end());
  leaveStore();
  execInStore(a, environment());
}
void buildThere(const std::vector<Built> &bs) {
  StrSet want;
  for (auto &b : bs) want.merge(wantOf(b));
  buildElsewhere(Strs(want.begin(), want.end()));
}
Str knownThere(const Str &path) {   // the evaluation has to know where it is
  if (inStore(path)) return path;
  throw Error("'--eval-store' does not work with '" + command + "' for a content-addressed derivation: only its build shows the path");
}
int cmdBuild() {
  std::vector<Built> bs;
  StrSet want;
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    bs.push_back(target(resolve(a, pkgPrefixes, pkgDefaults)));
    want.merge(wantOf(bs.back()));
  }
  const bool there = !elsewhere.empty();
  if (there) {
    if (A.dryRun || A.rebuild) throw Error(Str("'--dry-run' and '--rebuild' do not go with '--") + (buildDir ? "eval-store'" : "store " + elsewhere + "'"));
    if (!A.profile.empty() && !buildDir) throw Error("'--profile' is for builds in a store in a directory");
    buildElsewhere(Strs(want.begin(), want.end()));
  } else realise(want, {A.dryRun, A.rebuild});
  if (A.dryRun && !A.json) return 0;
  if (!A.dryRun && !there)
    for (auto &b : bs) paths(b);
  Json j = Json::array();
  int n = 0;
  for (auto &b : bs) {
    Str link = A.outLink + (n ? "-" + std::to_string(n) : "");
    if (!A.noLink && !A.dryRun) {
      auto add = [&](const Str &name, const Str &p) {   // on another machine there is nothing that a link here could name
        if (!there) store.addRoot(name, p);
        else if (buildDir && !p.empty()) rootElsewhere(absPath(name), p);
      };
      for (auto &[k, p] : b.outs) add(link + (k == "out" ? "" : "-" + k), p);
      if (!b.plain.empty()) add(link, b.plain);
    }
    n++;
    if (A.json) {
      Json x = Json::object();
      if (!b.drv.empty()) {
        x["drvPath"] = drvRefJson(b.drv), x["outputs"] = Json::object();
        for (auto &[k, p] : b.outs) x["outputs"][k] = p.empty() ? Json() : Json(p);
      } else x["path"] = b.plain;
      j.push(x);
    } else if (A.printPaths) {
      for (auto &[k, p] : b.outs) puts(p.c_str());
      if (!b.plain.empty()) puts(b.plain.c_str());
    }
  }
  if (A.json) puts(jsonText(j).c_str());
  if (!A.profile.empty() && !A.dryRun) {
    Strs all;
    for (auto &b : bs) {
      for (auto &[k, p] : b.outs) all.push_back(p);
      if (!b.plain.empty()) all.push_back(b.plain);
    }
    if (all.size() != 1) throw Error("'--profile' requires that the arguments produce a single store path, but there are " + std::to_string(all.size()));
    there ? profileElsewhere(absPath(A.profile), all[0]) : addToProfile(A.profile, all[0]);
  }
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
    v = newValue(r);
  }
  CtxSet c;
  if (!A.writeTo.empty()) {
    if (A.raw || A.json) throw Error("--write-to cannot be combined with --raw or --json");
    if (exists(A.writeTo)) throw Error("path '" + A.writeTo + "' already exists");
    std::function<void(Value &, const Str &)> write = [&](Value &x, const Str &p) {
      force(x);
      if (x.tag() == tString) return writeFile(p, x.sv());
      if (x.tag() != tAttrs) throw Error("value for '" + p + "' is not a string or an attribute set but " + typeName(x));
      if (mkdir(p.c_str(), 0777) < 0) sysErr("creating directory '" + p + "'");
      for (auto *a : x.at->sorted()) {
        Str n = symName(a->name);
        if (n.empty() || n == "." || n == ".." || n.find('/') != Str::npos || n.find('\0') != Str::npos) throw Error("'" + n +
            "' is not a file name");
        write(*a->v, p + "/" + n);
      }
    };
    write(*v, A.writeTo);
  } else if (A.raw) {
    Str s = coerceStr(*v, c, 0);
    fwrite(s.data(), 1, s.size(), stdout);
  } else if (A.json) puts(jsonText(toJson(*v, c, 0)).c_str());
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
const Strs appPrefixes{"apps.@.", "packages.@.", "legacyPackages.@."},
    appDefaults{"apps.@.default", "defaultApp.@", "packages.@.default", "defaultPackage.@"};
[[noreturn]] void runItem(const Item &i, const Strs &args) {
  Str prog;
  if (i.storePath.empty()) {
    Value *t = member(*i.v, "type");
    if (t && t->tag() == tString && t->sv() == "app") {
      Value *p = member(*i.v, "program");
      if (!p) throw Error("app '" + i.attr + "' lacks attribute 'program'");
      CtxSet c;
      prog = coerceStr(*p, c, 0);
      if (buildDir) {
        buildPaths = [](const StrSet &w) { buildElsewhere(Strs(w.begin(), w.end())); };
        StrSet plain;   // what is here already is not built, but the other store has to have it
        for (auto &e : c)
          if (store.valid(e)) plain.insert(e);
        if (!plain.empty()) buildElsewhere(Strs(plain.begin(), plain.end()));
      }
      prog = realiseCtx(c, prog);
    } else if (isDerivation(*i.v)) {
      Built b;
      b.drv = drvPathOf(*i.v);
      Str o = Str(forceStr(*member(*i.v, "outputName"), 0));
      b.outs[o] = "";
      if (buildDir) b.outs[o] = knownThere(store.outputPath(b.drv, o).value_or("")), buildThere({b});
      else realise(wantOf(b)), paths(b);
      prog = b.outs[o] + "/bin/" + mainProgram(*i.v);
    } else throw Error("attribute '" + i.attr + "' is neither an app nor a package");
  } else throw Error("cannot run the store path '" + i.storePath + "'");
  if (buildDir) {
    Strs last{"--", knownThere(prog)};
    last.insert(last.end(), args.begin(), args.end());
    thereInstead("enter", {}, last);
  }
  if (access(prog.c_str(), X_OK) != 0) throw Error("unable to execute '" + prog + "': " + strerror(errno));
  Strs a{prog};
  a.insert(a.end(), args.begin(), args.end());
  execInStore(a, shellEnv());
}
int cmdRun() {
  Strs rest(A.pos.begin() + (A.pos.empty() ? 0 : 1), A.pos.end());
  rest.insert(rest.end(), A.command.begin(), A.command.end());
  runItem(resolve(A.pos.empty() ? (A.expr || A.file ? "" : ".") : A.pos[0], appPrefixes, appDefaults), rest);
}
int cmdBundle() {
  if (A.pos.size() > 1) throw Error("unexpected argument '" + A.pos[1] + "'");
  if (A.json || A.noLink || A.printPaths) throw Error("'nix bundle' has no '--json', '--no-link' or '--print-out-paths'");
  Item what = resolve(A.pos.empty() ? (A.expr || A.file ? "" : ".") : A.pos[0], appPrefixes, appDefaults);
  if (!what.v) throw Error("cannot bundle the store path '" + what.storePath + "'");
  A.expr.reset(), A.file.reset();   // they are for the program only
  Item with = resolve(A.bundler, {"bundlers.@."}, {"bundlers.@.default", "defaultBundler.@"});
  const Str none = "the bundler '" + A.bundler + "' does not produce a derivation";
  if (!with.v) throw Error("'" + A.bundler + "' is not a bundler");
  Value r;
  callFn(*with.v, *what.v, r);
  Value *path = isDerivation(r) ? member(r, "outPath") : nullptr;
  if (!path || !member(r, "drvPath")) throw Error(none);
  CtxSet c;
  Str out = coerceStr(*path, c, 0), link = A.outLink;
  realiseCtx(c);
  if (link == "result") {
    Value *n = member(r, "name");
    if (!n) throw Error("attribute 'name' missing");
    link = forceStrNoCtx(*n, 0);
    checkName(link);
    if (link.find('/') != Str::npos) throw Error("the name '" + link + "' of the bundle is not a file name: use '--out-link'");
    if (!startDir.empty()) link = startDir + "/" + link;
  }
  store.addRoot(link, out);
  return 0;
}
int cmdEdit() {
  if (A.pos.size() > 1) throw Error("unexpected argument '" + A.pos[1] + "'");
  Item i = resolve(A.pos.empty() ? (A.expr || A.file ? "" : ".") : A.pos[0], pkgPrefixes, pkgDefaults);
  Value *m = i.v ? member(*i.v, "meta") : nullptr, *p = m ? member(*m, "position") : nullptr;
  if (!p) throw Error("cannot find position information for '" + i.text + "'");
  CtxSet c;
  const Str at = coerceStr(*p, c, 0), file = at.substr(0, at.rfind(':')), line = at.substr(std::min(file.size() + 1, at.size()));
  if (file.empty() || file[0] != '/' || line.empty() || line.find_first_not_of("0123456789") != Str::npos)
    throw Error("cannot parse 'meta.position' attribute '" + at + "'");
  realiseCtx(c);
  const Str editor = getEnv("EDITOR", "cat");
  Strs cmd = words(editor);
  if (cmd.empty()) throw Error("$EDITOR names no program");
  for (auto *known : {"emacs", "nano", "vim", "kak"})
    if (editor.find(known) != Str::npos) {
      cmd.push_back("+" + line);
      break;
    }
  cmd.push_back(file);
  execInStore(cmd, environment());
}
int cmdFmt() {
  Strs rest = A.pos;
  rest.insert(rest.end(), A.command.begin(), A.command.end());
  runItem(resolve(".", {}, {"formatter.@"}), rest);
}
int cmdShell() {
  StrSet want;
  Strs outs;
  std::vector<Built> bs;
  for (auto &a : argsOr({(A.expr || A.file) ? "" : "."})) {
    bs.push_back(target(resolve(a, pkgPrefixes, pkgDefaults)));
    want.merge(wantOf(bs.back()));
  }
  if (buildDir) {
    buildThere(bs);
    for (auto &b : bs) {
      for (auto &[k, p] : b.outs) outs.push_back(knownThere(p));
      if (!b.plain.empty()) outs.push_back(b.plain);
    }
    Strs last = A.command;
    if (!last.empty()) last.insert(last.begin(), "--command");
    thereInstead("shell", outs, last);
  }
  realise(want);
  for (auto &b : bs) {
    for (auto &[k, p] : paths(b).outs) outs.push_back(p);
    if (!b.plain.empty()) outs.push_back(b.plain);
  }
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

// --- develop, print-dev-env (scripts/nfcxx-nix-develop.rb) ---
// builds a derivation like PATH's with another name, SCRIPT as the only argument of its builder, and the environment changed by SET and UNSET
Json buildCopy(const Json &q) {
  Derivation d = store.readDrv(q.str("path"));
  Str script = store.addText("nfcxx-get-env.sh", q.str("script"), {});
  d.name = q.str("name"), d.args = {script};
  d.inputSrcs.insert(script);
  for (auto &k : q.get("unset")->a) d.env.erase(k.s);
  for (auto &[k, v] : q.get("set")->o) d.env[k] = v.s;
  store.fillOutputs(d);
  Str p = store.addDerivation(d);
  StrSet want;
  Json r = Json::object();
  for (auto &[k, o] : d.outputs) want.insert(p + "!" + k);
  realise(want);
  for (auto &[k, o] : d.outputs) r[k] = store.builtPath(p, k);
  return r;
}
// of what it names, or of what made the store path; "" when that is not known
Str drvOf(const Item &i, bool build = false) {
  if (i.v) return drvPathOf(*i.v);
  if (!i.drv.empty()) {
    size_t e = i.drv.rfind('!');
    if (build) realise({i.drv});
    return store.builtPath(i.drv.substr(0, e), i.drv.substr(e + 1));
  }
  if (endsWith(i.storePath, ".drv")) return i.storePath;
  auto q = store.query(i.storePath);
  return q ? q->deriver : store.outputDeriver(i.storePath);
}
[[noreturn]] void developThere(const Str &drv) {
  if (drv.empty()) throw Error("there is no derivation for '" + (A.pos.empty() ? Str(".") : A.pos[0]) + "' in the store of the evaluation");
  buildElsewhere({drv});   // only copies it
  Strs args{drv}, last;
  for (auto &[name, dir] : A.redirects) {
    Built b = target(resolve(name, shellPrefixes, shellDefaults));
    buildThere({b});
    if (!b.plain.empty()) b.outs[""] = b.plain;
    for (auto &[k, p] : b.outs) args.insert(args.end(), {"--redirect", knownThere(p), dir});
  }
  if (!A.phase.empty()) args.insert(args.end(), {"--phase", A.phase});
  if (!A.profile.empty()) args.insert(args.end(), {"--profile", A.profile});
  if (A.json) args.push_back("--json");
  if (!A.command.empty()) last = A.command, last.insert(last.begin(), "--command");
  if (conf.bashPrompt) args.insert(args.end(), {"--option", "bash-prompt", *conf.bashPrompt});   // the flake may have set it
  args.insert(args.end(), {"--option", "bash-prompt-prefix", conf.bashPromptPrefix, "--option", "bash-prompt-suffix", conf.bashPromptSuffix});
  thereInstead(command, args, last);
}
Json developCall(const Str &what) {
  Item i = resolve(A.pos.empty() ? ((A.expr || A.file) ? "" : ".") : A.pos[0], shellPrefixes, shellDefaults);
  if (i.storePath.empty() && !isDerivation(*i.v)) throw Error((i.attr.empty() ? "the expression" : "'" + i.attr + "'") + " is not a derivation");
  if (buildDir) developThere(drvOf(i));
  helperOps["buildCopy"] = buildCopy;
  helperOps["buildInputs"] = [](const Json &q) {   // and the environment that the derivation gives
    const Derivation d = store.readDrv(q.str("path"));
    StrSet want;
    for (auto &[p, outs] : d.inputDrvs)
      for (auto &o : outs) want.insert(p + "!" + o);
    realise(want);
    Json r = Json::object();
    r["builder"] = d.builder;
    for (auto &[k, v] : d.env) r[k] = v;
    return r;
  };
  helperOps["derivation"] = [](const Json &q) {
    auto &d = store.readDrv(q.str("path"));
    Json r = Json::object(), env = Json::array(), outs = Json::object();
    for (auto &[k, v] : d.env) env.push(Json(k));
    for (auto &[k, o] : d.outputs) outs[k] = o.path.empty() ? placeholder(k) : o.path;
    r["outputs"] = outs;
    r["name"] = d.name, r["builder"] = d.builder, r["env"] = env, r["json"] = d.env.count("__json") ? Json(d.env.at("__json")) : Json();
    return r;
  };
  helperOps["addToProfile"] = [](const Json &q) { return addToProfile(A.profile, q.str("path")), Json(); };
  Json c = Json::object();
  c["drv"] = drvOf(i, true);
  c["prompt"] = conf.bashPrompt ? Json(*conf.bashPrompt) : Json(), c["promptPrefix"] = conf.bashPromptPrefix, c["promptSuffix"] = conf.bashPromptSuffix;
  c["profile"] = Json(!A.profile.empty()), c["json"] = Json(A.json), c["hostBash"] = hostProgram("bash"), c["command"] = Json();
  for (auto &a : A.command) c["command"].push(Json(a));
  c["phase"] = A.phase, c["redirects"] = Json::array(), c["nixShell"] = Json();
  for (auto &[name, dir] : A.redirects) {
    Built b = target(resolve(name, shellPrefixes, shellDefaults));
    if (paths(b); !b.plain.empty()) b.outs[""] = b.plain;
    for (auto &[k, p] : b.outs) {
      Json x = Json::object();
      x["name"] = name, x["path"] = p, x["dir"] = absPath(dir);
      c["redirects"].push(x);
    }
  }
  if (command == "nix-shell") {
    auto &s = A.nixShell;
    Json x = Json::object();
    x["pure"] = Json(s.pure), x["interactive"] = Json(!s.run && isatty(0) && isatty(2)), x["command"] = s.command ? Json(*s.command) : Json();
    x["shell"] = getEnv("NIX_BUILD_SHELL");
    c["nixShell"] = x;
  }
  return helperCall(what, c);
}
int cmdDevelop() {
  Json r = developCall("develop");
  StrMap env = shellEnv();
  for (auto &[k, v] : r.get("env")->o) env[k] = v.s;
  Strs cmd;
  for (auto &a : r.get("command")->a) cmd.push_back(a.s);
  execInStore(cmd, env);
}
// before the builtins are made: they take NIX_PATH
StrMap nixShellStart;
void prepareNixShell() {
  if (!A.command.empty()) throw Error("nix-shell takes a command with '--run' or '--command'");
  if (auto &s = A.nixShell; !s.interpreter.empty() && !s.command) s.command = nixShellCommand(s), s.run = true;
  nixShellStart = nixShellEnv(A.nixShell, environment(), A.keep);
  conf.pure = false;
  setSearchPath(A.nixShell.include);
  setenv("IN_NIX_SHELL", A.nixShell.pure ? "pure" : "impure", 1);
  auto src = nixShellSource(A.nixShell, A.pos);
  A.expr = src.expr, A.file = src.file;
  if (!A.nixShell.packages) A.autoArgs.insert(A.autoArgs.begin(), {"inNixShell", "true"});
  if (!src.drv.empty() && !A.nixShell.attr.empty()) throw Error("'--attr' does not apply to the derivation '" + src.drv + "'");
  A.pos = {src.drv.empty() ? A.nixShell.attr : src.drv};
}
int cmdOld(int lock) try {
  return runOld(command, A.pos, A.autoArgs, lock);
} catch (std::exception &e) {
  if (!builderFailed || command == "nix-channel") throw;
  return logMsg(Str("error: ") + e.what()), builderFailed;   // as Nix's old commands end then
}
int cmdNixShell() {
  Json r = developCall("develop");
  StrMap env = nixShellStart;
  for (auto &[k, v] : r.get("env")->o) env[k] = v.s;
  Strs cmd;
  for (auto &a : r.get("command")->a) cmd.push_back(a.s);
  execInStore(cmd, env);
}
ReplHooks replHooks() {
  ReplHooks h;
  h.installable = [](const Str &s) { return resolve(s, pkgPrefixes, {"outputs"}).v; };
  h.autoCall = [](Value &v) { v = *autoCall(newValue(v)); };
  h.flake = [](const Str &s) {
    Value *v = nullptr;
    openFlake(s, v);
    return v;
  };
  h.drvPath = drvPathOf;
  h.forget = [] { openFlakes.clear(); };
  return h;
}
int cmdRepl() {
  helperApart = true;   // Control-C is for the evaluation
  return repl(A.pos, A.expr || A.file, replHooks());
}
int cmdPrintDevEnv() { return developCall("print-dev-env"), 0; }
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
  Input res = resolveRef(f.original);
  auto &l = f.src.locked;
  bool locked = l.get("rev") || l.strOr("type", "") == "path" || l.strOr("type", "") == "tarball";
  const Str print = flakeFingerprint(f);
  if (A.json) {
    Json j = Json::object();
    if (!f.description.empty()) j["description"] = f.description;
    j["original"] = f.original, j["originalUrl"] = showRef(f.original);
    j["resolved"] = res, j["resolvedUrl"] = showRef(res);
    j["locked"] = l;
    j["locked"]["__final"] = Json(true);
    for (auto &[k, v] : f.src.info.o)
      if (k.starts_with("dirty")) j["locked"][k] = v;
    if (!print.empty()) j["fingerprint"] = print;
    j["url"] = showRef(l), j["path"] = f.src.path;
    if (l.get("rev")) j["revision"] = l.str("rev");
    if (auto *d = f.src.info.get("dirtyRev")) j["dirtyRevision"] = d->s;
    for (auto *k : {"revCount", "lastModified"})
      if (l.get(k)) j[k] = *l.get(k);
    j["locks"] = f.lock;
    puts(jsonText(j).c_str());
    return 0;
  }
  printf("Resolved URL:  %s\n", showRef(res).c_str());
  if (locked) printf("Locked URL:    %s\n", showRef(l).c_str());
  if (!f.description.empty()) printf("Description:   %s\n", f.description.c_str());
  printf("Path:          %s\n", f.src.path.c_str());
  if (l.get("rev")) printf("Revision:      %s\n", l.str("rev").c_str());
  else if (auto *d = f.src.info.get("dirtyRev")) printf("Revision:      %s\n", d->s.c_str());
  if (l.get("revCount")) printf("Revisions:     %s\n", l.get("revCount")->dump().c_str());
  auto date = [](const Json &x) {
    time_t t = x.i;
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&t));
    return Str(b);
  };
  if (auto *m = l.get("lastModified")) printf("Last modified: %s\n", date(*m).c_str());
  if (!print.empty()) printf("Fingerprint:   %s\n", print.c_str());
  if (!lockTree(f.lock)->inputs.empty()) puts("Inputs:");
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
  show(*lockTree(f.lock), "");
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
  if (A.json) return puts(jsonText(top).c_str()), 0;
  printf("%s\n", showRef(fl->src.locked).c_str());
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
  j["path"] = f.src.path, j["inputs"] = go(*lockTree(f.lock));
  if (A.json) puts(jsonText(j).c_str());
  return 0;
}
int cmdFlake() {
  if (A.pos.empty()) throw Error("'nix flake' needs a subcommand: show, metadata, lock, update, check, init, new, archive, prefetch, prefetch-inputs or clone");
  Str s = A.pos[0];
  A.pos.erase(A.pos.begin());
  if (s == "show") return flakeShow();
  if (s == "metadata" || s == "info") return flakeMetadata();
  if (s == "lock" || s == "update") A.lock.write = !A.noWriteLock, A.lock.strict = true;   // with --override-input too
  if (s == "lock") return lockArg(refArg()), 0;
  if (s == "clone") return flakeClone(refArg(), A.dest), 0;
  if (s == "prefetch-inputs") return flakePrefetchInputs(lockArg(refArg())), 0;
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
    if (A.json) puts(jsonText(j).c_str());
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
  std::function<Json(const Str &)> node = [&](const Str &ref) {   // the outputs of REF, and those of the derivations that these are
    Json o = Json::array(), x = Json::object();
    if (auto it = d.inputDrvs.find(ref); it != d.inputDrvs.end())
      for (auto &n : it->second) o.push(Json(n));
    x["dynamicOutputs"] = Json::object(), x["outputs"] = o;
    for (auto &[n, more] : inputNodes(d.inputDrvs, ref)) x["dynamicOutputs"][n.substr(ref.size() + 1)] = node(n);
    return x;
  };
  for (auto &[k, more] : inputNodes(d.inputDrvs, "")) drvs[baseName(k)] = node(k);
  j["inputs"]["srcs"] = srcs, j["inputs"]["drvs"] = drvs;
  for (auto &[k, v] : d.env)
    if (k == "__json") j["structuredAttrs"] = Json::parse(v);
    else j["env"][k] = v;
  for (auto &[k, o] : d.outputs) {
    Json x = Json::object();
    if (!o.hashAlgo.empty()) x["method"] = o.method();
    if (d.fixed()) x["hash"] = parseHash(o.hash, o.algo()).sri();
    else if (d.floating()) x["hashAlgo"] = o.algo();
    else if (!o.path.empty()) x["path"] = baseName(o.path);
    if (d.impure()) x["impure"] = Json(true);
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
    StrSet d{drvOf(i)};
    if (A.recursive) d = store.closure(d);
    for (auto &p : d)
      if (endsWith(p, ".drv")) j[baseName(p)] = drvJson(store.readDrv(p));
  }
  Json r = Json::object();
  r["derivations"] = j, r["version"] = Json(4);
  puts(jsonText(r).c_str());
  return 0;
}
int cmdLog() {
  Item i = resolve(A.pos.empty() ? (A.expr || A.file) ? "" : "." : A.pos[0], pkgPrefixes, pkgDefaults);
  Str d = drvOf(i);
  if (!d.empty() && store.valid(d) && store.readDrv(d).needsResolve()) try {
      d = store.resolveDrv(d);   // which was built in its place
    } catch (Error &) {
    }
  Str l = d.empty() || !elsewhere.empty() ? "" : buildLog(d);
  if (l.empty() && !d.empty()) l = logElsewhere(d).value_or("");
  if (l.empty()) throw Error("build log of '" + (i.text.empty() ? d : i.text) + "' is not available");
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
      if (A.hashMode == "git") needFeature("git-hashing");
      else if (A.hashMode != "nar" && A.hashMode != "flat") throw Error("unknown mode '" + A.hashMode + "', expect 'nar', 'flat' or 'git'");
      printHash(hashPathBy(A.hashMode, A.hashType, absPath(p)), A.hashFormat);
    } else if (s == "convert" || s == "to-sri") printHash(parseHash(p, p.find('-') == Str::npos && p.find(':') == Str::npos ? A.hashType : ""), A.hashFormat);
    else throw Error("'" + s + "' is not a supported 'nix hash' subcommand");
  }
  return 0;
}

// --- for storecmd.cpp ---
StrSet pathsOf(const Strs &args, bool build, bool drv, bool def) {
  StrSet want, r;
  std::vector<Built> bs;
  topRealisations.clear();
  for (auto &a : args.empty() && def ? Strs{(A.expr || A.file) ? "" : "."} : args) {
    Item i = resolve(a, pkgPrefixes, pkgDefaults);
    if (drv) {
      Str d = drvOf(i);
      if (d.empty() || (!i.v && !store.valid(d))) throw Error("the derivation that made '" + i.storePath + "' is not in the store");
      r.insert(d);
      continue;
    }
    bs.push_back(target(i));
    want.merge(wantOf(bs.back()));
  }
  if (build) realise(want);
  for (auto &b : bs) {
    if (!b.plain.empty()) r.insert(b.plain);
    for (auto &[k, p] : paths(b).outs) {
      r.insert(p);
      Str d = b.drv;
      if (size_t e = d.rfind('!'); e != Str::npos) d = store.builtPath(d.substr(0, e), d.substr(e + 1));
      if (store.realisations && !store.readDrv(d).impure())
        if (auto x = store.realisation(store.realisationId(d, k), k)) topRealisations.push_back(*x);
    }
  }
  return r;
}
std::vector<std::pair<Strs, Value *>> searchFrom(const Str &arg) {
  size_t hash = arg.find('#');
  if (A.expr || A.file) return {{attrPathOf(arg), resolve(arg, {}, {}).v}};
  Str frag = hash == Str::npos ? "" : percentDecode(arg.substr(hash + 1));
  Value *root;
  auto fl = openFlake(hash == 0 ? "." : arg.substr(0, hash), root);
  Strs tried{"packages.@", "legacyPackages.@"};
  if (!frag.empty()) tried = frag[0] == '.' ? Strs{frag.substr(1)} : Strs{"packages.@." + frag, "legacyPackages.@." + frag, frag};
  std::vector<std::pair<Strs, Value *>> r;
  for (auto &t : tried) {
    t = replaceAll(t, "@", conf.system);
    if (Value *v = findPath(root, attrPathOf(t))) r.push_back({attrPathOf(t), v});
  }
  if (r.empty()) throw Error("flake '" + showRef(fl->original) + "' does not provide attribute '" + joinStr("' or '", tried) + "'");
  return r;
}

// --- nix profile: scripts/nfcxx-nix-profile.rb, which has the protocol; here is what needs the evaluator and the store ---

// the name of a new element: the last part of its attribute path, or its flake's; "" when neither says one
Str elementName(const Item &i) {
  Str n;
  if (!i.attr.empty()) n = attrPathOf(i.attr).back();
  if ((n.empty() || n == "default" || n == conf.system) && i.flake) {
    auto &ref = i.flake->original;
    Str u = ref.strOr("repo", ref.strOr("id", ref.strOr("dir", ref.strOr("path", ref.strOr("url", "")))));
    n = baseName(u.substr(0, u.find('?')));
    if (endsWith(n, ".git")) n = n.substr(0, n.size() - 4);
  }
  return n;
}
Json profileBuild(const Json &q) {
  bool upgrade = q.get("upgrade")->b;
  if (upgrade) conf.refresh = true;
  std::vector<std::pair<Item, Built>> items;
  StrSet want;
  auto one = [&](const Str &text) {
    Item i = upgrade ? resolve(text, {}, {}) : resolve(text, pkgPrefixes, pkgDefaults);
    Built b = target(i);
    want.merge(wantOf(b));
    items.push_back({i, b});
  };
  for (auto &x : q.get("items")->a)
    if (!upgrade) one(x.s);
    else {
      Str text = x.str("url") + "#." + percentEncode(x.str("attrPath"));
      if (auto *o = x.get("outputs"); o && o->kind == Json::Array) {
        Strs l;
        for (auto &n : o->a) l.push_back(n.s);
        text += "^" + joinStr(",", l);
      }
      one(text);
    }
  if (!upgrade && items.empty() && !A.fromStdin) one((A.expr || A.file) ? "" : ".");
  realise(want);
  Json r = Json::array();
  for (auto &[i, b] : items) {
    paths(b);
    Json e = Json::object();
    int64_t prio = 5;
    if (i.v)
      if (Value *x = member(*i.v, "meta"))
        if (Value *p = member(*x, "priority"); p && p->tag() == tInt) prio = p->i;
    e["priority"] = Json(prio), e["outputs"] = Json(), e["storePaths"] = Json::array(), e["name"] = Json(elementName(i));
    if (i.outputs) {
      e["outputs"] = Json::array();
      for (auto &o : *i.outputs) e["outputs"].push(Json(o));
    }
    StrSet ps;
    for (auto &[k, p] : b.outs) ps.insert(p);
    if (!b.plain.empty()) ps.insert(b.plain);
    for (auto &p : ps) e["storePaths"].push(Json(p));
    if (i.flake) e["originalUrl"] = showRef(i.flake->original), e["url"] = showRef(i.flake->src.locked), e["attrPath"] = i.attr;
    r.push(e);
  }
  return r;
}
Json profileInstall(const Json &q) {
  const Str &x = q.str("path");
  canonicalise(x);
  // content-addressed, as Nix's profiles are
  PathInfo i;
  for (auto &p : q.get("refs")->a) i.refs.insert(p.s);
  i.hash = narHash(x, &i.narSize), i.ultimate = true;
  Str type = "source";
  for (auto &r : i.refs) type += ":" + r;
  i.path = makeStorePath(type, i.hash, "profile"), i.ca = "fixed:r:sha256:" + i.hash.base32();
  PathLock l(i.path);
  if (!store.valid(i.path)) installPath(x, i.path), store.registerPaths({i});
  return Json(i.path);
}

int cmdProfile() {
  Profile profile(A.profile);
  if (startsWith(profile.path, "/nix/")) mkdirs(dirName(profile.path));
  const Str sub = A.pos.empty() ? "" : A.pos[0];
  std::optional<PathLock> lock;
  if (sub != "list" && sub != "history") lock.emplace(profile.path);
  if (sub == "rollback") return profile.rollback(A.generation, A.dryRun), 0;
  if (sub == "wipe-history") return profile.remove({A.olderThan.empty() ? "old" : A.olderThan}, A.dryRun), 0;
  TmpDir tmp;
  Json c = Json::object(), names = Json::array();
  for (size_t i = 1; i < A.pos.size(); i++) names.push(Json(A.pos[i]));
  c["sub"] = Json(sub), c["names"] = names, c["all"] = Json(A.all), c["json"] = Json(A.json);
  c["priority"] = A.priority ? Json(*A.priority) : Json();
  c["regex"] = Json::array(), c["pretty"] = Json(jsonPretty < 0 ? (bool)isatty(1) : jsonPretty > 0);
  for (auto &r : A.regex) c["regex"].push(Json(r));
  c["tmp"] = Json(tmp.path);
  helperOps["profileMatch"] = [](const Json &q) {   // the names that a regular expression matches as a whole
    Json r = Json::array();
    try {
      std::regex re(q.str("regex"), std::regex::extended | std::regex::icase);
      for (auto &n : q.get("names")->a)
        if (std::regex_match(n.s, re)) r.push(n);
    } catch (std::regex_error &e) {
      throw Error("invalid regular expression '" + q.str("regex") + "': " + e.what());
    }
    return r;
  };
  helperOps["profileBuild"] = profileBuild, helperOps["profileInstall"] = profileInstall;
  helperOps["profileInfo"] = [&](const Json &) {
    Json r = Json::object();
    r["current"] = profile.current(), r["path"] = profile.target(), r["generations"] = Json::array();
    for (auto &g : profile.generations()) {
      Json x = Json::object();
      x["number"] = g.number, x["time"] = Json((int64_t)g.time), x["path"] = followToStore(g.link);
      r["generations"].push(x);
    }
    return r;
  };
  helperOps["profileOldManifest"] = [](const Json &q) { return nixEnvPackages(q.str("path")); };
  helperOps["profileSwitch"] = [&](const Json &q) { return profile.add(q.str("path")), Json(); };
  helperCall("profile", c);
  if (sub == "add" || sub == "install") profile.writeCommands(), profile.adviseCommands();
  return 0;
}

// --- the command line ---
void checkEnvFlags() {
  if (A.ignoreEnv && !A.unset.empty()) throw Error("--unset-env-var does not make sense with --ignore-env");
  if (!A.ignoreEnv && !A.keep.empty()) throw Error("--keep-env-var does not make sense without --ignore-env");
  for (auto &k : A.unset)
    if (A.set.count(k)) throw Error("cannot unset environment variable '" + k + "' that is set with '--set-env-var'");
}
void parseArgs(Strs in) {
  size_t i = 0;
  if (!in.empty() && in[0] == "nix-env") envArgs(in);
  auto val = [&](const Str &f) -> Str {
    if (i + 1 >= in.size()) throw Error("flag '" + f + "' requires an argument");
    return in[++i];
  };
  for (; i < in.size(); i++) {
    // -rS is -r -S; nix-shell has -IPATH
    if (Str f = in[i]; command != "nix-shell" && !(oldCommand(command) && startsWith(f, "-I")) && f.size() > 2 && f[0] == '-' &&
                       std::all_of(f.begin() + 1, f.end(), [](char c) { return isalpha((unsigned char)c); })) {
      in[i] = f.substr(0, 2);
      for (size_t k = f.size() - 1; k > 1; k--) in.insert(in.begin() + (long)i + 1, Str("-") + f[k]);
    }
    const Str a = in[i];
    if (a == "--log-format") {
      static const StrSet formats{"raw", "raw-with-logs", "internal-json", "bar", "bar-with-logs", "multiline", "multiline-with-logs"};
      A.logFormat = val(a);
      if (!formats.count(A.logFormat)) throw Error("option 'log-format' has an invalid value '" + A.logFormat + "'");
      if (endsWith(A.logFormat, "-with-logs")) conf.printLogs = true, A.logFormat.resize(A.logFormat.size() - 10);
      continue;
    }
    if (command == "daemon" && daemonFlag(a)) continue;
    if (command == "nix-shell" && a.size() > 1 && a[0] == '-' && a != "--" && nixShellFlag(A.nixShell, a, val)) continue;
    if (oldCommand(command) && a.size() > 1 && a[0] == '-' && a != "--" && oldFlag(command, a, val)) continue;
    const bool withEnv = command == "develop" || command == "shell" || command == "env" || command == "run" || command == "enter";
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
    if (storeFlag(command, A.pos, a, [&] { return val(a); })) continue;
    if (a == "--help" || a == "-h") fputs(usage, stdout), exit(0);
    else if (a == "--version") printf("nix (nfcxx) 2.34.6\n"), exit(0);
    else if (a == "--store") {
      Str u = val(a);
      if (elsewhere = isRemoteUri(u) || isCache(u) ? u : ""; elsewhere.empty()) storeRoot = storeDirArg(u);
    } else if (a == "--eval-store") {
      const Str u = val(a);
      if (isRemoteUri(u) || isCache(u)) throw Error("'--eval-store " + u + "' is not supported: it has to be a store in a directory");
      evalStore = u == "auto" ? "" : storeDirArg(u);
    }
    else if (a == "--option") {
      Str k = val(a);
      conf.set(k, val(a));
    } else if (a == "--extra-experimental-features" || a == "--experimental-features") conf.set(a.substr(2), val(a));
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
    else if (a == "--keep-going" || (a == "-k" && !withEnv)) conf.keepGoing = true;
    else if (a == "--keep-failed" || a == "-K") conf.keepFailed = true;
    else if (a == "--fallback") conf.fallback = true;
    else if (a == "--accept-flake-config") conf.acceptFlakeConfig = true;
    else if (a == "--no-warn-dirty") conf.warnDirty = false;
    else if (a == "--no-substitute") conf.substitute = false;
    else if (a == "--substituters" || a == "--extra-substituters" || a == "--trusted-public-keys" || a == "--extra-trusted-public-keys") conf.set(a.substr(2), val(a));
    else if (a == "--timeout" || a == "--max-silent-time" || a == "--log-lines") conf.set(a.substr(2), val(a));
    else if (a == "--builders") conf.set("builders", val(a));
    else if (a == "--no-update-lock-file") A.lock.update = false;
    else if (a == "--no-write-lock-file") A.lock.write = false, A.noWriteLock = true;
    else if (a == "--reference-lock-file") A.lock.reference = absPath(val(a));
    else if (a == "--output-lock-file") A.lock.output = absPath(val(a));
    else if (a == "--inputs-from") A.registry.push_back({"", val(a)});
    else if (a == "--override-flake") {
      Str from = val(a);
      if (from.empty()) throw Error("'' is not a valid flake reference");
      A.registry.push_back({from, val(a)});
    } else if (a == "--no-registries" || a == "--no-use-registries") conf.useRegistries = false;
    else if (a == "--access-tokens" || a == "--extra-access-tokens" || a == "--netrc-file" || a == "--ssl-cert-file" || a == "--http-connections" ||
             a == "--connect-timeout" || a == "--download-attempts") conf.set(a.substr(2), val(a));
    else if (command == "registry" && a == "--registry") A.registryFile = val(a);
    else if (command == "flake" && !A.pos.empty() && A.pos[0] == "clone" && (a == "--dest" || a == "-f")) A.dest = val(a);
    else if (a == "--recreate-lock-file") A.lock.recreate = true;
    else if (a == "--commit-lock-file") A.lock.commit = true;
    else if (a == "--update-input") A.lock.updates.insert(inputPath(val(a)));
    else if (a == "--override-input") {
      Strs p = inputPath(val(a));
      A.lock.overrides[p] = val(a);
      A.lock.write = false;
    } else if (a == "--json") A.json = true;
    else if (a == "--raw") A.raw = true;
    else if (a == "--apply") A.apply = val(a);
    else if (a == "--expr") A.expr = val(a);
    else if (a == "--file" || a == "-f") A.file = val(a);
    else if (a == "--arg") {
      Str k = val(a);
      A.autoArgs.push_back({k, val(a)});
    } else if (a == "--argstr" || a == "--arg-from-file" || a == "--arg-from-stdin") {
      Str k = val(a), v;
      jsonQuote(v, a == "--argstr" ? val(a) : readFile(a == "--arg-from-stdin" ? "/dev/stdin" : absPath(val(a))));
      A.autoArgs.push_back({k, replaceAll(v, "$", "\\$")});
    } else if (a == "--pretty" || a == "--no-pretty") jsonPretty = a == "--pretty";
    else if (a == "--stdin" && StrSet{"build", "shell", "env", "derivation", "profile"}.count(command)) {
      for (auto &w : words(readFile("/dev/stdin"))) A.pos.push_back(w);
      A.fromStdin = true;
    } else if (command == "eval" && a == "--write-to") A.writeTo = absPath(val(a));
    else if (command == "eval" && a == "--read-only") store.noDrvs = true;
    else if (command == "profile" && a == "--regex") A.regex.push_back(val(a));
    else if (a == "--out-link" || a == "-o") A.outLink = val(a);
    else if (a == "--http2" || a == "--no-http2") conf.set("http2", a == "--http2" ? "true" : "false");
    else if (command == "bundle" && a == "--bundler") A.bundler = val(a);
    else if (a == "--no-link") A.noLink = true;
    else if (a == "--print-out-paths") A.printPaths = true;
    else if (a == "--dry-run") A.dryRun = true;
    else if (a == "--rebuild") A.rebuild = true;
    else if (withEnv && (a == "--ignore-environment" || a == "--ignore-env" || a == "-i")) A.ignoreEnv = true;
    else if ((withEnv && (a == "--keep-env-var" || a == "-k")) || ((withEnv || command == "nix-shell") && a == "--keep")) A.keep.push_back(val(a));
    else if (withEnv && (a == "--unset-env-var" || a == "--unset" || a == "-u")) A.unset.push_back(val(a));
    else if (withEnv && (a == "--set-env-var" || a == "-s")) {
      Str k = val(a);
      if (k.empty() || k.find('=') != Str::npos) throw Error("'" + k + "' is not the name of an environment variable");
      if (!A.set.emplace(k, val(a)).second) throw Error("duplicate definition of environment variable '" + k + "' with '--set-env-var' is ambiguous");
    } else if (command == "develop" && a == "--phase") {
      A.phase = val(a);
      if (A.phase.empty() || A.phase.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != Str::npos)
        throw Error("'" + A.phase + "' is not the name of a phase");
    } else if (command == "develop" && (a == "--unpack" || a == "--configure" || a == "--build" || a == "--check" || a == "--install")) A.phase = a.substr(2);
    else if (command == "develop" && a == "--installcheck") A.phase = "installCheck";
    else if ((command == "develop" || command == "print-dev-env") && a == "--redirect") {
      Str name = val(a);
      A.redirects.push_back({name, val(a)});
    }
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
    else if (a == "--type" || a == "--hash-algo" || a == "--from" || (command == "hash" && a == "--algo")) A.hashType = val(a);
    else if (command == "hash" && a == "--mode") A.hashMode = val(a);
    else if (a == "--sri") A.hashFormat = "sri";
    else if (a == "--base16" || a == "--base32" || a == "--base64") A.hashFormat = a.substr(2);
    else if (a == "--format" || a == "--to") A.hashFormat = val(a);
    else if (a == "--include" || a == "-I") A.include.push_back(val(a));
    else if (a == "--repair") repairWanted = true;
    else if (a == "--debugger") nixState().debugging = true;
    else if (a == "--debug") verbosity = std::max(verbosity, 4);
    else if (a == "--no-check-sigs" && command == "flake" && !A.pos.empty() && A.pos[0] == "archive") conf.requireSigs = false;
    else if (conf.flag(a, [&](const Str &) { return val(a); })) {}
    else throw Error("unrecognised flag '" + a + "'");
  }
  if (!A.profile.empty() && !StrSet{"build", "develop", "print-dev-env", "profile", "copy"}.count(command)) throw Error("unrecognised flag '--profile'");
  if (command == "nix-shell") return;
  if (oldCommand(command)) {
    if (!A.command.empty()) A.pos.insert(A.pos.end(), A.command.begin(), A.command.end()), A.command.clear();   // after "--"
    if (!startDir.empty()) O.link = absPath(O.link);
    return;
  }
  checkEnvFlags();
  if (!A.phase.empty() && !A.command.empty()) throw Error("you cannot use both '--command' and '--phase'");
  if (A.json && !A.redirects.empty()) throw Error("'--redirect' does not apply to the output of '--json'");
  if (command == "env") {
    if (A.pos.empty() || A.pos[0] != "shell") throw Error("'nix env' has one command: 'nix env shell'");
    A.pos.erase(A.pos.begin()), command = "shell";
  }
}

int dispatch() {
  if (command != "daemon" && !serving) {
    Str f = A.logFormat;
    if (f.empty() && !oldCommand(command) && isatty(2) && getEnv("TERM", "dumb") != "dumb") f = "bar";
    showProgress(f == "multiline" ? "bar" : f);
  }
  watchCalls();
  if (nixState().debugging) {
    static const ReplHooks hooks = replHooks();
    debugHooks = &hooks;
  }
  if (command == "daemon") return runDaemon(A.pos);
  if (command == "store" && A.pos == Strs{"roots-daemon"}) return store.open(), rootsDaemon();
  store.open();
  int lock = open("/nix/var/nix/gc.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (lock < 0) sysErr("opening the garbage collector's lock");
  if (command == "build" || command == "nix-build" || command == "develop" || command == "nix-shell" || command == "shell" || command == "run") makeRoom(lock);
  buildPaths = [](const StrSet &w) { realise(w); };
  if (!conf.pure || A.file || A.expr) {
    if (A.file) conf.pure = false;   // as in Nix, --file reads the file system
  }
  if (command == "repl") {
    conf.pure = false;
    // the only command that goes on for long; what the others make is gone with the process. The variable is for tests: also at each N-th allocation
    const Str every = getEnv("NFCXX_NIX_TEST_GC");
    nixState().collectAfter(every.empty() ? (size_t)64 << 20 : (size_t)1 << 20);
    if (!every.empty()) nixState().stress = (unsigned)std::stoul(every);
  }
  if (!A.include.empty()) conf.include = A.include;
  if (command == "nix-shell") prepareNixShell();
  if (oldCommand(command)) conf.pure = O.pure.value_or(false), setSearchPath(O.include);
  makeBuiltins();
  registerFetchOps();
  installablePaths = pathsOf, searchRoots = searchFrom;
  if (!A.registry.empty()) flock(lock, LOCK_SH), registryFlags(A.registry);
  if (oldCommand(command)) {
    if (!elsewhere.empty()) elsewhereCan(command, A.pos);
    return cmdOld(lock);
  }
  if (!elsewhere.empty()) elsewhereCan(command, A.pos);
  if (auto r = storeCommand(command, A.pos, lock)) return *r;
  flock(lock, LOCK_SH);
  if (command == "registry") return registryCommand(A.pos, A.registryFile), 0;
  static const std::map<Str, int (*)()> cmds{{"build", cmdBuild}, {"develop", cmdDevelop}, {"run", cmdRun}, {"bundle", cmdBundle}, {"edit", cmdEdit},
                                             {"shell", cmdShell}, {"nix-shell", cmdNixShell}, {"eval", cmdEval}, {"repl", cmdRepl}, {"fmt", cmdFmt},
                                             {"formatter", cmdFmt}, {"print-dev-env", cmdPrintDevEnv}, {"flake", cmdFlake}, {"derivation", cmdDerivation},
                                             {"log", cmdLog}, {"hash", cmdHash}, {"enter", cmdEnter}, {"profile", cmdProfile}};
  auto it = cmds.find(command);
  static const StrSet known{"channel"};
  if (command == "doctor") return cmdConfig({"check"});
  if (command == "upgrade-nix") throw Error("'nfcxx nix' is part of the nfcxx repository: update that, and the next start builds it");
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
  if (Str name = Str(argv[0]).substr(Str(argv[0]).rfind('/') + 1); name == "nix-shell" || name == "nix-daemon" || oldCommand(name))
    in.insert(in.begin(), name);   // a link of that name
  if (in.size() == 2 && in[0] == "__relay") return relay(in[1]);
  if (in.empty()) return fputs(usage, stderr), 1;
  serveArgs(in), daemonArgs(in);   // "nix-store --serve"
  signal(SIGPIPE, SIG_IGN);
  storeRoot = getEnv("NFCXX_NIX_STORE");
  if (storeRoot.empty()) {
    Str home = getEnv("XDG_DATA_HOME", getEnv("HOME").empty() ? "" : getEnv("HOME") + "/.local/share");
    storeRoot = home + "/nfcxx/nix";
  }
  if (in[0] == "nix-build")
    if (auto i = std::find(in.begin(), in.end(), "--run-env"); i != in.end()) in.erase(i), in[0] = "nix-shell";
  try {
    conf.load(), conf.loaded = true;
    if (in[0] == "nix-shell") nixShellScript(A.nixShell, in);
    const Str here = absPath(".");
    if (Str dir = nixScript(in); !dir.empty()) {   // its relative paths are from there, and what it runs is here
      if (chdir(dir.c_str()) < 0) sysErr("changing the directory to '" + dir + "'");
      startDir = here;
    }
    parseArgs(in);
    if (!startDir.empty() && !A.outLink.empty() && A.outLink[0] != '/') A.outLink = here + "/" + A.outLink;
    storeRoot = absPath(storeRoot);
    if (!evalStore.empty() && evalStore != storeRoot) {   // the evaluation has this store, and what it wants is done in the other
      if (elsewhere.empty()) elsewhere = storeRoot, buildDir = true;
      storeRoot = evalStore;
    }
    if (inStore(storeRoot) || startsWith(storeRoot, "/nix/")) throw Error("the store directory may not be inside /nix");
    toolPath = readLink("/proc/self/exe");
    enterNamespace(argc, argv);
  } catch (std::exception &e) {
    logMsg(Str("error: ") + e.what());
    return 1;
  }
  // the evaluator recurses deeply: it gets a stack of its own
  int rc = 1;
  try {
    Enter lang(nixState());
    onEvalStack([&] { rc = guarded(dispatch), profileDone(); });
  } catch (std::exception &e) {
    logMsg(Str("error: ") + e.what());
    rc = 1;
  }
  helperEnd();
  fflush(stdout);
  _exit(rc);
}
