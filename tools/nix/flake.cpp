#include "flake.hpp"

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

// --- lock files ---
static Strs strList(const Json &j) {
  Strs r;
  for (auto &x : j.a) r.push_back(x.s);
  return r;
}
static Json listOf(const Strs &v) {
  Json j = Json::array();
  for (auto &x : v) j.push(Json(x));
  return j;
}
LockFile LockFile::parse(const Str &text) {
  Json j = Json::parse(text);
  auto *ver = j.get("version");
  if (!ver || ver->i < 5 || ver->i > 7) throw Error("lock file has unsupported version " + (ver ? std::to_string(ver->i) : "(none)"));
  auto *ns = j.get("nodes");
  if (!ns) throw Error("lock file has no nodes");
  LockFile f;
  std::map<Str, std::shared_ptr<LockNode>> made;
  std::function<std::shared_ptr<LockNode>(const Str &)> get = [&](const Str &k) {
    auto it = made.find(k);
    if (it != made.end()) return it->second;
    auto *n = ns->get(k);
    if (!n) throw Error("lock file references missing node '" + k + "'");
    auto r = made[k] = std::make_shared<LockNode>();
    if (n->get("locked")) r->locked = *n->get("locked");
    if (n->get("original")) r->original = *n->get("original");
    if (n->get("flake")) r->flake = n->get("flake")->b;
    if (n->get("parent")) r->parent = strList(*n->get("parent"));
    if (auto *in = n->get("inputs"))
      for (auto &[id, v] : in->o) {
        if (v.kind == Json::Array) r->inputs[id].follows = strList(v);
        else r->inputs[id].node = get(v.s);
      }
    return r;
  };
  f.root = get(j.str("root"));
  return f;
}
Json LockFile::toJson() const {
  Json nodes = Json::object();
  std::map<const LockNode *, Str> keys;
  std::function<Str(Str, const LockNode &)> dump = [&](Str key, const LockNode &n) {
    auto it = keys.find(&n);
    if (it != keys.end()) return it->second;
    if (nodes.o.count(key))
      for (int i = 2;; i++)
        if (Str k = key + "_" + std::to_string(i); !nodes.o.count(k)) {
          key = k;
          break;
        }
    keys[&n] = key;
    nodes[key] = Json::object();
    Json j = Json::object();
    if (!n.inputs.empty()) {
      Json in = Json::object();
      for (auto &[id, e] : n.inputs) in[id] = e.node ? Json(dump(id, *e.node)) : listOf(e.follows);
      j["inputs"] = in;
    }
    if (n.locked.kind == Json::Object) {
      j["locked"] = n.locked, j["original"] = n.original;
      if (!n.flake) j["flake"] = Json(false);
      if (n.parent) j["parent"] = listOf(*n.parent);
    }
    nodes[key] = j;
    return key;
  };
  Json r = Json::object();
  r["root"] = dump("root", *root);
  r["nodes"] = nodes, r["version"] = Json(7);
  return r;
}

