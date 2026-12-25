// nix-env and nix-channel (docs/notes/nix.md, "nix-env and nix-channel"). A profile is the output of a derivation with the builder
// "builtin:buildenv": a tree of links to the packages with manifest.nix, which describes them. The derivation is stock Nix's to the
// byte, so its store path is too.
#include <sys/stat.h>

#include <algorithm>
#include <regex>
#include <utility>

#include "build.hpp"
#include "flake.hpp"
#include "helper.hpp"
#include "old.hpp"
#include "profile.hpp"
#include "shell.hpp"

namespace {
// --- the command line ---
struct Opts {
  Strs ops;
  bool query = false;     // known before the flags are read
  Str profile, file, fromProfile, attr, systemFilter = "*";
  bool dryRun = false, json = false, xml = false;
  bool byAttr = false, exprs = false, fromProf = false, removeAll = false, preserve = false, prebuilt = false;   // -i
  Str when;                                                                                                     // -u
  bool available = false, status = false, attrPath = false, noName = false, compare = false, system = false, drvPath = false, outPath = false,
       description = false, meta = false;   // -q
};
Opts E;
AutoArgs autoArgs;
}  // namespace

void envArgs(const Strs &in) {
  for (size_t i = 1; i < in.size(); i++) {
    const Str &a = in[i];
    if (a == "--query") E.query = true;
    if (a.size() < 2 || a[0] != '-' || startsWith(a, "-I") || !std::all_of(a.begin() + 1, a.end(), [](char c) { return isalpha((unsigned char)c); })) continue;
    E.query |= a.find('q') != Str::npos;
  }
}
bool envFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val) {
  static const std::map<Str, Str> shorts{{"-i", "--install"}, {"-u", "--upgrade"}, {"-e", "--uninstall"}, {"-q", "--query"}, {"-S", "--switch-profile"},
                                         {"-G", "--switch-generation"}, {"-p", "--profile"}, {"-f", "--file"}, {"-A", "--attr"}, {"-I", "--include"},
                                         {"-E", "--from-expression"}, {"-r", "--remove-all"}, {"-b", "--prebuilt-only"}, {"-a", "--available"},
                                         {"-s", "--status"}, {"-c", "--compare-versions"}};
  auto s = shorts.find(a);
  const Str f = s != shorts.end() ? s->second : a == "-P" ? E.query ? "--attr-path" : "--preserve-installed" : a;
  const bool env = command == "nix-env";
  static const StrSet envOps{"--install", "--upgrade", "--uninstall", "--query", "--set", "--set-flag", "--switch-profile", "--switch-generation",
                             "--rollback", "--list-generations", "--delete-generations"},
      channelOps{"--add", "--remove", "--list", "--update", "--rollback", "--list-generations"};
  if ((env ? envOps : channelOps).count(f)) {
    if (!E.ops.empty() && !(E.ops[0] == "--query" && f == "--query")) throw Error("only one operation may be specified");
    return E.ops = {f}, true;
  }
  if (env) {
    if (f == "--profile") return E.profile = val(a), true;
    if (f == "--file") return E.file = val(a), true;
    if (f == "--include") return O.include.push_back(val(a)), true;
    if (startsWith(a, "-I")) return O.include.push_back(a.substr(2)), true;
    if (f == "--dry-run") return E.dryRun = true;
    if (f == "--system-filter") return E.systemFilter = val(a), true;
    if (f == "--prebuilt-only") return E.prebuilt = true;
    if (f == "--from-profile") return E.fromProfile = val(a), E.fromProf = true;
    if (f == "--attr") return E.byAttr = true, E.attr = E.query ? val(a) : "", true;
    if (StrSet{"--lt", "--leq", "--eq", "--always"}.count(f)) return E.when = f, true;
    static const std::map<Str, bool Opts::*> flags{
        {"--from-expression", &Opts::exprs}, {"--remove-all", &Opts::removeAll}, {"--preserve-installed", &Opts::preserve}, {"--json", &Opts::json},
        {"--xml", &Opts::xml}, {"--available", &Opts::available}, {"--status", &Opts::status}, {"--attr-path", &Opts::attrPath}, {"--no-name", &Opts::noName},
        {"--compare-versions", &Opts::compare}, {"--system", &Opts::system}, {"--drv-path", &Opts::drvPath}, {"--out-path", &Opts::outPath},
        {"--description", &Opts::description}, {"--meta", &Opts::meta}};
    if (auto i = flags.find(f); i != flags.end() && (f != "--system" || E.query)) return E.*i->second = true;
    if (f == "--installed") return E.available = false, true;
  }
  if (commonFlag(a)) return false;
  throw Error("unknown flag '" + a + "'");
}

