#include "old.hpp"

#include <sys/file.h>

#include <algorithm>

#include "build.hpp"
#include "profile.hpp"
#include "shell.hpp"
#include "storecmd.hpp"

OldOpts O;

bool oldCommand(const Str &c) {
  static const StrSet all{"nix-build", "nix-instantiate", "nix-prefetch-url", "nix-collect-garbage", "nix-store", "nix-hash", "nix-copy-closure",
                          "nix-env", "nix-channel"};
  return all.count(c);
}
// Settings are options of all old commands: "--NAME VALUE", or "--NAME" and "--no-NAME". Those that change nothing here are taken in silence,
// as in a nix.conf.
static bool settingFlag(const Str &a, const std::function<Str(const Str &)> &val) {
  static const StrSet values{"timeout", "max-silent-time", "max-build-log-size", "system-features", "sandbox-paths", "extra-platforms", "netrc-file",
                             "access-tokens", "flake-registry", "max-substitution-jobs", "http-connections", "connect-timeout", "download-attempts",
                             "stalled-download-timeout", "log-lines", "min-free", "max-free", "build-dir", "nix-path", "allowed-uris", "trusted-users",
                             "allowed-users", "build-users-group", "narinfo-cache-negative-ttl", "narinfo-cache-positive-ttl", "tarball-ttl",
                             "post-build-hook", "pre-build-hook", "max-call-depth", "user-agent-suffix", "ssl-cert-file"};
  static const StrSet flags{"keep-derivations", "keep-outputs", "keep-env-derivations", "substitute", "require-sigs", "warn-dirty", "accept-flake-config",
                            "allow-import-from-derivation", "pure-eval", "auto-optimise-store", "use-registries", "builders-use-substitutes",
                            "keep-build-log", "compress-build-log", "eval-cache", "http2", "fsync-metadata", "use-sqlite-wal", "keep-going", "keep-failed",
                            "fallback", "always-allow-substitutes", "trace-verbose", "trace-function-calls", "sandbox-fallback", "use-cgroups"};
  if (!startsWith(a, "--")) return false;
  const Str n = a.substr(2);
  if (n == "sandbox") return true;
  if (n == "no-sandbox") return warnMsg("'--no-sandbox' is ignored: nfcxx nix builds in a sandbox only"), true;
  if (n == "restrict-eval") throw Error("'--restrict-eval' is not supported by nfcxx nix");
  if (n == "no-restrict-eval") return true;
  if (values.count(startsWith(n, "extra-") && !values.count(n) ? n.substr(6) : n)) return conf.set(n, val(a)), true;
  if (n == "log-format") return val(a), true;
  if (flags.count(n)) return conf.set(n, "true"), true;
  if (startsWith(n, "no-") && flags.count(n.substr(3))) return conf.set(n.substr(3), "false"), true;
  return n == "readonly-mode";
}
bool oldFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val) {
  if (a.size() > 2 && startsWith(a, "-j")) return conf.set("max-jobs", a.substr(2)), true;
  if (command == "nix-store" && nixStoreFlag(a, val)) return true;
  if (command == "nix-env" || command == "nix-channel") return envFlag(command, a, val);
  const bool build = command == "nix-build", inst = command == "nix-instantiate", fetch = command == "nix-prefetch-url",
             gc = command == "nix-collect-garbage";
  auto is = [&](const char *x, const char *y = nullptr) { return a == x || (y && a == y); };
  if (build || inst) {
    if (is("--attr", "-A")) return O.attrs.push_back(val(a)), true;
    if (is("--expr", "-E")) return O.exprs = true;
    if (is("--include", "-I")) return O.include.push_back(val(a)), true;
    if (startsWith(a, "-I")) return O.include.push_back(a.substr(2)), true;
  }
  if (build) {
    if (is("--out-link", "-o")) return O.link = val(a), true;
    if (is("--no-out-link", "--no-link")) return O.noLink = true;
    if (is("--check")) return O.check = true;
    if (is("--add-drv-link", "--indirect")) return true;   // nothing in stock Nix either
    if (is("--drv-link")) return val(a), true;
    if (is("--run-env")) throw Error("'nix-build --run-env' is 'nix-shell'");
    if (is("--no-build-output", "-Q")) return true;   // no build output is shown without -L
  }
  if (build || inst || gc)
    if (is("--dry-run")) return O.dryRun = true;
  if (build || inst) {
    if (is("--repair")) return O.repair = true;
    if (is("--impure", "--pure-eval")) return O.pure = a == "--pure-eval", true;
    if (is("--arg-from-file", "--arg-from-stdin")) return false;
  }
  if (inst) {
    if (is("--eval", "--eval-only")) return O.eval = true;
    if (is("--parse", "--parse-only")) return O.parse = true;
    if (is("--xml")) return O.xml = true;
    if (is("--no-location")) return O.noLocation = true;
    if (is("--strict")) return O.strict = true;
    if (is("--json")) return O.json = true;
    if (is("--raw")) return O.raw = true;
    if (is("--read-write-mode")) return O.readWrite = true;
    if (is("--find-file")) return O.findFile = true;
    if (is("--add-root")) return O.root = val(a), true;
    if (is("--indirect")) return true;   // all roots are
  }
  if (fetch) {
    if (is("--type")) return O.hashType = val(a), true;
    if (is("--print-path")) return O.printPath = true;
    if (is("--unpack")) return O.unpack = true;
    if (is("--executable")) return O.executable = true;
    if (is("--name")) return O.name = val(a), true;
    if (is("--attr", "-A")) return O.attrs = {val(a)}, true;
    if (is("--include", "-I")) return O.include.push_back(val(a)), true;
    if (startsWith(a, "-I")) return O.include.push_back(a.substr(2)), true;
  }
  if (gc) {
    if (is("--delete-old", "-d")) return O.wipe = true;
    if (is("--delete-older-than")) return O.wipe = true, O.olderThan = val(a), true;
    if (is("--max-freed")) return O.maxFreed = val(a), true;
  }
  if (command == "nix-hash") {
    if (is("--flat")) return O.flat = true;
    if (is("--truncate")) return O.truncate = true;
    if (is("--type")) return O.hashType = val(a), O.typed = true;
    for (Str f : {"base16", "base32", "base64", "sri"}) {
      if (a == "--" + f) return O.format = f, true;
      if (a == "--to-" + f) return O.convert = f, true;
    }
  }
  if (command == "nix-copy-closure") {
    if (is("--to", "--from")) return O.from = a == "--from", true;
    if (is("--include-outputs")) return O.includeOutputs = true;
    if (is("--use-substitutes", "-s")) return O.substitute = true;
    if (is("--gzip")) return O.compress = true;
    if (is("--bzip2", "--xz")) return warnMsg("'" + a + "' is not implemented, falling back to gzip"), O.compress = true;
    if (is("--show-progress")) return warnMsg("'--show-progress' is not implemented"), true;
  }
  if (commonFlag(a)) return false;
  if (settingFlag(a, val)) return true;
  throw Error("unrecognised flag '" + a + "' of " + command);
}

