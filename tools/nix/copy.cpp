// "nix copy": between this store and a binary cache in a directory, or another local store. The other store's side is a second
// nfcnix, which has that store at its own /nix and does what copyPeer() reads from its standard input: a line of JSON for each
// request and answer, and archives as they are. Stores of other machines are in remote.cpp, caches on the web in webcache.cpp.
#include <fcntl.h>
#include <lzma.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <mutex>

#include "build.hpp"
#include "helper.hpp"
#include "profile.hpp"
#include "side.hpp"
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
}  // namespace
void mayAdd(const PathInfo &i, bool sigs) {
  if (sigs && conf.requireSigs && !i.trustedSigs()) throw Error("cannot add path '" + i.path + "' because it lacks a signature by a trusted key");
  for (auto &r : i.refs)
    if (r != i.path && !store.valid(r)) throw Error("cannot add path '" + i.path + "' because the reference '" + r + "' is not valid");
}
void receivePath(const PathInfo &i, const Source &src, bool locked, bool check) {
  TmpDir t;
  Hasher h("sha256");
  narRestore([&](char *p, size_t n) { src(p, n), h.update(p, n); }, t.path + "/x");
  if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("hash mismatch importing path '" + i.path + "'");
  std::unique_ptr<PathLock> l;
  if (!locked) l = std::make_unique<PathLock>(i.path);
  if (store.valid(i.path)) return;
  checkContents(i, t.path + "/x");
  if (check && endsWith(i.path, ".drv")) {
    Str n = storeName(i.path);
    store.checkOutputs(Derivation::parse(readFile(t.path + "/x"), n.substr(0, n.size() - 4)));
  }
  installPath(t.path + "/x", i.path);
  store.registerPaths({i});
}

