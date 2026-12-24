// "nix copy": between this store and a binary cache in a directory, or another local store. The other store's side is a second
// nfcnix, which has that store at its own /nix and does what copyPeer() reads from its standard input: a line of JSON for each
// request and answer, and archives as they are.
#include <fcntl.h>
#include <lzma.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>

#include "build.hpp"
#include "helper.hpp"
#include "storecmd.hpp"

namespace {
void writeAll(int fd, const char *p, size_t n) {
  while (n) {
    ssize_t w = write(fd, p, n);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) sysErr("writing");
    p += w, n -= (size_t)w;
  }
}
struct Input {
  int fd;
  Str buf;
  size_t at = 0;
  bool fill() {
    buf.resize(65536), at = 0;
    ssize_t n;
    while ((n = ::read(fd, buf.data(), buf.size())) < 0 && errno == EINTR) {}
    buf.resize(n > 0 ? (size_t)n : 0);
    return n > 0;
  }
  void read(char *p, size_t n) {
    while (n) {
      if (at == buf.size() && !fill()) throw Error("unexpected end of the archive");
      size_t k = std::min(n, buf.size() - at);
      memcpy(p, buf.data() + at, k);
      p += k, n -= k, at += k;
    }
  }
  std::optional<Json> line() {
    Str r;
    for (;;) {
      if (at == buf.size() && !fill()) return {};
      size_t e = buf.find('\n', at);
      r.append(buf, at, e == Str::npos ? e : e - at);
      at = e == Str::npos ? buf.size() : e + 1;
      if (e != Str::npos) return Json::parse(r);
    }
  }
};

Json infoJson(const PathInfo &i) {
  Json j = Json::object(), refs = Json::array(), sigs = Json::array();
  for (auto &r : i.refs) refs.push(Json(r));
  for (auto &s : i.sigs) sigs.push(Json(s));
  j["path"] = i.path, j["deriver"] = i.deriver, j["ca"] = i.ca, j["hash"] = i.hash.sri(), j["size"] = Json(i.narSize), j["refs"] = refs,
      j["sigs"] = sigs;
  return j;
}
PathInfo infoOf(const Json &j) {
  PathInfo i;
  i.path = j.str("path"), i.deriver = j.str("deriver"), i.ca = j.str("ca"), i.hash = parseHash(j.str("hash")), i.narSize = (uint64_t)j.get("size")->i;
  for (auto &r : j.get("refs")->a) i.refs.insert(r.s);
  for (auto &s : j.get("sigs")->a) i.sigs.push_back(s.s);
  if (!isStorePath(i.path)) throw Error("'" + i.path + "' is not a store path");
  return i;
}
void mayAdd(const PathInfo &i) {
  if (conf.requireSigs && !i.trustedSigs()) throw Error("cannot add path '" + i.path + "' because it lacks a signature by a trusted key");
  for (auto &r : i.refs)
    if (r != i.path && !store.valid(r)) throw Error("cannot add path '" + i.path + "' because the reference '" + r + "' is not valid");
}
// reads the archive of I to its end, also when the path is there
void receive(const PathInfo &i, Input &in) {
  TmpDir t;
  Hasher h("sha256");
  narRestore([&](char *p, size_t n) { in.read(p, n), h.update(p, n); }, t.path + "/x");
  if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("hash mismatch importing path '" + i.path + "'");
  PathLock l(i.path);
  if (store.valid(i.path)) return;
  checkContents(i, t.path + "/x");
  installPath(t.path + "/x", i.path);
  store.registerPaths({i});
}

struct Peer {
  int to = -1;
  std::unique_ptr<HostPipe> p;
  Input in{-1, {}};
  explicit Peer(const Str &dir) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) < 0) sysErr("creating a pipe");
    auto flag = [](bool b) { return Str(b ? "true" : "false"); };
    p = std::make_unique<HostPipe>(Strs{toolPath, "--store", dir, "--option", "trusted-public-keys", joinStr(" ", conf.trustedKeys), "--option",
        "require-sigs", flag(conf.requireSigs),
                                        "store", "__copy-peer"}, fd[0]);
    close(fd[0]);
    to = fd[1], in.fd = p->fd;
  }
  ~Peer() {
    if (to >= 0) close(to);
  }
  Json answer() {
    auto a = in.line();
    if (!a) throw Error("the process for the other store ended early");
    if (auto *e = a->get("error")) throw Error(e->s);
    return *a;
  }
  void say(const Json &q) {
    Str s = q.dump() + "\n";
    writeAll(to, s.data(), s.size());
  }
  // what the other store has of PATHS, or of all
  std::map<Str, PathInfo> infos(const StrSet &paths, bool closure, bool all) {
    Json q = Json::object(), l = Json::array();
    for (auto &x : paths) l.push(Json(x));
    q["op"] = "info", q["paths"] = l, q["closure"] = Json(closure), q["all"] = Json(all);
    say(q);
    std::map<Str, PathInfo> r;
    Json a = answer();
    for (auto &x : a.get("infos")->a) r[x.str("path")] = infoOf(x);
    return r;
  }
};

