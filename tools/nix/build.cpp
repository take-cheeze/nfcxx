#include "build.hpp"
#include "storecmd.hpp"
#include "web.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <lzma.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>
#include <unordered_map>

// --- decompression ---
std::atomic<int> builderFailed;

namespace {
struct Reader {
  virtual ~Reader() = default;
  virtual size_t read(char *b, size_t n) = 0;   // 0 at the end
};
struct FdReader : Reader {
  int fd;
  explicit FdReader(int f) : fd(f) {}
  size_t read(char *b, size_t n) override {
    for (;;) {
      ssize_t r = ::read(fd, b, n);
      if (r >= 0) return (size_t)r;
      if (errno != EINTR) sysErr("reading a download");
    }
  }
};
struct XzReader : Reader {
  Reader &in;
  lzma_stream s = LZMA_STREAM_INIT;
  char buf[65536];
  bool eof = false, done = false;
  explicit XzReader(Reader &r) : in(r) {
    if (lzma_stream_decoder(&s, UINT64_MAX, LZMA_CONCATENATED) != LZMA_OK) throw Error("cannot start the xz decoder");
  }
  ~XzReader() override { lzma_end(&s); }
  size_t read(char *b, size_t n) override {
    s.next_out = (uint8_t *)b, s.avail_out = n;
    while (!done && s.avail_out == n) {
      if (!s.avail_in && !eof) {
        s.next_in = (uint8_t *)buf;
        s.avail_in = in.read(buf, sizeof buf);
        eof = !s.avail_in;
      }
      lzma_ret r = lzma_code(&s, eof ? LZMA_FINISH : LZMA_RUN);
      if (r == LZMA_STREAM_END) done = true;
      else if (r != LZMA_OK) throw Error("error while decompressing an xz file (truncated or damaged)");
    }
    return n - s.avail_out;
  }
};
struct ZstdReader : Reader {
  Reader &in;
  ZSTD_DStream *d = ZSTD_createDStream();
  char buf[65536];
  ZSTD_inBuffer ib{buf, 0, 0};
  size_t last = 0;
  bool eof = false;
  explicit ZstdReader(Reader &r) : in(r) {
    if (!d) throw Error("cannot start the zstd decoder");
  }
  ~ZstdReader() override { ZSTD_freeDStream(d); }
  size_t read(char *b, size_t n) override {
    ZSTD_outBuffer o{b, n, 0};
    while (!o.pos) {
      if (ib.pos == ib.size && !eof) {
        ib = {buf, in.read(buf, sizeof buf), 0};
        eof = !ib.size;
      }
      if (eof) {
        if (last) throw Error("error while decompressing a zstd file (truncated)");
        return 0;
      }
      last = ZSTD_decompressStream(d, &o, &ib);
      if (ZSTD_isError(last)) throw Error("error while decompressing a zstd file");
    }
    return o.pos;
  }
};
Source sourceOf(Reader &r, Hasher *h = nullptr) {
  // buffered: a NAR is read in many small pieces
  auto buf = std::make_shared<std::vector<char>>(65536);
  auto pos = std::make_shared<std::pair<size_t, size_t>>(0, 0);
  return [&r, h, buf, pos](char *b, size_t n) {
    while (n) {
      if (pos->first == pos->second) {
        pos->first = 0;
        pos->second = r.read(buf->data(), buf->size());
        if (!pos->second) throw Error("unexpected end of the archive");
        if (h) h->update(buf->data(), pos->second);
      }
      size_t k = std::min(n, pos->second - pos->first);
      memcpy(b, buf->data() + pos->first, k);
      b += k, n -= k, pos->first += k;
    }
  };
}

// --- binary caches ---
struct NarInfo {
  PathInfo info;
  Str cache, url, compression;
  uint64_t fileSize = 0;
  Str fileHash;
};
std::unordered_map<Str, std::optional<NarInfo>> narInfos;
bool onlyCopy = false, copyRefs = true;   // set by copyFromCache()

bool signedWell(const PathInfo &i, const Str &cache) {
  if (!conf.requireSigs || i.trustedSigs()) return true;
  if (onlyCopy) throw Error("cannot add path '" + i.path + "' because it lacks a signature by a trusted key");
  warnMsg("ignoring '" + i.path + "' from '" + cache + "': it lacks a signature by a trusted key");
  return false;
}
std::optional<NarInfo> parseNarInfo(const Str &text, const Str &path, const Str &cache) {
  NarInfo n;
  n.cache = cache;
  n.compression = "bzip2";
  try {
    for (auto &l : splitStr(text, '\n')) {
      size_t c = l.find(": ");
      if (c == Str::npos) continue;
      Str k = l.substr(0, c), v = trim(l.substr(c + 2));
      if (k == "StorePath") n.info.path = v;
      else if (k == "URL") n.url = v;
      else if (k == "Compression") n.compression = v;
      else if (k == "FileHash") n.fileHash = v;
      else if (k == "FileSize") n.fileSize = std::stoull(v);
      else if (k == "NarHash") n.info.hash = parseHash(v);
      else if (k == "NarSize") n.info.narSize = std::stoull(v);
      else if (k == "References") {
        for (auto &r : words(v)) n.info.refs.insert(storeDir + "/" + r);
      } else if (k == "Deriver" && v != "unknown-deriver") n.info.deriver = storeDir + "/" + v;
      else if (k == "Sig") n.info.sigs.push_back(v);
      else if (k == "CA") n.info.ca = v;
    }
  } catch (std::exception &) {
    warnMsg("bad .narinfo for '" + path + "' in " + cache);
    return {};
  }
  for (auto &r : n.info.refs)
    if (!isStorePath(r)) return {};
  if (n.info.path != path || n.url.empty() || n.info.hash.algo != "sha256") return {};
  if (!signedWell(n.info, cache)) return {};
  return n;
}

// takes those that another machine has out of TODO
void queryRemote(const Str &cache, Strs &todo);

// asks the caches about PATHS, all at the same time
void queryNarInfos(const StrSet &paths) {
  Strs todo;
  for (auto &p : paths)
    if (!narInfos.count(p)) todo.push_back(p);
  if (conf.offline || !conf.substitute) {
    for (auto &p : todo) narInfos[p] = {};
    return;
  }
  for (auto &cache : conf.substituters) {
    if (todo.empty()) break;
    WebCache web;
    try {
      if (isRemoteUri(cache)) {
        queryRemote(cache, todo);
        continue;
      }
      StrMap ignored;
      web = webCache(cache, startsWith(cache, "s3://") ? nullptr : &ignored);
      if (web.s3) s3Check(web);
    } catch (Error &e) {
      if (onlyCopy) throw;
      static StrSet told;
      if (told.insert(cache).second) warnMsg("substituter '" + cache.substr(0, cache.find('?')) + "' is not used: " + e.what());
      continue;
    }
    const Str &base = web.base;
    TmpDir t;
    std::vector<WebReq> q;
    for (auto &p : todo) q.push_back(webReq(web, base + "/" + p.substr(11, 32) + ".narinfo")), q.back().output = t.path + "/" + p.substr(11, 32);
    auto r = webRun(q);
    Strs left;
    Str bad;
    for (size_t i = 0; i < todo.size(); i++) {
      const Str &p = todo[i];
      const WebAnswer &a = r[i];
      if (!a.code) {
        if (auto n = parseNarInfo(readFile(q[i].output), p, web.s3 ? cache : base)) {
          narInfos[p] = n;
          continue;
        }
      } else if (a.status != 404 && a.status != 403 && a.status != 410 && a.code != 37) bad = a.error;   // 37: no such file
      left.push_back(p);
    }
    if (!bad.empty()) warnMsg("cannot ask the binary cache '" + web.name + "' about some paths: " + bad);
    todo = left;
  }
  for (auto &p : todo) narInfos[p] = {};
}

void withRemote(const Str &uri, const std::function<void(RemoteStore &)> &f);
// what the caches say that outputs of derivations were, by "ID!OUTPUT"
std::map<Str, std::optional<Realisation>> realisationInfos;
void queryRealisations(const StrSet &ids) {
  Strs todo;
  for (auto &i : ids)
    if (!realisationInfos.count(i)) todo.push_back(i);
  if (!conf.offline && conf.substitute)
    for (auto &cache : conf.substituters) {
      if (todo.empty()) break;
      if (isRemoteUri(cache)) {
        try {
          withRemote(cache, [&](RemoteStore &r) {
            std::erase_if(todo, [&](const Str &i) {
              size_t e = i.find('!');
              auto x = r.realisation(i.substr(0, e), i.substr(e + 1));
              if (x) realisationInfos[i] = x;
              return x.has_value();
            });
          });
        } catch (Error &e) {
          warnMsg(e.what());
        }
        continue;
      }
      if (!startsWith(cache, "http://") && !startsWith(cache, "https://") && !startsWith(cache, "file://") && !startsWith(cache, "s3://")) continue;
      TmpDir t;
      WebCache web;
      std::vector<WebAnswer> r;
      try {
        StrMap ignored;
        web = webCache(cache, startsWith(cache, "s3://") ? nullptr : &ignored);
        std::vector<WebReq> q;
        for (auto &i : todo) {
          q.push_back(webReq(web, web.base + "/realisations/" + (web.s3 ? percentEncode(i, "/") : i) + ".doi"));
          q.back().output = t.path + "/" + std::to_string(q.size() - 1);
        }
        r = webRun(q);
      } catch (Error &e) {
        warnMsg(e.what());
        continue;
      }
      Strs left;
      for (size_t n = 0; n < todo.size(); n++) {
        Str f = t.path + "/" + std::to_string(n);
        if (!r[n].code) try {
            auto x = Realisation::parse(Json::parse(readFile(f)));
            if (x.id + "!" + x.out != todo[n]) throw Error("it is for another derivation");
            realisationInfos[todo[n]] = x;
            continue;
          } catch (Error &e) {
            warnMsg("bad realisation '" + todo[n] + "' in " + web.name + ": " + e.what());
          }
        left.push_back(todo[n]);
      }
      todo = left;
    }
  for (auto &i : todo) realisationInfos[i] = {};
}

ino_t inodeOf(const Str &p) {
  struct stat st;
  return lstat(p.c_str(), &st) < 0 ? 0 : st.st_ino;
}

// --- other machines as caches: one connection to each, made again after an error ---
struct Shared {
  std::mutex mu;
  std::unique_ptr<RemoteStore> r;
};
void withRemote(const Str &uri, const std::function<void(RemoteStore &)> &f) {
  static std::mutex mu;
  static std::map<Str, Shared> all;
  Shared *s;
  {
    std::lock_guard<std::mutex> g(mu);
    s = &all[uri];
  }
  std::lock_guard<std::mutex> g(s->mu);
  if (!s->r) s->r = connectRemote(uri);
  try {
    f(*s->r);
  } catch (...) {
    s->r.reset();
    throw;
  }
}
void queryRemote(const Str &cache, Strs &todo) {
  std::map<Str, PathInfo> infos;
  withRemote(cache, [&](RemoteStore &r) { infos = r.infos(StrSet(todo.begin(), todo.end()), false); });
  std::erase_if(todo, [&](const Str &p) {
    auto i = infos.find(p);
    if (i == infos.end() || !signedWell(i->second, cache)) return false;
    narInfos[p] = NarInfo{i->second, cache, "", "none", i->second.narSize};
    return true;
  });
}

// gives USE the archive of a path from where it was found. Its size and hash are checked at the end
void readArchive(const NarInfo &n, const std::function<void(const Source &)> &use) {
  const Str &p = n.info.path;
  Hasher h("sha256");
  auto check = [&] {
    if (h.size != n.info.narSize || !(h.finish() == n.info.hash)) throw Error("hash mismatch importing path '" + p + "' from '" + n.cache + "'");
  };
  if (isRemoteUri(n.cache)) {
    withRemote(n.cache, [&](RemoteStore &r) {
      r.get(n.info, [&](const Source &s) {
        use([&](char *b, size_t k) { s(b, k), h.update(b, k); });
      });
      check();
    });
    return;
  }
  StrMap ignored;
  WebCache web = webCache(n.cache, &ignored);
  bool whole = n.url.find("://") != Str::npos;
  if (whole && web.s3) throw Error("the archive of '" + p + "' is said to be at another place than the bucket");
  Str url = whole ? n.url : web.base + "/" + n.url;
  WebReq q = webReq(web, url);
  q.stall = 60;
  WebPipe c(q);
  FdReader raw(c.fd);
  std::unique_ptr<Reader> dec;
  std::unique_ptr<HostPipe> prog;
  Reader *r = &raw;
  const Str &z = n.compression;
  if (z == "xz") dec = std::make_unique<XzReader>(raw), r = dec.get();
  else if (z == "zstd") dec = std::make_unique<ZstdReader>(raw), r = dec.get();
  else if (z == "bzip2" || z == "gzip" || z == "br") {
    prog = std::make_unique<HostPipe>(Strs{z == "br" ? "brotli" : z, "-dc"}, c.fd);
    dec = std::make_unique<FdReader>(prog->fd), r = dec.get();
  } else if (z != "none") throw Error("unknown compression '" + z + "'");
  Error bad("");
  bool failed = false;
  try {
    use(sourceOf(*r, &h));
    char b[4096];
    while (size_t k = r->read(b, sizeof b)) h.update(b, k);
  } catch (Error &e) {
    bad = e, failed = true;
  }
  if (WebAnswer a = c.wait(); a.code && !(failed && a.code == 23))   // 23: we stopped reading
    throw Error("unable to download '" + (web.s3 || whole ? url : web.name + "/" + n.url) + "': " + a.error);
  if (failed) throw bad;
  check();
}

// puts the path in place; registerCopies() makes it valid. REPAIR: it is, and gets new contents
void download(const NarInfo &n, bool repair = false) {
  const Str &p = n.info.path;
  PathLock l(p);
  if (!repair && store.valid(p)) return;
  if (!repair && exists(p)) {   // copied by a run that was stopped before it registered the path
    uint64_t size;
    if (narHash(p, &size) == n.info.hash) return canonicalise(p);
  }
  if (verbosity) logMsg("copying path '" + p + "' from '" + n.cache + "'...");
  const Str from = n.cache.substr(0, n.cache.find('?'));
  Watched seen(BuildWatch::copyPath, "copying path '" + p + "' from '" + from + "'", {p, from, storeRoot});
  for (int attempt = 1;; attempt++) try {
      TmpDir t;
      Copied some{seen.id, n.info.narSize};
      readArchive(n, [&](const Source &s) { narRestore(some.of(s), t.path + "/x"); });
      checkContents(n.info, t.path + "/x");
      if (repair) replacePath(t.path + "/x", p), store.update(n.info);
      else installPath(t.path + "/x", p);
      return;
    } catch (Error &e) {
      if (attempt == 3) throw Error("cannot copy '" + p + "' from '" + n.cache + "': " + e.what());
      sleep((unsigned)attempt);
    }
}

// Registers downloaded paths, given in the order of their references, with the inode of each. They were not locked since
// the download, so another process, not knowing them, can have replaced them.
void registerCopies(const std::vector<PathInfo> &infos, const std::map<Str, ino_t> &inodes) {
  const size_t part = 64;   // locks, so open files, at a time
  for (size_t from = 0; from < infos.size(); from += part) {
    std::vector<PathInfo> now(infos.begin() + (long)from, infos.begin() + (long)std::min(from + part, infos.size()));
    std::map<Str, std::unique_ptr<PathLock>> locks;   // taken in the order of their names, as everywhere
    for (auto &i : now) locks[i.path];
    for (auto &[p, l] : locks) l = std::make_unique<PathLock>(p);
    std::erase_if(now, [](const PathInfo &i) { return store.valid(i.path); });
    for (auto &i : now)
      if (inodeOf(i.path) != inodes.at(i.path)) throw Error("path '" + i.path + "' was replaced by another process while it was copied; run the command again");
    store.registerPaths(now);
  }
}

// --- the sandbox ---
// The sandbox's /bin/sh: a static busybox (x86-64: the one of Nix's own releases; aarch64: nixpkgs' busybox-sandbox-shell).
Str sandboxShell() {
  if (conf.system == "x86_64-linux" || conf.system == "i686-linux") return "/nix/store/l34zf9300cgydgsimmnxvjl9ivjn2yjc-busybox-1.36.1";
  if (conf.system == "aarch64-linux") return "/nix/store/h066cf54yyb9h1zsps6wlqiabr5j065w-busybox-1.37.0";
  return "";
}

struct Mount {
  Str from, to;
  bool readOnly;
};
[[noreturn]] void childFail(const Str &m) {
  dprintf(2, "nfcxx nix: setting up the build environment: %s: %s\n", m.c_str(), strerror(errno));
  _exit(125);
}
void bindTo(const Mount &m) {
  struct stat st;
  if (lstat(m.from.c_str(), &st) < 0) childFail(m.from);
  if (S_ISLNK(st.st_mode)) {
    if (symlink(readLink(m.from).c_str(), m.to.c_str()) < 0) childFail(m.to);
    return;
  }
  if (S_ISDIR(st.st_mode)) {
    if (mkdir(m.to.c_str(), 0755) < 0 && errno != EEXIST) childFail(m.to);
  } else {
    int fd = open(m.to.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) childFail(m.to);
    close(fd);
  }
  if (mount(m.from.c_str(), m.to.c_str(), nullptr, MS_BIND | MS_REC, nullptr) < 0) childFail("binding " + m.from);
  if (m.readOnly) {
    // the builder has the store owner's user id: only the mount keeps it from changing its inputs
    struct statvfs v;
    unsigned long f = MS_REMOUNT | MS_BIND | MS_RDONLY;
    if (statvfs(m.to.c_str(), &v) == 0)
      f |= (v.f_flag & ST_NOSUID ? MS_NOSUID : 0) | (v.f_flag & ST_NODEV ? MS_NODEV : 0) | (v.f_flag & ST_NOEXEC ? MS_NOEXEC : 0) |
           (v.f_flag & ST_NOATIME ? MS_NOATIME : 0) | (v.f_flag & ST_RELATIME ? MS_RELATIME : 0);
    if (mount(nullptr, m.to.c_str(), nullptr, f, nullptr) < 0) childFail("making " + m.from + " read-only");
  }
}
struct Sandbox {
  Str root, builder, dir = "/build", shm = "size=" + conf.text("sandbox-dev-shm-size");
  Strs args;
  StrMap env;
  std::vector<Mount> mounts;
  bool network = false, linux32 = false, kvm = false;
};
[[noreturn]] void sandboxChild(const Sandbox &s, int logFd) {
  dup2(logFd, 1), dup2(logFd, 2);
  int uid = (int)getuid(), gid = (int)getgid();
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  setsid();
  if (unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWIPC | CLONE_NEWUTS | (s.network ? 0 : CLONE_NEWNET)) < 0) childFail("creating namespaces");
  try {
    setMaps(uid, gid, 1000, 100);
  } catch (Error &e) {
    childFail(e.what());
  }
  pid_t pid = fork();
  if (pid < 0) childFail("fork");
  if (pid) {
    int st;
    close(logFd), close(1), close(2);
    syscall(SYS_close_range, 3u, ~0u, 0u);   // another thread's: a pipe that stays open here does not end for its reader
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
  }
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  if (!s.network) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    ifreq r{};
    strcpy(r.ifr_name, "lo");
    r.ifr_flags = IFF_UP | IFF_LOOPBACK | IFF_RUNNING;
    if (fd >= 0) ioctl(fd, SIOCSIFFLAGS, &r), close(fd);
  }
  if (sethostname("localhost", 9) < 0 || setdomainname("(none)", 6) < 0) childFail("setting the host name");
  if (mount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr) < 0) childFail("making mounts private");
  if (mount(s.root.c_str(), s.root.c_str(), nullptr, MS_BIND, nullptr) < 0) childFail("binding the root");
  for (auto &m : s.mounts) bindTo(m);
  Str dev = s.root + "/dev";
  for (auto *d : {"null", "zero", "full", "random", "urandom", "tty"}) bindTo({Str("/dev/") + d, dev + "/" + d, false});
  if (s.kvm && access("/dev/kvm", F_OK) == 0) bindTo({"/dev/kvm", dev + "/kvm", false});
  mkdir((dev + "/shm").c_str(), 0777);
  if (mount("none", (dev + "/shm").c_str(), "tmpfs", 0, s.shm.c_str()) < 0) childFail("mounting /dev/shm");
  mkdir((dev + "/pts").c_str(), 0755);
  if (mount("none", (dev + "/pts").c_str(), "devpts", 0, "newinstance,mode=0620,ptmxmode=0666") == 0) {
    if (symlink("pts/ptmx", (dev + "/ptmx").c_str()) < 0) childFail("ptmx");
  }
  for (auto [a, b] : {std::pair{"/proc/self/fd", "/fd"}, {"/proc/self/fd/0", "/stdin"}, {"/proc/self/fd/1", "/stdout"}, {"/proc/self/fd/2", "/stderr"}})
    if (symlink(a, (dev + b).c_str()) < 0) childFail(b);
  // a container that masks parts of /proc does not allow a new one: the host's is bound then
  if (mount("none", (s.root + "/proc").c_str(), "proc", 0, nullptr) < 0 && mount("/proc", (s.root + "/proc").c_str(), nullptr, MS_BIND | MS_REC, nullptr) < 0)
    childFail("mounting /proc");
  if (chdir(s.root.c_str()) < 0 || syscall(SYS_pivot_root, ".", ".") < 0 || umount2(".", MNT_DETACH) < 0 || chdir(s.dir.c_str()) < 0) childFail("entering the root");
  if (s.linux32) personality(PER_LINUX32);
  int cur = personality(0xffffffff);
  if (cur != -1) personality((unsigned long)cur | ADDR_NO_RANDOMIZE);
  rlimit none{0, RLIM_INFINITY};
  setrlimit(RLIMIT_CORE, &none);
  prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
  umask(022);
  int nul = open("/dev/null", O_RDONLY);
  dup2(nul, 0);
  syscall(SYS_close_range, 3u, ~0u, 0u);
  signal(SIGPIPE, SIG_DFL);
  sigset_t none2;
  sigemptyset(&none2);
  sigprocmask(SIG_SETMASK, &none2, nullptr);
  std::vector<Str> e;
  for (auto &[k, v] : s.env) e.push_back(k + "=" + v);
  std::vector<char *> ev, av;
  for (auto &x : e) ev.push_back(x.data());
  ev.push_back(nullptr);
  Str b = s.builder, b0 = baseName(b);
  Strs args = s.args;
  av.push_back(b0.data());
  for (auto &x : args) av.push_back(x.data());
  av.push_back(nullptr);
  execve(b.c_str(), av.data(), ev.data());
  dprintf(2, "nfcxx nix: executing '%s': %s\n", b.c_str(), strerror(errno));
  _exit(1);
}