namespace {
// --- packages, as expressions describe them ---
Value *memberOf(Value &v, const char *n) {
  force(v);
  if (v.tag() != tAttrs) return nullptr;
  auto *a = v.at->find(intern(n));
  if (!a) return nullptr;
  force(*a->v, a->pos);
  return a->v;
}
Str textOf(Value &v) {
  CtxSet c;
  return coerceStr(v, c, 0, true);
}
struct Package {
  Value *v;
  Str attrPath, name;
  Str text(const char *n) const {
    Value *x = memberOf(*v, n);
    return x ? textOf(*x) : "";
  }
  Str system() const { return memberOf(*v, "system") ? text("system") : "unknown"; }
  Str pname() const { return splitName(name).first; }
  Str version() const { return splitName(name).second; }
  Value *meta(const char *n) const {
    Value *m = memberOf(*v, "meta");
    return m && m->tag() == tAttrs ? memberOf(*m, n) : nullptr;
  }
  int64_t priority() const {
    Value *p = meta("priority");
    if (!p) return 0;
    if (p->tag() == tInt) return p->i;
    const Str s = p->tag() == tString ? Str(p->sv()) : "";
    return s.empty() || s.size() > 9 || s.find_first_not_of("0123456789", s[0] == '-' && s.size() > 1) != Str::npos ? 0 : std::stol(s);
  }
  bool prebuilt() const {
    const Str p = text("outPath");
    return store.valid(p) || inCache({p}).count(p);
  }
  // the names and, if PATHS, the store paths of all outputs, or of those to install
  StrMap outputs(bool install, bool paths = true) const {
    StrMap all;
    if (Value *l = memberOf(*v, "outputs"); l && l->tag() == tList) {
      for (size_t i = 0; i < l->size(); i++) {
        const Str n = forceStrNoCtx(*l->l[i], 0);
        if (!paths) all[n];
        else if (Value *o = memberOf(*v, n.c_str())) {
          Value *p = memberOf(*o, "outPath");
          if (!p) throw Error("output '" + n + "' of the derivation '" + name + "' lacks attribute 'outPath'");
          all[n] = textOf(*p);
        }
      }
    } else all["out"] = paths ? text("outPath") : "";
    if (!install) return all;
    if (Value *s = memberOf(*v, "outputSpecified"); s && s->tag() == tBool && s->i) {
      const Str n = text("outputName");
      return all.count(n) ? StrMap{{n, all[n]}} : StrMap{};
    }
    Value *want = meta("outputsToInstall");
    if (!want) return all;
    StrMap r;
    auto bad = [&] { return Error("the derivation '" + name + "' has bad 'meta.outputsToInstall'"); };
    if (want->tag() != tList) throw bad();
    for (size_t i = 0; i < want->size(); i++) {
      force(*want->l[i]);
      const Str n = want->l[i]->tag() == tString ? Str(want->l[i]->sv()) : "";
      if (!all.count(n)) throw bad();
      r[n] = all[n];
    }
    return r;
  }
};
using Packages = std::vector<Package>;

struct Finder {
  Packages found;
  std::set<const void *> seen;
  bool one(Value &v, const Str &path) {   // whether V is something to look into
    try {
      force(v);
      if (!isDerivation(v)) return true;
      if (!seen.insert(v.at).second) return false;
      Value *n = memberOf(v, "name");
      if (!n) throw Error("derivation name missing");
      found.push_back({&v, path, forceStrNoCtx(*n, 0)});
    } catch (CatchableError &) {   // a package that is not for this system, for instance
    }
    return false;
  }
  void all(Value *v, const Str &path, bool sets = false) {   // SETS: look into each set of V, as V joins the expressions of a directory
    v = autoArgs.call(v);
    if (!one(*v, path)) return;
    auto below = [&](const Str &n) { return path.empty() ? n : path + "." + n; };
    if (v->tag() == tAttrs) {
      for (auto *a : v->at->sorted()) {
        const Str &n = symName(a->name);
        auto plain = [](char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || c == '+'; };
        if ((!isalpha((unsigned char)n[0]) && n[0] != '_') || !std::all_of(n.begin(), n.end(), plain)) continue;
        if (sets) all(a->v, below(n));
        else if (one(*a->v, below(n)) && a->v->tag() == tAttrs)
          if (auto *r = a->v->at->find(intern("recurseForDerivations")); r && forceBool(*r->v, r->pos)) all(a->v, below(n));
      }
    } else if (v->tag() == tList) {
      for (size_t i = 0; i < v->size(); i++)
        if (const Str p = below(std::to_string(i)); one(*v->l[i], p)) all(v->l[i], p);
    } else throw Error("expression does not evaluate to a derivation (or a set or list of those)");
  }
};

// --- what the packages come from: -f, or ~/.nix-defexpr and the channels ---
struct Source {
  Value *v = nullptr;
  bool sets = false;
};
bool isExpr(const Str &p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && (S_ISREG(st.st_mode) || (S_ISDIR(st.st_mode) && exists(p + "/default.nix")));
}
void expressionsIn(const Str &dir, StrMap &to, int depth = 0) {   // attribute name -> file
  if (depth > 20) throw Error("too many directories below each other in '" + dir + "'");
  for (auto &n : listDir(dir)) {
    const Str p = dir + "/" + n;
    if (n[0] == '.' || n == "manifest.nix") continue;
    if (isExpr(p)) {
      Str name = n;
      if (!isDir(p)) {
        if (!endsWith(n, ".nix")) continue;
        name.resize(n.size() - 4);
      }
      if (!to.emplace(name, p).second) warnMsg("name collision in input Nix expressions, skipping '" + p + "'");
    } else if (isDir(p)) expressionsIn(p, to, depth + 1);
  }
}
Source directory(const StrMap &files) {
  AttrsBuilder b;
  Value *import = builtinsValue().at->find(intern("import"))->v;
  for (auto &[n, p] : files) {
    auto *path = new Value;
    path->mkPath(p);
    b.add(n).mkApp(import, path);
  }
  Source s{newValue(), true};
  b.into(*s.v);
  return s;
}
Source &source() {
  static Source s;
  if (s.v) return s;
  const Str &f = E.file, own = getEnv("HOME") + "/.nix-defexpr";
  StrMap files;
  if (!f.empty()) {
    if (!isDir(f) || isExpr(f)) {
      evalSource(f, *(s.v = newValue()));
      return s;
    }
    expressionsIn(absPath(f), files);
  } else {
    if (isExpr(own)) {
      evalFile(own, *(s.v = newValue()));
      return s;
    }
    // in place of the links that stock Nix keeps there to the channels of its own profiles
    if (isDir(channelsProfile)) expressionsIn(followToStore(channelsProfile), files);
    if (isDir(own))
      for (auto &n : listDir(own)) {
        const Str p = own + "/" + n;
        if (n[0] == '.' || n == "channels" || n == "channels_root" || n == "manifest.nix") continue;
        if (isDir(p) && !isExpr(p)) expressionsIn(p, files);
        else if (isExpr(p) && (isDir(p) || endsWith(n, ".nix")) && !files.emplace(isDir(p) ? n : n.substr(0, n.size() - 4), p).second)
          warnMsg("name collision in input Nix expressions, skipping '" + p + "'");
      }
  }
  return s = directory(files);
}
Packages available(const Str &attr) {
  Finder f;
  Source &s = source();
  if (attr.empty()) f.all(s.v, "", s.sets);
  else f.all(autoArgs.select(s.v, attr), attr);
  if (E.systemFilter != "*") std::erase_if(f.found, [](auto &p) { return p.system() != E.systemFilter; });
  return f.found;
}

// --- selectors: NAME or NAME-VERSION, with a regular expression for the name ---
struct Selector {
  Str text, name, version;
  std::optional<std::regex> re;
  explicit Selector(const Str &s) : text(s) {
    std::tie(name, version) = splitName(s);
    if (name != "*") try {
        re.emplace(name, std::regex::extended);
      } catch (std::regex_error &e) {
        throw Error("invalid regular expression '" + name + "': " + e.what());
      }
  }
  bool matches(const Str &full) const {
    const auto [n, v] = splitName(full);
    return (!re || std::regex_match(n, *re)) && (version.empty() || version == v);
  }
};
bool better(const Package &a, const Package &b) {   // whether A is the one of the two to take
  if (const Str x = a.system(), y = b.system(); x != y) {
    if (x == conf.system) return true;
    if (y == conf.system) return false;
  }
  if (a.priority() != b.priority()) return a.priority() < b.priority();
  return compareVersions(a.version(), b.version()) > 0;
}
Packages select(const Packages &all, Strs names, bool newest) {
  if (names.empty()) names = {"*"};
  Packages r;
  std::set<const Value *> had;
  for (auto &s : names) {
    Selector sel(s);
    std::vector<const Package *> found;
    for (auto &p : all)
      if (sel.matches(p.name)) found.push_back(&p);
    if (found.empty() && s != "*") {
      Str m = "selector '" + s + "' matches no derivations";
      StrSet near;
      for (auto &p : all)
        if (startsWith(p.pname(), s) && near.size() < 3) near.insert(p.pname());
      if (!near.empty()) m += ", maybe you meant:";
      for (auto &n : near) m += "\n       " + n;
      throw Error(m);
    }
    if (newest) {
      std::map<Str, const Package *> best;
      for (auto *p : found)
        if (auto &b = best[p->pname()]; !b || better(*p, *b)) b = p;
      found.clear();
      for (auto &[n, p] : best) found.push_back(p);
    }
    for (auto *p : found)
      if (had.insert(p->v).second) r.push_back(*p);
  }
  return r;
}

// --- the packages of a profile ---
struct Element {
  Str name, system, outPath, drv;   // DRV: when it may have to be built
  StrMap outs;                       // those that are installed
  StrMap meta;                       // printed values
  Str active = "true", priority = "5";
  bool keep = false;
  Str out;                           // of DRV: the one that is OUTPATH
  Str pname() const { return splitName(name).first; }
};
using Elements = std::vector<Element>;

bool plainMeta(Value &v) {   // manifest.nix has no functions, derivations and paths
  force(v);
  switch (v.tag()) {
    case tInt: case tBool: case tString: case tFloat: return true;
    case tList:
      for (size_t i = 0; i < v.size(); i++)
        if (!plainMeta(*v.l[i])) return false;
      return true;
    case tAttrs:
      if (v.at->find(intern("type")) && isDerivation(v)) return false;
      for (auto *a : v.at->sorted())
        if (!plainMeta(*a->v)) return false;
      return true;
    default: return false;
  }
}
Str printMeta(Value &v) {
  char b[64];
  if (v.tag() == tFloat) return snprintf(b, sizeof b, "%g", v.d), b;
  if (v.tag() != tList && v.tag() != tAttrs) return printValue(v);
  Str r = v.tag() == tList ? "[ " : "{ ";
  if (v.tag() == tList)
    for (size_t i = 0; i < v.size(); i++) r += printMeta(*v.l[i]) + " ";
  else
    for (auto *a : v.at->sorted()) r += printName(symName(a->name)) + " = " + printMeta(*a->v) + "; ";
  return r + (v.tag() == tList ? "]" : "}");
}
void takeFlags(Element &e, const Str &n, Value &v) {   // of meta, what the profile itself uses
  if (n == "active") e.active = textOf(v);
  if (n == "priority") e.priority = textOf(v);
  if (n == "keep") e.keep = v.tag() == tBool ? v.i : v.tag() == tString && v.sv() == "true";
}
Element element(const Package &p) {
  Element e;
  e.name = p.name, e.system = p.system(), e.outPath = p.text("outPath"), e.drv = p.text("drvPath"), e.outs = p.outputs(true);
  if (!e.drv.empty()) e.out = memberOf(*p.v, "outputName") ? p.text("outputName") : "out";
  if (Value *m = memberOf(*p.v, "meta"); m && m->tag() == tAttrs)
    for (auto *a : m->at->sorted()) try {
        if (!plainMeta(*a->v)) continue;
        e.meta[symName(a->name)] = printMeta(*a->v);
        if (a->v->tag() != tList && a->v->tag() != tAttrs) takeFlags(e, symName(a->name), *a->v);
      } catch (CatchableError &) {
      }
  return e;
}
Str packagesOf(const Profile &p) {   // the store path of the profile, "" without one; an error when "nix profile" wrote it
  const Str t = exists(p.path) ? p.target() : "";
  if (!t.empty() && exists(t + "/manifest.json"))
    throw Error("profile '" + p.path + "' is incompatible with 'nix-env'; please use 'nix profile' instead");
  return t;
}
Packages manifestOf(const Str &path) {
  Packages r;
  if (path.empty() || !exists(path + "/manifest.nix")) return r;
  auto *v = newValue();
  evalFile(path + "/manifest.nix", *v);
  Finder f;
  f.all(v, "");
  return f.found;
}
Packages installedIn(const Profile &p) { return manifestOf(packagesOf(p)); }

Str manifestText(const Elements &all) {
  auto set = [](const StrMap &m) {
    Str r = "{ ";
    for (auto &[k, v] : m) r += printName(k) + " = " + v + "; ";
    return r + "}";
  };
  auto text = [](const Str &s) { Value v; v.mkStr(s); return printValue(v); };
  Str r = "[ ";
  for (auto &e : all) {
    StrMap m{{"type", text("derivation")}, {"name", text(e.name)}, {"outPath", text(e.outPath)}, {"meta", set(e.meta)}};
    if (!e.system.empty()) m["system"] = text(e.system);
    Str names;
    for (auto &[o, p] : e.outs) names += text(o) + " ", m[o] = set({{"outPath", text(p)}});
    m["outputs"] = "[ " + names + "]";
    r += set(m) + " ";
  }
  return r + "]";
}
void buildAll(Elements &all, bool dryRun = false) {
  StrSet want;
  for (auto &e : all)
    if (e.drv.empty())
      for (auto &[o, p] : e.outs) want.insert(p);
    else {
      for (auto &[o, p] : e.outs) want.insert(e.drv + "!" + o);
      if (E.ops == Strs{"--set"}) want.insert(e.drv + "!" + e.out);
    }
  realise(want, {dryRun});
  if (dryRun) return;
  for (auto &e : all)   // a content-addressed output has its path only now
    if (!e.drv.empty()) {
      for (auto &[o, p] : e.outs) p = store.builtPath(e.drv, o);
      if (auto p = store.outputPath(e.drv, e.out)) e.outPath = *p;
    }
}
Str buildEnv(Elements all) {
  buildAll(all);
  StrSet refs;
  Strs list;
  for (auto &e : all) {
    for (auto &x : {e.active, e.priority, std::to_string(e.outs.size())}) list.push_back(x);
    for (auto &[o, p] : e.outs) refs.insert(p), list.push_back(p);
  }
  Derivation d;
  d.name = "user-environment", d.system = "builtin", d.builder = "builtin:buildenv";
  const Str manifest = store.addText("env-manifest.nix", manifestText(all), refs);
  d.inputSrcs = {manifest}, d.outputs["out"];
  d.env = {{"allowSubstitutes", ""}, {"builder", d.builder}, {"derivations", joinStr(" ", list)}, {"manifest", manifest}, {"name", d.name}, {"out", ""},
           {"preferLocalBuild", "1"}, {"system", d.system}};
  store.fillOutputs(d);
  const Str drv = store.addDerivation(d);
  realise({drv + "!out"});
  return store.builtPath(drv, "out");
}

// --- the operations on packages ---
Element fromPath(const Str &path) {   // a store path or a derivation's file
  Element e;
  const bool drv = endsWith(path, ".drv");
  e.name = storeName(path);
  if (drv) {
    auto &outs = store.readDrv(path).outputs;
    e.drv = path, e.out = outs.count("out") ? "out" : outs.begin()->first;
    e.outs[e.out] = e.outPath = store.outputPath(path, e.out).value_or("");
  } else e.outs["out"] = e.outPath = path;
  return e;
}
struct Chosen {   // what the arguments name: descriptions, or paths of the store
  Packages packages;
  Elements paths;
};
Chosen choose(const Strs &args, bool newest) {
  Chosen r;
  auto usable = [](Packages l) {
    if (E.prebuilt) std::erase_if(l, [](auto &p) { return !p.prebuilt(); });
    return l;
  };
  if (E.fromProf) r.packages = select(installedIn(Profile(E.fromProfile)), args, newest);
  else if (E.byAttr || E.exprs) {
    Finder f;
    for (auto &a : args)
      if (E.byAttr) f.all(autoArgs.select(source().v, a), "");
      else {
        auto *fn = newValue(), *r = newValue();
        evalText(a, absPath("."), *fn);
        forceFn(*fn, 0);
        callFn(*fn, *source().v, *r);
        f.all(r, "");
      }
    r.packages = f.found;
  } else if (std::any_of(args.begin(), args.end(), [](auto &a) { return a.find('/') != Str::npos; })) {
    for (auto &a : args) {
      const Str p = followToStore(a);
      if (p.empty()) throw Error("path '" + absPath(a) + "' is not in the Nix store");
      r.paths.push_back(fromPath(p));
    }
  } else r.packages = select(usable(available("")), args, newest);
  return r;
}
Elements elements(const Packages &l) {
  Elements r;
  for (auto &p : l) r.push_back(element(p));
  return r;
}
void switchTo(Profile &p, const Elements &all) { p.add(buildEnv(all)); }

int install(Profile &profile, const Strs &args) {
  const Chosen c = choose(args, true);
  Strs names;
  for (auto &p : c.packages) names.push_back(p.name);
  for (auto &e : c.paths) names.push_back(e.name);
  PathLock lock(profile.path);
  Elements kept;
  if (!E.removeAll) {
    for (auto &e : elements(installedIn(profile)))
      if (E.preserve || e.keep || std::none_of(names.begin(), names.end(), [&](auto &n) { return splitName(n).first == e.pname(); })) kept.push_back(e);
      else logMsg("replacing old '" + e.name + "'");
    for (auto &n : names) logMsg("installing '" + n + "'");
  } else packagesOf(profile);
  Elements all = elements(c.packages);
  all.insert(all.end(), c.paths.begin(), c.paths.end());
  all.insert(all.end(), kept.begin(), kept.end());
  if (E.dryRun) return buildAll(all, true), 0;
  switchTo(profile, all);
  profile.adviseCommands();
  return 0;
}
int upgrade(Profile &profile, const Strs &args) {
  const Chosen from = choose(args, false);
  PathLock lock(profile.path);
  Elements all;
  for (auto &p : installedIn(profile)) {
    Element old = element(p);
    all.push_back(old);
    if (old.keep) continue;
    const Package *best = nullptr;
    for (auto &n : from.packages) {
      if (n.pname() != old.pname()) continue;
      const int d = compareVersions(p.version(), n.version());
      if (n.priority() > p.priority()) continue;
      if (!(E.when == "--always" || (d < 0 && E.when != "--eq") || (d == 0 && (E.when == "--leq" || E.when == "--eq")))) continue;
      if (best && (n.priority() != best->priority() ? n.priority() > best->priority() : compareVersions(n.version(), best->version()) <= 0)) continue;
      best = &n;
    }
    if (!best || best->text("outPath") == old.outPath) continue;
    logMsg((compareVersions(p.version(), best->version()) <= 0 ? "upgrading '" : "downgrading '") + old.name + "' to '" + best->name + "'");
    all.back() = element(*best);
  }
  if (E.dryRun) return buildAll(all, true), 0;
  switchTo(profile, all);
  return 0;
}
int uninstall(Profile &profile, const Strs &args) {
  PathLock lock(profile.path);
  Elements all = elements(installedIn(profile));
  for (auto &a : args) {
    const Str path = a.find('/') == Str::npos ? "" : followToStore(a);
    if (path.empty() && a.find('/') != Str::npos) throw Error("path '" + absPath(a) + "' is not in the Nix store");
    Selector sel(path.empty() ? a : "*");
    const size_t before = all.size();
    std::erase_if(all, [&](auto &e) {
      if (path.empty() ? !sel.matches(e.name) : e.outPath != path) return false;
      logMsg("uninstalling '" + e.name + "'");
      return true;
    });
    if (all.size() == before) warnMsg("selector '" + a + "' matched no installed derivations");
  }
  if (!E.dryRun) switchTo(profile, all);
  return 0;
}
int set(Profile &profile, const Strs &args) {
  Chosen c = choose(args, true);
  Elements all = elements(c.packages);
  all.insert(all.end(), c.paths.begin(), c.paths.end());
  if (all.size() != 1) throw Error("--set requires exactly one derivation");
  buildAll(all, E.dryRun);
  if (E.dryRun) return 0;
  PathLock lock(profile.path);
  profile.add(all[0].outPath);
  return 0;
}
int setFlag(Profile &profile, const Strs &args) {
  if (args.size() < 2) throw Error("not enough arguments to '--set-flag'");
  PathLock lock(profile.path);
  Elements all = elements(installedIn(profile));
  std::vector<bool> used(args.size());
  std::vector<Selector> sels;
  for (size_t i = 2; i < args.size(); i++) sels.emplace_back(args[i]);
  Value v;
  v.mkStr(args[1]);
  for (auto &e : all)
    for (size_t i = 0; i < sels.size(); i++) {
      if (!sels[i].matches(e.name)) continue;
      logMsg("setting flag on '" + e.name + "'");
      used[i] = true, e.meta[args[0]] = printValue(v);
      takeFlags(e, args[0], v);
      break;
    }
  for (size_t i = 0; i < sels.size(); i++)
    if (!used[i]) throw Error("selector '" + sels[i].text + "' matches no derivations");
  if (!E.dryRun) switchTo(profile, all);
  return 0;
}

// --- --query ---
struct Compared {
  char sign = '-';
  Str version = "?";
};
Compared compare(const Package &p, const std::map<Str, Strs> &others) {   // with the packages of that name in the other place
  Compared r;
  auto l = others.find(p.pname());
  if (l == others.end()) return r;
  for (auto &v : l->second) {
    const int d = compareVersions(p.version(), v);
    if (d < 0) r = {'<', v};
    else if (d == 0 && r.sign != '<') r = {'=', v};
    else if (d > 0 && (r.sign == '-' || (r.sign == '>' && compareVersions(r.version, v) < 0))) r = {'>', v};
  }
  return r;
}
Str lower(Str s) {
  for (auto &c : s) c = (char)tolower((unsigned char)c);
  return s;
}
Json queryJson(const Package &p, bool installed) {
  Json j = Json::object();
  j["name"] = p.name, j["pname"] = p.pname(), j["version"] = p.version(), j["system"] = p.system();
  j["outputName"] = installed ? "" : p.text("outputName"), j["outputs"] = Json::object();
  for (auto &[o, path] : p.outputs(false, E.outPath)) j["outputs"][o] = E.outPath ? Json(path) : Json();
  if (Str d = E.drvPath ? p.text("drvPath") : ""; !d.empty()) j["drvPath"] = d;
  if (!E.meta) return j;
  j["meta"] = Json::object();
  if (Value *m = memberOf(*p.v, "meta"); m && m->tag() == tAttrs)
    for (auto *a : m->at->sorted()) {
      const Str &n = symName(a->name);
      if (CtxSet c; plainMeta(*a->v)) j["meta"][n] = toJson(*a->v, c, 0);
      else logMsg("derivation '" + p.name + "' has invalid meta attribute '" + n + "'"), j["meta"][n] = Json();
    }
  return j;
}
void printXml(const Package &p, StrMap attrs) {
  auto tag = [](int depth, const Str &name, const StrMap &a, bool open = false) {
    Str r = Str((size_t)depth * 2, ' ') + "<" + name;
    for (auto &[k, v] : a) r += " " + k + "=" + xmlAttr(v);
    puts((r + (open ? ">" : " />")).c_str());
  };
  tag(1, "item", attrs, true);
  for (auto &[o, path] : p.outputs(false, E.outPath)) tag(2, "output", E.outPath ? StrMap{{"name", o}, {"path", path}} : StrMap{{"name", o}});
  if (Value *m = E.meta ? memberOf(*p.v, "meta") : nullptr; m && m->tag() == tAttrs)
    for (auto *a : m->at->sorted()) {
      const Str &n = symName(a->name);
      if (!plainMeta(*a->v)) {
        logMsg("derivation '" + p.name + "' has invalid meta attribute '" + n + "'");
        continue;
      }
      Value &v = *a->v;
      auto one = [&](const char *type, const Str &x) { tag(2, "meta", {{"name", n}, {"type", type}, {"value", x}}); };
      switch (v.tag()) {
        case tString: one("string", Str(v.sv())); break;
        case tInt: one("int", std::to_string(v.i)); break;
        case tFloat: one("float", printMeta(v)); break;
        case tBool: one("bool", v.i ? "true" : "false"); break;
        default: {   // the texts in it
          tag(2, "meta", {{"name", n}, {"type", "strings"}}, true);
          if (v.tag() == tList) {
            for (size_t i = 0; i < v.size(); i++)
              if (v.l[i]->tag() == tString) tag(3, "string", {{"value", Str(v.l[i]->sv())}});
          } else
            for (auto *x : v.at->sorted())
              if (x->v->tag() == tString) tag(3, "string", {{"type", symName(x->name)}, {"value", Str(x->v->sv())}});
          puts("    </meta>");
        }
      }
    }
  puts("  </item>");
}
int query(Profile &profile, const Strs &args) {
  if (E.attrPath && !E.available) throw Error("--attr-path(-P) only works with --available");
  Packages have, offered;
  if (!E.available || E.compare || E.status) have = installedIn(profile);
  if (E.available || E.compare) offered = available(E.attr);
  Packages list = select(E.available ? offered : have, args, false);
  std::stable_sort(list.begin(), list.end(), [](auto &a, auto &b) { return lower(a.name) < lower(b.name); });
  if (E.available && E.prebuilt) std::erase_if(list, [](auto &p) { return !p.prebuilt(); });
  StrSet paths, wanted, cached;
  if (E.status) {
    for (auto &p : have) paths.insert(p.text("outPath"));
    for (auto &p : list) try {
        wanted.insert(p.text("outPath"));
      } catch (CatchableError &) {
      }
    cached = inCache(wanted);
  }
  std::map<Str, Strs> others;
  if (E.compare)
    for (auto &p : E.available ? have : offered) others[p.pname()].push_back(p.version());
  if (E.json) {
    Json all = Json::object();
    for (auto &p : list) try {
        all[p.attrPath] = queryJson(p, !E.available);
      } catch (CatchableError &) {
      }
    puts(all.dump(2).c_str());
    return 0;
  }
  if (E.xml) puts("<?xml version='1.0' encoding='utf-8'?>\n<items>");
  std::vector<Strs> table;
  for (auto &p : list) try {
      StrMap a;
      Strs row;
      if (E.status) {
        const Str o = p.text("outPath");
        const bool in = paths.count(o), valid = store.valid(o), sub = cached.count(o);
        a["installed"] = in ? "1" : "0", a["valid"] = valid ? "1" : "0", a["substitutable"] = sub ? "1" : "0";
        row.push_back(Str(in ? "I" : "-") + (valid ? "P" : "-") + (sub ? "S" : "-"));
      }
      a["attrPath"] = p.attrPath, a["name"] = p.name, a["pname"] = p.pname(), a["version"] = p.version(), a["system"] = p.system();
      if (E.attrPath) row.push_back(p.attrPath);
      if (!E.noName) row.push_back(p.name);
      if (E.compare) {
        auto c = compare(p, others);
        if (c.sign != '-') a["versionDiff"] = Str(1, c.sign), a["maxComparedVersion"] = c.version;
        row.push_back(Str(1, c.sign) + " " + c.version);
      }
      if (E.system) row.push_back(p.system());
      if (E.drvPath) {
        const Str d = p.text("drvPath");
        if (!d.empty()) a["drvPath"] = d;
        row.push_back(d.empty() ? "-" : d);
      }
      if (E.outPath && !E.xml) {
        Str s;
        for (auto &[o, path] : p.outputs(false)) s += (s.empty() ? "" : ";") + (o == "out" ? "" : o + "=") + path;
        row.push_back(s);
      }
      if (E.description) {
        Value *d = p.meta("description");
        const Str s = d && d->tag() == tString ? Str(d->sv()) : "";
        if (!s.empty()) a["description"] = s;
        row.push_back(s);
      }
      if (E.xml) a["outputName"] = E.available ? p.text("outputName") : "", printXml(p, a);
      else table.push_back(row);
    } catch (CatchableError &) {
    }
  if (E.xml) return puts("</items>"), 0;
  std::vector<size_t> width;
  for (auto &row : table)
    for (size_t i = 0; i < row.size(); i++) {
      if (width.size() <= i) width.push_back(0);
      width[i] = std::max(width[i], row[i].size());
    }
  for (auto &row : table) {
    Str s;
    for (size_t i = 0; i < row.size(); i++) s += (i ? "  " : "") + row[i] + (i + 1 < row.size() ? Str(width[i] - row[i].size(), ' ') : "");
    puts(replaceAll(s, "\n", " ").c_str());
  }
  return 0;
}
int number(const Str &s) {
  if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789") != Str::npos) throw Error("expected a generation number, not '" + s + "'");
  return std::stoi(s);
}
void noArgs(const Strs &pos) {
  if (!pos.empty()) throw Error("no arguments expected");
}
}  // namespace

