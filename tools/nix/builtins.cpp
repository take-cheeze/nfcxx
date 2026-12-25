// The builtins that know the store, and what files they may read; those of the language itself are in lib/ast/nix/nfcast_nix_lib.cpp.
// docs/notes/nix.md lists what is missing. derivationStrict is the one whose every byte matters: the text it
// writes is what store paths are hashed from.
#include <sys/stat.h>

#include <algorithm>
#include <ctime>
#include <unordered_map>

#include "eval.hpp"
#include "profile.hpp"

std::function<void(const StrSet &)> buildPaths;

#define ARGS [[maybe_unused]] Value **a, [[maybe_unused]] Pos p, [[maybe_unused]] Value &o

static const Str derivationNix = R"(args@{ outputs ? [ "out" ], ... }:
let
  strict = derivationStrict args;
  common = args // builtins.listToAttrs byName // { all = map (x: x.value) byName; drvAttrs = args; };
  byName = map (outputName: {
    name = outputName;
    value = common // {
      outPath = builtins.getAttr outputName strict;
      drvPath = strict.drvPath;
      type = "derivation";
      inherit outputName;
    };
  }) outputs;
in (builtins.head byName).value
)";
static const Str fetchurlNix = R"({ system ? "", url, hash ? "", md5 ? "", sha1 ? "", sha256 ? "", sha512 ? ""
, outputHash ? if hash != "" then hash else if sha512 != "" then sha512 else if sha1 != "" then sha1 else if md5 != "" then md5 else sha256
, outputHashAlgo ? if hash != "" then "" else if sha512 != "" then "sha512" else if sha1 != "" then "sha1" else if md5 != "" then "md5" else "sha256"
, executable ? false, unpack ? false, name ? baseNameOf (toString url), impure ? false }:
derivation ({
  builder = "builtin:fetchurl";
  outputHashMode = if unpack || executable then "recursive" else "flat";
  inherit name url executable unpack;
  system = "builtin";
  preferLocalBuild = true;
  impureEnvVars = [ "http_proxy" "https_proxy" "ftp_proxy" "all_proxy" "no_proxy" ];
  urls = [ url ];
} // (if impure then { __impure = true; } else { inherit outputHashAlgo outputHash; }))
)";
const Str *virtualFile(const Str &p) { return p == "/__corepkgs__/fetchurl.nix" ? &fetchurlNix : nullptr; }

Str realiseCtx(const CtxSet &ctx, Str s) {
  StrSet want;
  for (auto &e : ctx) {
    Str d, out;
    char k;
    parseDrvCtx(e, d, out, k);
    if (k == 'b') want.insert(d + "!" + out);
    else if (!store.valid(d)) want.insert(d);
  }
  bool any = false;
  for (auto &w : want) any |= w.find('!') != Str::npos;
  if (want.empty()) return s;
  if (any && !conf.allowIfd) throw EvalError("cannot build '" + *want.begin() + "' during evaluation because the option 'allow-import-from-derivation' is disabled");
  if (any && conf.on("trace-import-from-derivation"))
    for (auto &w : want)
      if (size_t e = w.rfind('!'); e != Str::npos) warnMsg("built '" + w.substr(0, e) + "^" + w.substr(e + 1) + "' during evaluation due to an import from derivation");
  buildPaths(want);
  for (auto &w : want)
    if (size_t e = w.rfind('!'); e != Str::npos && s.find('/') != Str::npos) {
      Str d = w.substr(0, e), o = w.substr(e + 1);
      if (d.find('!') != Str::npos || store.readDrv(d).outputs.at(o).path.empty())
        s = replaceAll(s, upstreamPlaceholder(d, o), store.builtPath(d, o));
    }
  return s;
}

