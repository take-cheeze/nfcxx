// What nixstore.cpp needs for nix-store: graphs, "--export" and "--import", and the store's database as text (docs/notes/nix.md, "The old
// commands"). The formats are Nix's. Archives and texts that come in are not trusted to be well formed: names, hashes and references are
// checked before anything is registered.
#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>

#include "build.hpp"
#include "old.hpp"
#include "storecmd.hpp"

PathInfo validInfo(const Str &p) {
  auto i = store.query(p);
  if (!i) throw Error("path '" + p + "' is not valid");
  return *i;
}
static StrSet refsOf(const Str &p) {
  StrSet r = validInfo(p).refs;
  r.erase(p);
  return r;
}

// --- graphs ---
void showTree(const Str &top) {
  static StrSet seen;
  std::function<void(const Str &, const Str &, const Str &)> show = [&](const Str &p, const Str &first, const Str &pad) {
    const bool again = !seen.insert(p).second;
    printf("%s%s%s\n", first.c_str(), p.c_str(), again ? " [...]" : "");
    if (again) return;
    const Strs l = inOrder(refsOf(p));
    for (size_t i = 0; i < l.size(); i++) {
      const bool last = i + 1 == l.size();
      show(l[i], pad + (last ? "└───" : "├───"), pad + (last ? "    " : "│   "));
    }
  };
  show(top, "", "");
}
void showGraph(StrSet todo, bool ml) {
  static const char *colours[] = {"black", "red", "green", "blue", "magenta", "burlywood"};
  size_t edges = 0;
  puts(ml ? "<?xml version='1.0' encoding='utf-8'?>\n<graphml xmlns='http://graphml.graphdrawing.org/xmlns'\n"
            "    xmlns:xsi='http://www.w3.org/2001/XMLSchema-instance'\n"
            "    xsi:schemaLocation='http://graphml.graphdrawing.org/xmlns/1.0/graphml.xsd'>\n"
            "<key id='narSize' for='node' attr.name='narSize' attr.type='long'/><key id='name' for='node' attr.name='name' attr.type='string'/>"
            "<key id='type' for='node' attr.name='type' attr.type='string'/><graph id='G' edgedefault='directed'>"
          : "digraph G {");
  StrSet done;
  while (!todo.empty()) {
    const Str p = *todo.begin(), b = baseName(p), name = storeName(p);
    todo.erase(todo.begin());
    if (!done.insert(p).second) continue;
    if (ml)   // the name goes up to its first "-", as in stock Nix
      printf("  <node id=\"%s\">\n    <data key=\"narSize\">%llu</data>\n    <data key=\"name\">%s</data>\n    <data key=\"type\">%s</data>\n  </node>\n",
             b.c_str(), (unsigned long long)validInfo(p).narSize, name.substr(0, name.find('-') + 1).c_str(), endsWith(p, ".drv") ? "derivation" : "output-path");
    else printf("\"%s\" [label = \"%s\", shape = box, style = filled, fillcolor = \"#ff0000\"];\n", b.c_str(), name.c_str());
    for (auto &r : refsOf(p)) {
      todo.insert(r);
      if (ml) printf("  <edge source=\"%s\" target=\"%s\"/>\n", b.c_str(), baseName(r).c_str());
      else printf("\"%s\" -> \"%s\" [color = \"%s\"];\n", baseName(r).c_str(), b.c_str(), colours[edges++ % std::size(colours)]);
    }
  }
  puts(ml ? "</graph>\n</graphml>" : "}");
}

// --- archives of several paths ---
static const uint64_t exportMagic = 0x4558494e;