int runNixEnv(const Strs &pos, const std::vector<std::pair<Str, Str>> &args) {
  autoArgs.texts = args;
  if (E.ops.empty()) throw Error("no operation specified");
  const Str &op = E.ops[0];
  if (op != "--upgrade" && !E.when.empty()) throw Error("unknown flag '" + E.when + "'");
  const bool installs = op == "--install" || op == "--set", takes = installs || op == "--upgrade";
  if (E.fromProf && !takes) throw Error("unknown flag '--from-profile'");
  if ((E.removeAll || E.preserve) && op != "--install") throw Error(Str("unknown flag '") + (E.removeAll ? "--remove-all'" : "--preserve-installed'"));
  Profile profile(E.profile.empty() ? getEnv("NIX_PROFILE") : E.profile);
  if (exists(profile.path) && profile.path != "/nix" && op != "--switch-profile") readLink(profile.path);   // an error when it is not a link
  if (startsWith(profile.path, "/nix/")) mkdirs(dirName(profile.path));
  if (E.dryRun && op != "--query" && op != "--switch-profile") logMsg("(dry run; not doing anything)");
  if (op == "--install") return install(profile, pos);
  if (op == "--upgrade") return upgrade(profile, pos);
  if (op == "--uninstall") return uninstall(profile, pos);
  if (op == "--set") return set(profile, pos);
  if (op == "--set-flag") return setFlag(profile, pos);
  if (op == "--query") return query(profile, pos);
  if (op == "--switch-profile") {
    if (pos.size() != 1) throw Error("exactly one argument expected");
    return useProfile(pos[0]), 0;
  }
  if (op == "--list-generations") return noArgs(pos), profile.list(), 0;
  PathLock lock(profile.path);
  if (op == "--rollback") return noArgs(pos), profile.rollback(std::nullopt, E.dryRun), 0;
  if (op == "--switch-generation") {
    if (pos.size() != 1) throw Error("exactly one argument expected");
    return profile.rollback(number(pos[0]), E.dryRun), 0;
  }
  return profile.remove(pos, E.dryRun), 0;
}