namespace {
void receive(const PathInfo &i, Input &in) {
  receivePath(i, [&](char *p, size_t n) { in.read(p, n); });
}
}  // namespace
Strs toolIn(const Str &dir) {
  auto flag = [](bool b) { return Str(b ? "true" : "false"); };
  Strs a{toolPath, "--store", dir, "--option", "trusted-public-keys", joinStr(" ", conf.trustedKeys), "--option",
      "require-sigs", flag(conf.requireSigs), "--option", "experimental-features", joinStr(" ", Strs(conf.features.begin(), conf.features.end()))};
  for (auto &[k, v] : conf.given)
    if (k != "store" && k != "json-log-path") a.insert(a.end(), {"--option", k, v});
  if (conf.printLogs) a.push_back("-L");
  if (conf.keepGoing) a.push_back("--keep-going");
  if (conf.keepFailed) a.push_back("--keep-failed");
  if (conf.offline) a.push_back("--offline");
  return a;
}
namespace {
struct Peer {
  int to = -1;
  std::unique_ptr<HostPipe> p;
  Input in{-1, {}};
  explicit Peer(const Str &dir) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) < 0) sysErr("creating a pipe");
    Strs args = toolIn(dir);
    args.insert(args.end(), {"store", "__copy-peer"});
    p = std::make_unique<HostPipe>(args, fd[0]);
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
using Give = std::function<void(const Sink &)>;   // writes an archive to the sink
struct CacheWriter {
  WebCache web;
  Str dir, kind = "xz", ext;   // dir: of a file:// cache, else empty
  TmpDir tmp;
  std::vector<SecretKey> keys;
  explicit CacheWriter(const Str &uri) {
    StrMap params;
    web = webCache(uri, &params);
    for (auto &[k, v] : params) {
      if (k == "compression") kind = v;
      else if (k == "secret-key" || k == "secret-keys") {
        for (auto &f : splitStr(v, ','))
          if (!f.empty()) keys.push_back(SecretKey::parse(readFile(absPath(f))));
      } else throw Error("parameter '" + k + "' of a binary cache is not supported (only compression, secret-key and secret-keys" +
          (web.s3 ? ", region, profile, endpoint, scheme and addressing-style)" : ")"));
    }
    ext = kind == "xz" ? ".xz" : kind == "zstd" ? ".zst" : kind == "none" ? "" : throw Error("compression '" + kind +
        "' is not supported (only xz, zstd and none)");
    if (startsWith(uri, "file://")) dir = cacheDir(web.base), mkdirs(dir + "/nar");
    else if (conf.offline) throw Error("cannot write to '" + web.name + "' with --offline");
    std::optional<Str> info;
    if (dir.empty()) info = webGet(web, "nix-cache-info");
    else if (exists(dir + "/nix-cache-info")) info = readFile(dir + "/nix-cache-info");
    if (!info) place("nix-cache-info", info.emplace("StoreDir: " + storeDir + "\n"), "text/x-nix-cache-info");
    for (auto &l : splitStr(*info, '\n'))
      if (startsWith(l, "StoreDir:") && trim(l.substr(9)) != storeDir) throw Error("the binary cache '" + web.name +
          "' is for the store directory '" + trim(l.substr(9)) + "'");
  }
  void place(const Str &name, const Str &text, const Str &type) {   // whole or not at all
    static std::atomic<int> n{0};
    Str t = (dir.empty() ? tmp.path + "/" + baseName(name) : dir + "/" + name) + ".tmp-" + std::to_string(getpid()) + "-" + std::to_string(n++);
    writeFile(t, text);
    if (dir.empty()) webPut(web, name, t, type), unlink(t.c_str());
    else if (rename(t.c_str(), (dir + "/" + name).c_str()) < 0) sysErr("creating '" + dir + "/" + name + "'");
  }
  static Str infoFile(const Str &p) { return p.substr(11, 32) + ".narinfo"; }
  void placeRealisation(Realisation x) {
    if (!dir.empty()) mkdirs(dir + "/realisations");
    for (auto &k : keys)
      if (Str s = k.sign(x.fingerprint()); std::find(x.sigs.begin(), x.sigs.end(), s) == x.sigs.end()) x.sigs.push_back(s);
    place("realisations/" + x.id + "!" + x.out + ".doi", x.json().dump(), "application/json");
  }
  std::optional<Str> read(const Str &name) {
    if (dir.empty()) return webGet(web, name);
    return exists(dir + "/" + name) ? std::optional<Str>(readFile(dir + "/" + name)) : std::nullopt;
  }
  void addSigs(const Str &p, const Strs &sigs) {
    auto t = read(infoFile(p));
    if (!t) throw Error("path '" + p + "' is not in '" + web.name + "'");
    if (!t->empty() && t->back() != '\n') *t += '\n';
    for (auto &s : sigs) *t += "Sig: " + s + "\n";
    placeInfo(p, *t);
  }
  void placeLog(const Str &drv, const Str &text) {
    if (!dir.empty()) mkdirs(dir + "/log");
    place("log/" + baseName(drv), text, "text/plain; charset=utf-8");
  }
  void placeInfo(const Str &p, const Str &text) { place(infoFile(p), text, "text/x-nix-narinfo"); }
  StrSet have(const StrSet &paths) {
    StrSet r, there;
    if (dir.empty()) {
      Strs l;
      for (auto &p : paths) l.push_back(infoFile(p));
      there = webHas(web, l);
    }
    for (auto &p : paths)
      if (dir.empty() ? there.count(infoFile(p)) : exists(dir + "/" + infoFile(p))) r.insert(p);
    return r;
  }
  // puts the archive in place; returns what belongs into the path's .narinfo. N: another for each of those at the same time
  Str archive(PathInfo i, const Give &give, size_t n = 0) {
    const Str &p = i.path;
    Str part = (dir.empty() ? tmp.path + "/nar-" : dir + "/nar/.tmp-") + std::to_string(getpid()) + "-" + std::to_string(n);
    try {
      Str url;
      uint64_t size;
      Hash f;
      {
        Squeeze z(kind, part);
        Hasher h("sha256");
        give([&](const char *q, size_t k) { h.update(q, k), z.add(q, k); });
        if (kind != "none") z.add(nullptr, 0, true);
        if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("the contents of path '" + p +
            "' have changed since it was registered; see 'nix store verify' and 'repair'");
        size = z.h.size, f = z.h.finish(), url = "nar/" + f.base32() + ".nar" + ext;
      }
      if (dir.empty()) webPut(web, url, part, "application/x-nix-nar"), unlink(part.c_str());
      else if (rename(part.c_str(), (dir + "/" + url).c_str()) < 0) sysErr("creating '" + url + "'");
      for (auto &k : keys)
        if (Str s = k.sign(i.fingerprint()); std::find(i.sigs.begin(), i.sigs.end(), s) == i.sigs.end()) i.sigs.push_back(s);
      std::sort(i.sigs.begin(), i.sigs.end());
      Strs refs;
      for (auto &r : i.refs) refs.push_back(baseName(r));
      Str text = "StorePath: " + p + "\nURL: " + url + "\nCompression: " + kind + "\nFileHash: sha256:" + f.base32() + "\nFileSize: " +
          std::to_string(size) + "\nNarHash: sha256:" +
             i.hash.base32() + "\nNarSize: " + std::to_string(i.narSize) + "\nReferences: " + joinStr(" ", refs) + "\n";
      if (!i.deriver.empty()) text += "Deriver: " + baseName(i.deriver) + "\n";
      for (auto &s : i.sigs) text += "Sig: " + s + "\n";
      if (!i.ca.empty()) text += "CA: " + i.ca + "\n";
      return text;
    } catch (...) {
      unlink(part.c_str());
      throw;
    }
  }
};
void copyToCache(const Str &uri, const StrSet &paths) {
  CacheWriter to(uri);
  StrSet have = to.have(paths), others;
  Strs todo;
  for (auto &p : inOrder(paths))
    if (!have.count(p)) todo.push_back(p);
  logMsg("copying " + std::to_string(todo.size()) + " paths to '" + to.web.name + "'...");
  std::map<Str, Str> texts, needs;
  StrSet going(todo.begin(), todo.end());
  for (auto &p : todo)
    for (auto i = store.query(p); auto &r : i->refs)
      if (!going.count(r) && !have.count(r)) others.insert(r), needs[r] = p;
  have = to.have(others);
  for (auto &[r, p] : needs)
    if (!have.count(r)) throw Error("cannot add '" + p + "' to the binary cache because the reference '" + r + "' is not valid");
  std::mutex mu;
  size_t written = 0;
  parallelFor(todo.size(), 4, [&](size_t n) {
    const Str &p = todo[n];
    if (verbosity) logMsg("copying path '" + p + "' to '" + to.web.name + "'...");
    Str text = to.archive(*store.query(p), [&](const Sink &s) { narDump(p, s); }, n);
    // a path is in the cache when all that it refers to is
    std::lock_guard<std::mutex> g(mu);
    texts[p] = text;
    for (; written < todo.size() && texts.count(todo[written]); written++) to.placeInfo(todo[written], texts[todo[written]]);
  });
  for (auto &r : topRealisations) to.placeRealisation(r);   // of what the command names, as stock Nix has it
}
}  // namespace
StrSet allOfCache(const Str &uri) {
  const Str dir = cacheDir(webCache(uri).base);
  StrSet r;
  for (auto &n : listDir(dir))
    if (endsWith(n, ".narinfo"))
      for (auto &l : splitStr(readFile(dir + "/" + n), '\n'))
        if (startsWith(l, "StorePath: ") && isStorePath(trim(l.substr(11)))) r.insert(trim(l.substr(11)));
  return r;
}