// the store paths whose hash part occurs in a NAR
struct RefScan {
  const std::unordered_map<std::string_view, const Str *> &want;
  StrSet found;
  Str tail;
  static bool b32(unsigned char c) {
    static const auto t = [] {
      std::array<bool, 256> a{};
      for (char x : Str("0123456789abcdfghijklmnpqrsvwxyz")) a[(unsigned char)x] = true;
      return a;
    }();
    return t[c];
  }
  void scan(std::string_view s) {
    for (size_t i = 0; i + 32 <= s.size();) {
      size_t j = 32;
      while (j && b32((unsigned char)s[i + j - 1])) j--;
      if (j) {
        i += j;
        continue;
      }
      auto it = want.find(s.substr(i, 32));
      if (it != want.end()) found.insert(*it->second);
      i++;
    }
  }
  void add(const char *p, size_t n) {
    Str edge = tail + Str(p, std::min<size_t>(n, 31));
    scan(edge);
    scan({p, n});
    if (n >= 31) tail.assign(p + n - 31, 31);
    else {
      tail.append(p, n);
      if (tail.size() > 31) tail.erase(0, tail.size() - 31);
    }
  }
};

// --- attributes of a derivation, from its environment or its structured attributes ---
struct DrvAttrs {
  const Derivation &d;
  std::optional<Json> js;
  explicit DrvAttrs(const Derivation &x) : d(x) {
    if (d.env.count("__json")) js = Json::parse(d.get("__json"));
  }
  bool flag(const Str &k, bool def = false) const {
    if (js) {
      auto *j = js->get(k);
      return j && j->kind == Json::Bool ? j->b : def;
    }
    return d.env.count(k) ? d.get(k) == "1" : def;
  }
  std::optional<Strs> list(const Str &k) const {
    if (js) {
      auto *j = js->get(k);
      if (!j || j->kind != Json::Array) return {};
      Strs r;
      for (auto &x : j->a) r.push_back(x.s);
      return r;
    }
    if (!d.env.count(k)) return {};
    return words(d.get(k));
  }
};