Json nixEnvPackages(const Str &path) {
  Json r = Json::array();
  for (auto &p : manifestOf(path)) {
    Json x = Json::object();
    x["name"] = p.pname(), x["path"] = p.text("outPath");
    r.push(x);
  }
  return r;
}

// --- nix-channel ---
namespace {
Str channelsFile() { return getEnv("HOME") + "/.nix-channels"; }
StrMap channels() {   // name -> URL
  StrMap r;
  if (!exists(channelsFile())) return r;
  for (auto &l : splitStr(readFile(channelsFile()), '\n')) {
    auto w = words(l);
    if (w.empty() || w[0][0] == '#') continue;
    Str url = w[0];
    while (endsWith(url, "/")) url.pop_back();
    r[w.size() > 1 ? w[1] : baseName(url)] = url;
  }
  return r;
}
void writeChannels(const StrMap &l) {
  Str s;
  for (auto &[n, u] : l) s += u + " " + n + "\n";
  const Str f = channelsFile(), tmp = f + ".tmp-" + std::to_string(getpid());
  writeFile(tmp, s);
  if (rename(tmp.c_str(), f.c_str()) < 0) sysErr("writing '" + f + "'");
}
void checkChannel(const Str &name, const Str &url) {   // the name becomes a file name, the URL an argument of curl
  static const std::regex names("[a-zA-Z0-9_][a-zA-Z0-9_.-]*"), urls("(file|http|https)://[^ \t\r\n'\"\\\\]+");
  if (!std::regex_match(name, names)) throw Error("invalid channel identifier '" + name + "'");
  if (!std::regex_match(url, urls)) throw Error("invalid channel URL '" + url + "'");
}
Element fetchChannel(const Str &name, const Str &url) {
  TmpDir t;
  const Str f = t.path + "/f";
  Str from = url;
  const size_t dash = std::adjacent_find(from.begin() + (long)from.rfind('/'), from.end(), [](char a, char b) { return a == '-' && b >= '0' && b <= '9'; }) - from.begin();
  const Str version = from.substr(std::min(dash, from.size()));
  static const std::regex archive(".*\\.tar\\.(gz|bz2|xz)");
  if (!std::regex_match(url, archive)) {   // a page, that may send us to the one of the newest version
    if (!startsWith(url, "file://")) downloadFile(url, f, nullptr, &from);
    while (endsWith(from, "/")) from.pop_back();
    const Str dir = from;
    try {
      downloadFile(from = dir + "/nixexprs.tar.xz", f);
    } catch (Error &e) {
      try {
        downloadFile(from = dir + "/nixexprs.tar.bz2", f);
      } catch (Error &) {
        throw e;
      }
    }
  } else downloadFile(url, f);
  Derivation d;
  d.name = name + version, d.system = "builtin", d.builder = "builtin:unpack-channel";
  checkName(d.name);
  const Str src = store.addPath(baseName(from), f, false);
  d.inputSrcs = {src}, d.outputs["out"];
  d.env = {{"builder", d.builder}, {"channelName", name}, {"name", d.name}, {"out", ""}, {"preferLocalBuild", "1"}, {"src", src}, {"system", d.system}};
  store.fillOutputs(d);
  Element e;
  e.name = d.name, e.system = d.system, e.drv = store.addDerivation(d), e.out = "out";
  e.outs["out"] = e.outPath = store.outputPath(e.drv, "out").value();
  return e;
}
void updateChannels(Profile &profile, const Strs &names) {
  const auto all = channels();
  const Elements have = elements(installedIn(profile));
  Elements next;
  for (auto &[n, u] : all) {
    checkChannel(n, u);
    const Element *old = nullptr;
    if (!names.empty() && std::find(names.begin(), names.end(), n) == names.end())
      for (auto &e : have)
        if (exists(e.outPath + "/" + n)) old = &e;
    next.push_back(old ? *old : fetchChannel(n, u));   // one that was never fetched is, also when it is not among NAMES
  }
  logMsg("unpacking " + std::to_string(all.size()) + " channels...");
  switchTo(profile, next);
}
}  // namespace