Str quotedNix(const Str &s) {
  Str r;
  jsonQuote(r, s);
  return replaceAll(r, "$", "\\$");
}
Str urlFolder(const Str &url) { return "(builtins.findFile [ { prefix = \"x\"; path = " + quotedNix(url) + "; } ] \"x\")"; }
void setSearchPath(const Strs &include) {
  Str path = getEnv("NIX_PATH");
  Strs l = include;
  l.push_back(path.empty() ? channelsProfile + ":nixpkgs=flake:nixpkgs" : path);   // nix-channel's, or the registry's
  setenv("NIX_PATH", joinStr(":", l).c_str(), 1);
}

Value *AutoArgs::call(Value *v) {
  force(*v);
  if (v->tag() != tLambda || !v->lambda()->hasFormals) return v;
  if (!args) {
    AttrsBuilder b;
    for (auto &[n, e] : texts) evalText(e, absPath("."), b.add(n));
    Value a;
    b.into(a);
    args = a.at;
  }
  auto *f = v->lambda();
  AttrsBuilder b;
  if (f->ellipsis)
    for (auto *x : args->sorted()) b.add(x->name, x->v);
  else
    for (auto &x : f->formals)
      if (auto *a = args->find(x.name)) b.add(x.name, a->v);
  for (auto &x : f->formals)
    if (!x.def && !args->find(x.name)) throw Error("cannot evaluate a function that has an argument without a value ('" + symName(x.name) +
        "'): use '--arg' or '--argstr'");
  auto *a = new Value, *r = new Value;
  b.into(*a);
  callFn(*v, *a, *r);
  return call(r);
}
static Strs parts(const Str &path) {
  Strs r;
  for (size_t i = 0; i < path.size(); i++) {
    if (r.empty()) r.push_back("");
    if (path[i] == '.') r.push_back("");
    else if (path[i] == '"') {
      size_t e = path.find('"', i + 1);
      if (e == Str::npos) throw Error("missing closing quote in selection path '" + path + "'");
      r.back() += path.substr(i + 1, e - i - 1), i = e;
    } else r.back() += path[i];
  }
  return r;
}
Value *AutoArgs::select(Value *v, const Str &path) {
  for (auto &p : parts(path)) {
    v = call(v);
    const bool index = !p.empty() && p.size() < 10 && p.find_first_not_of("0123456789") == Str::npos;
    if (v->tag() == tList && index) {
      if (std::stoul(p) >= v->size()) throw Error("list index " + p + " in selection path '" + path + "' is out of range");
      v = v->l[std::stoul(p)];
    } else if (v->tag() != tAttrs) {
      throw Error("the expression selected by the selection path '" + path + "' should be " + (index ? "a list" : "a set") +
                  " but is " + typeName(*v));
    } else {
      auto *a = v->at->find(intern(p));
      if (!a) throw Error("attribute '" + p + "' in selection path '" + path + "' not found");
      v = a->v;
    }
  }
  force(*v);
  return v;
}
bool isUrl(const Str &p) { return p.find("://") != Str::npos || startsWith(p, "channel:") || startsWith(p, "flake:"); }
void evalSource(const Str &p, Value &v) {
  if (p == "-") evalText(readFile("/dev/stdin"), absPath("."), v);
  else if (p.size() > 2 && p[0] == '<' && p.back() == '>')
    evalText("import (builtins.findFile builtins.nixPath " + quotedNix(p.substr(1, p.size() - 2)) + ")", absPath("."), v);
  else if (isUrl(p)) evalText("import " + urlFolder(p), absPath("."), v);
  else if (!exists(p)) throw Error("path '" + absPath(p) + "' does not exist");
  else evalFile(absPath(p), v);
}