// --- the two ends of a copy, for all but this store and a cache ---
void Side::realisation(const Realisation &r) {
  warnMsg("'" + name + "' does not get to know that '" + r.path + "' is output '" + r.out + "' of a content-addressed derivation");
}
void Side::give(const PathInfo &i, const Sink &to) {
  get(i, [&](const Source &s) {
    char b[65536];
    for (uint64_t left = i.narSize; left;) {
      size_t k = (size_t)std::min<uint64_t>(left, sizeof b);
      s(b, k), to(b, k), left -= k;
    }
  });
}
namespace {
struct ThisStore : Side {
  ThisStore() { name = storeRoot; }
  std::map<Str, PathInfo> infos(const StrSet &top, bool closure, bool all) override {
    std::map<Str, PathInfo> r;
    for (auto &p : all ? store.allPaths() : closure ? store.closure(top) : top)
      if (auto i = store.query(p)) r[p] = *i;
    return r;
  }
  StrSet have(const StrSet &paths) override {
    StrSet r;
    for (auto &p : paths)
      if (store.valid(p)) r.insert(p);
    return r;
  }
  void get(const PathInfo &, const std::function<void(const Source &)> &) override { throw Error("a store is not copied to itself"); }
  void give(const PathInfo &i, const Sink &to) override { narDump(i.path, to); }
  void put(const PathInfo &i, const Give &) override { throw Error("a store is not copied to itself: '" + i.path + "'"); }
  std::optional<Str> log(const Str &drv) override {
    Str l = buildLog(drv);
    return l.empty() ? std::nullopt : std::optional<Str>(l);
  }
  void putLog(const Str &drv, const Str &text) override { keepLog(drv, text); }
  void addSigs(const PathInfo &i, const Strs &sigs) override { store.addSigs(i.path, sigs); }
};
struct OtherDir : Side {
  Peer peer;
  explicit OtherDir(const Str &dir) : peer(dir) { name = dir; }
  std::map<Str, PathInfo> infos(const StrSet &top, bool closure, bool all) override { return peer.infos(top, closure, all); }
  StrSet have(const StrSet &paths) override {
    StrSet r;
    for (auto &[p, i] : peer.infos(paths, false, false)) r.insert(p);
    return r;
  }
  void get(const PathInfo &i, const std::function<void(const Source &)> &use) override {
    Json q = Json::object();
    q["op"] = "get", q["path"] = i.path;
    peer.say(q);
    use([&](char *p, size_t n) { peer.in.read(p, n); });
  }
  void put(const PathInfo &i, const Give &give) override {
    Json q = Json::object();
    q["op"] = "put", q["info"] = infoJson(i);
    peer.say(q), peer.answer();
    bool stopped = false;
    try {
      give([&](const char *s, size_t n) {
        stopped = true;
        writeAll(peer.to, s, n);
        stopped = false;
      });
    } catch (Error &) {
      if (stopped) peer.answer();   // says why it reads no more
      throw;
    }
    peer.answer();
  }
  void realisation(const Realisation &r) override {
    Json q = Json::object();
    q["op"] = "realisation", q["info"] = r.json();
    peer.say(q), peer.answer();
  }
  std::optional<Str> log(const Str &drv) override {
    Json q = Json::object();
    q["op"] = "log", q["path"] = drv;
    peer.say(q);
    uint64_t n = (uint64_t)peer.answer().get("size")->i;
    if (!n) return {};
    Str s(n, '\0');
    peer.in.read(s.data(), n);
    return s;
  }
  void putLog(const Str &drv, const Str &text) override {
    Json q = Json::object();
    q["op"] = "put-log", q["path"] = drv, q["size"] = Json((uint64_t)text.size());
    peer.say(q), writeAll(peer.to, text.data(), text.size()), peer.answer();
  }
  void build(const Strs &want) override {
    Json q = Json::object();
    q["op"] = "build", q["paths"] = Json::array();
    for (auto &w : want) q["paths"].push(Json(w));
    peer.say(q), peer.answer();
  }
  void root(const Str &link, const Str &path) override {
    Json q = Json::object();
    q["op"] = "root", q["link"] = link, q["path"] = path;
    peer.say(q), peer.answer();
  }
  void profile(const Str &at, const Str &path) override {
    Json q = Json::object();
    q["op"] = "profile", q["at"] = at, q["path"] = path;
    peer.say(q), peer.answer();
  }
};
struct OtherMachine : Side {
  std::unique_ptr<RemoteStore> r;
  explicit OtherMachine(const Str &uri) : r(connectRemote(uri)) { name = r->name; }
  std::map<Str, PathInfo> infos(const StrSet &top, bool closure, bool all) override { return r->infos(all ? r->all() : top, closure && !all); }
  StrSet have(const StrSet &paths) override { return r->have(paths, S.substituteThere); }
  void get(const PathInfo &i, const std::function<void(const Source &)> &use) override { r->get(i, use); }
  void put(const PathInfo &i, const Give &give) override { r->put(i, give); }
  void putLog(const Str &drv, const Str &text) override { r->putLog(drv, text); }
  void addSigs(const PathInfo &i, const Strs &sigs) override { r->addSigs(i.path, sigs); }
  void build(const Strs &want) override { r->buildAll(want); }
  Json about() override { return r->about(); }
  void realisation(const Realisation &x) override {
    if (!r->addRealisation(x)) Side::realisation(x);
  }
};
struct Cache : Side {   // as the one end when the other is not this store
  Str uri;
  std::unique_ptr<CacheWriter> w;
  Cache(const Str &u, bool write) : uri(u) {
    if (write) w = std::make_unique<CacheWriter>(u);
    name = webCache(u, &rest).name;
  }
  StrMap rest;
  std::map<Str, PathInfo> infos(const StrSet &top, bool closure, bool) override { return cacheInfos(uri, top, closure); }
  StrSet have(const StrSet &paths) override { return w->have(paths); }
  void get(const PathInfo &i, const std::function<void(const Source &)> &use) override { cacheArchive(i.path, use); }
  void put(const PathInfo &i, const Give &give) override { w->placeInfo(i.path, w->archive(i, give)); }
  std::optional<Str> log(const Str &drv) override { return webGet(webCache(uri, &rest), "log/" + baseName(drv)); }
  void putLog(const Str &drv, const Str &text) override { writer().placeLog(drv, text); }
  void addSigs(const PathInfo &i, const Strs &sigs) override { writer().addSigs(i.path, sigs); }
  CacheWriter &writer() {
    if (!w) w = std::make_unique<CacheWriter>(uri);
    return *w;
  }
};
}  // namespace