int runNixChannel(const Strs &pos) {
  if (E.ops.empty()) throw Error("no command specified");
  const Str &op = E.ops[0];
  Profile profile(channelsProfile);
  mkdirs(profilesDir);
  if (op == "--list") {
    if (!pos.empty()) throw Error("'--list' expects no arguments");
    for (auto &[n, u] : channels()) puts((n + " " + u).c_str());
    return 0;
  }
  if (op == "--list-generations") {
    if (!pos.empty()) throw Error("'--list-generations' expects no arguments");
    return profile.list(), 0;
  }
  PathLock lock(profile.path);
  if (op == "--rollback") {
    if (pos.size() > 1) throw Error("'--rollback' has at most one argument");
    return profile.rollback(pos.empty() ? std::nullopt : std::optional(number(pos[0]))), 0;
  }
  if (op == "--update") return updateChannels(profile, pos), 0;
  auto all = channels();
  if (op == "--add") {
    if (pos.empty() || pos.size() > 2) throw Error("'--add' requires one or two arguments");
    Str url = pos[0], name;
    while (endsWith(url, "/")) url.pop_back();
    if (pos.size() > 1) name = pos[1];
    else {
      name = baseName(url);
      for (auto *x : {"-unstable", "-stable"})
        if (endsWith(name, x)) name.resize(name.size() - strlen(x));
    }
    checkChannel(name, url);
    all[name] = url;
    return writeChannels(all), 0;
  }
  if (pos.size() != 1) throw Error("'--remove' requires one argument");
  if (all.erase(pos[0])) writeChannels(all);
  Elements left;
  bool found = false;
  for (auto &e : elements(installedIn(profile)))
    if (exists(e.outPath + "/" + pos[0])) found = true, logMsg("uninstalling '" + e.name + "'");
    else left.push_back(e);
  if (!found) warnMsg("selector '" + pos[0] + "' matched no installed derivations");
  switchTo(profile, left);
  return 0;
}