// --- flake.nix ---
static Strs inputPath(const Str &s) {
  Strs r;
  for (auto &x : splitStr(s, '/'))
    if (!x.empty()) r.push_back(x);
  return r;
}
static std::map<Str, FlakeInput> parseInputs(Value &v, Pos p, const Strs &prefix);
static FlakeInput parseInput(Value &v, Pos p, const Strs &prefix) {
  FlakeInput r;
  Json attrs = Json::object();
  std::optional<Str> url;
  for (auto *x : forceAttrs(v, p)->sorted()) {
    auto &k = symName(x->name);
    if (k == "inputs") r.overrides = parseInputs(*x->v, x->pos, prefix);
    else if (k == "flake") r.flake = forceBool(*x->v, x->pos);
    else if (k == "follows") {
      r.follows = prefix;
      for (auto &s : inputPath(forceStrNoCtx(*x->v, x->pos))) r.follows->push_back(s);
    } else if (k == "url") {
      force(*x->v, x->pos);
      if (x->v->tag() == tPath) throw EvalError("the URL of a flake input must be a string, not a path", x->pos);
      url = forceStrNoCtx(*x->v, x->pos);
    } else {
      force(*x->v, x->pos);
      switch (x->v->tag()) {
        case tString: attrs[k] = forceStrNoCtx(*x->v, x->pos); break;
        case tInt: attrs[k] = Json(x->v->i); break;
        case tBool: attrs[k] = Json(x->v->i != 0); break;
        default: throw EvalError("flake input attribute '" + k + "' is " + typeName(*x->v) + " while a string, Boolean, or integer is expected", x->pos);
      }
    }
  }
  if (attrs.get("type")) {
    if (url) attrs["url"] = *url;
    r.ref = attrs;
  } else {
    if (!attrs.o.empty()) throw EvalError("unexpected flake input attribute '" + attrs.o.begin()->first + "'", p);
    if (url) r.ref = parseRef(*url, "/");
  }
  return r;
}
static std::map<Str, FlakeInput> parseInputs(Value &v, Pos p, const Strs &prefix) {
  std::map<Str, FlakeInput> r;
  for (auto *x : forceAttrs(v, p)->sorted()) r[symName(x->name)] = parseInput(*x->v, x->pos, prefix);
  return r;
}
// PREFIX: where the flake is in the tree of inputs; "follows" paths are made absolute with it
static Flake readFlake(const Input &orig, const Fetched &src, const Str &dir, const Strs &prefix) {
  Flake f;
  f.original = orig, f.src = src, f.dir = dir;
  Str file = f.root() + "/flake.nix";
  if (!inStore(canonPath(file)) || !startsWith(canonPath(file), src.path + "/")) throw Error("'flake.nix' of flake '" + showRef(orig) + "' is outside of the flake");
  if (!exists(file)) throw Error("source tree referenced by '" + showRef(orig) + "' does not contain a '" + (dir.empty() ? "" : dir + "/") + "flake.nix' file");
  Value v;
  evalFile(file, v);
  Value *outputs = nullptr;
  for (auto *x : forceAttrs(v, 0)->sorted()) {
    auto &k = symName(x->name);
    if (k == "description") f.description = forceStrNoCtx(*x->v, x->pos);
    else if (k == "inputs") f.inputs = parseInputs(*x->v, x->pos, prefix);
    else if (k == "outputs") outputs = x->v;
    else if (k == "nixConfig") f.config = x->v;
    else throw EvalError("flake '" + showRef(orig) + "' has an unsupported attribute '" + k + "'", x->pos);
  }
  if (!outputs) throw Error("flake '" + showRef(orig) + "' lacks attribute 'outputs'");
  force(*outputs);
  f.inputs.erase("self");
  if (outputs->tag() == tLambda)
    for (auto &a : outputs->lambda()->formals)
      if (symName(a.name) != "self" && !f.inputs.count(symName(a.name))) f.inputs[symName(a.name)].ref = indirectRef(symName(a.name));
  return f;
}
static bool relativeRef(const Input &i) {
  if (i.strOr("type", "") != "path") return false;
  Str p = i.strOr("path", "");
  return p.empty() || p[0] != '/';
}

