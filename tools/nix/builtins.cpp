// The builtins (docs/notes/nix.md lists what is missing). derivationStrict is the one whose every byte matters: the text it
// writes is what store paths are hashed from.
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <regex>
#include <unordered_map>

#include "eval.hpp"
#include "profile.hpp"

void evalArith(int op, Value &a, Value &b, Value &o, Pos p);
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

static Value *vals[2];
Value &builtinsValue() { return *vals[0]; }
static StaticEnv *bStatic;
static Env *bEnv;
StaticEnv *baseStatic() { return bStatic; }
Env *baseEnv() { return bEnv; }

void addPrimOp(AttrsBuilder &b, const Str &name, int arity, std::function<void(Value **, Pos, Value &)> fn) {
  Value &v = b.add(name);
  v.w = tPrimOp;
  v.p = new PrimOp{name, arity, std::move(fn)};
}
static const Attr *need(Attrs *at, const char *n, Pos p) {
  if (auto *x = at->find(intern(n))) return x;
  throw EvalError("attribute '" + Str(n) + "' missing", p);
}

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

// --- versions ---
static std::string_view versionPart(std::string_view &s) {
  while (!s.empty() && (s[0] == '.' || s[0] == '-')) s.remove_prefix(1);
  size_t n = 0;
  if (!s.empty() && isdigit((unsigned char)s[0]))
    while (n < s.size() && isdigit((unsigned char)s[n])) n++;
  else
    while (n < s.size() && !isdigit((unsigned char)s[n]) && s[n] != '.' && s[n] != '-') n++;
  auto r = s.substr(0, n);
  s.remove_prefix(n);
  return r;
}
static bool partLess(std::string_view a, std::string_view b) {
  auto num = [](std::string_view x) -> std::optional<long long> {
    if (x.empty() || !std::all_of(x.begin(), x.end(), [](unsigned char c) { return isdigit(c); })) return {};
    try {
      return std::stoll(Str(x));
    } catch (std::exception &) {
      return {};
    }
  };
  auto x = num(a), y = num(b);
  if (x && y) return *x < *y;
  if (a.empty() && y) return true;
  if (a == "pre" && b != "pre") return true;
  if (b == "pre") return false;
  if (y) return true;
  if (x) return false;
  return a < b;
}
int compareVersions(std::string_view a, std::string_view b) {
  while (!a.empty() || !b.empty()) {
    auto x = versionPart(a), y = versionPart(b);
    if (partLess(x, y)) return -1;
    if (partLess(y, x)) return 1;
  }
  return 0;
}

std::pair<Str, Str> splitName(const Str &s) {
  for (size_t i = 0; i + 1 < s.size(); i++)
    if (s[i] == '-' && !isalpha((unsigned char)s[i + 1])) return {s.substr(0, i), s.substr(i + 1)};
  return {s, ""};
}

static const std::regex &regexFor(const Str &s, Pos p) {
  static std::unordered_map<Str, std::regex> cache;
  auto it = cache.find(s);
  if (it != cache.end()) return it->second;
  try {
    return cache.emplace(s, std::regex(s, std::regex::extended)).first->second;
  } catch (std::regex_error &) {
    throw EvalError("invalid regular expression '" + s + "'", p);
  }
}