bool isCache(const Str &uri) {
  for (auto *x : {"file://", "https://", "http://", "s3://"})
    if (startsWith(uri, x)) return true;
  return false;
}
// the directory of a local store
static Str localStore(const Str &uri) {
  UriParts u = parseStoreUri(uri);
  if (u.base != "local" && u.base != "local://" && u.base.find("://") != Str::npos) throw Error("the store '" + u.base +
      "' is not supported: only directories, 'local?root=DIR', other machines (ssh://, ssh-ng://), 'daemon' "
      "and binary caches (file://, https://, http://, s3://)");
  Str dir = storeDirArg(uri);
  if (dir == "/" || dir == "/nix" || startsWith(dir, "/nix/")) throw Error("the host's own store is 'daemon' in 'nix copy'");
  return dir;
}
std::unique_ptr<Side> sideOf(const Str &uri, bool write) {
  if (uri.empty()) return std::make_unique<ThisStore>();
  if (isRemoteUri(uri)) return std::make_unique<OtherMachine>(uri);
  if (isCache(uri)) return std::make_unique<Cache>(uri, write);
  Str dir = localStore(uri);
  if (!write && !exists(dir + "/nix/var/nix/db/db.sqlite")) throw Error("there is no Nix store in '" + dir + "'");
  return std::make_unique<OtherDir>(dir);
}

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
      } else if (op == "realisation") {
        auto r = Realisation::parse(*q->get("info"));
        if (!trustedRealisation(r)) throw Error("cannot register realisation '" + r.id + "!" + r.out + "' ('" + r.path +
            "') because neither it nor its path has a signature by a trusted key");
        store.addRealisation(r);
        say(a);
      } else if (op == "log") {
        Str l = buildLog(q->str("path"));
        a["size"] = Json((uint64_t)l.size());
        say(a), writeAll(1, l.data(), l.size());
      } else if (op == "put-log") {
        Str l((size_t)q->get("size")->i, '\0');
        in.read(l.data(), l.size());
        keepLog(q->str("path"), l);
        say(a);
      } else if (op == "build") {
        StrSet want;
        for (auto &p : q->get("paths")->a) want.insert(p.s);
        realise(want), say(a);
      } else if (op == "root") {
        store.addRoot(q->str("link"), q->str("path")), say(a);
      } else if (op == "profile") {
        addToProfile(q->str("at"), q->str("path")), say(a);
      } else throw Error("unknown request");
    } catch (Error &e) {
      Json a = Json::object();
      a["error"] = e.what();
      say(a);
    }
  return 0;
}