namespace {
struct Locker {
  const LockFlags &flags;
  std::map<Strs, FlakeInput> overrides;
  std::set<Strs> used;
  void addOverrides(const FlakeInput &in, const Strs &path) {
    for (auto &[id, o] : in.overrides) {
      Strs p = path;
      p.push_back(id);
      if (o.ref || o.follows) overrides.emplace(p, o);   // an outer flake's override is there first and wins
      addOverrides(o, p);
    }
  }
  // the inputs of one flake. OLD is the node to take locks from, whose "follows" are relative to OLDPREFIX
  void compute(const std::map<Str, FlakeInput> &inputs, LockNode &node, const Strs &prefix, const LockNode *old, const Strs &oldPrefix, const Fetched &src,
               const Str &dir) {
    for (auto &[id, in] : inputs) {
      Strs p = prefix;
      p.push_back(id);
      addOverrides(in, p);
    }
    for (auto &[id, in2] : inputs) {
      Strs path = prefix;
      path.push_back(id);
      FlakeInput in = in2;
      bool cli = flags.overrides.count(path);
      auto ov = overrides.find(path);
      bool over = ov != overrides.end();
      if (over) {
        used.insert(path);
        in = ov->second;
        in.flake = in2.flake;
        if (!in.ref && !in.follows) in.ref = in2.ref, in.follows = in2.follows;
      }
      if (cli) in.ref = flags.overrides.at(path), in.follows.reset();
      if (in.follows) {
        node.inputs[id] = {nullptr, *in.follows};
        continue;
      }
      if (!in.ref) in.ref = indirectRef(id);
      try {
        lockOne(id, in, cli || over, path, node, old, oldPrefix, src, dir, over ? overrideParent(path) : prefix);
      } catch (EvalError &e) {
        e.trace.push_back("while updating the flake input '" + joinStr("/", path) + "'");
        throw;
      } catch (Error &e) {
        throw Error(Str(e.what()) + "\n       … while updating the flake input '" + joinStr("/", path) + "'");
      }
    }
  }
  static Strs overrideParent(const Strs &) { return {}; }   // overrides are written in the root flake in practice
  void lockOne(const Str &id, const FlakeInput &in, bool over, const Strs &path, LockNode &node, const LockNode *old, const Strs &oldPrefix, const Fetched &src,
               const Str &dir, const Strs &parent) {
    const LockNode *was = nullptr;
    if (old && !flags.updates.count(path) && !flags.recreate) {
      auto it = old->inputs.find(id);
      if (it != old->inputs.end() && it->second.node) was = it->second.node.get();
    }
    auto child = std::make_shared<LockNode>();
    child->flake = in.flake, child->original = *in.ref;
    node.inputs[id] = {child, {}};
    bool rel = relativeRef(*in.ref);
    if (rel) child->parent = parent;
    (void)over;
    if (was && was->original == *in.ref && was->flake == in.flake) {
      child->locked = was->locked;
      // its own inputs are as the lock file says, unless one below is to be updated or was a "follows" that is gone
      bool refetch = false;
      for (auto &u : flags.updates) refetch |= u.size() > path.size() && std::equal(path.begin(), path.end(), u.begin());
      for (auto &[u, x] : flags.overrides) refetch |= u.size() > path.size() && std::equal(path.begin(), path.end(), u.begin());
      std::map<Str, FlakeInput> fake;
      if (!refetch)
        for (auto &[k, e] : was->inputs) {
          FlakeInput x;
          if (e.node) x.ref = e.node->original, x.flake = e.node->flake;
          else {
            Strs f = oldPrefix;
            f.insert(f.end(), e.follows.begin(), e.follows.end());
            Strs cp = path;
            cp.push_back(k);
            auto o = overrides.find(cp);
            auto o2 = in.overrides.find(k);
            bool still = (o != overrides.end() && o->second.follows) || (o2 != in.overrides.end() && o2->second.follows);
            // a "follows" that the input's own flake.nix has points into that input
            bool own = f.size() > path.size() - 0 && std::equal(path.begin(), path.end(), f.begin());
            if (!still && !own) {
              refetch = true;
              break;
            }
            x.follows = f;
          }
          fake[k] = x;
        }
      for (auto &[cp, o] : overrides)   // an override that is new since the lock was written
        if (cp.size() == path.size() + 1 && std::equal(path.begin(), path.end(), cp.begin()) && !fake.count(cp.back())) refetch = true;
      if (!in.flake) return;
      if (refetch) {
        Fetched f = rel ? src : fetchInput(child->locked);
        Str d = rel ? subDir(dir, child->locked.str("path")) : child->locked.strOr("dir", "");
        Flake fl = readFlake(*in.ref, f, d, path);
        compute(fl.inputs, *child, path, was, oldPrefix, f, d);
      } else compute(fake, *child, path, was, oldPrefix, rel ? src : Fetched{}, "");
      return;
    }
    if (!flags.update) throw Error("cannot update unlocked flake input '" + joinStr("/", path) + "' because --no-update-lock-file was given");
    Fetched f;
    Str d;
    if (rel) f = src, d = subDir(dir, in.ref->str("path")), child->locked = *in.ref;
    else {
      f = fetchInput(*in.ref);
      child->locked = f.locked, d = f.locked.strOr("dir", "");
    }
    if (!in.flake) return;
    Flake fl = readFlake(*in.ref, f, d, path);
    LockFile own;
    if (!old || !was) {
      Str lf = fl.root() + "/flake.lock";
      if (exists(lf)) own = LockFile::parse(readFile(lf));
    }
    compute(fl.inputs, *child, path, was ? was : own.root.get(), was ? oldPrefix : path, f, d);
  }
  static Str subDir(const Str &dir, const Str &p) {
    Str r = canonPath("/" + dir + "/" + p);
    return r == "/" ? "" : r.substr(1);
  }
};
}  // namespace

