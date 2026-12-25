#include "flake.hpp"

#include "helper.hpp"

#include <algorithm>

#include <unistd.h>

// The value of a locked flake. "fetch" turns locked attributes into a sourceInfo set; each input is fetched when it is first used.
static const Str callNix = R"(lock: rootInfo: rootDir: fetch:
let
  follow = key: path:
    if path == [ ] then key
    else follow (target lock.nodes.${key}.inputs.${builtins.head path}) (builtins.tail path);
  target = spec: if builtins.isList spec then follow lock.root spec else spec;
  join = a: b: if a == "" then b else if b == "" then a else a + "/" + b;
  nodes = builtins.mapAttrs (key: node:
    let
      locked = node.locked;
      isRoot = key == lock.root;
      relative = !isRoot && locked.type == "path" && builtins.substring 0 1 locked.path != "/";
      parent = nodes.${follow lock.root (node.parent or [ ])};
      dir = if isRoot then rootDir else if relative then join parent.dir locked.path else locked.dir or "";
      sourceInfo = if isRoot then rootInfo else if relative then parent.sourceInfo else fetch (removeAttrs locked [ "dir" ]);
      outPath = if dir == "" then sourceInfo.outPath else sourceInfo.outPath + "/" + dir;
      flake = import (outPath + "/flake.nix");
      inputs = builtins.mapAttrs (name: spec: nodes.${target spec}.result) (node.inputs or { });
      outputs = flake.outputs (inputs // { self = self; });
      self = outputs // sourceInfo // { inherit outPath inputs outputs sourceInfo; _type = "flake"; };
    in {
      inherit dir sourceInfo;
      result = if node.flake or true then self else sourceInfo // { inherit sourceInfo outPath; };
    }) lock.nodes;
in nodes.${lock.root}.result
)";

// the nodes of a lock file, which scripts/nfcxx-nix-lock.rb made
static Strs strList(const Json &j) {
  Strs r;
  for (auto &x : j.a) r.push_back(x.s);
  return r;
}
std::shared_ptr<LockNode> lockTree(const Json &lock) {
  auto *ns = lock.get("nodes");
  std::map<Str, std::shared_ptr<LockNode>> made;
  std::function<std::shared_ptr<LockNode>(const Str &)> get = [&](const Str &k) {
    auto it = made.find(k);
    if (it != made.end()) return it->second;
    auto *n = ns->get(k);
    auto r = made[k] = std::make_shared<LockNode>();
    if (n->get("locked")) r->locked = *n->get("locked");
    if (auto *in = n->get("inputs"))
      for (auto &[id, v] : in->o) {
        if (v.kind == Json::Array) r->inputs[id].follows = strList(v);
        else r->inputs[id].node = get(v.s);
      }
    return r;
  };
  return get(lock.str("root"));
}

