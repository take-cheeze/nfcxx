// Registries and what takes a flake's locked inputs (docs/notes/nix.md, "Registries"); scripts/nfcxx-nix-registry.rb has the lookups
// and the user's file.
#include "flake.hpp"
#include "helper.hpp"

void registryFlags(const std::vector<std::pair<Str, Str>> &flags) {
  auto add = [](const Input &from, const Input &to) {
    Json q = Json::object();
    q["from"] = from, q["to"] = to;
    helperCall("overrideFlake", q);
  };
  for (auto &[from, ref] : flags) {
    Input to = parseRef(ref, absPath("."), true);
    if (!from.empty()) {
      add(parseRef(from, absPath("."), true), to);
      continue;
    }
    LockFlags l;
    l.write = false;
    auto root = lockTree(lockFlake(to, l).lock);
    std::function<std::shared_ptr<LockNode>(const LockEdge &, int)> nodeOf = [&](const LockEdge &e, int depth) {
      auto at = e.node ? e.node : root;   // else it follows another input
      if (depth > 100) throw Error("an input of '" + ref + "' follows itself");
      if (!e.node)
        for (auto &x : e.follows) {
          auto it = at->inputs.find(x);
          if (it == at->inputs.end()) throw Error("an input of '" + ref + "' follows '" + joinStr("/", e.follows) + "', which does not exist");
          at = nodeOf(it->second, depth + 1);
        }
      return at;
    };
    for (auto &[id, e] : root->inputs) {
      auto node = nodeOf(e, 0);
      if (node == root) continue;
      Input name = Json::object();
      name["type"] = "indirect", name["id"] = id;
      add(name, node->locked);
    }
  }
}

void registryCommand(const Strs &args, const Str &file) {
  Json q = Json::object(), l = Json::array();
  for (auto &a : args) l.push(Json(a));
  q["args"] = l, q["file"] = file.empty() ? "" : absPath(file);
  helperCall("registry", q);
}

void flakeClone(const Str &ref, const Str &dest) {
  if (dest.empty()) throw Error("'nix flake clone' needs '--dest DIR'");
  Json q = Json::object();
  q["input"] = parseRef(ref, absPath("."), true), q["dest"] = absPath(dest);
  helperCall("clone", q);
}

void flakePrefetchInputs(const LockedFlake &f) {
  std::vector<Input> inputs;
  std::set<const LockNode *> seen;
  std::function<void(const LockNode &)> go = [&](const LockNode &n) {
    for (auto &[id, e] : n.inputs) {
      if (!e.node || !seen.insert(e.node.get()).second) continue;
      auto &l = e.node->locked;
      if (l.strOr("type", "") != "path" || l.strOr("path", "/")[0] == '/') inputs.push_back(l);   // else it is in the flake that has it
      go(*e.node);
    }
  };
  go(*lockTree(f.lock));
  struct End {
    ~End() { earlyEnd(); }
  } end;
  fetchEarly(inputs);
  for (auto &i : inputs) fetchInput(i);
}