void copyBetween(Side &from, Side &to, std::map<Str, PathInfo> &infos, const Str &where) {
  StrSet want, seen;
  for (auto &[p, i] : infos) want.insert(p);
  const StrSet have = to.have(want);
  Strs order;
  std::function<void(const Str &)> visit = [&](const Str &p) {
    auto i = infos.find(p);
    if (i == infos.end() || !seen.insert(p).second) return;
    for (auto &r : i->second.refs) visit(r);
    if (!have.count(p)) order.push_back(p);
  };
  for (auto &[p, i] : infos) visit(p);
  const bool here = dynamic_cast<ThisStore *>(&to);
  logMsg("copying " + std::to_string(order.size()) + " paths " + where + "...");
  if (watch) watch->expect(BuildWatch::copyPath, order.size());
  for (auto &p : order) {
    if (verbosity) logMsg("copying path '" + p + "' " + where + "...");
    const PathInfo &i = infos[p];
    Watched seen(BuildWatch::copyPath, "copying path '" + p + "' " + where, {p, from.name, to.name});
    Copied some{seen.id, i.narSize};
    if (here) mayAdd(i), from.get(i, [&](const Source &s) { receivePath(i, some.of(s)); });
    else to.put(i, [&](const Sink &s) {
      from.give(i, [&](const char *d, size_t n) { s(d, n), some.add(n); });
    });
  }
}