Str registrationText(const StrSet &paths) {
  Str r;
  for (auto &p : paths) {
    auto i = store.query(p);
    r += p + "\n\n" + std::to_string(i->refs.size()) + "\n";
    for (auto &x : i->refs) r += x + "\n";
  }
  return r;
}
Json closureJson(const StrSet &paths) {
  Json l = Json::array();
  for (auto &p : paths) {
    auto i = store.query(p);
    Json j = Json::object();
    j["path"] = p, j["narHash"] = "sha256:" + i->hash.base32(), j["narSize"] = Json(i->narSize), j["valid"] = Json(true);
    Json r = Json::array();
    for (auto &x : i->refs) r.push(Json(x));
    j["references"] = r;
    uint64_t c = 0;
    for (auto &x : store.closure({p})) c += store.query(x)->narSize;
    j["closureSize"] = Json(c);
    if (!i->ca.empty()) j["ca"] = i->ca;
    l.push(j);
  }
  return l;
}
Str attrsShell(const Json &js) {
  auto simple = [](const Json &j) -> std::optional<Str> {
    switch (j.kind) {
      case Json::String: return shellQuote(j.s);
      case Json::Int: return std::to_string(j.i);
      case Json::Float:
        if (j.d == (double)(int64_t)j.d) return std::to_string((int64_t)j.d);
        return {};
      case Json::Null: return "''";
      case Json::Bool: return j.b ? "1" : "";
      default: return {};
    }
  };
  Str r;
  for (auto &[k, v] : js.o) {
    if (k.empty() || isdigit((unsigned char)k[0]) || !std::all_of(k.begin(), k.end(), [](unsigned char c) { return isalnum(c) || c == '_'; })) continue;
    if (auto s = simple(v)) r += "declare " + k + "=" + *s + "\n";
    else if (v.kind == Json::Array || v.kind == Json::Object) {
      Str x;
      bool ok = true;
      for (auto &e : v.a) {
        auto s2 = simple(e);
        if (!(ok = ok && s2)) break;
        x += *s2 + " ";
      }
      if (ok)
        for (auto &[n, e] : v.o) {
          auto s2 = simple(e);
          if (!(ok = ok && s2)) break;
          x += "[" + shellQuote(n) + "]=" + *s2 + " ";
        }
      if (ok) r += Str("declare ") + (v.kind == Json::Array ? "-a " : "-A ") + k + "=(" + x + ")\n";
    }
  }
  return r;
}

Str logFile(const Str &drv) {
  Str b = baseName(drv);
  return "/nix/var/log/nix/drvs/" + b.substr(0, 2) + "/" + b.substr(2);
}

Str locateLink(Str p) {   // follows a chain of links: /etc/resolv.conf often is one
  struct stat st;
  for (int i = 0; i < 40 && lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode); i++) {
    Str t = readLink(p);
    p = canonPath(t[0] == '/' ? t : dirName(p) + "/" + t);
  }
  return p;
}

struct TmpBuild {   // kept when asked: a failed build's directory
  Str path;
  bool keep = false;
  TmpBuild() {
    const Str dir = conf.text("build-dir");
    if (!dir.empty() && dir[0] != '/') throw Error("setting 'build-dir' needs an absolute path, not '" + dir + "'");
    Str t = (dir.empty() ? "/nix/var/nix/builds" : dir) + "/nfcxx-XXXXXX";
    mkdirs(dirName(t));
    if (!mkdtemp(t.data())) sysErr("creating a build directory");
    path = t;
  }
  ~TmpBuild() {
    if (!keep) try {
        removeAll(path);
      } catch (std::exception &) {
      }
  }
};

void checkRefs(const DrvAttrs &at, const Str &output, const PathInfo &info, const std::map<Str, PathInfo> &made) {
  auto closure = [&] {
    StrSet seen;
    Strs todo{info.path};
    while (!todo.empty()) {
      Str p = todo.back();
      todo.pop_back();
      if (!seen.insert(p).second) continue;
      const StrSet *refs = nullptr;
      std::optional<PathInfo> q;
      for (auto &[k, m] : made)
        if (m.path == p) refs = &m.refs;
      if (!refs) q = store.query(p), refs = &q->refs;
      todo.insert(todo.end(), refs->begin(), refs->end());
    }
    return seen;
  };
  auto resolve = [&](const Strs &l) {
    StrSet r;
    for (auto &x : l) r.insert(made.count(x) ? made.at(x).path : x);
    return r;
  };
  auto check = [&](const std::optional<Strs> &l, bool allowed, bool recursive, const char *name) {
    if (!l) return;
    StrSet spec = resolve(*l), have = recursive ? closure() : info.refs;
    if (recursive && !allowed) have.erase(info.path);
    if (recursive && allowed) have.erase(info.path);
    Strs bad;
    for (auto &r : have)
      if ((spec.count(r) > 0) != allowed) bad.push_back(r);
    if (!bad.empty()) throw Error("output '" + info.path + "' is not allowed to refer to the following paths (" + name + "):\n  " + joinStr("\n  ", bad));
  };
  auto run = [&](auto get) {
    check(get("allowedReferences"), true, false, "allowedReferences");
    check(get("disallowedReferences"), false, false, "disallowedReferences");
    check(get("allowedRequisites"), true, true, "allowedRequisites");
    check(get("disallowedRequisites"), false, true, "disallowedRequisites");
  };
  if (!at.js) return run([&](const char *k) { return at.list(k); });
  auto *oc = at.js->get("outputChecks");
  auto *c = oc ? oc->get(output) : nullptr;
  if (!c) return;
  run([&](const char *k) -> std::optional<Strs> {
    auto *j = c->get(k);
    if (!j || j->kind != Json::Array) return {};
    Strs r;
    for (auto &x : j->a) r.push_back(x.s);
    return r;
  });
  if (auto *m = c->get("maxSize"); m && (int64_t)info.narSize > m->i) throw Error("path '" + info.path + "' is too large at " + std::to_string(info.narSize) + " bytes; limit is " + std::to_string(m->i));
}