// --- a binary cache in a directory ---
struct Squeeze {   // compresses into a file, whose hash and size it takes
  Str kind;
  int fd;
  Hasher h{"sha256"};
  lzma_stream z = LZMA_STREAM_INIT;
  ZSTD_CCtx *c = nullptr;
  char buf[65536];
  Squeeze(const Str &k, const Str &file) : kind(k), fd(open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644)) {
    if (fd < 0) sysErr("creating file '" + file + "'");
    if (kind == "xz" && lzma_easy_encoder(&z, LZMA_PRESET_DEFAULT, LZMA_CHECK_CRC64) != LZMA_OK) throw Error("cannot start the xz encoder");
    if (kind == "zstd" && !(c = ZSTD_createCCtx())) throw Error("cannot start the zstd encoder");
  }
  ~Squeeze() { lzma_end(&z), ZSTD_freeCCtx(c), close(fd); }
  void put(const char *p, size_t n) { h.update(p, n), writeAll(fd, p, n); }
  void add(const char *p, size_t n, bool end = false) {
    if (kind == "none") return put(p, n);
    if (kind == "xz") {
      z.next_in = (const uint8_t *)p, z.avail_in = n;
      for (;;) {
        z.next_out = (uint8_t *)buf, z.avail_out = sizeof buf;
        lzma_ret r = lzma_code(&z, end ? LZMA_FINISH : LZMA_RUN);
        if (r != LZMA_OK && r != LZMA_STREAM_END) throw Error("error while compressing with xz");
        put(buf, sizeof buf - z.avail_out);
        if (end ? r == LZMA_STREAM_END : !z.avail_in && z.avail_out) return;
      }
    }
    ZSTD_inBuffer i{p, n, 0};
    for (;;) {
      ZSTD_outBuffer o{buf, sizeof buf, 0};
      size_t left = ZSTD_compressStream2(c, &o, &i, end ? ZSTD_e_end : ZSTD_e_continue);
      if (ZSTD_isError(left)) throw Error("error while compressing with zstd");
      put(buf, o.pos);
      if (end ? !left : i.pos == i.size) return;
    }
  }
};
Str cacheDir(const Str &base) {
  Str d = absPath(percentDecode(base.substr(7)));
  if (d == "/nix" || startsWith(d, "/nix/")) throw Error("a binary cache may not be inside /nix");
  return d;
}
void copyToCache(const UriParts &uri, const StrSet &paths) {
  Str dir = cacheDir(uri.base), kind = "xz";
  std::vector<SecretKey> keys;
  for (auto &[k, v] : uri.params) {
    if (k == "compression") kind = v;
    else if (k == "secret-key") keys.push_back(SecretKey::parse(readFile(absPath(v))));
    else throw Error("parameter '" + k + "' of a binary cache is not supported (only compression and secret-key)");
  }
  const Str ext = kind == "xz" ? ".xz" : kind == "zstd" ? ".zst" : kind == "none" ? "" : throw Error("compression '" + kind +
      "' is not supported (only xz, zstd and none)");
  mkdirs(dir + "/nar");
  auto place = [&](const Str &file, const Str &text) {   // whole or not at all
    Str t = file + ".tmp-" + std::to_string(getpid());
    writeFile(t, text);
    if (rename(t.c_str(), file.c_str()) < 0) sysErr("creating '" + file + "'");
  };
  if (!exists(dir + "/nix-cache-info")) place(dir + "/nix-cache-info", "StoreDir: " + storeDir + "\n");
  for (auto &l : splitStr(readFile(dir + "/nix-cache-info"), '\n'))
    if (startsWith(l, "StoreDir:") && trim(l.substr(9)) != storeDir) throw Error("the binary cache '" + uri.base +
        "' is for the store directory '" + trim(l.substr(9)) + "'");
  auto infoFile = [&](const Str &p) { return dir + "/" + p.substr(11, 32) + ".narinfo"; };
  Strs todo;
  for (auto &p : inOrder(paths))
    if (!exists(infoFile(p))) todo.push_back(p);
  logMsg("copying " + std::to_string(todo.size()) + " paths to '" + uri.base + "'...");
  std::map<Str, Str> texts;
  StrSet going(todo.begin(), todo.end());
  for (auto &p : todo)
    for (auto i = store.query(p); auto &r : i->refs)
      if (!going.count(r) && !exists(infoFile(r))) throw Error("cannot add '" + p + "' to the binary cache because the reference '" + r +
          "' is not valid");
  std::mutex mu;
  size_t written = 0;
  parallelFor(todo.size(), 4, [&](size_t n) {
    const Str &p = todo[n];
    if (verbosity) logMsg("copying path '" + p + "' to '" + uri.base + "'...");
    PathInfo i = *store.query(p);
    Str tmp = dir + "/nar/.tmp-" + std::to_string(getpid()) + "-" + std::to_string(n), text;
    try {
      Squeeze z(kind, tmp);
      Hasher h("sha256");
      narDump(p, [&](const char *q, size_t k) { h.update(q, k), z.add(q, k); });
      if (kind != "none") z.add(nullptr, 0, true);
      if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("the contents of path '" + p +
          "' have changed since it was registered; see 'nix store verify' and 'repair'");
      uint64_t size = z.h.size;
      Hash f = z.h.finish();
      Str url = "nar/" + f.base32() + ".nar" + ext;
      if (rename(tmp.c_str(), (dir + "/" + url).c_str()) < 0) sysErr("creating '" + url + "'");
      for (auto &k : keys)
        if (Str s = k.sign(i.fingerprint()); std::find(i.sigs.begin(), i.sigs.end(), s) == i.sigs.end()) i.sigs.push_back(s);
      std::sort(i.sigs.begin(), i.sigs.end());
      Strs refs;
      for (auto &r : i.refs) refs.push_back(baseName(r));
      text = "StorePath: " + p + "\nURL: " + url + "\nCompression: " + kind + "\nFileHash: sha256:" + f.base32() + "\nFileSize: " +
          std::to_string(size) + "\nNarHash: sha256:" +
             i.hash.base32() + "\nNarSize: " + std::to_string(i.narSize) + "\nReferences: " + joinStr(" ", refs) + "\n";
      if (!i.deriver.empty()) text += "Deriver: " + baseName(i.deriver) + "\n";
      for (auto &s : i.sigs) text += "Sig: " + s + "\n";
      if (!i.ca.empty()) text += "CA: " + i.ca + "\n";
    } catch (...) {
      unlink(tmp.c_str());
      throw;
    }
    // a path is in the cache when all that it refers to is
    std::lock_guard<std::mutex> g(mu);
    texts[p] = text;
    for (; written < todo.size() && texts.count(todo[written]); written++) place(infoFile(todo[written]), texts[todo[written]]);
  });
}
StrSet allOfCache(const Str &dir) {
  StrSet r;
  for (auto &n : listDir(dir))
    if (endsWith(n, ".narinfo"))
      for (auto &l : splitStr(readFile(dir + "/" + n), '\n'))
        if (startsWith(l, "StorePath: ") && isStorePath(trim(l.substr(11)))) r.insert(trim(l.substr(11)));
  return r;
}