// --- the builders ---
namespace {
struct Tree {   // of links, below ROOT; the messages name it SHOWN
  Str root, shown;
  std::map<Str, int> priorities;   // of the links to files and directories
  static bool skipped(const Str &p) {
    for (auto *x : {"/propagated-build-inputs", "/nix-support", "/perllocal.pod", "/info/dir", "/log", "/manifest.nix", "/manifest.json"})
      if (endsWith(p, x)) return true;
    return false;
  }
  void add(const Str &from, const Str &to, int priority) {   // the lowest priorities come first
    for (auto &n : listDir(from)) {
      const Str src = from + "/" + n, rel = to + "/" + n, dst = root + rel;
      if (n[0] == '.' || skipped(src)) continue;
      struct stat st, old;
      if (stat(src.c_str(), &st) < 0) {
        warnMsg("skipping dangling symlink '" + shown + rel + "'");
        continue;
      }
      const bool there = lstat(dst.c_str(), &old) == 0, link = there && S_ISLNK(old.st_mode);
      if (S_ISDIR(st.st_mode)) {
        if (link) {   // the directory of one package becomes one of links
          const Str other = readLink(dst);
          if (!isDir(other)) throw Error("collision between '" + src + "' and non-directory '" + other + "'");
          const int p = priorities[rel];
          if (unlink(dst.c_str()) < 0 || mkdir(dst.c_str(), 0755) < 0) sysErr("creating '" + dst + "'");
          add(other, rel, p);
        }
        if (there) {
          add(src, rel, priority);
          continue;
        }
      } else if (link) {
        const int p = priorities[rel];
        if (p == priority) {
          throw Error("Unable to build profile. There is a conflict for the following files:\n         \"" + readLink(dst) + "\"\n         \"" + src +
                      "\"\n       Give one of them another priority ('nix-env --set-flag priority NUMBER NAME' for an installed package; the lowest wins)");
        }
        continue;   // the one that is there wins
      } else if (there) throw Error("collision between non-directory '" + src + "' and directory '" + shown + rel + "'");
      if (symlink(src.c_str(), dst.c_str()) < 0) sysErr("creating '" + dst + "'");
      priorities[rel] = priority;
    }
  }
};
}  // namespace