int cmdCopy(const Strs &pos) {
  // --store is the end that is not named, as in stock Nix
  if (!elsewhere.empty()) (S.from.empty() ? S.from : S.to.empty() ? S.to : throw Error("'nix copy' takes '--from' and '--to', or one of them and '--store'")) = elsewhere;
  if (S.from.empty() && S.to.empty()) throw Error("you must pass '--from' or '--to'");
  if (S.noCheckSigs) conf.requireSigs = false;
  if (S.substituteThere && !isRemoteUri(S.to)) throw Error("'--substitute-on-destination' is for copies to ssh:// and ssh-ng:// stores");
  if (!S.profile.empty() && (isCache(S.to) || isRemoteUri(S.to))) throw Error("'--profile' is for copies to a store in a directory, not to '" + S.to + "'");
  signal(SIGPIPE, SIG_IGN);
  if (S.all && !pos.empty()) throw Error("'--all' does not expect arguments");
  if (!S.from.empty() && S.all && isCache(S.from) && !startsWith(S.from, "file://"))
    throw Error("'--all' is not possible with '" + parseStoreUri(S.from).base + "': it does not say what it has");
  if (isCache(S.from)) {
    StrMap rest;
    WebCache c = webCache(S.from, &rest);
    for (auto &[k, v] : rest) throw Error("parameter '" + k + "' is not supported with '--from'");
    if (startsWith(S.from, "file://")) cacheDir(c.base);
  }
  // a wrong store is an error before anything is built
  std::unique_ptr<Side> to;
  if (!S.to.empty() && !(S.from.empty() && isCache(S.to))) to = sideOf(S.to, true);
  StrSet top;
  if (!S.all) top = installablePaths(pos, S.from.empty(), S.derivation, !S.fromStdin);
  else if (isCache(S.from)) top = allOfCache(S.from);
  auto links = [&] {
    size_t n = 0;
    if (!S.outLink.empty())
      for (auto &p : top) store.addRoot(S.outLink + (n ? "-" + std::to_string(n) : ""), p), n++;
    if (!S.profile.empty()) {
      if (top.size() != 1) throw Error("'--profile' requires that the arguments produce a single store path, but there are " + std::to_string(top.size()));
      if (S.to.empty()) addToProfile(S.profile, *top.begin());
      else to->profile(S.profile, *top.begin());
    }
    return 0;
  };
  if (S.from.empty() && isCache(S.to)) {
    if (S.all) top = store.allPaths();
    copyToCache(S.to, S.noRecursive || S.all ? top : store.closure(top));
    return links();
  }
  if (S.to.empty() && isCache(S.from)) {
    copyFromCache(S.from, top, !S.noRecursive);
    return links();
  }
  const bool here = S.to.empty();
  if (here) to = std::make_unique<ThisStore>();
  if (isCache(S.from) && !here) conf.requireSigs = false;   // the receiving store decides, and was told to
  auto from = sideOf(S.from, false);
  auto infos = from->infos(top, !S.noRecursive, S.all && !isCache(S.from));
  StrSet missing;
  for (auto &p : top)
    if (!infos.count(p)) missing.insert(p);
  if (!missing.empty())
    for (auto have = to->have(missing); auto &p : missing)
      if (!have.count(p)) throw Error("path '" + p + "' is not valid in '" + from->name + "'");
  copyBetween(*from, *to, infos, here ? "from '" + from->name + "'" : S.from.empty() ? "to '" + to->name + "'"
      : "from '" + from->name + "' to '" + to->name + "'");
  if (S.from.empty())
    for (auto &r : topRealisations) to->realisation(r);
  if (S.all)
    for (auto &[p, i] : infos) top.insert(p);
  return links();
}