// restrict-eval: only what the search path and allowed-uris name can be read, and the store
static Strs allowedPaths;
void allowPath(const Str &p) {
  for (char *real = realpath(p.c_str(), nullptr); real; free(real), real = nullptr) allowedPaths.push_back(real);
  allowedPaths.push_back(p);
}
static bool allowed(const Str &p) {
  if (inStore(p) || p == storeDir) return true;
  return std::any_of(allowedPaths.begin(), allowedPaths.end(), [&](auto &a) { return p == a || startsWith(p, a == "/" ? a : a + "/"); });
}
bool mayRead(const Str &p) {
  if (virtualFile(p)) return true;
  if (conf.pure) return inStore(p) || p == storeDir;
  if (!conf.on("restrict-eval")) return true;
  if (!allowed(p)) return false;
  char *real = realpath(p.c_str(), nullptr);   // a link may not lead out
  const bool r = !real || allowed(real);
  free(real);
  return r;
}
void checkUri(const Str &uri) {
  if (conf.pure || !conf.on("restrict-eval")) return;
  for (auto &a : conf.items("allowed-uris"))
    if (uri == a || (!a.empty() && startsWith(uri, a) && (a.back() == '/' || a.find(':') == a.size() - 1 || uri[a.size()] == '/'))) return;
  if (startsWith(uri, "/")) return checkAccess(canonPath(uri));
  if (startsWith(uri, "file://")) return checkAccess(canonPath(percentDecode(uri.substr(7, uri.find_first_of("?#") - 7))));
  throw EvalError("access to URI '" + uri + "' is forbidden in restricted mode");
}
void checkAccess(const Str &p) {
  if (mayRead(p)) return;
  if (!conf.pure) throw EvalError("access to absolute path '" + p + "' is forbidden in restricted mode");
  throw EvalError("access to absolute path '" + p + "' is forbidden in pure evaluation mode (use '--impure' to override)");
}
Str copyToStore(const Str &p) {
  static std::unordered_map<Str, Str> cache;
  auto it = cache.find(p);
  if (it != cache.end()) return it->second;
  if (endsWith(p, ".drv")) throw EvalError("file names are not allowed to end in '.drv'");
  Str r;
  if (auto *f = virtualFile(p)) {
    TmpDir t;
    writeFile(t.path + "/x", *f);
    r = store.addPath(baseName(p), t.path + "/x");
  } else {
    checkAccess(p);
    if (!exists(p)) throw EvalError("path '" + p + "' does not exist");
    r = store.addPath(baseName(p), p);
  }
  return cache[p] = r;
}

// --- what the interpreter asks for ---
namespace {
struct NixHost : Host {
  void log(const Str &line) override { logMsg(line); }
  bool on(const char *setting) override {
    const std::string_view n = setting;
    return n == "pure-eval" ? conf.pure : n == "show-trace" ? conf.showTrace : n == "parse-toml-timestamps" ? conf.feature(setting) : conf.on(setting);
  }
  Str text(const char *setting) override { return conf.text(setting); }
  bool mayRead(const Str &p) override { return ::mayRead(p); }
  void checkAccess(const Str &p) override { ::checkAccess(p); }
  const Str *virtualFile(const Str &p) override { return ::virtualFile(p); }
  Str copyPath(const Str &p) override { return copyToStore(p); }
  Str realise(const CtxSet &ctx, Str s) override { return realiseCtx(ctx, s); }
  void fileContext(const Str &f, const Str &s, CtxSet &r) override {
    if (inStore(f)) {
      Str sp = f.substr(0, f.find('/', 11));
      if (isStorePath(sp))
        if (auto i = store.query(sp))
          for (auto &x : i->refs)
            if (s.find(x.substr(11, 32)) != Str::npos) r.insert(x);
    }
  }
  void stopped(EvalError *e, const Str &why) override { debugStop(e, why); }
};
}  // namespace
State &nixState() {
  static State &s = *new State(*new NixHost);   // never freed: the process ends with it
  return s;
}
void watchCalls() {
  State &s = nixState();
  s.maxDepth = (int)std::min<uint64_t>(conf.num("max-call-depth"), INT32_MAX);
  const Str p = conf.text("eval-profiler");
  if (p != "disabled" && p != "flamegraph") throw Error("setting 'eval-profiler' has invalid value '" + p + "'");
  s.watch(conf.on("trace-function-calls"), p == "flamegraph" ? std::max<uint64_t>(1, conf.num("eval-profiler-frequency")) : 0);
}
void profileDone() {
  if (conf.text("eval-profiler") != "flamegraph") return;
  Str r;
  for (auto &[s, n] : nixState().samples()) r += s + " " + std::to_string(n) + "\n";
  writeFile(absPath(conf.text("eval-profile-file")), r);
}