void buildEnvBuiltin(const Derivation &d, const Str &dest, const Str &shown) {
  struct Pkg {
    int priority;
    Str path;
    bool operator<(const Pkg &o) const { return std::tie(priority, path) < std::tie(o.priority, o.path); }
  };
  std::vector<Pkg> pkgs;
  auto w = words(d.get("derivations"));
  size_t i = 0;
  auto next = [&]() -> const Str & {
    if (i >= w.size()) throw Error("the list of packages of '" + shown + "' is not valid");
    return w[i++];
  };
  auto num = [&](const Str &s) {
    if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789", s[0] == '-' && s.size() > 1) != Str::npos)
      throw Error("a package's priority or number of outputs in the profile is not a number: '" + s + "'");
    return std::stoi(s);
  };
  while (i < w.size()) {
    const bool active = next() != "false";
    const int priority = num(next());
    for (int n = num(next()); n > 0; n--)
      if (const Str p = toStorePath(next()); active) pkgs.push_back({priority, p});
  }
  std::sort(pkgs.begin(), pkgs.end());
  if (mkdir(dest.c_str(), 0755) < 0) sysErr("creating '" + dest + "'");
  Tree tree{dest, shown, {}};
  StrSet done, later;
  auto add = [&](const Str &p, int priority) {
    if (!done.insert(p).second) return;
    if (isDir(p)) tree.add(p, "", priority);
    if (const Str f = p + "/nix-support/propagated-user-env-packages"; exists(f))
      for (auto &x : words(readFile(f)))
        if (const Str q = toStorePath(x); !done.count(q)) later.insert(q);
  };
  for (auto &p : pkgs) add(p.path, p.priority);
  int priority = 1000;   // what packages want installed with them loses against all others
  while (!later.empty())
    for (auto &p : std::exchange(later, {})) add(p, priority++);
  if (symlink(d.get("manifest").c_str(), (dest + "/manifest.nix").c_str()) < 0) sysErr("creating '" + dest + "/manifest.nix'");
}
void unpackChannelBuiltin(const Derivation &d, const Str &dest, const Str &tmp) {
  const Str name = d.get("channelName"), src = d.get("src");
  if (name.empty() || name[0] == '.' || name.find('/') != Str::npos) throw Error("'" + name + "' cannot be the name of a channel");
  unpackArchive(src, tmp, nullptr);
  const auto l = listDir(tmp);
  if (l.size() != 1) throw Error("channel tarball '" + src + "' contains " + (l.empty() ? "nothing" : "more than one file"));
  struct stat st;
  if (lstat((tmp + "/" + l[0]).c_str(), &st) < 0 || !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
    throw Error("channel tarball '" + src + "' contains neither a directory nor a file");
  chmod((tmp + "/" + l[0]).c_str(), st.st_mode | 0700);
  if (mkdir(dest.c_str(), 0755) < 0 || rename((tmp + "/" + l[0]).c_str(), (dest + "/" + name).c_str()) < 0) sysErr("creating '" + dest + "'");
}