void exportPaths(const StrSet &paths) {
  for (auto &p : paths) validInfo(p);
  Wire w;
  w.out = 1, w.ended = [] { return Str("writing the output failed"); };
  for (auto &p : inOrder(paths)) {
    const PathInfo i = validInfo(p);
    Hasher h("sha256");
    w.put((uint64_t)1);
    narDump(p, [&](const char *q, size_t n) { h.update(q, n), w.raw(q, n); });
    if (Hash got = h.finish(); !(got == i.hash)) {
      w.flush();
      throw Error("hash of path '" + p + "' has changed from 'sha256:" + i.hash.base32() + "' to 'sha256:" + got.base32() + "'!");
    }
    w.put(exportMagic).put(p).putAll(i.refs).put(i.deriver).put((uint64_t)0);
  }
  w.put((uint64_t)0).flush();
}

// a derivation names the paths of its outputs: they must be those that it leads to, or a build of it would fill another path
static void checkDrv(const Str &p) {
  Derivation d = store.readDrv(p);
  if (d.floating() || d.deferred() || d.impure()) return;
  const auto outs = d.outputs;
  if (!d.fixed()) store.fillOutputs(d);
  for (auto &[k, o] : outs)
    if (o.path != (d.fixed() ? makeCaPath(o.method(), parseHash(o.hash, o.algo()), d.name, {}, false) : d.outputs.at(k).path))
      throw Error("derivation '" + p + "' has incorrect output '" + o.path + "'");
}

Strs importPaths(int fd) {
  Wire w;
  w.in = fd, w.ended = [] { return Str("unexpected end-of-file"); };
  auto name = [&](bool mayBeEmpty) {
    Str p = w.str(4096);
    if (!(p.empty() && mayBeEmpty) && (p.find('\0') != Str::npos || !isStorePath(p))) throw Error("bad archive: '" + p + "' is not a store path");
    return p;
  };
  Strs r;
  for (;;) {
    const uint64_t more = w.num();
    if (!more) return r;
    if (more != 1) throw Error("input doesn't look like something created by 'nix-store --export'");
    TmpDir t;
    const Str f = t.path + "/x";
    PathInfo i;
    Hasher h("sha256");
    narRestore([&](char *p, size_t n) { w.read(p, n), h.update(p, n); }, f);
    i.narSize = h.size, i.hash = h.finish();
    if (w.num() != exportMagic) throw Error("Nix archive cannot be imported; wrong format");
    i.path = name(false);
    for (uint64_t n = w.num(); n; n--) i.refs.insert(name(false)), w.taken += 32;
    i.deriver = name(true);
    if (w.num() == 1) w.str();   // a signature of old versions
    w.taken = 0;
    // as with stock Nix: who may write to the store may do this, without signatures
    mayAdd(i, false);
    PathLock l(i.path);
    if (!store.valid(i.path)) {
      installPath(f, i.path);
      if (endsWith(i.path, ".drv")) checkDrv(i.path);
      store.registerPaths({i});
    }
    r.push_back(i.path);
  }
}

// --- the database as text ---
void dumpDb(const Strs &paths) {
  for (auto &p : paths) {
    const PathInfo i = validInfo(p);
    printf("%s\n%s\n%llu\n%s\n%zu\n", p.c_str(), i.hash.hex().c_str(), (unsigned long long)i.narSize, i.deriver.c_str(), i.refs.size());
    for (auto &r : i.refs) puts(r.c_str());
  }
}