void fetchurlBuiltin(const Derivation &d, const Str &out, const std::function<void(const Str &)> &log) {
  Str url = d.get("url");
  TmpDir t;
  log("downloading '" + url + "'...\n");
  Str f = t.path + "/f";
  WebReq q;
  q.output = f;
  bool have = false;
  if (auto &o = d.outputs.begin()->second; !o.hash.empty() && o.hashAlgo.find(':') == Str::npos)   // servers that have files by their hash
    for (auto &m : conf.items("hashed-mirrors")) {
      q.url = m + (endsWith(m, "/") ? "" : "/") + o.hashAlgo + "/" + o.hash;
      if ((have = !webRun(q).code)) break;
    }
  q.url = url;
  if (WebAnswer a = have ? WebAnswer() : webRun(q); a.code) throw Error("unable to download '" + url + "': " + a.error);
  if (d.get("unpack") == "1") {
    int fd = open(f.c_str(), O_RDONLY | O_CLOEXEC);
    char m[6] = {};
    if (fd < 0 || pread(fd, m, 6, 0) < 0) sysErr("opening '" + f + "'");
    FdReader raw(fd);
    std::unique_ptr<XzReader> x;
    if (!memcmp(m, "\xfd" "7zXZ", 5)) x = std::make_unique<XzReader>(raw);
    narRestore(sourceOf(x ? (Reader &)*x : raw), out);
    close(fd);
  } else {
    copyTree(f, out);
    chmod(out.c_str(), d.get("executable") == "1" ? 0755 : 0644);
  }
}

// at most max-jobs builders run at a time, whoever waits for them
struct Slot {
  static inline std::mutex mu;
  static inline std::condition_variable cv;
  static inline int used = 0;
  bool held = true;
  Slot() {
    std::unique_lock<std::mutex> l(mu);
    cv.wait(l, [] { return used < std::max(1, conf.maxJobs); });
    used++;
  }
  void release() {
    if (!held) return;
    std::lock_guard<std::mutex> l(mu);
    held = false, used--, cv.notify_one();
  }
  ~Slot() { release(); }
};

void noteRealisations(const Str &drv) {   // of the outputs that are there; stock Nix does it for all derivations when it has the feature
  if (!conf.features.count("ca-derivations") || store.readDrv(drv).impure()) return;
  for (auto &[k, o] : store.readDrv(drv).outputs)
    if (auto p = store.outputPath(drv, k); p && store.valid(*p)) store.addRealisation({store.realisationId(drv, k), k, *p, {}});
}

std::mutex buildersMu;
std::set<pid_t> builders;
std::atomic<bool> stopped;

