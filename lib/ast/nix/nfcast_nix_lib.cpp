// The builtins that need nothing but the language and files (docs/notes/nfcast-nix.md). A host adds its own: setBuiltins().
#include <sys/stat.h>

#include <algorithm>
#include <cmath>

#include "nfcast_nix_impl.hpp"

namespace nfcast::nix {

#define ARGS [[maybe_unused]] Value **a, [[maybe_unused]] Pos p, [[maybe_unused]] Value &o

void addPrimOp(AttrsBuilder &b, const Str &name, int arity, std::function<void(Value **, Pos, Value &)> fn) {
  Value &v = b.add(name);
  v.w = tPrimOp;
  v.p = new PrimOp(name, arity, std::move(fn));
}
const Attr *needAttr(Attrs *at, Sym n, Pos p) {
  if (auto *x = at->find(n)) return x;
  throw EvalError("attribute '" + symName(n) + "' missing", p);
}
static const char *fileType(mode_t m) { return S_ISREG(m) ? "regular" : S_ISDIR(m) ? "directory" : S_ISLNK(m) ? "symlink" : "unknown"; }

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
  auto &cache = interp->regexes;
  auto it = cache.find(s);
  if (it != cache.end()) return it->second;
  try {
    return cache.emplace(s, std::regex(s, std::regex::extended)).first->second;
  } catch (std::regex_error &) {
    throw EvalError("invalid regular expression '" + s + "'", p);
  }
}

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

void setBuiltins(const AttrsBuilder &more, const StrSet &plain) {
  AttrsBuilder b = more;   // of equal names the first stays
  auto def = [&](const char *n, int ar, auto fn) { addPrimOp(b, n, ar, fn); };
  auto isType = [&](const char *n, auto pred) {
    addPrimOp(b, n, 1, [pred](ARGS) { force(*a[0], p), o.mkBool(pred(*a[0])); });
  };
  auto &self = *(interp->builtins = newValue());
  b.add(kBuiltins, &self);
  b.add("true").mkBool(true);
  b.add("false").mkBool(false);
  b.add("null").mkNull();
  b.add("langVersion").mkInt(6);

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
      Try() { interp->tryDepth++; }
      ~Try() { interp->tryDepth--; }
    } in;
    AttrsBuilder r;
    try {
      force(*a[0], p);
      r.add(kValue, a[0]);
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
      interp->host.log(pre + (a[0]->tag() == tString ? Str(a[0]->sv()) : printValue(*a[0])));
      if (interp->debugging && interp->host.on(warn ? "debugger-on-warn" : "debugger-on-trace")) interp->host.stopped(nullptr, "");
      if (warn && interp->host.on("abort-on-warn")) throw EvalError("aborting to reveal stack trace of warning, as abort-on-warn is set", p);
      force(*a[1], p);
      o = *a[1];
    };
  };
  def("trace", 2, trace("trace: "));
  def("warn", 2, trace("evaluation warning: "));
  if (interp->host.on("trace-verbose")) def("traceVerbose", 2, trace("trace: "));
  else def("traceVerbose", 2, [](ARGS) { force(*a[1], p), o = *a[1]; });
  def("break", 1, [](ARGS) {
    if (interp->debugging) interp->host.stopped(nullptr, "info: breakpoint reached");
    force(*a[0], p), o = *a[0];
  });
  def("getEnv", 1, [](ARGS) {
    Str n = forceStrNoCtx(*a[0], p);
    const char *v = interp->host.on("pure-eval") || interp->host.on("restrict-eval") ? nullptr : getenv(n.c_str());
    o.mkStr(v ? v : "");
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
    auto *ss = needAttr(at, kStartSet, p);
    forceList(*ss->v, p);
    if (!ss->v->size()) return void(o = *ss->v);
    auto *opr = needAttr(at, kOperator, p);
    forceFn(*opr->v, p);
    std::vector<Value *> work(ss->v->l, ss->v->l + ss->v->size()), res;
    auto less = [&](Value *x, Value *y) { return lessValues(*x, *y, p); };
    std::set<Value *, decltype(less)> done(less);
    for (size_t i = 0; i < work.size(); i++) {
      Value *e = work[i];
      auto *k = needAttr(forceAttrs(*e, p), kKey, p);
      force(*k->v, p);
      if (!done.insert(k->v).second) continue;
      res.push_back(e);
      Value r;
      callFn(*opr->v, *e, r, p);
      forceList(r, p);
      for (size_t k = 0; k < r.size(); k++) work.push_back(r.l[k]);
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
    auto *x = needAttr(forceAttrs(*a[1], p), n.c_str(), p);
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
      auto *n = needAttr(e, kName, p);
      Sym s = intern(forceStrNoCtx(*n->v, n->pos));
      auto *v = needAttr(e, kValue, p);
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
    if (!interp->host.mayRead(s)) return o.mkBool(false);
    o.mkBool(interp->host.virtualFile(s) || (dir ? isDir(s) : exists(s)));
  });
  def("readFile", 1, [](ARGS) {
    CtxSet c, r;
    Str f = canonPath(coercePath(*a[0], c, p));
    interp->host.checkAccess(f);
    auto *v = interp->host.virtualFile(f);
    if (!v && !exists(f)) throw EvalError("path '" + f + "' does not exist", p);
    Str s = v ? *v : readFile(f);
    if (s.find('\0') != Str::npos) throw EvalError("the contents of the file '" + f + "' cannot be represented as a Nix string", p);
    interp->host.fileContext(f, s, r);
    o.mkStr(s, r);
  });
  def("readDir", 1, [](ARGS) {
    CtxSet c;
    Str d = canonPath(coercePath(*a[0], c, p));
    interp->host.checkAccess(d);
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
    interp->host.checkAccess(f);
    struct stat st;
    if (lstat(f.c_str(), &st) < 0) throw EvalError("path '" + f + "' does not exist", p);
    o.mkStr(fileType(st.st_mode));
  });
  def("import", 1, [](ARGS) {
    CtxSet c;
    evalFile(canonPath(coercePath(*a[0], c, p)), o);
  });
  def("scopedImport", 2, [](ARGS) {
    Attrs *sc = forceAttrs(*a[0], p);
    CtxSet c;
    Str f = locateFile(canonPath(coercePath(*a[1], c, p)));
    interp->host.checkAccess(f);
    auto *s = new StaticEnv;
    s->up = baseStatic();
    Env *e = allocEnv(sc->n);
    e->up = baseEnv();
    for (uint32_t i = 0; i < sc->n; i++) s->vars.push_back({sc->a[i].name, i}), e->v[i] = sc->a[i].v;
    parseNix(readFile(f), f, dirName(f), s)->eval(e, o);
  });

  // --- the outermost scope: some builtins under their own names, all others with two underscores ---
  Attrs *all = b.build();
  self.mkAttrs(all);
  static const StrSet own{"abort", "baseNameOf", "break", "builtins", "dirOf", "false", "fromTOML", "import", "isNull", "map", "null", "removeAttrs",
                          "scopedImport", "throw", "toString", "true"};
  auto *s = interp->scope = new StaticEnv;
  interp->env = allocEnv(all->n);
  for (uint32_t i = 0; i < all->n; i++) {
    const Str &n = symName(all->a[i].name);
    s->vars.push_back({own.count(n) || plain.count(n) ? all->a[i].name : intern("__" + n), i});
    interp->env->v[i] = all->a[i].v;
  }
  s->sort();
}

}  // namespace nfcast::nix