// the directory of a local store, or "" for a binary cache
Str localStore(const Str &uri, const UriParts &u) {
  if (u.base == "daemon" || u.base == "auto" || startsWith(u.base, "unix://")) throw Error("the store '" + uri +
      "' is not supported: nfcxx nix is no client of the daemon");
  Str dir;
  if (u.base == "local" || u.base == "local://" || u.base.find("://") == Str::npos) dir = storeDirArg(uri);
  else if (startsWith(u.base, "file://") || startsWith(u.base, "https://") || startsWith(u.base, "http://")) return "";
  else throw Error("the store '" + u.base +
      "' is not supported: only directories, 'local?root=DIR' and binary caches (file://; with '--from' also http and https)");
  if (dir == "/" || dir == "/nix" || startsWith(dir, "/nix/")) throw Error("the host's own store is not supported in 'nix copy'");
  return dir;
}
}  // namespace

int copyPeer() {
  Input in{0, {}};
  auto say = [](const Json &j) {
    Str s = j.dump() + "\n";
    writeAll(1, s.data(), s.size());
  };
  while (auto q = in.line()) try {
      const Str &op = q->str("op");
      Json a = Json::object();
      if (op == "info") {
        StrSet ps;
        for (auto &p : q->get("paths")->a) ps.insert(p.s);
        if (q->get("all")->b) ps = store.allPaths();
        else if (q->get("closure")->b) ps = store.closure(ps);
        a["infos"] = Json::array();
        for (auto &p : ps)
          if (auto i = store.query(p)) a["infos"].push(infoJson(*i));
        say(a);
      } else if (op == "get") {
        narDump(q->str("path"), [](const char *p, size_t n) { writeAll(1, p, n); });
      } else if (op == "put") {
        PathInfo i = infoOf(*q->get("info"));
        mayAdd(i);
        say(a);   // now the archive
        try {
          receive(i, in);
        } catch (Error &e) {   // the rest of the archive is not to be read as requests
          a["error"] = e.what();
          say(a);
          return 1;
        }
        say(a);
      } else throw Error("unknown request");
    } catch (Error &e) {
      Json a = Json::object();
      a["error"] = e.what();
      say(a);
    }
  return 0;
}