// --- derivationStrict ---
static void derivationStrict(ARGS) {
  Attrs *at = forceAttrs(*a[0], p);
  const Attr *na = needAttr(at, kName, p);
  Str name;
  try {
    name = forceStrNoCtx(*na->v, na->pos);
  } catch (EvalError &x) {
    x.trace.push_back("while evaluating the `name` attribute passed to builtins.derivationStrict");
    throw;
  }
  auto flag = [&](const char *n) {
    auto *x = at->find(intern(n));
    return x && forceBool(*x->v, x->pos);
  };
  try {
    bool ignoreNulls = flag("__ignoreNulls"), structured = flag("__structuredAttrs");
    Derivation d;
    d.name = name;
    CtxSet ctx;
    Json js = Json::object();
    std::optional<Str> outHash;
    Str outAlgo, outMode;
    bool contentAddressed = false, impure = false;
    StrSet outputs{"out"};
    auto setMode = [&](const Str &m) {
      if (m == "text") needFeature("dynamic-derivations", "text-hashed derivation '" + name + "', outputHashMode = \"text\"");
      else if (m == "git") needFeature("git-hashing");
      else if (m != "" && m != "flat" && m != "recursive" && m != "nar") throw EvalError("invalid value '" + m + "' for 'outputHashMode' attribute");
      outMode = m;
    };
    auto setOutputs = [&](const Strs &l) {
      outputs.clear();
      for (auto &x : l) {
        if (x == "drvPath") throw EvalError("invalid derivation output name 'drvPath'");
        if (!outputs.insert(x).second) throw EvalError("duplicate derivation output '" + x + "'");
      }
      if (outputs.empty()) throw EvalError("derivation cannot have an empty set of outputs");
    };
    for (auto *i : at->sorted()) {
      const Str &k = symName(i->name);
      if (k == "__ignoreNulls") continue;
      try {
        if (ignoreNulls) {
          force(*i->v, i->pos);
          if (i->v->tag() == tNull) continue;
        }
        if (k == "__contentAddressed" || k == "__impure") {   // neither is in the environment, whatever it says
          if (!forceBool(*i->v, i->pos)) continue;
          needFeature(k == "__impure" ? "impure-derivations" : "ca-derivations");
          (k == "__impure" ? impure : contentAddressed) = true;
        }
        else if (k == "args") {
          forceList(*i->v, i->pos);
          for (size_t n = 0; n < i->v->size(); n++) d.args.push_back(coerceStr(*i->v->l[n], ctx, i->pos, true));
        } else if (structured) {
          if (k == "__structuredAttrs") continue;
          js.o[k] = toJson(*i->v, ctx, i->pos);
          if (k == "builder") d.builder = Str(forceStr(*i->v, ctx, i->pos));
          else if (k == "system") d.system = forceStrNoCtx(*i->v, i->pos);
          else if (k == "outputHash") outHash = forceStrNoCtx(*i->v, i->pos);
          else if (k == "outputHashAlgo") outAlgo = forceStrNoCtx(*i->v, i->pos);
          else if (k == "outputHashMode") setMode(forceStrNoCtx(*i->v, i->pos));
          else if (k == "outputs") {
            forceList(*i->v, i->pos);
            Strs l;
            for (size_t n = 0; n < i->v->size(); n++) l.push_back(forceStrNoCtx(*i->v->l[n], i->pos));
            setOutputs(l);
          }
        } else {
          Str s = coerceStr(*i->v, ctx, i->pos, true);
          if (k == "builder") d.builder = s;
          else if (k == "system") d.system = s;
          else if (k == "outputHash") outHash = s;
          else if (k == "outputHashAlgo") outAlgo = s;
          else if (k == "outputHashMode") setMode(s);
          else if (k == "outputs") setOutputs(words(s));
          d.env[k] = s;
        }
      } catch (EvalError &x) {
        x.trace.push_back("while evaluating attribute '" + k + "' of derivation '" + name + "'");
        throw;
      } catch (Error &x) {
        throw EvalError(Str(x.what()) + "\n       … while evaluating attribute '" + k + "' of derivation '" + name + "'", i->pos);
      }
    }
    if (structured) d.env["__json"] = js.dump();
    for (auto &e : ctx) {
      Str drv, out;
      char k;
      parseDrvCtx(e, drv, out, k);
      if (k == 'p') d.inputSrcs.insert(drv);
      else if (k == 'b') d.inputDrvs[drv].insert(out);
      else
        for (auto &r : store.closure({drv})) {
          d.inputSrcs.insert(r);
          if (endsWith(r, ".drv"))
            for (auto &[id, x] : store.readDrv(r).outputs) d.inputDrvs[r].insert(id);
        }
    }
    if (d.builder.empty()) throw EvalError("required attribute 'builder' missing", p);
    if (d.system.empty()) throw EvalError("required attribute 'system' missing", p);
    if (endsWith(name, ".drv") && !(outMode == "text" && outputs == StrSet{"out"}))
      throw EvalError("derivation names are allowed to end in '.drv' only if they produce a single derivation file", p);
    checkName(name);
    if (outHash) {
      if (outputs != StrSet{"out"}) throw EvalError("multiple outputs are not supported in fixed-output derivations", p);
      const Str method = outMode.empty() ? "flat" : outMode == "recursive" ? "nar" : outMode;
      Hash h = parseHashAllowEmpty(*outHash, outAlgo);
      DrvOutput x{makeCaPath(method, h, name, {}, false), (method == "nar" ? "r:" : method == "flat" ? "" : method + ":") + h.algo, h.hex()};
      d.env["out"] = x.path;
      d.outputs["out"] = x;
    } else if (contentAddressed || impure) {
      if (contentAddressed && impure) throw EvalError("derivation cannot be both content-addressed and impure", p);
      const Str algo = outAlgo.empty() ? "sha256" : outAlgo;
      hashSize(algo);   // throws when there is no such one
      for (auto &x : outputs) {
        d.outputs[x] = {"", (outMode == "flat" ? "" : outMode == "text" || outMode == "git" ? outMode + ":" : "r:") + algo, impure ? "impure" : ""};
        d.env[x] = placeholder(x);
      }
    } else {
      for (auto &x : outputs) d.outputs[x] = {};
      store.fillOutputs(d);
    }
    Str drv = store.addDerivation(d);
    AttrsBuilder b;
    b.add("drvPath").mkStr(drv, CtxSet{"=" + drv});
    for (auto &[k, x] : d.outputs) b.add(k).mkStr(x.path.empty() ? upstreamPlaceholder(drv, k) : x.path, CtxSet{"!" + k + "!" + drv});
    b.into(o);
  } catch (EvalError &x) {
    x.trace.push_back("while evaluating derivation '" + name + "' at " + posStr(na->pos));
    throw;
  }
}