static void describe(const LockNode &n, const Str &prefix, StrMap &out) {
  for (auto &[id, e] : n.inputs) {
    Str p = prefix.empty() ? id : prefix + "/" + id;
    if (!e.node) out[p] = "follows '" + joinStr("/", e.follows) + "'";
    else {
      Input l = e.node->locked;
      Str date;
      if (auto *m = l.get("lastModified")) {
        time_t t = m->i;
        char b[32];
        strftime(b, sizeof b, " (%Y-%m-%d)", gmtime(&t));
        date = b;
      }
      out[p] = "'" + showRef(l) + "'" + date;
      describe(*e.node, p, out);
    }
  }
}
static Str lockDiff(const LockFile &a, const LockFile &b) {
  StrMap x, y;
  describe(*a.root, "", x), describe(*b.root, "", y);
  Str r;
  for (auto &[k, v] : y) {
    auto it = x.find(k);
    if (it == x.end()) r += "• Added input '" + k + "':\n    " + v + "\n";
    else if (it->second != v) r += "• Updated input '" + k + "':\n    " + it->second + "\n  → " + v + "\n";
  }
  for (auto &[k, v] : x)
    if (!y.count(k)) r += "• Removed input '" + k + "'\n";
  return r;
}

static void applyConfig(const Flake &f) {
  if (!f.config) return;
  for (auto *x : forceAttrs(*f.config, 0)->sorted()) {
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
    if (k == "bash-prompt" || k == "bash-prompt-prefix" || k == "bash-prompt-suffix") continue;
    if (conf.acceptFlakeConfig) conf.set(k, v);
    else warnMsg("ignoring untrusted flake configuration setting '" + k + "'. Pass '--accept-flake-config' to trust it");
  }
}

LockedFlake lockFlake(const Input &ref, const LockFlags &flags) {
  LockedFlake r;
  Fetched src = fetchInput(ref);
  Str dir = ref.strOr("dir", "");
  if (dir.empty()) dir = src.locked.strOr("dir", "");
  r.flake = readFlake(ref, src, dir, {});
  applyConfig(r.flake);
  Str lf = r.flake.root() + "/flake.lock";
  LockFile old;
  if (exists(lf)) old = LockFile::parse(readFile(lf));
  Locker l{flags, {}, {}};
  l.compute(r.flake.inputs, *r.lock.root, {}, old.root.get(), {}, src, dir);
  for (auto &[p, o] : l.overrides)
    if (!l.used.count(p)) warnMsg("input '" + joinStr("/", Strs(p.begin(), p.end() - 1)) + "' has an override for a non-existent input '" + p.back() + "'");
  Json before = old.toJson(), after = r.lock.toJson();
  if (before == after) return r;
  if (!flags.update) throw Error("flake '" + showRef(ref) + "' requires lock file changes but they're not allowed due to '--no-update-lock-file'");
  Str diff = lockDiff(old, r.lock);
  // where the flake is on disk, if it is
  Input res = resolveRef(ref);
  Str t = res.strOr("type", ""), base;
  if (t == "path") base = res.str("path");
  else if (t == "git" && startsWith(res.str("url"), "file://") && !res.get("rev") && !res.get("ref")) base = percentDecode(res.str("url").substr(7));
  if (!flags.write || base.empty() || inStore(base)) {
    if (!diff.empty() && !flags.write) {
      if (verbosity) logMsg("not writing the modified lock file of '" + showRef(ref) + "':\n" + trim(diff));
    } else if (!diff.empty()) warnMsg("not writing the modified lock file of '" + showRef(ref) + "':\n" + trim(diff));
    return r;
  }
  Str out = canonPath(base + "/" + dir + "/flake.lock");
  bool had = exists(out);
  writeFile(out, r.lock.text());
  logMsg(Str("warning: ") + (had ? "updating" : "creating") + " lock file '" + out + "':\n" + trim(diff));
  if (t == "git") {   // an untracked file would not be part of the flake
    Str rel = (dir.empty() ? "" : dir + "/") + Str("flake.lock");
    hostTry({"git", "-C", base, "add", "--intent-to-add", "--force", "--", rel});
    if (flags.commit) hostRun({"git", "-C", base, "commit", "--quiet", "--message", "flake.lock: " + Str(had ? "Update" : "Add") + "\n\nFlake lock file updates:\n\n" + diff, "--", rel});
  }
  // the source now includes the new lock file
  Input again = ref;
  bool w = conf.warnDirty;
  conf.warnDirty = false;
  r.flake.src = fetchInput(again);
  conf.warnDirty = w;
  return r;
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
  jsonToValue(f.lock.toJson(), lock);
  AttrsBuilder b;
  sourceInfo(f.flake.src, b);
  b.into(info);
  dir.mkStr(f.flake.dir);
  Value *args[4] = {new Value(lock), new Value(info), new Value(dir), fetch};
  callFn(*fn, 4, args, out, 0);
}