// DRVPATH is one that does not have to be resolved
// post-build-hook: a program of the host, for which an "nfcxx nix" that it starts has this store
void postBuild(const Str &drv, const Strs &made) {
  if (conf.postBuildHook.empty()) return;
  RunOpts o;
  o.env = {{"DRV_PATH", drv}, {"OUT_PATHS", joinStr(" ", made)}, {"NFCXX_NIX_STORE", storeRoot}};
  RunResult r = hostTry({conf.postBuildHook}, o);
  for (auto &l : splitStr(r.out + r.err, '\n'))
    if (!l.empty() && (r.status || conf.printLogs || verbosity)) logMsg("post-build-hook: " + l);
  if (r.status) throw Error("program '" + conf.postBuildHook + "' (the post-build-hook) failed with exit code " + std::to_string(r.status));
}
// pre-build-hook: its output is commands with arguments, a line each, that end with an empty line. There is one
Strs preBuild(const Str &drv, const Str &root) {
  const Str hook = conf.text("pre-build-hook");
  if (hook.empty()) return {};
  RunOpts o;
  o.inheritErr = true;
  o.env = {{"NFCXX_NIX_STORE", storeRoot}};
  Strs r;
  bool paths = false;
  for (auto &l : splitStr(hostRun({hook, drv, hostPath(root)}, o), '\n')) {
    if (paths && !l.empty()) r.push_back(l);
    else if (paths) paths = false;
    else if (l == "extra-sandbox-paths" || l == "extra-chroot-dirs") paths = true;
    else if (!l.empty()) throw Error("unknown pre-build hook command '" + l + "'");
  }
  return r;
}
// diff-hook: shows how two results of a build differ
void showDiff(const Str &was, const Str &now, const Str &drv, const Str &tmp) {
  const Str hook = conf.text("diff-hook");
  if (!conf.on("run-diff-hook") || hook.empty()) return;
  RunOpts o;
  o.cwd = "/", o.env = {{"NFCXX_NIX_STORE", storeRoot}};
  RunResult r = hostTry({hook, hostPath(was), hostPath(now), drv, hostPath(tmp)}, o);
  for (auto &l : splitStr(r.out + r.err, '\n'))
    if (!l.empty()) logMsg(l);
  if (r.status) logMsg("error: the diff-hook '" + hook + "' failed with exit code " + std::to_string(r.status));
}
void buildDrv(const Str &drvPath, bool check, const Str &repair) {
  const Derivation &d = store.readDrv(drvPath);
  const bool floating = d.floating();
  std::vector<std::unique_ptr<PathLock>> locks;
  {
    StrSet l;
    for (auto &[k, o] : d.outputs) l.insert(floating ? drvPath + "." + k : o.path);
    for (auto &p : l) locks.push_back(std::make_unique<PathLock>(p));
  }
  bool all = true;
  for (auto &[k, o] : d.outputs) {
    auto p = store.outputPath(drvPath, k);
    all &= p && store.valid(*p);
  }
  if (all && !check) return noteRealisations(drvPath);
  if (check && !all && repair.empty()) throw Error("some outputs of '" + drvPath + "' are not valid, so checking is not possible");
  // where the builder puts its outputs: a floating one gets its name afterwards
  StrMap outs;
  for (auto &[k, o] : d.outputs)
    outs[k] = floating ? makeStorePath("rewrite:" + baseName(drvPath) + ":name:" + k, {"sha256", Str(32, '\0')}, outputName(d.name, k)) : o.path;
  DrvAttrs at(d);
  bool isBuiltin = startsWith(d.builder, "builtin:");
  if (!isBuiltin) {
    if (d.system != conf.system && std::find(conf.extraPlatforms.begin(), conf.extraPlatforms.end(), d.system) == conf.extraPlatforms.end())
      builderFailed |= 100, throw Error("a '" + d.system + "' is required to build '" + drvPath + "', but I am a '" + conf.system + "'");
    if (auto fs = at.list("requiredSystemFeatures"))
      for (auto &f : *fs)
        if (!conf.systemFeatures.count(f)) throw Error("the system feature '" + f + "' is required to build '" + drvPath + "', but it is not in 'system-features'");
    if (at.flag("__noChroot")) throw Error("derivation '" + drvPath + "' has '__noChroot' set, which nfcxx nix does not support: every build is sandboxed");
  }
  if (stopped) throw Error("the build of '" + drvPath + "' was stopped");
  Watched seen(BuildWatch::build, (check ? "checking outputs of '" : "building '") + drvPath + "'", {drvPath, ""});
  if (!serving && !watch) logMsg((check ? "checking outputs of '" : "building '") + drvPath + "'...");

  StrSet inputs = d.inputSrcs;
  for (auto &[k, l] : d.inputDrvs)
    for (auto &o : l) inputs.insert(store.builtPath(k, o));
  inputs = store.closure(inputs);

  Slot slot;
  TmpBuild tmp;
  std::unique_ptr<TmpDir> renamed;
  Str root = tmp.path + "/root";
  const Str dir = canonPath(conf.text("sandbox-build-dir"));
  if (dir.size() < 2 || startsWith(dir + "/", "/nix/")) throw Error("setting 'sandbox-build-dir' has invalid value '" + dir + "'");
  mkdirs("/nix/var/log/nix/drvs/" + baseName(drvPath).substr(0, 2));
  int lf = !conf.on("keep-build-log") ? -1 : open(logFile(drvPath).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  std::deque<Str> last;
  Str line;
  auto log = [&](const Str &s) {
    if (lf >= 0 && write(lf, s.data(), s.size()) < 0) {}
    for (char c : s) {
      if (c != '\n') {
        line += c;
        continue;
      }
      size_t cr = line.rfind('\r');
      if (cr != Str::npos) line = line.substr(cr + 1);
      if (!startsWith(line, "@nix ")) {
        if (watch) watch->line(seen.id, line);
        else if (conf.printLogs || serving) logMsg(serving ? line : d.name + "> " + line);
        last.push_back(line);
        if (last.size() > (size_t)conf.logLines) last.pop_front();
      } else tellPhase(seen.id, line);
      line.clear();
    }
  };
  int status = 0;
  Str over;   // the limit that the builder went over
  if (isBuiltin) {
    mkdirs(root + storeDir);
    if (!outs.count("out")) throw Error("a builtin builder needs the output 'out'");
    const Str &out = outs.at("out"), dest = root + out;
    try {
      if (d.builder == "builtin:fetchurl") fetchurlBuiltin(d, dest, log);
      else if (d.builder == "builtin:buildenv") buildEnvBuiltin(d, dest, out);
      else if (d.builder == "builtin:unpack-channel") unpackChannelBuiltin(d, dest, root + dir + "/channel");
      else throw Error("unsupported builtin builder '" + d.builder.substr(8) + "'");
    } catch (Error &) {
      builderFailed |= 100;
      throw;
    }
  } else {
    Sandbox s;
    s.root = root, s.dir = dir;
    s.network = d.fixed() || d.impure();
    s.linux32 = d.system == "i686-linux" && conf.system != "i686-linux";
    if (auto fs = at.list("requiredSystemFeatures")) s.kvm = std::count(fs->begin(), fs->end(), "kvm");
    for (auto *x : {"/nix/store", dir.c_str(), "/tmp", "/etc", "/dev", "/proc", "/bin", "/usr"}) mkdirs(root + x);
    chmod((root + "/tmp").c_str(), 01777);
    writeFile(root + "/etc/passwd", "root:x:0:0:Nix build user:" + dir + ":/noshell\nnixbld:x:1000:100:Nix build user:" + dir + ":/noshell\nnobody:x:65534:65534:Nobody:/:/noshell\n");
    writeFile(root + "/etc/group", "root:x:0:\nnixbld:!:100:\nnogroup:x:65534:\n");
    writeFile(root + "/etc/hosts", "127.0.0.1 localhost\n::1 localhost\n");
    if (s.network) {
      for (auto *f : {"resolv.conf", "services", "nsswitch.conf"})
        if (access((Str("/etc/") + f).c_str(), R_OK) == 0) copyTree(locateLink(Str("/etc/") + f), root + "/etc/" + f);
      unlink((root + "/etc/hosts").c_str());
      copyTree(locateLink("/etc/hosts"), root + "/etc/hosts");
    }
    for (auto &p : inputs) s.mounts.push_back({p, root + p, true});
    bool haveSh = false;
    auto mount = [&](const Str &x) {
      size_t e = x.find('=');
      Str to = e == Str::npos ? x : x.substr(0, e), from = e == Str::npos ? x : x.substr(e + 1);
      if (endsWith(from, "?")) {
        from.pop_back();
        if (e == Str::npos) to = from;
        if (!exists(from)) return;
      }
      mkdirs(dirName(root + to));
      s.mounts.push_back({from, root + to, true});
      haveSh |= to == "/bin/sh";
    };
    for (auto &x : conf.sandboxPaths) mount(x);
    for (auto &l : preBuild(drvPath, root)) mount(l);
    Str sh = sandboxShell();
    if (!haveSh && !sh.empty() && store.valid(sh)) s.mounts.push_back({sh + "/bin/busybox", root + "/bin/sh", true});

    // the environment
    int cores = conf.cores > 0 ? conf.cores : (int)std::max(1u, std::thread::hardware_concurrency());
    s.env = {{"PATH", "/path-not-set"}, {"HOME", "/homeless-shelter"}, {"NIX_STORE", storeDir}, {"NIX_BUILD_CORES", std::to_string(cores)}};
    StrMap rewrite;
    for (auto &[k, p] : outs) rewrite[placeholder(k)] = p;
    auto rw = [&](Str x) {
      for (auto &[a, b] : rewrite) x = replaceAll(x, a, b);
      return x;
    };
    if (at.js) {
      Json js = *at.js;
      js["outputs"] = Json::object();
      for (auto &[k, p] : outs) js["outputs"][k] = p;
      if (auto *g = js.get("exportReferencesGraph"); g && g->kind == Json::Object)
        for (auto &[k, v] : std::map<Str, Json>(g->o)) {
          StrSet ps;
          if (v.kind == Json::Array)
            for (auto &x : v.a) ps.insert(toStorePath(x.s));
          else ps.insert(toStorePath(v.s));
          js[k] = closureJson(store.closure(ps));
        }
      js = Json::parse(rw(js.dump()));
      writeFile(root + dir + "/.attrs.json", js.dump());
      writeFile(root + dir + "/.attrs.sh", attrsShell(js));
      s.env["NIX_ATTRS_JSON_FILE"] = dir + "/.attrs.json", s.env["NIX_ATTRS_SH_FILE"] = dir + "/.attrs.sh";
    } else {
      StrSet asFile;
      for (auto &x : words(d.get("passAsFile"))) asFile.insert(x);
      for (auto &[k, v] : d.env)
        if (asFile.count(k)) {
          Str n = ".attr-" + hashString("sha256", k).base32();
          writeFile(root + dir + "/" + n, rw(v));
          s.env[k + "Path"] = dir + "/" + n;
        } else s.env[k] = rw(v);
      auto g = words(d.get("exportReferencesGraph"));
      for (size_t i = 0; i + 1 < g.size(); i += 2) {
        if (g[i].find('/') != Str::npos) throw Error("invalid file name '" + g[i] + "' in 'exportReferencesGraph'");
        writeFile(root + dir + "/" + g[i], registrationText(store.closure({toStorePath(g[i + 1])})));
      }
    }
    for (auto *k : {"NIX_BUILD_TOP", "TMPDIR", "TEMPDIR", "TMP", "TEMP", "PWD"}) s.env[k] = dir;
    s.env["NIX_LOG_FD"] = "2", s.env["TERM"] = "xterm-256color";
    if (d.fixed()) s.env["NIX_OUTPUT_CHECKED"] = "1";
    if (s.network) {
      const StrMap set = conf.feature("configurable-impure-env") ? conf.pairs("impure-env") : StrMap();
      if (auto vars = at.list("impureEnvVars"))
        for (auto &v : *vars)
          if (auto i = set.find(v); i != set.end()) s.env[v] = i->second;
          else if (const char *x = getenv(v.c_str())) s.env[v] = x;
      // the host's certificates, when it has its own (a proxy that ends TLS), at a path the sandbox can hold
      for (auto *v : {"NIX_SSL_CERT_FILE", "SSL_CERT_FILE"}) {
        const char *x = getenv(v);
        if (!x || access(x, R_OK) != 0) continue;
        mkdirs(root + "/etc/ssl/certs");
        writeFile(root + "/etc/ssl/certs/ca-certificates.crt", readFile(x));
        s.env["NIX_SSL_CERT_FILE"] = s.env["SSL_CERT_FILE"] = "/etc/ssl/certs/ca-certificates.crt";
        break;
      }
    }
    s.builder = rw(d.builder);
    for (auto &a : d.args) s.args.push_back(rw(a));

    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) sysErr("creating a pipe");
    pid_t pid = fork();
    if (pid < 0) sysErr("fork");
    if (!pid) sandboxChild(s, p[1]);
    {
      std::lock_guard<std::mutex> g(buildersMu);
      builders.insert(pid);
      if (stopped) kill(pid, SIGKILL);
    }
    close(p[1]);
    char b[65536];
    ssize_t n;
    auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const double start = now();
    double heard = start;
    uint64_t bytes = 0;
    const bool limits = conf.timeout || conf.maxSilent;
    auto stop = [&](const Str &why) { over = why, kill(pid, SIGKILL); };   // what it runs dies with it, and then the pipe ends
    auto left = [&] {   // seconds until a limit is reached; stops the builder then
      const double t = now(), all = conf.timeout ? start + (double)conf.timeout - t : 1e6, quiet = conf.maxSilent ? heard + (double)conf.maxSilent - t : 1e6;
      if (over.empty() && std::min(all, quiet) <= 0) {
        builderFailed |= 101;
        stop("timed out after " + std::to_string(all <= 0 ? conf.timeout : conf.maxSilent) + " seconds" + (all <= 0 ? "" : " of silence"));
      }
      return over.empty() ? std::min({all, quiet, 1e6}) : 1e6;
    };
    for (;;) {
      pollfd f{p[0], POLLIN, 0};
      if (const double t = left(); poll(&f, 1, (int)(t * 1000) + 1) == 0) continue;
      if ((n = read(p[0], b, sizeof b)) == 0) break;
      if (n < 0 && errno != EINTR) break;
      if (n < 0 || !over.empty()) continue;
      heard = now(), bytes += (uint64_t)n, log(Str(b, (size_t)n));
      if (conf.maxLog && bytes > conf.maxLog) stop("wrote more than " + std::to_string(conf.maxLog) + " bytes of log output");
    }
    close(p[0]);
    // without taking its number, which may be another's afterwards. The limits also count for a builder that has closed its output
    for (siginfo_t si{};;) {
      const int r = waitid(P_PID, (id_t)pid, &si, WEXITED | WNOWAIT | (limits ? WNOHANG : 0));
      if (r < 0 ? errno != EINTR : si.si_pid != 0) break;
      if (!r) left(), usleep(5000);
    }
    {
      std::lock_guard<std::mutex> g(buildersMu);
      while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
      builders.erase(pid);
    }
    if (!line.empty()) log("\n");
  }
  slot.release();
  if (lf >= 0) close(lf);
  auto tail = [&] {
    Str r;
    if ((!conf.printLogs || (watch && !watch->shows())) && !serving && !last.empty()) {
      r = ";\n       last " + std::to_string(last.size()) + " log lines:";
      for (auto &l : last) r += "\n       > " + l;
      if (conf.on("keep-build-log")) r += "\n       For full logs, run:\n         nfcxx nix log " + drvPath;
    }
    if (tmp.keep) r += "\n       the build directory was kept: " + hostPath(root + dir);
    return r;
  };
  if (!over.empty()) {
    tmp.keep = conf.keepFailed;
    throw Error("builder for '" + drvPath + "' " + over + tail());
  }
  if (status) {
    tmp.keep = conf.keepFailed;
    builderFailed |= 100;
    throw Error("builder for '" + drvPath + "' failed " + (WIFEXITED(status) ? "with exit code " + std::to_string(WEXITSTATUS(status)) : "due to signal " + std::to_string(WTERMSIG(status))) + tail());
  }

  // the outputs: what they refer to, and each after those of them that it refers to
  std::unordered_map<std::string_view, const Str *> cand;
  for (auto &p : inputs) cand[std::string_view(p).substr(11, 32)] = &p;
  for (auto &[k, p] : outs) cand[std::string_view(p).substr(11, 32)] = &p;
  std::map<Str, PathInfo> made;
  StrMap files;
  std::map<Str, StrSet> left;
  for (auto &[k, p] : outs) {
    Str f = files[k] = root + p;
    if (!exists(f)) throw Error("builder for '" + drvPath + "' failed to produce output path for output '" + k + "' at '" + p + "'" + tail());
    canonicalise(f);
    PathInfo &i = made[k];
    i.path = p, i.deriver = drvPath, i.ultimate = true;
    RefScan scan{cand, {}, {}};
    Hasher h("sha256");
    narDump(f, [&](const char *q, size_t n) { h.update(q, n), scan.add(q, n); });
    i.narSize = h.size, i.hash = h.finish(), i.refs = scan.found;
    for (auto &[k2, p2] : outs)
      if (k != k2 && i.refs.count(p2)) left[k].insert(k2);
    left[k];
  }
  Strs order;
  for (bool more = true; more;) {
    more = false;
    for (auto it = left.begin(); it != left.end(); it++) {
      std::erase_if(it->second, [&](const Str &x) { return !left.count(x); });
      if (it->second.empty()) {
        order.push_back(it->first), left.erase(it), more = true;
        break;
      }
    }
  }
  if (!left.empty()) {   // they could never be deleted or copied one by one, nor have paths of their contents
    auto &[k, to] = *left.begin();
    throw Error("cycle detected in build of '" + drvPath + "' in the references of output '" + k + "' from output '" + *to.begin() + "'");
  }
  auto contents = [&](const Str &method, const Str &algo, const Str &k, const Str &self, const StrMap &rewrite) {   // their hash
    struct stat st;
    if (method != "nar" && method != "git" && (lstat(files[k].c_str(), &st) < 0 || !S_ISREG(st.st_mode) || (st.st_mode & S_IXUSR)))
      throw Error("output path '" + outs[k] + "' should be a non-executable regular file since recursive hashing is not enabled"
                  " (one of outputHashMode={flat,text} is true)");
    if (method == "nar" && algo == "sha256" && self.empty() && rewrite.empty()) return made[k].hash;
    return hashModulo(method, algo, files[k], self, rewrite);
  };
  if (d.fixed()) {
    auto &[k, o] = *d.outputs.begin();
    PathInfo &i = made[k];
    Hash got = contents(o.method(), o.algo(), k, "", {});
    if (got.hex() != o.hash)
      builderFailed |= 102, throw Error("hash mismatch in fixed-output derivation '" + drvPath + "':\n         specified: " + parseHash(o.hash, o.algo()).sri() +
                  "\n            got:    " + got.sri());
    if (!i.refs.empty()) throw Error("fixed-output derivation '" + drvPath + "' is not allowed to refer to other store paths, but its output"
        " refers to:\n  " + joinStr("\n  ", Strs(i.refs.begin(), i.refs.end())));
    i.ca = caText(o.method(), got);
  }
  if (floating) {
    TmpDir &t = *(renamed = std::make_unique<TmpDir>());
    StrMap to;   // the hash parts of the outputs, that they had for the builder and that they get
    for (auto &k : order) {
      PathInfo &i = made[k];
      auto &o = d.outputs.at(k);
      Str was = hashPart(outs[k]);
      bool self = i.refs.erase(outs[k]);
      StrSet refs;
      StrMap here;
      for (auto &x : i.refs) {
        Str h = hashPart(x);
        if (to.count(h)) here[h] = to[h], refs.insert(storeDir + "/" + to[h] + x.substr(43));
        else refs.insert(x);
      }
      Hash h = contents(o.method(), o.algo(), k, self ? was : "", here);
      i.path = makeCaPath(o.method(), h, outputName(d.name, k), refs, self), i.ca = caText(o.method(), h);
      to[was] = hashPart(i.path);
      if (self) here[was] = to[was], refs.insert(i.path);
      i.refs = refs;
      if (here.empty()) continue;
      Str f = t.path + "/" + k;
      rewriteTree(files[k], f, here);
      canonicalise(f);
      files[k] = f, i.hash = narHash(f, &i.narSize);
    }
  }
  if (check) {
    for (auto &[k, i] : made) {
      Str have = store.builtPath(drvPath, k);
      if (!repair.empty() && have != repair) continue;
      if (have != i.path || !(store.query(have)->hash == i.hash)) {
        tmp.keep = conf.keepFailed, builderFailed |= 104;
        showDiff(have, files[k], drvPath, root + dir);
        throw Error("derivation '" + drvPath + "' may not be deterministic: output '" + have + "' differs" +
                    (tmp.keep ? " from '" + hostPath(root + outs[k]) + "'" : ""));
      }
      if (!repair.empty()) replacePath(files[k], repair);
    }
    return;
  }
  for (auto &[k, i] : made) checkRefs(at, k, i, made);
  for (auto &f : conf.secretKeys)
    for (auto k = SecretKey::parse(readFile(f)); auto &[o, i] : made) i.sigs.push_back(k.sign(i.fingerprint()));
  Strs built;   // for the hook
  for (auto &[k, i] : made) built.push_back(i.path);
  if (floating) {   // other derivations may have the same outputs
    for (auto &k : order) {
      PathInfo &i = made[k];
      PathLock l(i.path);
      if (!store.valid(i.path)) installPath(files[k], i.path), store.registerPaths({i});
    }
    for (auto &[k, i] : made)
      if (d.impure()) store.noteImpure(drvPath, k, i.path);
      else store.addRealisation({store.realisationId(drvPath, k), k, i.path, {}});
    postBuild(drvPath, built);
    return;
  }
  std::vector<PathInfo> reg;
  for (auto &[k, i] : made)
    if (!store.valid(i.path)) installPath(files[k], i.path), reg.push_back(i);
  store.registerPaths(reg);
  noteRealisations(drvPath);
  postBuild(drvPath, built);
}
}  // namespace

