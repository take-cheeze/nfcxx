#include "old.hpp"

#include <sys/file.h>

#include <algorithm>

#include "build.hpp"
#include "shell.hpp"
#include "storecmd.hpp"

OldOpts O;

bool oldCommand(const Str &c) {
  static const StrSet all{"nix-build", "nix-instantiate", "nix-prefetch-url", "nix-collect-garbage", "nix-store"};
  return all.count(c);
}
bool oldFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val) {
  if (a.size() > 2 && startsWith(a, "-j")) return conf.set("max-jobs", a.substr(2)), true;
  if (command == "nix-store" && nixStoreFlag(a, val)) return true;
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
    if (is("--no-build-output", "-Q")) return true;   // no build output is shown without -L
  }
  if (build || gc)
    if (is("--dry-run")) return O.dryRun = true;
  if (inst) {
    if (is("--eval")) return O.eval = true;
    if (is("--strict")) return O.strict = true;
    if (is("--json")) return O.json = true;
    if (is("--raw")) return O.raw = true;
    if (is("--read-write-mode")) return O.readWrite = true;
    if (is("--find-file")) return O.findFile = true;
    if (is("--add-root")) return O.root = val(a), true;
    if (is("--indirect")) return true;   // all roots are
    if (is("--parse", "--xml")) throw Error("'nix-instantiate " + a + "' is not implemented in nfcxx nix");
  }
  if (fetch) {
    if (is("--type")) return O.hashType = val(a), true;
    if (is("--print-path")) return O.printPath = true;
    if (is("--unpack")) return O.unpack = true;
    if (is("--executable")) return O.executable = true;
    if (is("--name")) return O.name = val(a), true;
    if (is("--attr", "-A")) throw Error("'nix-prefetch-url --attr' is not implemented in nfcxx nix: give it the URL");
  }
  if (gc) {
    if (is("--delete-old", "-d")) return O.wipe = true;
    if (is("--delete-older-than")) return O.wipe = true, O.olderThan = val(a), true;
    if (is("--max-freed")) return O.maxFreed = val(a), true;
  }
  if (commonFlag(a)) return false;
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
  l.push_back(path.empty() ? "nixpkgs=flake:nixpkgs" : path);   // the registry's
  setenv("NIX_PATH", joinStr(":", l).c_str(), 1);
}

namespace {
struct Found {   // a derivation
  Str drv, output;
};
struct Evaluator {
  std::vector<std::pair<Str, Str>> texts;
  Attrs *args = nullptr;

  // V, called with the arguments of the command line when it is a function that takes a set
  Value *call(Value *v) {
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
  Value *select(Value *v, const Str &path) {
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

int evaluate(bool build, Strs pos, const std::vector<std::pair<Str, Str>> &args) {
  if (O.findFile) {
    for (auto &n : pos) {
      Value v;
      evalText("builtins.findFile builtins.nixPath " + quotedNix(n), absPath("."), v);
      puts(Str(v.sv()).c_str());
    }
    return 0;
  }
  Evaluator ev;
  ev.texts = args;
  if (pos.empty()) {
    if (O.exprs) throw Error("'--expr' needs an expression");
    pos = {"default.nix"};
    if (!exists("default.nix")) throw Error("no argument specified and no 'default.nix' file found in the working directory");
  }
  store.noDrvs = O.eval && !O.readWrite;
  std::vector<Found> found;
  for (auto &p : pos) {
    if (!O.eval && !O.exprs && startsWith(p, "/nix/store/") && endsWith(p, ".drv")) {
      if (!O.attrs.empty()) throw Error("'--attr' does not apply to the derivation '" + p + "'");
      auto &d = store.readDrv(p);
      found.push_back({p, d.outputs.count("out") ? "out" : d.outputs.begin()->first});
      continue;
    }
    auto *v = new Value;
    if (p == "-") evalText(readFile("/dev/stdin"), absPath("."), *v);
    else if (O.exprs) evalText(p, absPath("."), *v);
    else if (p.size() > 2 && p[0] == '<' && p.back() == '>')
      evalText("import (builtins.findFile builtins.nixPath " + quotedNix(p.substr(1, p.size() - 2)) + ")", absPath("."), *v);
    else if (p.find("://") != Str::npos || startsWith(p, "channel:") || startsWith(p, "flake:")) evalText("import " + urlFolder(p), absPath("."), *v);
    else if (!exists(p)) throw Error("path '" + absPath(p) + "' does not exist");
    else evalFile(absPath(p), *v);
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
    if (!O.root.empty()) {
      shown = absPath(O.root) + (n++ ? "-" + std::to_string(n) : "");
      store.addRoot(shown, f.drv);
    }
    puts((shown + (f.output == "out" ? "" : "!" + f.output)).c_str());
  }
  return 0;
}

int prefetchUrl(const Strs &pos) {
  if (pos.empty()) throw Error("you must specify a URL");
  if (pos.size() > 2) throw Error("too many arguments");
  if (startsWith(pos[0], "mirror://")) throw Error("'mirror://' URLs are not supported by nfcxx's nix-prefetch-url");
  S.name = O.name, S.hashType = O.hashType, S.unpack = O.unpack, S.executable = O.executable;
  if (pos.size() == 2) S.expectedHash = pos[1];
  auto [path, hash] = prefetchFile(pos[0]);
  if (!O.printPath) logMsg("path is '" + path + "'");
  puts((hash.algo == "md5" ? hash.hex() : hash.base32()).c_str());
  if (O.printPath) puts(path.c_str());
  return 0;
}
}  // namespace

int runOld(const Str &command, const Strs &pos, const std::vector<std::pair<Str, Str>> &args, int lockFd,
           const std::function<void(const Str &)> &wipe) {
  if (command == "nix-store") return runNixStore(pos, lockFd);
  if (command == "nix-collect-garbage") {
    if (!pos.empty()) throw Error("unexpected argument '" + pos[0] + "'");
    S.dryRun = O.dryRun;
    Strs gc{"gc"};
    if (!O.maxFreed.empty()) storeFlag("store", gc, "--max", [] { return O.maxFreed; });
    if (O.wipe) flock(lockFd, LOCK_SH), wipe(O.olderThan);
    return *storeCommand("store", gc, lockFd);
  }
  flock(lockFd, LOCK_SH);
  if (command == "nix-prefetch-url") return prefetchUrl(pos);
  return evaluate(command == "nix-build", pos, args);
}