namespace {
struct Found {   // a derivation
  Str drv, output;
};
struct Evaluator : AutoArgs {
  bool one(Value &v, std::vector<Found> &to, std::set<const void *> &seen) {   // whether V is a derivation
    force(v);
    if (!isDerivation(v)) return false;
    if (!seen.insert(v.at).second) return true;
    auto text = [&](const char *n) -> std::optional<Str> {
      auto *a = v.at->find(intern(n));
      CtxSet c;
      return a ? std::optional(coerceStr(*a->v, c, a->pos)) : std::nullopt;
    };
    auto drv = text("drvPath");
    if (!drv) throw Error("derivation lacks attribute 'drvPath'");
    to.push_back({*drv, text("outputName").value_or("out")});
    return true;
  }
  void all(Value *v, std::vector<Found> &to, std::set<const void *> &seen) {
    v = call(v);
    if (one(*v, to, seen)) return;
    if (v->tag() == tAttrs) {
      for (auto *a : v->at->sorted()) {
        const Str &n = symName(a->name);
        auto plain = [](char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || c == '+'; };
        if ((!isalpha((unsigned char)n[0]) && n[0] != '_') || !std::all_of(n.begin(), n.end(), plain)) continue;   // as Nix does
        if (one(*a->v, to, seen) || a->v->tag() != tAttrs) continue;
        if (auto *r = a->v->at->find(intern("recurseForDerivations")); r && forceBool(*r->v, r->pos)) all(a->v, to, seen);
      }
    } else if (v->tag() == tList) {
      for (size_t i = 0; i < v->size(); i++)
        if (!one(*v->l[i], to, seen)) all(v->l[i], to, seen);
    } else throw Error("expression does not evaluate to a derivation (or a set or list of those)");
  }
};

Str printOld(Value &v, std::set<const void *> &seen) {   // what is not evaluated stays so
  switch (v.tag()) {
    case tAttrs: {
      if (!v.at->n) return "{ }";
      if (!seen.insert(v.at).second) return "«repeated»";
      Str r = "{ ";
      for (auto *a : v.at->sorted()) r += printName(symName(a->name)) + " = " + printOld(*a->v, seen) + "; ";
      return r + "}";
    }
    case tList: {
      if (!v.size()) return "[ ]";
      if (!seen.insert(v.l).second) return "«repeated»";
      Str r = "[ ";
      for (size_t i = 0; i < v.size(); i++) r += printOld(*v.l[i], seen) + " ";
      return r + "]";
    }
    case tLambda: return "<LAMBDA>";
    case tPrimOp: return "<PRIMOP>";
    case tPrimOpApp: return "<PRIMOP-APP>";
    default: return v.tag() <= tBlackhole ? "<CODE>" : printValue(v);
  }
}
void printEval(Value &v) {
  CtxSet c;
  if (O.raw) {
    Str s = coerceStr(v, c, 0);
    fwrite(s.data(), 1, s.size(), stdout);
  } else if (O.json) puts(toJson(v, c, 0).dump().c_str());
  else {
    if (O.strict) forceDeep(v);
    if (O.xml) return (void)fputs(toXmlText(v, c, 0, O.strict, !O.noLocation).c_str(), stdout);
    std::set<const void *> seen;
    puts(printOld(v, seen).c_str());
  }
}

int buildAll(const std::vector<Found> &found) {
  StrSet want;
  for (auto &f : found) {
    if (!store.readDrv(f.drv).outputs.count(f.output)) throw Error("derivation '" + f.drv + "' does not have an output '" + f.output + "'");
    want.insert(f.drv + "!" + f.output);
  }
  if (O.repair && !O.dryRun)
    for (auto &f : found)
      if (auto p = store.outputPath(f.drv, f.output); p && store.valid(*p)) repairPath(*p);
  realise(want, {O.dryRun, O.check});
  if (O.dryRun) return 0;
  std::map<Str, size_t> number;   // outputs of one derivation share it
  Strs outs;
  for (auto &f : found) {
    const Str out = store.builtPath(f.drv, f.output);
    const size_t n = number.emplace(f.drv, number.size() + 1).first->second;
    if (!O.noLink) store.addRoot(O.link + (n > 1 ? "-" + std::to_string(n) : "") + (f.output == "out" ? "" : "-" + f.output), out);
    outs.push_back(out);
  }
  for (auto &p : outs) puts(p.c_str());
  return 0;
}

Str searched(const Str &name) {   // what <NAME> is
  Value v;
  evalText("builtins.findFile builtins.nixPath " + quotedNix(name), absPath("."), v);
  return Str(v.sv());
}
bool angled(const Str &s) { return s.size() > 2 && s[0] == '<' && s.back() == '>'; }

int parseOnly(const Strs &pos) {
  for (auto &p : pos) {
    const Str dir = absPath("."), file = angled(p) ? searched(p.substr(1, p.size() - 2)) : absPath(p);
    if (p == "-") puts(showExpr(parseNix(readFile("/dev/stdin"), "", dir, baseStatic())).c_str());
    else if (O.exprs) puts(showExpr(parseNix(p, "", dir, baseStatic())).c_str());
    else {
      const Str f = locateFile(file);
      if (!exists(f)) throw Error("path '" + f + "' does not exist");
      puts(showExpr(parseNix(readFile(f), f, dirName(f), baseStatic())).c_str());
    }
  }
  return 0;
}
Value *fromArg(const Str &p) {
  auto *v = new Value;
  if (O.exprs && p != "-") evalText(p, absPath("."), *v);
  else evalSource(p, *v);
  return v;
}
int evaluate(bool build, Strs pos, const std::vector<std::pair<Str, Str>> &args) {
  if (O.findFile) {
    for (auto &n : pos) puts(searched(n).c_str());
    return 0;
  }
  Evaluator ev;
  ev.texts = args;
  if (pos.empty()) {
    if (O.exprs) throw Error("'--expr' needs an expression");
    pos = {"default.nix"};
    if (!exists("default.nix")) throw Error("no argument specified and no 'default.nix' file found in the working directory");
  }
  if (O.parse) return parseOnly(pos);
  store.noDrvs = (O.eval && !O.readWrite) || (!build && O.dryRun);
  std::vector<Found> found;
  for (auto &p : pos) {
    if (!O.eval && !O.exprs && startsWith(p, "/nix/store/") && endsWith(p, ".drv")) {
      if (!O.attrs.empty()) throw Error("'--attr' does not apply to the derivation '" + p + "'");
      auto &d = store.readDrv(p);
      found.push_back({p, d.outputs.count("out") ? "out" : d.outputs.begin()->first});
      continue;
    }
    Value *v = fromArg(p);
    for (auto &a : O.attrs.empty() ? Strs{""} : O.attrs) {
      Value *x = ev.select(v, a);
      if (O.eval) {
        printEval(*(args.empty() ? x : ev.call(x)));
        continue;
      }
      std::set<const void *> seen;
      ev.all(x, found, seen);
    }
  }
  if (O.eval) return 0;
  if (build) return buildAll(found);
  if (O.root.empty() && !found.empty()) warnMsg("you did not specify '--add-root'; the result might be removed by the garbage collector");
  size_t n = 0;
  for (auto &f : found) {
    Str shown = f.drv;
    if (!O.root.empty() && !O.dryRun) {
      shown = absPath(O.root) + (n++ ? "-" + std::to_string(n) : "");
      store.addRoot(shown, f.drv);
    }
    puts((shown + (f.output == "out" ? "" : "!" + f.output)).c_str());
  }
  return 0;
}

// the places of mirror://NAME/FILE, by the list of nixpkgs; other URLs as they are
Strs mirrored(const Str &url) {
  if (!startsWith(url, "mirror://")) return {url};
  const size_t e = url.find('/', 9);
  if (e == Str::npos) throw Error("invalid mirror URL '" + url + "'");
  const Str name = url.substr(9, e - 9);
  Value v;
  evalFile(searched("nixpkgs/pkgs/build-support/fetchurl/mirrors.nix"), v);
  auto *a = forceAttrs(v, 0)->find(intern(name));
  if (!a) throw Error("unknown mirror name '" + name + "'");
  forceList(*a->v, a->pos);
  Strs r;
  for (size_t i = 0; i < a->v->size(); i++) {
    const Str base = forceStrNoCtx(*a->v->l[i], a->pos);
    r.push_back(base + (endsWith(base, "/") ? "" : "/") + url.substr(e + 1));
  }
  if (r.empty()) throw Error("mirror URL '" + url + "' did not expand to anything");
  return r;
}
int prefetchUrl(const Strs &pos, const std::vector<std::pair<Str, Str>> &args) {
  if (pos.empty() && O.attrs.empty()) throw Error("you must specify a URL");
  if (pos.size() > 2) throw Error("too many arguments");
  Str url = pos.empty() ? "" : pos[0];
  if (!O.attrs.empty()) {   // of a call of fetchurl, in a file
    Evaluator ev;
    ev.texts = args;
    Value *v = ev.call(ev.select(fromArg(pos.empty() ? "." : pos[0]), O.attrs[0]));
    auto *all = forceAttrs(*v, 0);
    auto *urls = all->find(intern("urls"));
    if (!urls) throw Error("attribute 'urls' missing");
    forceList(*urls->v, urls->pos);
    if (!urls->v->size()) throw Error("'urls' list is empty");
    url = forceStrNoCtx(*urls->v->l[0], urls->pos);
    if (auto *m = all->find(intern("outputHashMode"))) O.unpack |= forceStrNoCtx(*m->v, m->pos) == "recursive";
    else warnMsg("this does not look like a fetchurl call");
  }
  S.name = O.name, S.hashType = O.hashType, S.unpack = O.unpack, S.executable = O.executable;
  if (pos.size() == 2) S.expectedHash = pos[1];
  const Strs from = mirrored(url);
  for (size_t i = 0;; i++) try {
      auto [path, hash] = prefetchFile(from[i]);
      if (!O.printPath) logMsg("path is '" + path + "'");
      puts((hash.algo == "md5" ? hash.hex() : hash.base32()).c_str());
      if (O.printPath) puts(path.c_str());
      return 0;
    } catch (Error &e) {
      if (i + 1 == from.size()) throw;
      warnMsg(Str(e.what()) + "; trying the next mirror");
    }
}

int hashCommand(const Strs &pos) {
  auto text = [](const Hash &h, const Str &f) { return f == "sri" ? h.sri() : f == "base64" ? h.base64() : f == "base32" ? h.base32() : h.hex(); };
  for (auto &p : pos) {
    if (!O.convert.empty()) {
      puts(text(parseHash(p, O.typed ? O.hashType : ""), O.convert).c_str());
      continue;
    }
    const Str algo = O.typed ? O.hashType : "md5";
    Hash h = hashPathBy(O.flat ? "flat" : "nar", algo, absPath(p));
    // cut to 20 bytes: no longer a hash that its name describes, so it is written here
    if (O.truncate && h.bytes.size() > 20) h.bytes = folded(h);
    puts(text(h, O.format).c_str());
  }
  return 0;
}

int copyClosure(const Strs &pos) {
  if (pos.empty()) throw Error("you must specify a host name");
  const Str &host = pos[0];
  if (host.empty() || host[0] == '-' || host.find("://") != Str::npos || host.find('?') != Str::npos) throw Error("'" + host + "' is not the name of a host");
  if (O.from && O.includeOutputs) throw Error("'--include-outputs' is only possible with '--to'");
  if (O.from && O.substitute) throw Error("'--use-substitutes' is only possible with '--to'");
  StrSet paths;
  for (size_t i = 1; i < pos.size(); i++) paths.insert(storePathOf(pos[i]));
  if (!O.from) {
    for (auto &p : paths) validInfo(p);
    paths = store.closure(paths);
    if (O.includeOutputs) paths = withOutputs(paths);
  }
  installablePaths = [&](const Strs &, bool, bool, bool) { return paths; };
  (O.from ? S.from : S.to) = "ssh://" + host + (O.compress ? "?compress=true" : "");
  S.noCheckSigs = true, S.substituteThere = O.substitute;   // as in Nix: who logs in there is trusted
  return paths.empty() ? 0 : cmdCopy({});
}
}  // namespace