// A realisation makes the contents of its path stand for a derivation, which the path's content address does not show. Stock Nix takes
// one from a cache as it is; here it, or its path, has to be signed.
bool trustedRealisation(const Realisation &r) {
  if (!conf.requireSigs || r.trusted()) return true;
  auto n = narInfos.find(r.path);
  if (n != narInfos.end() && n->second && n->second->info.trustedSigs(false)) return true;
  auto i = store.query(r.path);
  return i && i->trustedSigs(false);
}

void unzstd(const Str &from, const Str &to) {
  int in = open(from.c_str(), O_RDONLY | O_CLOEXEC), out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (in < 0 || out < 0) sysErr("opening '" + (in < 0 ? from : to) + "'");
  FdReader raw(in);
  ZstdReader z(raw);
  std::vector<char> b(1 << 17);
  while (size_t n = z.read(b.data(), b.size()))
    for (size_t k = 0; k < n;) {
      ssize_t w = write(out, b.data() + k, n - k);
      if (w < 0 && errno != EINTR) sysErr("writing '" + to + "'");
      if (w > 0) k += (size_t)w;
    }
  close(in), close(out);
}

bool serving = false;
BuildWatch *watch = nullptr;
void tellPhase(uint64_t id, const Str &line) {
  if (watch) try {
      Json j = Json::parse(line.substr(5));
      if (auto *p = j.get("phase"); p && j.str("action") == "setPhase") watch->phase(id, p->s);
    } catch (Error &) {   // a builder can write anything
    }
}
void stopBuilds() {
  std::lock_guard<std::mutex> g(buildersMu);
  stopped = true;
  for (pid_t p : builders) kill(p, SIGKILL);
}
std::map<Str, std::pair<PathInfo, uint64_t>> offered(const StrSet &paths) {
  queryNarInfos(paths);
  std::map<Str, std::pair<PathInfo, uint64_t>> r;
  for (auto &p : paths)
    if (auto &n = narInfos[p]) r[p] = {n->info, n->fileSize};
  return r;
}
Str buildLogFile(const Str &drv) { return logFile(drv); }
static BuildNeeds needsOf(const Str &drv) {
  const Derivation &d = store.readDrv(drv);
  DrvAttrs at(d);
  BuildNeeds n{d.system, {}, startsWith(d.builder, "builtin:"), at.flag("preferLocalBuild")};
  if (auto l = at.list("requiredSystemFeatures")) n.features = *l;
  if (d.floating() || d.impure()) n.features.push_back("ca-derivations");   // as in Nix: a machine must say that it has it
  return n;
}
BuildReply buildFor(const Str &drvPath, const Derivation &d) {
  Str drv = drvPath;
  auto outputs = [&] {
    std::map<Str, Realisation> r;
    for (auto &[k, o] : d.outputs) r[k] = {store.realisationId(drv, k), k, store.builtPath(drv, k), {}};
    return r;
  };
  if (!d.floating()) {
    bool all = !d.outputs.empty();
    for (auto &[k, o] : d.outputs) all &= !o.path.empty() && store.valid(o.path);
    if (all) return {2, "", {}};
  }
  struct Forget {   // D, which is not the file DRV: what was read of it before, or is afterwards, is that file
    Str drv = {};
    void now() {
      std::lock_guard<std::recursive_mutex> g(store.mu);
      if (!drv.empty()) store.drvs.erase(drv), store.hashes.erase(drv), store.ids.erase(drv);
    }
    ~Forget() { now(); }
  } forget;
  try {
    for (auto &p : d.inputSrcs)
      if (!store.valid(p)) throw Error("the input '" + p + "' of '" + drv + "' is not valid");
    if (d.floating()) {   // its own name, by its contents: what it makes is noted for that
      needFeature(d.impure() ? "impure-derivations" : "ca-derivations");
      store.checkOutputs(d);
      drv = store.addDerivation(d);
    } else {
      for (auto &[k, o] : d.outputs) {
        if (o.path.empty()) throw Error("derivation '" + drv + "' has no path for its output '" + k + "'");
        if (o.hash.empty()) continue;
        if (!d.fixed() || makeCaPath(o.method(), parseHash(o.hash, o.algo()), d.name, {}, false) != o.path)
          throw Error("derivation '" + drv + "' has a wrong path for its output '" + k + "'");
      }
      forget.drv = drv, forget.now();
      std::lock_guard<std::recursive_mutex> g(store.mu);
      store.drvs[drv] = d;
    }
    Str sh = sandboxShell();
    if (conf.sandboxPaths.empty() && !sh.empty()) substitutePaths({sh});
    buildDrv(drv, false, "");
    return {0, "", outputs()};
  } catch (Error &e) {
    return {3, e.what(), {}};   // a permanent failure
  }
}
void substitutePaths(const StrSet &paths) {
  StrSet have;
  for (auto &p : paths)
    if (!store.valid(p)) have.insert(p);
  queryNarInfos(have);
  std::erase_if(have, [](const Str &p) { return !narInfos[p]; });
  if (!have.empty()) try {
      realise(have);
    } catch (Error &e) {
      warnMsg(e.what());
    }
}
StrSet inCache(StrSet paths) {
  queryNarInfos(paths);
  std::erase_if(paths, [](const Str &p) { return !narInfos[p]; });
  return paths;
}
std::map<Str, PathInfo> cacheInfos(const Str &url, const StrSet &paths, bool refs) {
  conf.substituters = {url}, conf.substitute = true, onlyCopy = true;
  narInfos.clear();
  std::map<Str, PathInfo> r;
  StrSet seen = paths;
  for (StrSet todo = paths; !todo.empty();) {
    queryNarInfos(todo);
    StrSet next;
    for (auto &p : todo) {
      auto &n = narInfos[p];
      if (!n && !paths.count(p)) throw Error("path '" + p + "' is not in '" + url.substr(0, url.find('?')) + "'");
      if (!n) continue;
      r[p] = n->info;
      for (auto &x : n->info.refs)
        if (refs && seen.insert(x).second) next.insert(x);
    }
    todo = next;
  }
  return r;
}
void cacheArchive(const Str &path, const std::function<void(const Source &)> &use) { readArchive(*narInfos.at(path), use); }