static void addPathTo(const Str &path, const Str &name, Value *filter, bool rec, const std::optional<Hash> &want, Value &o, Pos p) {
  Str r;
  if (want) {
    r = makeFixedPath(rec, *want, name);
    if (store.valid(r)) return o.mkStr(r, CtxSet{r});
  }
  checkAccess(path);
  if (!exists(path)) throw EvalError("path '" + path + "' does not exist", p);
  Str real = path;
  struct stat st;
  if (lstat(real.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) real = locateFile(real);
  PathFilter f;
  if (filter)
    f = [&](const Str &q, const char *type) {
      Value x, y, r1;
      x.mkStr(q), y.mkStr(type);
      Value *xy[2] = {new Value(x), new Value(y)};
      callFn(*filter, 2, xy, r1, p);
      return forceBool(r1, p);
    };
  // the filter runs once for each file, in the order of the archive: the answers are kept for the copy
  std::unordered_map<Str, bool> memo;
  PathFilter once;
  if (f)
    once = [&](const Str &q, const char *type) {
      auto it = memo.find(q);
      if (it == memo.end()) it = memo.emplace(q, f(q, type)).first;
      return it->second;
    };
  Str got = store.addPath(name, real, rec, "sha256", once);
  if (want && got != r) throw EvalError("store path mismatch in (possibly filtered) path added from '" + path + "'", p);
  o.mkStr(got, CtxSet{got});
}


Str searchPathUrl(const Str &url);
static void findFile(Value **a, Pos p, Value &o) {
  forceList(*a[0], p);
  Str n = Str(forceStr(*a[1], p));
  for (size_t i = 0; i < a[0]->size(); i++) {
    Attrs *e = forceAttrs(*a[0]->l[i], p);
    Str pre;
    if (auto *x = e->find(intern("prefix"))) pre = Str(forceStr(*x->v, p));
    CtxSet c;
    const Attr *pa = needAttr(e, "path", p);
    Str path = coerceStr(*pa->v, c, p, false, false);
    Str suffix;
    if (pre.empty()) suffix = "/" + n;
    else if (n == pre) suffix = "";
    else if (startsWith(n, pre + "/")) suffix = n.substr(pre.size());
    else continue;
    if (path.find(':') != Str::npos) path = searchPathUrl(path);
    Str r = canonPath(path + suffix);
    if (char *real = realpath(r.c_str(), nullptr)) {   // without symbolic links, as a channel's would be
      o.mkPath(real);
      return free(real);
    }
  }
  if (startsWith(n, "nix/") && virtualFile("/__corepkgs__" + n.substr(3))) return o.mkPath("/__corepkgs__" + n.substr(3));
  throw CatchableError(conf.pure ? "cannot look up '<" + n + ">' in pure evaluation mode (use '--impure' to override)"
                                 : "file '" + n + "' was not found in the Nix search path (add it using $NIX_PATH)", p);
}

void registerFetchers(AttrsBuilder &b);
void registerClosure(AttrsBuilder &b);

void makeBuiltins() {
  AttrsBuilder b;
  auto def = [&](const char *n, int ar, auto fn) { addPrimOp(b, n, ar, fn); };
  b.add("nixVersion").mkStr("2.34.6");
  b.add("storeDir").mkStr(storeDir);
  if (!conf.pure) {
    b.add("currentTime").mkInt(time(nullptr));
    b.add("currentSystem").mkStr(conf.text("eval-system").empty() ? conf.system : conf.text("eval-system"));
  }
  {
    Strs l;
    if (!conf.pure) {
      l = conf.include;
      for (auto &x : conf.nixPath.value_or(Strs{channelsProfile})) l.push_back(x);
    }
    std::vector<Value *> v;
    for (auto &e : l) {
      if (e.empty()) continue;
      size_t q = e.find('=');
      Str pre = q == Str::npos ? "" : e.substr(0, q), path = q == Str::npos ? e : e.substr(q + 1);
      bool url = path.find(':') != Str::npos;   // fetched when it is looked at
      if (!url && !exists(absPath(path))) continue;
      if (!url) allowPath(absPath(path));
      AttrsBuilder x;
      x.add("prefix").mkStr(pre);
      x.add("path").mkStr(url ? path : absPath(path));
      x.into(*v.emplace_back(newValue()));
    }
    Value **r = allocList(v.size());
    std::copy(v.begin(), v.end(), r);
    b.add("nixPath").mkList(r, v.size());
  }

  def("hashString", 2, [](ARGS) {
    Str al = forceStrNoCtx(*a[0], p);
    CtxSet c;
    o.mkStr(hashString(al, forceStr(*a[1], c, p)).hex());
  });
  def("hashFile", 2, [](ARGS) {
    Str al = forceStrNoCtx(*a[0], p);
    CtxSet c;
    Str f = coercePath(*a[1], c, p);
    checkAccess(f);
    o.mkStr(hashFile(al, f).hex());
  });
  def("convertHash", 1, [](ARGS) {
    Attrs *at = forceAttrs(*a[0], p);
    Str h = forceStrNoCtx(*needAttr(at, "hash", p)->v, p), f = forceStrNoCtx(*needAttr(at, "toHashFormat", p)->v, p), al;
    if (auto *x = at->find(intern("hashAlgo"))) al = forceStrNoCtx(*x->v, p);
    Hash r = parseHash(h, al);
    if (f == "base16") o.mkStr(r.hex());
    else if (f == "nix32" || f == "base32") o.mkStr(r.base32());
    else if (f == "base64") o.mkStr(r.base64());
    else if (f == "sri") o.mkStr(r.sri());
    else throw EvalError("unknown hash format '" + f + "', expect 'base16', 'base32', 'base64', or 'sri'", p);
  });
  def("placeholder", 1, [](ARGS) { o.mkStr(placeholder(forceStrNoCtx(*a[0], p))); });
  if (conf.features.count("dynamic-derivations"))
    def("outputOf", 2, [](ARGS) {   // an output of the derivation that a string names, which may itself be an output
      CtxSet c;
      Str s = Str(forceStr(*a[0], c, p)), out = forceStrNoCtx(*a[1], p), ref, o1;
      if (c.size() != 1) throw EvalError("string '" + s + "' has " +
          (c.empty() ? "no context" : std::to_string(c.size()) + " entries in its context") +
          ", but builtins.outputOf needs one: the derivation", p);
      char k;
      parseDrvCtx(*c.begin(), ref, o1, k);
      if (k == 'd') throw EvalError("string '" + s + "' has a context which refers to a complete source and binary closure."
          " This is not supported at this time", p);
      Str is = ref;
      bool known = false;
      if (k == 'b') {
        known = ref.find('!') == Str::npos && !store.readDrv(ref).outputs.at(o1).path.empty();
        is = known ? store.readDrv(ref).outputs.at(o1).path : upstreamPlaceholder(ref, o1), ref += "!" + o1;
      }
      if (is != s) throw EvalError("string '" + s + "' is not what its context stands for: '" + is + "'", p);
      if (k == 'p' && !endsWith(ref, ".drv")) throw EvalError("path '" + ref + "' is not a derivation", p);
      Str path;
      if (k == 'p') {
        auto &outs = store.readDrv(ref).outputs;
        if (!outs.count(out)) throw EvalError("derivation '" + ref + "' does not have output '" + out + "'", p);
        path = outs.at(out).path;
      }
      o.mkStr(path.empty() ? upstreamPlaceholder(ref, out) : path, CtxSet{outputCtx(ref, out)});
    });
  def("appendContext", 2, [](ARGS) {
    CtxSet c;
    auto s = forceStr(*a[0], c, p);
    Attrs *at = forceAttrs(*a[1], p);
    for (auto *x : at->sorted()) {
      Str k = symName(x->name);
      if (!isStorePath(k)) throw EvalError("context key '" + k + "' is not a store path", x->pos);
      Attrs *i = forceAttrs(*x->v, x->pos);
      if (auto *y = i->find(intern("path")); y && forceBool(*y->v, y->pos)) c.insert(k);
      if (auto *y = i->find(intern("allOutputs")); y && forceBool(*y->v, y->pos)) {
        if (!endsWith(k, ".drv")) throw EvalError("tried to add all-outputs context of " + k + ", which is not a derivation, to a string", x->pos);
        c.insert("=" + k);
      }
      if (auto *y = i->find(intern("outputs"))) {
        forceList(*y->v, y->pos);
        if (y->v->size() && !endsWith(k, ".drv")) throw EvalError("tried to add derivation output context of " + k + ", which is not a derivation, to a string", x->pos);
        for (size_t n = 0; n < y->v->size(); n++) c.insert("!" + forceStrNoCtx(*y->v->l[n], y->pos) + "!" + k);
      }
    }
    o.mkStr(s, c);
  });

  // --- files ---
  def("findFile", 2, findFile);
  def("toFile", 2, [](ARGS) {
    CtxSet c;
    Str n = forceStrNoCtx(*a[0], p), s = Str(forceStr(*a[1], c, p));
    StrSet refs;
    for (auto &e : c) {
      if (e[0] == '!' || e[0] == '=')
        throw EvalError("files created by builtins.toFile may not reference derivations, but '" + n + "' references " + e, p);
      refs.insert(e);
    }
    Str r = store.addText(n, s, refs);
    o.mkStr(r, CtxSet{r});
  });
  def("storePath", 1, [](ARGS) {
    if (conf.pure) throw EvalError("'builtins.storePath' is not allowed in pure evaluation mode", p);
    CtxSet c;
    Str s = coercePath(*a[0], c, p);
    if (!inStore(s)) throw EvalError("path '" + s + "' is not in the Nix store", p);
    Str sp = toStorePath(s);
    if (!store.valid(sp)) buildPaths({sp});
    c.insert(sp);
    o.mkStr(s, c);
  });
  def("filterSource", 2, [](ARGS) {
    CtxSet c;
    Str f = coercePath(*a[1], c, p);
    forceFn(*a[0], p);
    addPathTo(f, baseName(f), a[0], true, {}, o, p);
  });
  def("path", 1, [](ARGS) {
    Str path, name;
    Value *filter = nullptr;
    bool rec = true;
    std::optional<Hash> want;
    for (auto *x : forceAttrs(*a[0], p)->sorted()) {
      auto &k = symName(x->name);
      CtxSet c;
      if (k == "path") path = coercePath(*x->v, c, x->pos);
      else if (k == "name") name = forceStrNoCtx(*x->v, x->pos);
      else if (k == "filter") forceFn(*x->v, x->pos), filter = x->v;
      else if (k == "recursive") rec = forceBool(*x->v, x->pos);
      else if (k == "sha256") want = parseHashAllowEmpty(forceStrNoCtx(*x->v, x->pos), "sha256");
      else throw EvalError("unsupported argument '" + k + "' to 'builtins.path'", x->pos);
    }
    if (path.empty()) throw EvalError("missing required 'path' attribute in the first argument to 'builtins.path'", p);
    addPathTo(path, name.empty() ? baseName(path) : name, filter, rec, want, o, p);
  });
  def("derivationStrict", 1, derivationStrict);
  registerFetchers(b);
  registerClosure(b);

  Value *drv = newValue();
  drv->mkNull();
  b.add("derivation", drv);
  setBuiltins(b, {"derivation", "derivationStrict", "fetchGit", "fetchMercurial", "fetchTarball", "fetchTree", "placeholder"});
  parseNix(derivationNix, "", "/", baseStatic())->eval(baseEnv(), *drv);
}