int runOld(const Str &command, const Strs &pos, const std::vector<std::pair<Str, Str>> &args, int lockFd) {
  if (command == "nix-store") return runNixStore(pos, lockFd);
  if (command == "nix-collect-garbage") {
    if (!pos.empty()) throw Error("unexpected argument '" + pos[0] + "'");
    S.dryRun = O.dryRun;
    Strs gc{"gc"};
    if (!O.maxFreed.empty()) storeFlag("store", gc, "--max", [] { return O.maxFreed; });
    if (O.wipe) {
      flock(lockFd, LOCK_SH);
      for (auto &p : allProfiles()) {
        if (p.generations().size() > 1) logMsg("removing old generations of profile '" + p.path + "'");
        PathLock lock(p.path);
        p.remove({O.olderThan.empty() ? "old" : O.olderThan}, O.dryRun);
      }
    }
    return *storeCommand("store", gc, lockFd);
  }
  flock(lockFd, LOCK_SH);
  if (command == "nix-prefetch-url") return prefetchUrl(pos, args);
  if (command == "nix-hash") return hashCommand(pos);
  if (command == "nix-copy-closure") return copyClosure(pos);
  if (command == "nix-env") return runNixEnv(pos, args);
  if (command == "nix-channel") return runNixChannel(pos);
  return evaluate(command == "nix-build", pos, args);
}