// --- flake.nix, for scripts/nfcxx-nix-lock.rb ---
// each input as {url or ref, flake, follows, inputs}
static Json readInputs(Value &v, Pos p);
static Json readInput(Value &v, Pos p) {
  Json r = Json::object(), attrs = Json::object();
  r["flake"] = Json(true), r["inputs"] = Json::object();
  for (auto *x : forceAttrs(v, p)->sorted()) {
    auto &k = symName(x->name);
    if (k == "inputs") r["inputs"] = readInputs(*x->v, x->pos);
    else if (k == "flake") r["flake"] = Json(forceBool(*x->v, x->pos));
    else if (k == "follows") r["follows"] = forceStrNoCtx(*x->v, x->pos);
    else {
      force(*x->v, x->pos);
      if (k == "url" && x->v->tag() == tPath) throw EvalError("the URL of a flake input must be a string, not a path", x->pos);
      switch (x->v->tag()) {
        case tString: attrs[k] = forceStrNoCtx(*x->v, x->pos); break;
        case tInt: attrs[k] = Json(x->v->i); break;
        case tBool: attrs[k] = Json(x->v->i != 0); break;
        case tList:
          if (k == "publicKeys") {
            attrs[k] = publicKeysText(*x->v, x->pos);
            break;
          }
          [[fallthrough]];
        default: throw EvalError("flake input attribute '" + k + "' is " + typeName(*x->v) + " while a string, Boolean, or integer is expected", x->pos);
      }
    }
  }
  if (attrs.get("type")) r["ref"] = attrs;
  else
    for (auto &[k, x] : attrs.o)
      if (k != "url" || x.kind != Json::String) throw EvalError("unexpected flake input attribute '" + k + "'", p);
      else r["url"] = x;
  return r;
}
static Json readInputs(Value &v, Pos p) {
  Json r = Json::object();
  for (auto *x : forceAttrs(v, p)->sorted())
    if (symName(x->name) != "self") r[symName(x->name)] = readInput(*x->v, x->pos);
  return r;
}
// inputs.self: how the flake itself is to be fetched
static Json readSelf(Value &v, Pos p) {
  Json r = Json::object();
  for (auto *x : forceAttrs(v, p)->sorted()) {
    auto &k = symName(x->name);
    if (k != "submodules" && k != "lfs") throw EvalError("flake 'self' attribute '" + k + "' is not supported", x->pos);
    force(*x->v, x->pos);
    if (x->v->tag() != tBool) throw EvalError("input attribute '" + k + "' is not a Boolean", x->pos);
    r[k] = Json(x->v->i != 0);
  }
  return r;
}
static void applyConfig(Value &config);
static Json readFlake(const Json &q) {
  const Str &src = q.str("path"), &dir = q.str("dir");
  auto name = [&] { return "'" + showRef(*q.get("original")) + "'"; };
  Str file = src + (dir.empty() ? "" : "/" + dir) + "/flake.nix";
  if (!inStore(canonPath(file)) || !startsWith(canonPath(file), src + "/")) throw Error("'flake.nix' of flake " + name() + " is outside of the flake");
  if (!exists(file)) throw Error("source tree referenced by " + name() + " does not contain a '" + (dir.empty() ? "" : dir + "/") + "flake.nix' file");
  Value v;
  evalFile(file, v);
  Json r = Json::object();
  r["inputs"] = Json::object(), r["self"] = Json::object(), r["description"] = "";
  Value *outputs = nullptr, *config = nullptr;
  for (auto *x : forceAttrs(v, 0)->sorted()) {
    auto &k = symName(x->name);
    if (k == "description") r["description"] = forceStrNoCtx(*x->v, x->pos);
    else if (k == "inputs") {
      for (auto *i : forceAttrs(*x->v, x->pos)->sorted())
        if (symName(i->name) == "self") r["self"] = readSelf(*i->v, i->pos);
      r["inputs"] = readInputs(*x->v, x->pos);
    } else if (k == "outputs") outputs = x->v;
    else if (k == "nixConfig") config = x->v;
    else throw EvalError("flake " + name() + " has an unsupported attribute '" + k + "'", x->pos);
  }
  if (!outputs) throw Error("flake " + name() + " lacks attribute 'outputs'");
  force(*outputs);
  Json &in = r["inputs"];
  if (outputs->tag() == tLambda)
    for (auto &a : outputs->lambda()->formals)
      if (auto &n = symName(a.name); n != "self" && !in.get(n)) {
        Json x = Json::object();
        x["flake"] = Json(true), x["inputs"] = Json::object();   // no reference: the registry's flake of that name
        in[n] = x;
      }
  if (config && q.get("root")->b) applyConfig(*config);
  return r;
}

static void applyConfig(Value &config) {
  for (auto *x : forceAttrs(config, 0)->sorted()) {
    auto &k = symName(x->name);
    force(*x->v, x->pos);
    Str v;
    if (x->v->tag() == tList) {
      for (size_t i = 0; i < x->v->size(); i++) v += (i ? " " : "") + forceStrNoCtx(*x->v->l[i], x->pos);
    } else if (x->v->tag() == tBool) v = x->v->i ? "true" : "false";
    else {
      CtxSet c;
      v = coerceStr(*x->v, c, x->pos, true);
    }
    static const StrSet harmless{"bash-prompt", "bash-prompt-prefix", "bash-prompt-suffix", "commit-lock-file-summary"};
    if (harmless.count(k) || conf.acceptFlakeConfig) conf.set(k, v);
    else warnMsg("ignoring untrusted flake configuration setting '" + k + "'. Pass '--accept-flake-config' to trust it");
  }
}