// --- derivationStrict ---
static void derivationStrict(ARGS) {
  Attrs *at = forceAttrs(*a[0], p);
  const Attr *na = need(at, "name", p);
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

static const char *fileType(mode_t m) { return S_ISREG(m) ? "regular" : S_ISDIR(m) ? "directory" : S_ISLNK(m) ? "symlink" : "unknown"; }

Str searchPathUrl(const Str &url);
static void findFile(Value **a, Pos p, Value &o) {
  forceList(*a[0], p);
  Str n = Str(forceStr(*a[1], p));
  for (size_t i = 0; i < a[0]->size(); i++) {
    Attrs *e = forceAttrs(*a[0]->l[i], p);
    Str pre;
    if (auto *x = e->find(intern("prefix"))) pre = Str(forceStr(*x->v, p));
    CtxSet c;
    const Attr *pa = need(e, "path", p);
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

Str xmlAttr(std::string_view s) {
  Str r = "\"";
  for (char c : s) switch (c) {
      case '"': r += "&quot;"; break;
      case '<': r += "&lt;"; break;
      case '>': r += "&gt;"; break;
      case '&': r += "&amp;"; break;
      case '\n': r += "&#xA;"; break;
      default: r += c;
    }
  return r + '"';
}
namespace {
struct XmlWriter {
  CtxSet &ctx;
  bool deep, places;
  Str r = "<?xml version='1.0' encoding='utf-8'?>\n<expr>\n";
  StrSet seen = {};   // derivations already written, by path

  // <TAG ...>, with the attributes in the order of their names, as in Nix
  void open(size_t ind, const char *tag, StrMap attrs, Pos place = 0, const char *end = "") {
    if (places && place) {
      const PosInfo i = posInfo(place);
      if (!i.file.empty()) attrs["path"] = i.file;
      if (i.line) attrs["line"] = std::to_string(i.line), attrs["column"] = std::to_string(i.col);
    }
    r += Str(2 * ind, ' ') + "<" + tag;
    for (auto &[k, x] : attrs) r += " " + k + "=" + xmlAttr(x);
    r += Str(end) + ">\n";
  }
  void close(size_t ind, const char *tag) { r += Str(2 * ind, ' ') + "</" + tag + ">\n"; }
  void attrs(Value &v, size_t ind) {
    for (auto *a : v.at->sorted()) {
      open(ind, "attr", {{"name", symName(a->name)}}, a->pos);
      write(*a->v, a->pos, ind + 1);
      close(ind, "attr");
    }
  }
  void write(Value &v, Pos p, size_t ind) {
    if (deep) force(v, p);
    auto one = [&](const char *t, const Str &x) { open(ind, t, {{"value", x}}, 0, " /"); };
    switch (v.tag()) {
      case tInt: return one("int", std::to_string(v.i));
      case tFloat: return one("float", printValue(v));
      case tBool: return one("bool", v.i ? "true" : "false");
      case tNull: return open(ind, "null", {}, 0, " /");
      case tString: return addCtx(ctx, v.s), one("string", Str(v.sv()));
      case tPath: return one("path", Str(v.sv()));
      case tAttrs: {
        if (!isDerivation(v)) {
          open(ind, "attrs", {});
          attrs(v, ind + 1);
          return close(ind, "attrs");
        }
        StrMap m;
        for (auto *n : {"drvPath", "outPath"})
          if (auto *a = v.at->find(intern(n))) {
            if (deep) force(*a->v, a->pos);
            if (a->v->tag() == tString) m[n] = Str(a->v->sv());
          }
        open(ind, "derivation", m, v.at->pos);
        if (m.count("drvPath") && seen.insert(m["drvPath"]).second) attrs(v, ind + 1);
        else open(ind + 1, "repeated", {}, 0, " /");
        return close(ind, "derivation");
      }
      case tList:
        open(ind, "list", {});
        for (size_t i = 0; i < v.size(); i++) write(*v.l[i], p, ind + 1);
        return close(ind, "list");
      case tLambda: {
        auto *l = v.lambda();
        open(ind, "function", {}, l->pos);
        StrMap m;
        if (l->arg) m["name"] = symName(l->arg);
        if (l->hasFormals) {
          if (l->ellipsis) m["ellipsis"] = "1";
          open(ind + 1, "attrspat", m);
          StrSet names;
          for (auto &f : l->formals) names.insert(symName(f.name));
          for (auto &n : names) open(ind + 2, "attr", {{"name", n}}, 0, " /");
          close(ind + 1, "attrspat");
        } else open(ind + 1, "varpat", m, 0, " /");
        return close(ind, "function");
      }
      default: open(ind, "unevaluated", {}, 0, " /");
    }
  }
};
}  // namespace
Str toXmlText(Value &v, CtxSet &ctx, Pos p, bool deep, bool places) {
  XmlWriter w{ctx, deep, places};
  force(v, p);
  w.write(v, p, 1);
  return w.r + "</expr>\n";
}
void makeBuiltins() {
  AttrsBuilder b;
  auto def = [&](const char *n, int ar, auto fn) { addPrimOp(b, n, ar, fn); };
  auto isType = [&](const char *n, auto pred) {
    addPrimOp(b, n, 1, [pred](ARGS) { force(*a[0], p), o.mkBool(pred(*a[0])); });
  };
  auto &self = *newValue();
  vals[0] = &self;
  b.add(intern("builtins"), &self);
  b.add("true").mkBool(true);
  b.add("false").mkBool(false);
  b.add("null").mkNull();
  b.add("nixVersion").mkStr("2.34.6");
  b.add("langVersion").mkInt(6);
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

  // --- types ---
  isType("isNull", [](Value &v) { return v.tag() == tNull; });
  isType("isFunction", [](Value &v) { return v.isFn(); });
  isType("isInt", [](Value &v) { return v.tag() == tInt; });
  isType("isFloat", [](Value &v) { return v.tag() == tFloat; });
  isType("isString", [](Value &v) { return v.tag() == tString; });
  isType("isBool", [](Value &v) { return v.tag() == tBool; });
  isType("isPath", [](Value &v) { return v.tag() == tPath; });
  isType("isAttrs", [](Value &v) { return v.tag() == tAttrs; });
  isType("isList", [](Value &v) { return v.tag() == tList; });
  def("typeOf", 1, [](ARGS) { force(*a[0], p), o.mkStr(typeName(*a[0], false)); });

  // --- control ---
  def("abort", 1, [](ARGS) {
    CtxSet c;
    throw EvalError("evaluation aborted with the following error message: '" + coerceStr(*a[0], c, p) + "'", p);
  });
  def("throw", 1, [](ARGS) {
    CtxSet c;
    throw CatchableError(coerceStr(*a[0], c, p), p);
  });
  def("addErrorContext", 2, [](ARGS) {
    try {
      force(*a[1], p);
      o = *a[1];
    } catch (EvalError &e) {
      CtxSet c;
      e.trace.push_back(coerceStr(*a[0], c, p, false, false));
      throw;
    }
  });
  def("tryEval", 1, [](ARGS) {
    struct Try {
      Try() { tryDepth++; }
      ~Try() { tryDepth--; }
    } in;
    AttrsBuilder r;
    try {
      force(*a[0], p);
      r.add(intern("value"), a[0]);
      r.add("success").mkBool(true);
    } catch (CatchableError &) {
      r.add("value").mkBool(false);
      r.add("success").mkBool(false);
    }
    r.into(o);
  });
  def("seq", 2, [](ARGS) { force(*a[0], p), force(*a[1], p), o = *a[1]; });
  def("deepSeq", 2, [](ARGS) { forceDeep(*a[0]), force(*a[1], p), o = *a[1]; });
  auto trace = [](const char *pre) {
    return [pre, warn = pre[0] == 'e'](ARGS) {
      force(*a[0], p);
      logMsg(pre + (a[0]->tag() == tString ? Str(a[0]->sv()) : printValue(*a[0])));
      if (debugging && conf.on(warn ? "debugger-on-warn" : "debugger-on-trace")) debugStop(nullptr, "");
      if (warn && conf.on("abort-on-warn")) throw EvalError("aborting to reveal stack trace of warning, as abort-on-warn is set", p);
      force(*a[1], p);
      o = *a[1];
    };
  };
  def("trace", 2, trace("trace: "));
  def("warn", 2, trace("evaluation warning: "));
  if (conf.on("trace-verbose")) def("traceVerbose", 2, trace("trace: "));
  else def("traceVerbose", 2, [](ARGS) { force(*a[1], p), o = *a[1]; });
  def("break", 1, [](ARGS) {
    if (debugging) debugStop(nullptr, "info: breakpoint reached");
    force(*a[0], p), o = *a[0];
  });
  def("getEnv", 1, [](ARGS) {
    Str n = forceStrNoCtx(*a[0], p);
    o.mkStr(conf.pure || conf.on("restrict-eval") ? "" : getEnv(n.c_str()));
  });

  // --- numbers ---
  auto ar = [](int op) { return [op](ARGS) { evalArith(op, *a[0], *a[1], o, p); }; };
  def("add", 2, ar(oAdd));
  def("sub", 2, ar(oSub));
  def("mul", 2, ar(oMul));
  def("div", 2, ar(oDiv));
  def("bitAnd", 2, [](ARGS) { o.mkInt(forceInt(*a[0], p) & forceInt(*a[1], p)); });
  def("bitOr", 2, [](ARGS) { o.mkInt(forceInt(*a[0], p) | forceInt(*a[1], p)); });
  def("bitXor", 2, [](ARGS) { o.mkInt(forceInt(*a[0], p) ^ forceInt(*a[1], p)); });
  def("lessThan", 2, [](ARGS) { o.mkBool(lessValues(*a[0], *a[1], p)); });
  auto round = [](double (*f)(double)) {
    return [f](ARGS) {
      force(*a[0], p);
      if (a[0]->tag() == tInt) return void(o = *a[0]);
      if (a[0]->tag() != tFloat) throw EvalError("expected a float but found " + typeName(*a[0]), p);
      double d = f(a[0]->d);
      if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) throw EvalError("the float is outside the range of integers", p);
      o.mkInt((int64_t)d);
    };
  };
  def("ceil", 1, round(std::ceil));
  def("floor", 1, round(std::floor));

  // --- lists ---
  def("length", 1, [](ARGS) { forceList(*a[0], p), o.mkInt((int64_t)a[0]->size()); });
  auto elemAt = [](Value &l, int64_t n, Value &r, Pos p) {
    forceList(l, p);
    if (n < 0 || (uint64_t)n >= l.size()) throw EvalError("list index " + std::to_string(n) + " is out of bounds", p);
    force(*l.l[n], p);
    r = *l.l[n];
  };
  def("elemAt", 2, [elemAt](ARGS) { elemAt(*a[0], forceInt(*a[1], p), o, p); });
  def("head", 1, [](ARGS) {
    forceList(*a[0], p);
    if (!a[0]->size()) throw EvalError("'builtins.head' called on an empty list", p);
    force(*a[0]->l[0], p);
    o = *a[0]->l[0];
  });
  def("tail", 1, [](ARGS) {
    forceList(*a[0], p);
    if (!a[0]->size()) throw EvalError("'builtins.tail' called on an empty list", p);
    o.mkList(a[0]->l + 1, a[0]->size() - 1);
  });
  def("map", 2, [](ARGS) {
    forceList(*a[1], p);
    size_t n = a[1]->size();
    if (!n) return void(o = *a[1]);
    forceFn(*a[0], p);
    Value **l = allocList(n);
    for (size_t i = 0; i < n; i++) (l[i] = newValue())->mkApp(a[0], a[1]->l[i]);
    o.mkList(l, n);
  });
  def("filter", 2, [](ARGS) {
    forceList(*a[1], p);
    if (!a[1]->size()) return void(o = *a[1]);
    forceFn(*a[0], p);
    std::vector<Value *> k;
    for (size_t i = 0; i < a[1]->size(); i++) {
      Value r;
      callFn(*a[0], *a[1]->l[i], r, p);
      if (forceBool(r, p)) k.push_back(a[1]->l[i]);
    }
    Value **l = allocList(k.size());
    std::copy(k.begin(), k.end(), l);
    o.mkList(l, k.size());
  });
  def("elem", 2, [](ARGS) {
    forceList(*a[1], p);
    for (size_t i = 0; i < a[1]->size(); i++)
      if (eqValues(*a[0], *a[1]->l[i], p)) return o.mkBool(true);
    o.mkBool(false);
  });
  auto concat = [](Value **ls, size_t n, Value &r, Pos p) {
    size_t t = 0;
    for (size_t i = 0; i < n; i++) forceList(*ls[i], p), t += ls[i]->size();
    Value **l = allocList(t), **q = l;
    for (size_t i = 0; i < n; i++) q = std::copy(ls[i]->l, ls[i]->l + ls[i]->size(), q);
    r.mkList(l, t);
  };
  def("concatLists", 1, [concat](ARGS) { forceList(*a[0], p), concat(a[0]->l, a[0]->size(), o, p); });
  def("concatMap", 2, [concat](ARGS) {
    forceFn(*a[0], p), forceList(*a[1], p);
    std::vector<Value *> r(a[1]->size());
    for (size_t i = 0; i < r.size(); i++) callFn(*a[0], *a[1]->l[i], *(r[i] = newValue()), p);
    concat(r.data(), r.size(), o, p);
  });
  def("foldl'", 3, [](ARGS) {
    forceFn(*a[0], p), forceList(*a[2], p);
    if (!a[2]->size()) return force(*a[1], p), void(o = *a[1]);
    Value *cur = a[1];
    for (size_t i = 0; i < a[2]->size(); i++) {
      Value *n = newValue(), *two[2] = {cur, a[2]->l[i]};
      callFn(*a[0], 2, two, *n, p);
      force(*n, p);
      cur = n;
    }
    o = *cur;
  });
  auto anyAll = [](bool any) {
    return [any](ARGS) {
      forceFn(*a[0], p), forceList(*a[1], p);
      for (size_t i = 0; i < a[1]->size(); i++) {
        Value r;
        callFn(*a[0], *a[1]->l[i], r, p);
        if (forceBool(r, p) == any) return o.mkBool(any);
      }
      o.mkBool(!any);
    };
  };
  def("any", 2, anyAll(true));
  def("all", 2, anyAll(false));
  def("genList", 2, [](ARGS) {
    int64_t n = forceInt(*a[1], p);
    if (n < 0 || n > (1LL << 32)) throw EvalError("cannot create list of size " + std::to_string(n), p);
    if (n) forceFn(*a[0], p);
    Value **l = allocList((size_t)n);
    for (int64_t i = 0; i < n; i++) {
      Value *x = newValue();
      x->mkInt(i);
      (l[i] = newValue())->mkApp(a[0], x);
    }
    o.mkList(l, (size_t)n);
  });
  def("sort", 2, [](ARGS) {
    forceList(*a[1], p);
    size_t n = a[1]->size();
    if (!n) return void(o = *a[1]);
    forceFn(*a[0], p);
    std::vector<Value *> v(a[1]->l, a[1]->l + n);
    for (auto *x : v) force(*x, p);
    std::stable_sort(v.begin(), v.end(), [&](Value *x, Value *y) {
      Value r, *two[2] = {x, y};
      callFn(*a[0], 2, two, r, p);
      return forceBool(r, p);
    });
    Value **l = allocList(n);
    std::copy(v.begin(), v.end(), l);
    o.mkList(l, n);
  });
  def("partition", 2, [](ARGS) {
    forceFn(*a[0], p), forceList(*a[1], p);
    std::vector<Value *> k[2];
    for (size_t i = 0; i < a[1]->size(); i++) {
      Value r;
      callFn(*a[0], *a[1]->l[i], r, p);
      k[forceBool(r, p)].push_back(a[1]->l[i]);
    }
    AttrsBuilder r;
    for (int i = 0; i < 2; i++) {
      Value **l = allocList(k[i].size());
      std::copy(k[i].begin(), k[i].end(), l);
      r.add(i ? "right" : "wrong").mkList(l, k[i].size());
    }
    r.into(o);
  });
  def("groupBy", 2, [](ARGS) {
    forceFn(*a[0], p), forceList(*a[1], p);
    std::map<Sym, std::vector<Value *>> g;
    for (size_t i = 0; i < a[1]->size(); i++) {
      Value r;
      callFn(*a[0], *a[1]->l[i], r, p);
      g[intern(forceStrNoCtx(r, p))].push_back(a[1]->l[i]);
    }
    AttrsBuilder r;
    for (auto &[k, v] : g) {
      Value **l = allocList(v.size());
      std::copy(v.begin(), v.end(), l);
      Value *x = newValue();
      x->mkList(l, v.size());
      r.add(k, x);
    }
    r.into(o);
  });
  def("genericClosure", 1, [](ARGS) {
    Attrs *at = forceAttrs(*a[0], p);
    auto *ss = need(at, "startSet", p);
    forceList(*ss->v, p);
    if (!ss->v->size()) return void(o = *ss->v);
    auto *opr = need(at, "operator", p);
    forceFn(*opr->v, p);
    std::vector<Value *> work(ss->v->l, ss->v->l + ss->v->size()), res;
    auto less = [&](Value *x, Value *y) { return lessValues(*x, *y, p); };
    std::set<Value *, decltype(less)> done(less);
    for (size_t i = 0; i < work.size(); i++) {
      Value *e = work[i];
      auto *k = need(forceAttrs(*e, p), "key", p);
      force(*k->v, p);
      if (!done.insert(k->v).second) continue;
      res.push_back(e);
      Value r;
      callFn(*opr->v, *e, r, p);
      forceList(r, p);
      work.insert(work.end(), r.l, r.l + r.size());
    }
    Value **l = allocList(res.size());
    std::copy(res.begin(), res.end(), l);
    o.mkList(l, res.size());
  });

  // --- sets ---
  def("attrNames", 1, [](ARGS) {
    auto v = forceAttrs(*a[0], p)->sorted();
    Value **l = allocList(v.size());
    for (size_t i = 0; i < v.size(); i++) (l[i] = newValue())->mkStr(symName(v[i]->name));
    o.mkList(l, v.size());
  });
  def("attrValues", 1, [](ARGS) {
    auto v = forceAttrs(*a[0], p)->sorted();
    Value **l = allocList(v.size());
    for (size_t i = 0; i < v.size(); i++) l[i] = v[i]->v;
    o.mkList(l, v.size());
  });
  def("getAttr", 2, [](ARGS) {
    Str n = Str(forceStr(*a[0], p));
    auto *x = need(forceAttrs(*a[1], p), n.c_str(), p);
    force(*x->v, x->pos);
    o = *x->v;
  });
  def("hasAttr", 2, [](ARGS) {
    Sym n = intern(forceStr(*a[0], p));
    o.mkBool(forceAttrs(*a[1], p)->find(n));
  });
  def("unsafeGetAttrPos", 2, [](ARGS) {
    Sym n = intern(forceStr(*a[0], p));
    auto *x = forceAttrs(*a[1], p)->find(n);
    auto i = posInfo(x ? x->pos : 0);
    if (i.file.empty()) return o.mkNull();
    AttrsBuilder r;
    r.add("file").mkStr(i.file);
    r.add("line").mkInt(i.line);
    r.add("column").mkInt(i.col);
    r.into(o);
  });
  def("removeAttrs", 2, [](ARGS) {
    Attrs *at = forceAttrs(*a[0], p);
    forceList(*a[1], p);
    std::vector<Sym> n;
    for (size_t i = 0; i < a[1]->size(); i++) n.push_back(intern(forceStr(*a[1]->l[i], p)));
    std::sort(n.begin(), n.end());
    Attrs *r = allocAttrs(at->n);
    for (uint32_t i = 0; i < at->n; i++)
      if (!std::binary_search(n.begin(), n.end(), at->a[i].name)) r->a[r->n++] = at->a[i];
    o.mkAttrs(r);
  });
  def("listToAttrs", 1, [](ARGS) {
    forceList(*a[0], p);
    AttrsBuilder r;
    for (size_t i = 0; i < a[0]->size(); i++) {
      Attrs *e = forceAttrs(*a[0]->l[i], p);
      auto *n = need(e, "name", p);
      Sym s = intern(forceStrNoCtx(*n->v, n->pos));
      auto *v = need(e, "value", p);
      r.add(s, v->v, v->pos);
    }
    r.into(o);
  });
  def("intersectAttrs", 2, [](ARGS) {
    Attrs *x = forceAttrs(*a[0], p), *y = forceAttrs(*a[1], p);
    Attrs *r = allocAttrs(std::min(x->n, y->n));
    if (x->n < y->n) {
      for (uint32_t i = 0; i < x->n; i++)
        if (auto *f = y->find(x->a[i].name)) r->a[r->n++] = *f;
    } else
      for (uint32_t i = 0; i < y->n; i++)
        if (x->find(y->a[i].name)) r->a[r->n++] = y->a[i];
    o.mkAttrs(r);
  });
  def("catAttrs", 2, [](ARGS) {
    Sym n = intern(forceStr(*a[0], p));
    forceList(*a[1], p);
    Value **l = allocList(a[1]->size());
    size_t k = 0;
    for (size_t i = 0; i < a[1]->size(); i++)
      if (auto *f = forceAttrs(*a[1]->l[i], p)->find(n)) l[k++] = f->v;
    o.mkList(l, k);
  });
  def("mapAttrs", 2, [](ARGS) {
    Attrs *at = forceAttrs(*a[1], p), *r = allocAttrs(at->n);
    r->n = at->n;
    for (uint32_t i = 0; i < at->n; i++) {
      Value *n = newValue(), *f = newValue(), *v = newValue();
      n->mkStr(symName(at->a[i].name));
      f->mkApp(a[0], n);
      v->mkApp(f, at->a[i].v);
      r->a[i] = {at->a[i].name, at->a[i].pos, v};
    }
    o.mkAttrs(r);
  });
  def("zipAttrsWith", 2, [](ARGS) {
    forceFn(*a[0], p), forceList(*a[1], p);
    std::map<Sym, std::vector<Value *>> g;
    for (size_t i = 0; i < a[1]->size(); i++) {
      Attrs *at = forceAttrs(*a[1]->l[i], p);
      for (uint32_t k = 0; k < at->n; k++) g[at->a[k].name].push_back(at->a[k].v);
    }
    AttrsBuilder r;
    for (auto &[k, v] : g) {
      Value **l = allocList(v.size());
      std::copy(v.begin(), v.end(), l);
      Value *n = newValue(), *f = newValue(), *ls = newValue(), *x = newValue();
      n->mkStr(symName(k));
      f->mkApp(a[0], n);
      ls->mkList(l, v.size());
      x->mkApp(f, ls);
      r.add(k, x);
    }
    r.into(o);
  });
  def("functionArgs", 1, [](ARGS) {
    force(*a[0], p);
    if (!a[0]->isFn()) throw EvalError("'functionArgs' requires a function", p);
    AttrsBuilder r;
    if (a[0]->tag() == tLambda)
      for (auto &f : a[0]->lambda()->formals) {
        Value *v = newValue();
        v->mkBool(f.def);
        r.add(f.name, v, f.pos);
      }
    r.into(o);
  });

  // --- strings ---
  def("toString", 1, [](ARGS) {
    CtxSet c;
    Str s = coerceStr(*a[0], c, p, true, false);
    o.mkStr(s, c);
  });
  def("stringLength", 1, [](ARGS) {
    CtxSet c;
    o.mkInt((int64_t)coerceStr(*a[0], c, p).size());
  });
  def("substring", 3, [](ARGS) {
    int64_t st = forceInt(*a[0], p), len = forceInt(*a[1], p);
    if (st < 0) throw EvalError("negative start position in 'substring'", p);
    CtxSet c;
    Str s = coerceStr(*a[2], c, p);
    o.mkStr((uint64_t)st >= s.size() ? "" : s.substr((size_t)st, len < 0 ? Str::npos : (size_t)len), c);
  });
  def("concatStringsSep", 2, [](ARGS) {
    CtxSet c;
    Str sep = Str(forceStr(*a[0], c, p)), r;
    forceList(*a[1], p);
    for (size_t i = 0; i < a[1]->size(); i++) r += (i ? sep : "") + coerceStr(*a[1]->l[i], c, p);
    o.mkStr(r, c);
  });
  def("replaceStrings", 3, [](ARGS) {
    forceList(*a[0], p), forceList(*a[1], p);
    if (a[0]->size() != a[1]->size()) throw EvalError("'from' and 'to' arguments passed to builtins.replaceStrings have different lengths", p);
    Strs from;
    for (size_t i = 0; i < a[0]->size(); i++) from.emplace_back(forceStr(*a[0]->l[i], p));
    CtxSet c;
    auto s = forceStr(*a[2], c, p);
    std::vector<std::optional<std::string_view>> to(from.size());
    Str r;
    for (size_t q = 0; q <= s.size();) {
      bool hit = false;
      for (size_t i = 0; i < from.size() && !hit; i++)
        if (s.compare(q, from[i].size(), from[i]) == 0) {
          hit = true;
          if (!to[i]) to[i] = forceStr(*a[1]->l[i], c, p);
          r += *to[i];
          if (from[i].empty()) {
            if (q < s.size()) r += s[q];
            q++;
          } else q += from[i].size();
        }
      if (!hit) {
        if (q < s.size()) r += s[q];
        q++;
      }
    }
    o.mkStr(r, c);
  });
  def("match", 2, [](ARGS) {
    Str pat = forceStrNoCtx(*a[0], p);
    auto &re = regexFor(pat, p);
    CtxSet c;
    auto s = forceStr(*a[1], c, p);
    std::cmatch m;
    if (!std::regex_match(s.data(), s.data() + s.size(), m, re)) return o.mkNull();
    Value **l = allocList(m.size() - 1);
    for (size_t i = 1; i < m.size(); i++) {
      l[i - 1] = newValue();
      if (m[i].matched) l[i - 1]->mkStr({m[i].first, (size_t)m[i].length()});
      else l[i - 1]->mkNull();
    }
    o.mkList(l, m.size() - 1);
  });
  def("split", 2, [](ARGS) {
    Str pat = forceStrNoCtx(*a[0], p);
    auto &re = regexFor(pat, p);
    CtxSet c;
    auto s = forceStr(*a[1], c, p);
    std::vector<Value *> r;
    const char *last = s.data(), *end = last + s.size();
    auto text = [&](const char *x, const char *y) { r.emplace_back(newValue())->mkStr({x, (size_t)(y - x)}, a[1]->s->ctx); };
    for (std::cregex_iterator i(last, end, re), e; i != e; ++i) {
      auto &m = *i;
      text(last, m[0].first);
      Value **l = allocList(m.size() - 1);
      for (size_t k = 1; k < m.size(); k++) {
        l[k - 1] = newValue();
        if (m[k].matched) l[k - 1]->mkStr({m[k].first, (size_t)m[k].length()});
        else l[k - 1]->mkNull();
      }
      r.emplace_back(newValue())->mkList(l, m.size() - 1);
      last = m[0].second;
    }
    if (r.empty()) r.push_back(a[1]);
    else text(last, end);
    Value **l = allocList(r.size());
    std::copy(r.begin(), r.end(), l);
    o.mkList(l, r.size());
  });
  def("compareVersions", 2, [](ARGS) { o.mkInt(compareVersions(forceStrNoCtx(*a[0], p), forceStrNoCtx(*a[1], p))); });
  def("splitVersion", 1, [](ARGS) {
    Str s = forceStrNoCtx(*a[0], p);
    std::string_view v = s;
    std::vector<Value *> r;
    for (;;) {
      auto x = versionPart(v);
      if (x.empty()) break;
      r.emplace_back(newValue())->mkStr(x);
    }
    Value **l = allocList(r.size());
    std::copy(r.begin(), r.end(), l);
    o.mkList(l, r.size());
  });
  def("parseDrvName", 1, [](ARGS) {
    auto [n, v] = splitName(forceStrNoCtx(*a[0], p));
    AttrsBuilder r;
    r.add("name").mkStr(n);
    r.add("version").mkStr(v);
    r.into(o);
  });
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
    Str h = forceStrNoCtx(*need(at, "hash", p)->v, p), f = forceStrNoCtx(*need(at, "toHashFormat", p)->v, p), al;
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
  def("toJSON", 1, [](ARGS) {
    CtxSet c;
    Str s = toJson(*a[0], c, p).dump();
    o.mkStr(s, c);
  });
  def("fromJSON", 1, [](ARGS) {
    CtxSet c;
    try {
      jsonToValue(Json::parse(forceStr(*a[0], c, p)), o);
    } catch (EvalError &) {
      throw;
    } catch (Error &e) {
      throw EvalError(e.what(), p);
    }
  });
  def("fromTOML", 1, [](ARGS) {
    CtxSet c;
    try {
      tomlToValue(Str(forceStr(*a[0], c, p)), o);
    } catch (EvalError &) {
      throw;
    } catch (Error &e) {
      throw EvalError(Str("while parsing TOML: ") + e.what(), p);
    }
  });
  def("toXML", 1, [](ARGS) {
    CtxSet c;
    o.mkStr(toXmlText(*a[0], c, p, true, false), c);
  });

  // --- contexts ---
  def("hasContext", 1, [](ARGS) { forceStr(*a[0], p), o.mkBool(a[0]->s->ctx); });
  def("unsafeDiscardStringContext", 1, [](ARGS) {
    CtxSet c;
    o.mkStr(coerceStr(*a[0], c, p));
  });
  def("unsafeDiscardOutputDependency", 1, [](ARGS) {
    CtxSet c, r;
    Str s = coerceStr(*a[0], c, p);
    for (auto &e : c) r.insert(e[0] == '=' ? e.substr(1) : e);
    o.mkStr(s, r);
  });
  def("addDrvOutputDependencies", 1, [](ARGS) {
    CtxSet c;
    Str s = coerceStr(*a[0], c, p);
    if (c.size() != 1) throw EvalError("context of string '" + s + "' must have exactly one element, but has " + std::to_string(c.size()), p);
    Str e = *c.begin();
    if (e[0] == '!') throw EvalError("`addDrvOutputDependencies` can only act on derivations, not on a derivation output such as '" + e + "'", p);
    if (e[0] != '=' && !endsWith(e, ".drv")) throw EvalError("path '" + e + "' is not a derivation", p);
    o.mkStr(s, CtxSet{e[0] == '=' ? e : "=" + e});
  });
  def("getContext", 1, [](ARGS) {
    forceStr(*a[0], p);
    struct Info {
      bool path = false, all = false;
      Strs outs;
    };
    std::map<Str, Info> m;
    CtxSet c;
    addCtx(c, a[0]->s);
    for (auto &e : c) {
      Str d, out;
      char k;
      parseDrvCtx(e, d, out, k);
      if (d.find('!') != Str::npos) throw EvalError("cannot say in an attribute set that a string depends on an output of the derivation '" +
          replaceAll(d, "!", "^") + "', which is not built yet", p);
      auto &i = m[d];
      if (k == 'p') i.path = true;
      else if (k == 'd') i.all = true;
      else i.outs.push_back(out);
    }
    AttrsBuilder r;
    for (auto &[k, i] : m) {
      AttrsBuilder x;
      if (i.path) x.add("path").mkBool(true);
      if (i.all) x.add("allOutputs").mkBool(true);
      if (!i.outs.empty()) {
        Value **l = allocList(i.outs.size());
        for (size_t n = 0; n < i.outs.size(); n++) (l[n] = newValue())->mkStr(i.outs[n]);
        x.add("outputs").mkList(l, i.outs.size());
      }
      x.into(r.add(k));
    }
    r.into(o);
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
  def("toPath", 1, [](ARGS) {
    CtxSet c;
    o.mkStr(canonPath(coercePath(*a[0], c, p)), c);
  });
  def("baseNameOf", 1, [](ARGS) {
    CtxSet c;
    o.mkStr(baseName(coerceStr(*a[0], c, p, false, false, false)), c);
  });
  def("dirOf", 1, [](ARGS) {
    force(*a[0], p);
    if (a[0]->tag() == tPath) return o.mkPath(dirName(a[0]->sv()));
    CtxSet c;
    Str s = coerceStr(*a[0], c, p, false, false, false);
    o.mkStr(dirName(s), c);
  });
  def("pathExists", 1, [](ARGS) {
    CtxSet c;
    force(*a[0], p);
    bool dir = a[0]->tag() == tString && (endsWith(a[0]->sv(), "/") || endsWith(a[0]->sv(), "/."));
    Str s = canonPath(coercePath(*a[0], c, p));
    if (!mayRead(s)) return o.mkBool(false);
    o.mkBool(virtualFile(s) || (dir ? isDir(s) : exists(s)));
  });
  def("readFile", 1, [](ARGS) {
    CtxSet c, r;
    Str f = canonPath(coercePath(*a[0], c, p));
    checkAccess(f);
    auto *v = virtualFile(f);
    if (!v && !exists(f)) throw EvalError("path '" + f + "' does not exist", p);
    Str s = v ? *v : readFile(f);
    if (s.find('\0') != Str::npos) throw EvalError("the contents of the file '" + f + "' cannot be represented as a Nix string", p);
    if (inStore(f)) {
      Str sp = f.substr(0, f.find('/', 11));
      if (isStorePath(sp))
        if (auto i = store.query(sp))
          for (auto &x : i->refs)
            if (s.find(x.substr(11, 32)) != Str::npos) r.insert(x);
    }
    o.mkStr(s, r);
  });
  def("readDir", 1, [](ARGS) {
    CtxSet c;
    Str d = canonPath(coercePath(*a[0], c, p));
    checkAccess(d);
    AttrsBuilder r;
    for (auto &n : listDir(d)) {
      struct stat st;
      r.add(n).mkStr(lstat((d + "/" + n).c_str(), &st) == 0 ? fileType(st.st_mode) : "unknown");
    }
    r.into(o);
  });
  def("readFileType", 1, [](ARGS) {
    CtxSet c;
    Str f = canonPath(coercePath(*a[0], c, p));
    checkAccess(f);
    struct stat st;
    if (lstat(f.c_str(), &st) < 0) throw EvalError("path '" + f + "' does not exist", p);
    o.mkStr(fileType(st.st_mode));
  });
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
  def("import", 1, [](ARGS) {
    CtxSet c;
    evalFile(canonPath(coercePath(*a[0], c, p)), o);
  });
  def("scopedImport", 2, [](ARGS) {
    Attrs *sc = forceAttrs(*a[0], p);
    CtxSet c;
    Str f = locateFile(canonPath(coercePath(*a[1], c, p)));
    checkAccess(f);
    auto *s = new StaticEnv;
    s->up = baseStatic();
    Env *e = allocEnv(sc->n);
    e->up = baseEnv();
    for (uint32_t i = 0; i < sc->n; i++) s->vars.push_back({sc->a[i].name, i}), e->v[i] = sc->a[i].v;
    parseNix(readFile(f), f, dirName(f), s)->eval(e, o);
  });
  def("derivationStrict", 1, derivationStrict);
  registerFetchers(b);
  registerClosure(b);

  // --- the outermost scope: some builtins under their own names, all others with two underscores ---
  Value *drv = newValue();
  drv->mkNull();
  b.add(intern("derivation"), drv);
  Attrs *all = b.build();
  self.mkAttrs(all);
  static const StrSet plain{"abort", "baseNameOf", "break", "builtins", "derivation", "derivationStrict", "dirOf", "false", "fetchGit", "fetchMercurial",
                            "fetchTarball", "fetchTree", "fromTOML", "import", "isNull", "map", "null", "placeholder", "removeAttrs", "scopedImport",
                            "throw", "toString", "true"};
  bStatic = new StaticEnv;
  bEnv = allocEnv(all->n);
  for (uint32_t i = 0; i < all->n; i++) {
    const Str &n = symName(all->a[i].name);
    bStatic->vars.push_back({intern(plain.count(n) ? n : "__" + n), i});
    bEnv->v[i] = all->a[i].v;
  }
  bStatic->sort();
  parseNix(derivationNix, "", "/", bStatic)->eval(bEnv, *drv);
}