void copyFromCache(const Str &url, const StrSet &paths, bool refs) {
  conf.substituters = {url}, conf.substitute = true, onlyCopy = true, copyRefs = refs;
  if (startsWith(url, "file://")) conf.offline = false;
  narInfos.clear();
  realise(paths);
}
struct Keep {   // the user's caches are asked again afterwards
  Strs from = conf.substituters;
  bool use = conf.substitute, only = onlyCopy, refs = copyRefs, sigs = conf.requireSigs;
  decltype(narInfos) known = std::move(narInfos);
  ~Keep() {
    conf.substituters = from, conf.substitute = use, onlyCopy = only, copyRefs = refs, conf.requireSigs = sigs;
    narInfos = std::move(known);
  }
};
void fetchFromCache(const Str &url, const StrSet &paths) {
  Keep keep;
  copyFromCache(url, paths, true);
}
Str rewriteFromCache(const Str &url, const Str &path) {
  Keep keep;
  conf.requireSigs = false;   // PATH itself does not get into the store
  auto infos = cacheInfos(url, {path}, true);
  if (!infos.count(path)) throw Error("path '" + path + "' is not in '" + url + "'");
  return makeContentAddressed(infos, [](const PathInfo &i, const TmpDir &t) {
    Str to = t.path + "/from";
    cacheArchive(i.path, [&](const Source &s) { narRestore(s, to); });
    return to;
  }).at(path);
}
void repairPath(const Str &p) {
  auto have = store.query(p);
  if (!have) throw Error("path '" + p + "' is not valid");
  if (exists(p)) try {
      if (narHash(p) == have->hash) return;
    } catch (Error &) {   // a file that is no longer readable, or not of a kind that a store has
    }
  queryNarInfos({p});
  auto &n = narInfos[p];
  if (n && n->info.refs == have->refs) {
    logMsg("copying path '" + p + "' from '" + n->cache + "'...");
    return download(*n, true);
  }
  Str d = have->deriver;
  if (d.empty() || !store.valid(d)) d = store.outputDeriver(p);
  if (!d.empty())
    for (auto &[k, o] : store.readDrv(d).outputs)
      if (store.outputPath(d, k) == p) return realise({d + "!" + k}, {.rebuild = true, .repair = p});
  throw Error("cannot repair path '" + p + "': no binary cache has it, and the derivation that made it is not in the store");
}

void keepLog(const Str &drv, const Str &text) {
  if (!isStorePath(drv) || !endsWith(drv, ".drv")) throw Error("'" + drv + "' is not a derivation");
  Str f = logFile(drv), t = f + ".tmp-" + std::to_string(getpid());
  mkdirs(dirName(f));
  writeFile(t, text);
  if (rename(t.c_str(), f.c_str()) < 0) sysErr("creating '" + f + "'");
}
Json inCacheAs(const Str &path) {
  Json j = Json::object();
  auto n = narInfos.find(path);
  if (n == narInfos.end() || !n->second) return j;
  j["url"] = n->second->url, j["compression"] = n->second->compression, j["downloadSize"] = Json(n->second->fileSize);
  if (!n->second->fileHash.empty()) j["downloadHash"] = parseHash(n->second->fileHash, "sha256").sri();
  return j;
}
Str buildLog(const Str &drv) {
  Str f = logFile(drv);
  return exists(f) ? readFile(f) : "";
}

static Str mib(uint64_t n) {
  char b[32];
  snprintf(b, sizeof b, "%.1f MiB", (double)n / 1048576);
  return b;
}

static std::atomic<bool> copyFailed;
static StrMap buildErrors;
std::optional<Str> buildError(const Str &drv) {
  std::lock_guard<std::mutex> g(buildersMu);
  auto i = buildErrors.find(drv);
  if (i == buildErrors.end()) return {};
  return i->second;
}
static void realiseOnce(const StrSet &want, const BuildOpts &opt);
bool repairWanted = false;
void realise(const StrSet &want, const BuildOpts &opt) {
  if (repairWanted && !opt.dryRun && !opt.rebuild)
    for (auto &w : want) {
      const size_t e = w.rfind('!');
      if (e != Str::npos && w.find('!') != e) continue;   // of a derivation that is itself built
      if (auto p = e == Str::npos ? std::optional(w) : store.outputPath(w.substr(0, e), w.substr(e + 1)); p && store.valid(*p)) repairPath(*p);
    }
  buildErrors.clear();
  for (;;) try {
      copyFailed = false;
      return realiseOnce(want, opt);
    } catch (Error &e) {
      if (!copyFailed || !conf.fallback) throw;
      warnMsg(Str(e.what()) + "; building instead");   // the path that failed is no longer in narInfos
    }
}
static std::recursive_mutex planning;   // what the caches say, and copies: the builds of what was not known before come back to it