LockedFlake lockFlake(const Input &ref, const LockFlags &f) {
  Json q = Json::object(), l = Json::object(), updates = Json::array(), overrides = Json::array();
  auto list = [](const Strs &v) {
    Json j = Json::array();
    for (auto &x : v) j.push(Json(x));
    return j;
  };
  for (auto &u : f.updates) updates.push(list(u));
  for (auto &[p, r] : f.overrides) {
    Json x = list(p), o = Json::array();
    o.push(x), o.push(Json(r)), overrides.push(o);
  }
  l["update"] = Json(f.update), l["write"] = Json(f.write), l["recreate"] = Json(f.recreate), l["commit"] = Json(f.commit), l["strict"] = Json(f.strict);
  l["updates"] = updates, l["overrides"] = overrides, l["base"] = absPath("."), l["verbose"] = Json(verbosity != 0);
  l["summary"] = conf.commitSummary, l["reference"] = f.reference, l["output"] = f.output;
  q["input"] = ref, q["flags"] = l;
  helperOps["readFlake"] = readFlake;
  struct End {
    ~End() { earlyEnd(); }
  } end;
  Json r = helperCall("lock", q);
  return {ref, fetchedFrom(*r.get("source")), r.str("dir"), r.str("description"), *r.get("lock")};
}

// What the evaluation of a flake depends on, as one hash: Nix names its evaluation cache by it
Str flakeFingerprint(const LockedFlake &f) {
  auto &l = f.src.locked;
  const Str type = l.strOr("type", ""), rev = l.strOr("rev", "");
  auto on = [&](const char *k) { return l.get(k) && l.get(k)->b; };
  Str r;
  if (type == "path") r = "path:" + l.strOr("narHash", "");
  else if (type == "tarball") r = l.strOr("narHash", "");
  else if (type == "git") {
    r = !rev.empty() ? rev : f.src.info.get("dirtyRev") ? f.src.info.str("dirtyRev").substr(0, 40) : Str(40, '0');
    r += Str(on("submodules") ? ";s" : "") + (on("exportIgnore") ? ";e" : "") + (on("lfs") ? ";l" : "");
    if (rev.empty()) {   // the files with uncommitted changes, in strings as an archive has them
      Hasher h("sha512");
      auto add = [&](const Str &s) {
        char n[8];
        for (int i = 0; i < 8; i++) n[i] = (char)(s.size() >> 8 * i);
        h.update(n, 8), h.update(s.data(), s.size()), h.update("\0\0\0\0\0\0\0", -s.size() & 7);
      };
      Json c = inputCall("gitChanges", l);
      const Str top = percentDecode(l.str("url").substr(7));
      auto each = [&](const char *kind, const std::function<void(const Str &)> &then) {
        std::set<Strs> names;   // by their parts
        for (auto &x : c.get(kind)->a) names.insert(splitStr(x.s, '/'));
        for (auto &n : names) add(Str(kind) + ":"), add("/" + joinStr("/", n)), then(top + "/" + joinStr("/", n));
      };
      each("modified", [&](const Str &p) { narDump(p, [&](const char *q, size_t n) { h.update(q, n); }); });
      each("deleted", [](const Str &) {});
      r += ";d=" + h.finish().hex();
    }
  } else r = rev;
  if (r.empty()) return "";
  r += ";" + f.dir + ";" + f.lock.dump(2);
  if (auto *c = l.get("revCount")) r += ";revCount=" + c->dump();
  if (auto *m = l.get("lastModified")) r += ";lastModified=" + m->dump();
  return hashString("sha256", r).hex();
}

void callFlake(const LockedFlake &f, Value &out) {
  static Value *fn = nullptr, *fetch = nullptr;
  if (!fn) {
    evalText(callNix, "/", *(fn = newValue()));
    fetch = newValue();
    fetch->w = tPrimOp;
    fetch->p = new PrimOp{"fetchLockedInput", 1, [](Value **a, Pos p, Value &o) {
                            CtxSet c;
                            AttrsBuilder b;
                            sourceInfo(fetchInput(toJson(*a[0], c, p)), b);
                            b.into(o);
                          }};
  }
  Value lock, info, dir;
  jsonToValue(f.lock, lock);
  AttrsBuilder b;
  sourceInfo(f.src, b);
  b.into(info);
  dir.mkStr(f.dir);
  Value *args[4] = {new Value(lock), new Value(info), new Value(dir), fetch};
  callFn(*fn, 4, args, out, 0);
}