void registerFrom(const Str &text, bool hashes, bool again, bool canonical) {
  size_t at = 0;
  auto line = [&](Str &to) {
    if (at >= text.size()) return false;
    const size_t e = std::min(text.find('\n', at), text.size());
    to = text.substr(at, e - at), at = e + 1;
    return true;
  };
  auto need = [&] {
    Str l;
    if (!line(l)) throw Error("missing input");
    return l;
  };
  auto path = [](const Str &p) {
    if (p.find('\0') != Str::npos || !isStorePath(p)) throw Error("'" + p + "' is not a store path");
    checkName(storeName(p));
    return p;
  };
  auto number = [&] {
    const Str l = need();
    if (l.empty() || l.size() > 18 || l.find_first_not_of("0123456789") != Str::npos) throw Error("number expected");
    return std::stoull(l);
  };
  std::map<Str, PathInfo> infos;
  for (Str l; line(l);) {
    PathInfo i;
    i.path = path(l);
    if (hashes) i.hash = parseHash(need(), "sha256"), i.narSize = number();
    if (Str d = need(); !d.empty()) i.deriver = path(d);
    for (auto n = number(); n; n--) i.refs.insert(path(need()));
    if (store.valid(i.path) && !again) continue;
    if (!exists(i.path)) throw Error("path '" + i.path + "' does not exist");
    if (canonical) canonicalise(i.path);
    if (!hashes) i.hash = narHash(i.path, &i.narSize);
    infos[i.path] = i;
  }
  // in an order, so that each can be deleted one day
  std::vector<PathInfo> all;
  std::map<Str, int> state;
  std::function<void(const Str &)> visit = [&](const Str &p) {
    auto it = infos.find(p);
    if (it == infos.end()) {
      if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
      return;
    }
    int &s = state[p];
    if (s == 1) throw Error("cycle detected in the references of '" + p + "'");
    if (s) return;
    s = 1;
    for (auto &r : it->second.refs)
      if (r != p) visit(r);
    state[p] = 2, all.push_back(it->second);
  };
  for (auto &[p, i] : infos) visit(p);
  for (auto &i : all)
    if (endsWith(i.path, ".drv")) checkDrv(i.path);
  store.registerPaths(all, again);
}

// --- checks ---
bool verifyPath(const Str &p) {   // says so when it is not as it was registered
  const PathInfo i = validInfo(p);
  const Hash h = narHash(p);
  if (h == i.hash) return true;
  logMsg("path '" + p + "' was modified! expected hash 'sha256:" + i.hash.base32() + "', got 'sha256:" + h.base32() + "'");
  return false;
}
int verifyStore(bool contents, bool repair) {
  bool errors = false;
  auto fix = [&](const Str &p) {
    if (repair) try {
        return repairPath(p);   // says how, or why not
      } catch (std::exception &e) {
        logMsg(Str("error: ") + e.what());
      }
    errors = true;
  };
  logMsg("reading the Nix store...");
  StrSet all = store.allPaths(), gone;
  logMsg("checking path existence...");
  for (auto &p : all)
    if (!exists(p)) gone.insert(p);
  StrSet go = gone;   // all but those that something needs that is there
  for (bool more = true; more;) {
    more = false;
    for (auto it = go.begin(); it != go.end();) {
      const StrSet users = store.referrers(*it);
      if (std::all_of(users.begin(), users.end(), [&](const Str &u) { return go.count(u); })) ++it;
      else it = go.erase(it), more = true;
    }
  }
  for (auto &p : go) logMsg("path '" + p + "' disappeared, removing from database...");
  Strs order = inOrder(go);
  std::reverse(order.begin(), order.end());
  for (auto &p : order) {
    PathLock l(p);
    if (!exists(p)) store.remove({p});
  }
  for (auto &p : gone)
    if (!go.count(p)) logMsg("path '" + p + "' disappeared, but it still has valid referrers!"), fix(p);
  if (contents) {
    const Str links = "/nix/store/.links";
    logMsg("checking link hashes...");
    if (exists(links))
      for (auto &n : listDir(links)) {
        const Str f = links + "/" + n, h = narHash(f).base32();
        if (h == n) continue;
        logMsg("link '" + f + "' was modified! expected hash " + n + ", got '" + h + "'");
        if (!repair) errors = true;
        else if (unlink(f.c_str()) < 0) sysErr("deleting '" + f + "'");
        else logMsg("removed link '" + f + "'");
      }
    logMsg("checking store hashes...");
    for (auto &p : all)
      if (!gone.count(p)) try {
          if (!verifyPath(p)) fix(p);
        } catch (std::exception &e) {
          logMsg(Str("error: ") + e.what()), errors = true;
        }
  }
  if (errors) warnMsg("not all store errors were fixed");
  return errors;
}