// builds DRV, whose inputs are there: when it, or what it needs, has no path before they are, the derivation that has them does it
static void buildNode(const Str &drv, const StrSet &asked, const BuildOpts &opt) {
  const Derivation &d = store.readDrv(drv);
  if (!d.needsResolve()) return buildDrv(drv, opt.rebuild, opt.repair);
  Str r = store.resolveDrv(drv);
  if (verbosity) logMsg("derivation '" + drv + "' is built as '" + r + "'");
  StrSet want;
  for (auto &[k, o] : d.outputs)
    if (asked.empty() || asked.count(k)) want.insert(r + "!" + k);
  realiseOnce(want, opt);
  for (auto &[k, o] : d.outputs) {
    auto p = store.outputPath(r, k);
    if (!p || !store.valid(*p)) continue;
    if (d.impure()) store.noteImpure(drv, k, *p);
    else store.addRealisation({store.realisationId(drv, k), k, *p, {}});
  }
}
static void realiseOnce(const StrSet &want, const BuildOpts &opt) {
  if (opt.rebuild && !opt.dryRun)   // an output of a derivation that is itself built: that one has to be there to be built again
    for (auto &w : want) {
      size_t e = w.rfind('!'), e2 = e ? w.rfind('!', e - 1) : e;
      if (e == Str::npos || e2 == Str::npos) continue;
      realiseOnce({w.substr(0, e)}, {});
      StrSet l = want;
      l.erase(w), l.insert(store.builtPath(w.substr(0, e2), w.substr(e2 + 1, e - e2 - 1)) + w.substr(e));
      return realiseOnce(l, opt);
    }
  std::unique_lock<std::recursive_mutex> plan(planning);
  // what to copy and what to build: one round of questions to the caches for each level of the graph
  std::map<Str, StrSet> todoDrv;   // derivation -> outputs
  StrSet todoPath, copy, seenPath;
  std::map<Str, StrSet> asked;
  std::set<Str> build, later;           // later: "DRV!OUTPUT", an output that is a derivation and has to be made first
  std::map<Str, Str> alias;             // the same, when it is there
  std::vector<Realisation> learnt;      // from the caches
  auto needDrv = [&](const Str &drv, const Str &o) {
    if (asked[drv].insert(o).second) todoDrv[drv].insert(o);
  };
  auto needPath = [&](const Str &p) {
    if (seenPath.insert(p).second) todoPath.insert(p);
  };
  for (auto &w : want) {
    size_t e = w.rfind('!');
    if (e == Str::npos) needPath(w);
    else needDrv(w.substr(0, e), w.substr(e + 1));
  }
  auto planBuild = [&](const Str &drv) {
    if (!build.insert(drv).second) return;
    const Derivation &d = store.readDrv(drv);
    for (auto &[k, outs] : d.inputDrvs) {
      if (k.find('!') == Str::npos && !d.impure() && !d.fixed() && store.readDrv(k).impure())
        throw Error("pure derivation '" + drv + "' depends on impure derivation '" + k + "'");
      for (auto &o : outs) needDrv(k, o);
    }
    for (auto &p : d.inputSrcs) needPath(p);
    if (!startsWith(d.builder, "builtin:") && conf.sandboxPaths.empty()) {
      Str sh = sandboxShell();
      if (!sh.empty() && !conf.offline && conf.maxJobs) needPath(sh);
    }
  };
  StrSet rebuild;
  if (opt.rebuild)
    for (auto &w : want)
      if (size_t e = w.rfind('!'); e != Str::npos && w.find('!') == e) rebuild.insert(w.substr(0, e)), planBuild(w.substr(0, e));
  while (!todoDrv.empty() || !todoPath.empty()) {
    auto drvs = std::move(todoDrv);
    auto paths = std::move(todoPath);
    todoDrv.clear(), todoPath.clear();
    StrSet query;
    struct Open {   // a derivation with outputs that are not here: their paths, and the realisations that would tell them
      Str drv;
      StrSet missing, unknown;
    };
    std::vector<Open> open;
    StrSet ids;
    for (auto &[ref, outs] : drvs) {
      if (size_t e = ref.rfind('!'); e != Str::npos) {
        auto p = store.outputPath(ref.substr(0, e), ref.substr(e + 1));
        if (p && store.valid(*p)) alias[ref] = *p;
        else later.insert(ref), needDrv(ref.substr(0, e), ref.substr(e + 1));
        if (alias.count(ref))
          for (auto &o : outs) needDrv(*p, o);
        continue;
      }
      if (!store.valid(ref)) {
        if (opt.missing) {
          opt.missing->unknown.insert(ref);
          continue;
        }
        throw Error("derivation '" + ref + "' is not in the store");
      }
      const Derivation &d = store.readDrv(ref);
      const bool ask = conf.on("always-allow-substitutes") || DrvAttrs(d).flag("allowSubstitutes", true);
      Open x{ref, {}, {}};
      for (auto &o : outs) {
        auto p = store.outputPath(ref, o);
        if (p && store.valid(*p)) continue;
        if (p) x.missing.insert(*p);
        else x.unknown.insert(d.impure() ? "" : store.realisationId(ref, o) + "!" + o);
      }
      if (x.missing.empty() && x.unknown.empty()) continue;
      if (ask) {
        query.insert(x.missing.begin(), x.missing.end());
        for (auto &i : x.unknown)
          if (!i.empty()) ids.insert(i);
      } else {
        for (auto &m : x.missing) narInfos.emplace(m, std::nullopt);
        for (auto &i : x.unknown) realisationInfos.emplace(i, std::nullopt);
      }
      open.push_back(x);
    }
    if (!ids.empty()) queryRealisations(ids);
    for (auto &i : ids)
      if (auto &r = realisationInfos[i]) query.insert(r->path);
    StrSet absent;
    for (auto &p : paths)
      if (!store.valid(p)) query.insert(p), absent.insert(p);
    queryNarInfos(query);
    auto take = [&](const Str &p) {
      copy.insert(p);
      for (auto &r : narInfos[p]->info.refs)
        if (r != p && copyRefs) needPath(r);
    };
    for (auto &[drv, missing, unknown] : open) {
      bool have = true;
      for (auto &m : missing) have &= narInfos[m].has_value();
      for (auto &i : unknown) {
        auto &r = realisationInfos[i];
        if (!(have &= r && (store.valid(r->path) || narInfos[r->path]))) break;
        if (!(have &= trustedRealisation(*r))) {
          warnMsg("ignoring what a binary cache says to be output '" + r->out + "' of '" + drv + "', '" + r->path +
              "': neither that nor the path has a signature by a trusted key");
          break;
        }
      }
      if (!have) {
        planBuild(drv);
        continue;
      }
      for (auto &m : missing) take(m);
      for (auto &i : unknown) {
        auto &r = realisationInfos[i];
        learnt.push_back(*r);
        if (!store.valid(r->path)) take(r->path);
      }
    }
    for (auto &p : absent) {
      if (narInfos[p]) take(p);
      else if (Str dr = onlyCopy ? "" : store.outputDeriver(p); !dr.empty()) planBuild(dr);
      else if (p == sandboxShell()) continue;
      else if (opt.missing) opt.missing->unknown.insert(p);
      else throw Error("path '" + p + (onlyCopy ? "' is not in '" +
          conf.substituters[0].substr(0, conf.substituters[0].find('?')) + "'"
          : "' does not exist in the store, and no binary cache has it"));
    }
  }
  // an output that is built and was also found in a cache is not copied
  for (auto &b : build)
    for (auto &[k, o] : store.readDrv(b).outputs) copy.erase(o.path);

  if (opt.missing) {
    opt.missing->build = build, opt.missing->copy = copy;
    for (auto &p : copy) opt.missing->download += narInfos[p]->fileSize, opt.missing->unpacked += narInfos[p]->info.narSize;
    return;
  }
  const bool say = opt.dryRun || conf.on("print-missing");
  if (say && !build.empty() && (opt.dryRun || verbosity || build.size() > 1)) {
    Str m = build.size() == 1 ? "this derivation will be built:" : "these " + std::to_string(build.size()) + " derivations will be built:";
    for (auto &b : build) m += "\n  " + b;
    logMsg(m);
  }
  if (opt.dryRun)
    for (auto &l : later) logMsg("'" + replaceAll(l, "!", "^") + "' is a derivation that is not made yet: what it needs is not listed");
  if (say && !copy.empty()) {
    uint64_t dl = 0, un = 0;
    for (auto &p : copy) dl += narInfos[p]->fileSize, un += narInfos[p]->info.narSize;
    Str m = (copy.size() == 1 ? "this path" : "these " + std::to_string(copy.size()) + " paths") + " will be fetched (" + mib(dl) + " download, " + mib(un) + " unpacked)";
    if (opt.dryRun || verbosity) {
      m += ":";
      for (auto &p : copy) m += "\n  " + p;
    }
    logMsg(m);
  }
  if (opt.dryRun) return;
  if (watch) watch->expect(BuildWatch::build, build.size()), watch->expect(BuildWatch::copyPath, copy.size());

  if (!copy.empty()) {
    // copied in parallel; a path is registered once all that it refers to is
    std::vector<Str> order(copy.begin(), copy.end());
    std::stable_sort(order.begin(), order.end(), [](auto &a, auto &b) { return narInfos[a]->fileSize > narInfos[b]->fileSize; });   // large ones first
    std::mutex mu;
    StrSet done;
    std::map<Str, ino_t> inodes;
    Strs failedCopies;
    std::function<void()> flush = [&] {
      std::vector<PathInfo> reg;
      bool more = true;
      StrSet now;
      while (more) {
        more = false;
        for (auto &p : done) {
          if (now.count(p)) continue;
          auto &i = narInfos[p]->info;
          bool ok = true;
          for (auto &r : i.refs) ok &= r == p || now.count(r) || !copy.count(r);
          if (ok) reg.push_back(i), now.insert(p), more = true;
        }
      }
      if (reg.empty()) return;
      registerCopies(reg, inodes);
      for (auto &p : now) done.erase(p), copy.erase(p);
    };
    size_t left = order.size();
    try {
      parallelFor(order.size(), conf.downloads, [&](size_t i) {
        try {
          download(*narInfos.at(order[i]));
        } catch (Error &) {
          std::lock_guard<std::mutex> g(mu);
          failedCopies.push_back(order[i]);
          throw;
        }
        std::lock_guard<std::mutex> g(mu);
        inodes[order[i]] = inodeOf(order[i]);
        done.insert(order[i]);
        if (--left % 16 == 0) flush();
      });
    } catch (...) {
      flush();   // what is complete stays
      for (auto &p : failedCopies) narInfos[p] = {};
      copyFailed = !failedCopies.empty();
      throw;
    }
    if (!done.empty()) throw Error("the binary cache's references form a cycle");
  }
  for (auto &r : learnt)
    if (store.valid(r.path)) store.addRealisation(r);
  plan.unlock();
  if (build.empty() && later.empty()) return;

  // builds, each when its inputs are there
  std::map<Str, StrSet> waits, users;
  StrSet nodes(build.begin(), build.end());
  nodes.insert(later.begin(), later.end());
  for (auto &b : nodes) {
    StrSet in;
    if (later.count(b)) in.insert(b.substr(0, b.rfind('!')));
    else
      for (auto &[k, outs] : store.readDrv(b).inputDrvs) in.insert(k);
    for (auto &k : in)
      if (Str n = alias.count(k) ? alias[k] : k; nodes.count(n)) waits[b].insert(n), users[n].insert(b);
  }
  std::deque<Str> ready;
  for (auto &b : nodes)
    if (!waits.count(b)) ready.push_back(b);
  std::mutex mu;
  std::condition_variable cv;
  size_t running = 0;
  static std::atomic<int> here{0};   // builds on this machine, of all that run this function
  Strs errors;
  auto work = [&] {
    std::unique_lock<std::mutex> l(mu);
    for (;;) {
      cv.wait(l, [&] { return !ready.empty() || !running; });
      if (ready.empty()) return;
      Str b, err;
      std::optional<BuildPlace> place;
      // these wait for others (see realiseOnce() and buildNode()): the builds that they come down to have their own turn
      auto leads = [&](const Str &x) { return later.count(x) || store.readDrv(x).needsResolve(); };
      for (auto it = ready.begin(); it != ready.end() && b.empty(); it++) try {
          if (leads(*it)) place = BuildPlace{};
          else if (rebuild.count(*it)) {   // always here
            if (here < std::max(1, conf.maxJobs)) place = BuildPlace{};
          } else place = placeFor(*it, needsOf(*it), (size_t)std::max(0, here.load()));
          if (place) b = *it;
        } catch (Error &e) {
          b = *it, err = e.what();
        }
      if (b.empty()) {   // also for the end of another process' builds, which nobody tells
        cv.wait_for(l, std::chrono::milliseconds(500));
        continue;
      }
      ready.erase(std::find(ready.begin(), ready.end(), b));
      running++;
      const bool lead = err.empty() && leads(b), local = !lead && place && place->machine < 0;
      bool again = false;
      here += local;
      l.unlock();
      if (place) try {
          if (later.count(b)) {
            Str d = store.builtPath(b.substr(0, b.rfind('!')), b.substr(b.rfind('!') + 1));
            StrSet w;
            for (auto &o : asked.at(b)) w.insert(d + "!" + o);
            realiseOnce(w, {});
          } else if (local || lead) buildNode(b, rebuild.count(b) || !asked.count(b) ? StrSet{} : asked.at(b), rebuild.count(b) ? opt : BuildOpts{});
          else again = !buildRemotely(b, *place);
        } catch (std::exception &e) {
          err = e.what();
        }
      place.reset();
      l.lock();
      running--, here -= local;
      if (again) ready.push_back(b);
      else if (err.empty()) {
        for (auto &u : users[b])
          if (waits[u].erase(b), waits[u].empty()) ready.push_back(u);
      } else {
        errors.push_back(err);
        {
          std::lock_guard<std::mutex> g(buildersMu);
          buildErrors.emplace(b, err);
        }
        if (!conf.keepGoing) ready.clear();
      }
      cv.notify_all();
    }
  };
  std::vector<std::thread> t;
  for (size_t i = 1; i < std::min(nodes.size(), (size_t)std::max(1, conf.maxJobs) + std::min<size_t>(builderSlots(), 256)); i++) t.emplace_back(work);
  work();
  for (auto &x : t) x.join();
  if (!errors.empty()) throw Error(joinStr("\nerror: ", errors));
}