int cmdCopy(const Strs &pos) {
  if (S.from.empty() == S.to.empty()) {
    if (S.from.empty()) throw Error("you must pass '--from' or '--to'");
    throw Error("'--from' and '--to' together are not supported: the other store is the one that '--store' names");
  }
  if (S.noCheckSigs) conf.requireSigs = false;
  const Str &uri = S.from.empty() ? S.to : S.from;
  UriParts u = parseStoreUri(uri);
  Str dir = localStore(uri, u);
  signal(SIGPIPE, SIG_IGN);
  StrSet top;
  auto named = [&](bool build) {
    if (S.all && !pos.empty()) throw Error("'--all' does not expect arguments");
    if (!S.all) top = installablePaths(pos, build, S.derivation, !S.fromStdin);
  };
  if (!S.to.empty()) {
    named(true);
    StrSet paths = S.all ? store.allPaths() : S.noRecursive ? top : store.closure(top);
    if (dir.empty()) {
      if (!startsWith(u.base, "file://")) throw Error("cannot copy to '" + u.base + "': only binary caches in a directory (file://) can be written");
      copyToCache(u, paths);
    } else {
      Peer peer(dir);
      auto have = peer.infos(paths, false, false);
      std::erase_if(paths, [&](const Str &p) { return have.count(p); });
      logMsg("copying " + std::to_string(paths.size()) + " paths to '" + dir + "'...");
      for (auto &p : inOrder(paths)) {
        if (verbosity) logMsg("copying path '" + p + "' to '" + dir + "'...");
        auto i = store.query(p);
        if (!i) throw Error("path '" + p + "' is not valid");
        Json q = Json::object();
        q["op"] = "put", q["info"] = infoJson(*i);
        peer.say(q), peer.answer();
        try {
          narDump(p, [&](const char *s, size_t n) { writeAll(peer.to, s, n); });
        } catch (Error &) {
          peer.answer();   // says why it stopped reading, if it did
          throw;
        }
        peer.answer();
      }
    }
  } else {
    named(false);
    if (dir.empty()) {
      for (auto &[k, v] : u.params) throw Error("parameter '" + k + "' is not supported with '--from'");
      if (S.all) {
        if (!startsWith(u.base, "file://")) throw Error("'--all' is not possible with '" + u.base + "': it does not say what it has");
        top = allOfCache(cacheDir(u.base));
      }
      Str base = u.base;
      while (base.size() > 8 && base.back() == '/') base.pop_back();
      copyFromCache(base, top, !S.noRecursive);
    } else {
      if (!exists(dir + "/nix/var/nix/db/db.sqlite")) throw Error("there is no Nix store in '" + dir + "'");
      Peer peer(dir);
      auto infos = peer.infos(top, !S.noRecursive, S.all);
      for (auto &p : top)
        if (!infos.count(p) && !store.valid(p)) throw Error("path '" + p + "' is not valid in '" + dir + "'");
      Strs order;
      StrSet seen;
      std::function<void(const Str &)> visit = [&](const Str &p) {
        auto i = infos.find(p);
        if (i == infos.end() || !seen.insert(p).second) return;
        for (auto &r : i->second.refs) visit(r);
        if (!store.valid(p)) order.push_back(p);
      };
      for (auto &[p, i] : infos) visit(p);
      logMsg("copying " + std::to_string(order.size()) + " paths from '" + dir + "'...");
      for (auto &p : order) {
        if (verbosity) logMsg("copying path '" + p + "' from '" + dir + "'...");
        mayAdd(infos[p]);
        Json q = Json::object();
        q["op"] = "get", q["path"] = p;
        peer.say(q);
        receive(infos[p], peer.in);
      }
      if (S.all)
        for (auto &[p, i] : infos) top.insert(p);
    }
  }
  if (!S.outLink.empty()) {
    size_t n = 0;
    for (auto &p : top) store.addRoot(S.outLink + (n ? "-" + std::to_string(n) : ""), p), n++;
  }
  return 0;
}
