// "nix daemon" and "nix-daemon": this store for clients that speak Nix's worker protocol, stock Nix or this tool (remote.cpp has the
// client's side). With --stdio for one client, which starts it by ssh for ssh-ng:// stores; else on a Unix socket for this user's
// processes, with a process for each client: settings, what is known of caches and derivations, and a failure are that client's own.
// Whatever a client sends is checked: sizes, names of paths, hashes, what derivations say about their outputs, and signatures unless
// the client is trusted (docs/notes/nix.md, "The daemon").
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <thread>

#include "build.hpp"
#include "storecmd.hpp"

namespace {
struct {
  bool stdio = false;
  enum { usual, always, never } trust = usual;
  bool given = false;   // --default-trust, which is not the default with --stdio
} opts;

const uint64_t protocol = 0x123;   // 1.35: every Nix since 2.4 goes down to it, and later ones add nothing that is needed here
enum : uint64_t {
  msgLast = 0x616c7473, msgError = 0x63787470, msgNext = 0x6f6c6d67, msgStart = 0x53545254, msgStop = 0x53544f50, msgResult = 0x52534c54
};

struct UnixAddress {   // of a path of any length
  sockaddr_un un{};
  int dir = -1;
  explicit UnixAddress(const Str &path) {
    un.sun_family = AF_UNIX;
    Str p = path;
    if (p.size() >= sizeof un.sun_path) {   // named by a descriptor of its folder
      if ((dir = open(dirName(path).c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)) < 0) sysErr("opening '" + dirName(path) + "'");
      p = "/proc/self/fd/" + std::to_string(dir) + "/" + baseName(path);
    }
    if (p.size() >= sizeof un.sun_path) throw Error("the name of the socket '" + path + "' is too long");
    memcpy(un.sun_path, p.c_str(), p.size() + 1);
  }
  ~UnixAddress() {
    if (dir >= 0) close(dir);
  }
  UnixAddress(const UnixAddress &) = delete;
};

int wakeUp[2] = {-1, -1};   // signals, for a poll()
void onSignal(int s) {
  int e = errno;
  char c = s == SIGCHLD ? 'c' : 's';
  if (write(wakeUp[1], &c, 1) < 0) {}
  errno = e;
}
void takeSignals(std::initializer_list<int> l) {
  if (wakeUp[0] >= 0) close(wakeUp[0]), close(wakeUp[1]);
  if (pipe2(wakeUp, O_CLOEXEC | O_NONBLOCK) < 0) sysErr("creating a pipe");
  for (int s : l) {
    struct sigaction a{};
    a.sa_handler = onSignal, a.sa_flags = SA_RESTART;
    sigaction(s, &a, nullptr);
  }
}

// what this client's paths are kept by until it goes, as by a process of stock Nix: a file that names them, locked
struct TempRoots {
  Str file;
  int fd = -1;
  StrSet have;
  void add(const Str &p) {
    if (!have.insert(p).second) return;
    while (fd < 0) {
      file = "/nix/var/nix/temproots/" + std::to_string(getpid());
      if ((fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600)) < 0) sysErr("opening '" + file + "'");
      struct stat st;
      flock(fd, LOCK_EX);
      if (fstat(fd, &st) == 0 && !st.st_size) break;
      unlink(file.c_str()), close(fd), fd = -1;   // an earlier process' that a collector has not seen yet, or is about to delete
    }
    if (write(fd, p.c_str(), p.size() + 1) < 0) sysErr("writing '" + file + "'");
  }
  void end() {
    if (fd >= 0) unlink(file.c_str());
  }
} temp;

// contents of any size: parts, each after its size, and an empty one
struct Parts {
  Wire &w;
  uint64_t left = 0;
  bool end = false;
  size_t some(char *p, size_t n) {
    if (!left && !end) end = !(left = w.num());
    if (end || !n) return 0;
    n = (size_t)std::min<uint64_t>(n, left);
    w.read(p, n), left -= n;
    return n;
  }
  void all(char *p, size_t n) {
    while (n) {
      size_t k = some(p, n);
      if (!k) throw Error("the client's data ends early");
      p += k, n -= k;
    }
  }
  void skip() {
    char b[65536];
    while (some(b, sizeof b)) {}
  }
};

bool nameOf(uid_t uid, Str &name, StrSet &groups) {
  passwd *p = getpwuid(uid);
  if (!p) return name = std::to_string(uid), false;
  name = p->pw_name;
  int n = 64;
  std::vector<gid_t> g((size_t)n);
  if (getgrouplist(p->pw_name, p->pw_gid, g.data(), &n) < 0) g.resize((size_t)n), getgrouplist(p->pw_name, p->pw_gid, g.data(), &n);
  for (int i = 0; i < n; i++)
    if (group *x = getgrgid(g[(size_t)i])) groups.insert(x->gr_name);
  return true;
}
// "trusted-users", by default the user whose store this is
bool isTrusted(uid_t uid, Str &name) {
  StrSet groups;
  nameOf(uid, name, groups);
  if (opts.trust != opts.usual) return opts.trust == opts.always;
  if (opts.stdio && !opts.given) return true;   // who may start this may do the same without it
  if (conf.trustedUsers.empty()) return uid == getuid();
  return std::any_of(conf.trustedUsers.begin(), conf.trustedUsers.end(),
                     [&](const Str &x) { return x == "*" || x == name || (x[0] == '@' && groups.count(x.substr(1))); });
}

struct Client : BuildWatch {
  Wire in, out;
  int lock = -1;   // the garbage collector's: held during each request
  bool trusted, talking = false, gone = false;
  uint64_t minor = 0, last = 0;
  std::mutex mu;
  Client(int i, int o, bool t) : trusted(t) {
    in.in = i, out.out = o;
    in.ended = [this] { return gone = true, Str("the client ended the connection"); };
    out.ended = in.ended, in.kind = "request";
  }

  // --- messages, from any thread; one that cannot be sent is lost: the end of the connection is seen elsewhere ---
  template <class F> void say(F f) {
    std::lock_guard<std::mutex> g(mu);
    if (talking) try {
        f(), out.flush();
      } catch (Error &) {
      }
  }
  void tell(const Str &s) {
    say([&] { out.put(msgNext).put(s + "\n"); });
  }
  uint64_t start(Kind k, const Str &text, const Strs &fields) override {
    uint64_t id = 0;
    if (k == transfer) return id;
    say([&] {
      id = (uint64_t)getpid() << 32 | ++last;
      out.put(msgStart).put(id).put((uint64_t)3).put((uint64_t)k).put(text).put(fields.size() + (k == build ? 2 : 0));
      for (auto &f : fields) out.put((uint64_t)1).put(f);
      if (k == build) out.put((uint64_t)0).put((uint64_t)1).put((uint64_t)0).put((uint64_t)1);   // the first round of one
      out.put((uint64_t)0);
    });
    return id;
  }
  void line(uint64_t id, const Str &s) override {
    say([&] { out.put(msgResult).put(id).put((uint64_t)101).put((uint64_t)1).put((uint64_t)1).put(s); });
  }
  void stop(uint64_t id) override {
    if (id) say([&] { out.put(msgStop).put(id); });
  }

  // --- a request: its arguments are read, begin(), the work, done(), its answer ---
  void begin() {
    std::lock_guard<std::mutex> g(mu);
    talking = true;
  }
  Wire &done() {
    std::lock_guard<std::mutex> g(mu);
    talking = false;
    return out.put(msgLast);
  }
  void needTrust(const char *what) {
    if (!trusted) throw Error(Str("you are not privileged to ") + what);
  }
  void parts(const std::function<void(Parts &)> &f) {   // all of them are read, also after an error
    Parts p{in};
    try {
      f(p);
    } catch (Error &) {
      if (!gone) p.skip();
      throw;
    }
    p.skip();
  }

  // --- pieces of the protocol ---
  static PathInfo info(Wire &w) {
    PathInfo i;
    i.path = w.path(), i.deriver = w.path(true), i.hash = parseHash(w.str(256), "sha256"), i.refs = w.paths(), i.time = (int64_t)w.num();
    i.narSize = w.num(), i.ultimate = w.num(), i.sigs = w.strs(), i.ca = w.str(4096);
    if (i.hash.algo != "sha256") throw Error("the hash of the archive of '" + i.path + "' is not SHA-256");
    for (auto &s : i.sigs)
      if (s.size() > 4096 || s.find_first_of(Str(" \t\r\n\0", 5)) != Str::npos) throw Error("bad signature for '" + i.path + "'");
    return i;
  }
  void putInfo(const PathInfo &i) {
    out.put(i.deriver).put(i.hash.hex()).putAll(i.refs).put((uint64_t)i.time).put(i.narSize).put((uint64_t)i.ultimate).putAll(i.sigs).put(i.ca);
  }
  void put(const Realisation &r) { out.put(r.json().dump()); }

  // what a client wants: a path, or outputs of a derivation, "DRV!OUT,..." or "DRV!*", where DRV can be "DRV!OUT" too
  struct Want {
    Str text, path, drv;
    StrSet outs;   // empty: all
    bool before = false;
  };
  std::vector<Want> wants() {
    std::vector<Want> r;
    for (auto &x : in.strs()) {
      Strs l = splitStr(x, '!');
      if (l[0].find('\0') != Str::npos || !isStorePath(l[0])) throw Error("'" + printable(x) + "' is not a store path");
      Want w{x, "", "", {}};
      if (l.size() == 1) w.path = x;
      else {
        if (l.size() > 16) throw Error("'" + l[0] + "' is asked for with too many steps");
        if (!endsWith(l[0], ".drv")) throw Error("'" + l[0] + "' is not a derivation");
        if (l.back() != "*")
          for (auto &o : splitStr(l.back(), ',')) checkName(o), w.outs.insert(o);
        l.pop_back();
        for (size_t i = 1; i < l.size(); i++) checkName(l[i]);
        w.drv = joinStr("!", l);
      }
      r.push_back(w);
    }
    return r;
  }
  // as realise() has it. BUILD: what has to be made first to know what is made
  static StrSet targets(Want &w, bool build) {
    if (w.drv.empty()) return {w.path};
    Str drv = w.drv;
    StrSet r;
    if (w.outs.empty() || drv.find('!') == Str::npos) {
      if (size_t e = drv.rfind('!'); e != Str::npos) {
        if (build) realise({drv});
        auto p = store.outputPath(drv.substr(0, e), drv.substr(e + 1));
        if (!p || !store.valid(*p)) return {drv};
        drv = *p;
      } else if (!store.valid(drv)) {
        if (build) substitutePaths({drv});
        if (!store.valid(drv)) {
          if (build) throw Error("path '" + drv + "' is not valid");
          return {drv};
        }
      }
      auto &outs = store.readDrv(drv).outputs;
      for (auto &o : w.outs)
        if (!outs.count(o)) throw Error("derivation '" + drv + "' does not have wanted outputs '" + o + "'");
      if (w.outs.empty())
        for (auto &[k, o] : outs) w.outs.insert(k);
    }
    for (auto &o : w.outs) r.insert(w.drv + "!" + o);
    return r;
  }
  static std::optional<Str> placeOf(const Str &target) {   // when it is there
    size_t e = target.rfind('!');
    auto p = e == Str::npos ? target : store.outputPath(target.substr(0, e), target.substr(e + 1));
    return p && store.valid(*p) ? p : std::nullopt;
  }
  void make(std::vector<Want> &l, uint64_t mode) {
    if (mode > 2) throw Error("unknown kind of a build: " + std::to_string(mode));
    if (mode == 1 && !trusted) throw Error("repairing is not allowed because you are not in 'trusted-users'");
    StrSet all;
    for (auto &w : l) {
      StrSet t = targets(w, true);
      w.before = std::all_of(t.begin(), t.end(), [](auto &x) { return placeOf(x).has_value(); });
      all.merge(t);
    }
    if (mode == 1)
      for (auto &x : StrSet(all))
        if (auto p = placeOf(x)) repairPath(*p), all.erase(x);
    if (!all.empty()) realise(all, {.rebuild = mode == 2});
    for (auto &x : all)
      if (auto p = placeOf(x)) temp.add(*p);
  }
  BuildReply result(Want &w, const Str &error, bool &told) {
    BuildReply r{error.empty() && !w.before ? 0u : 2u, "", {}};
    Str drv = w.drv;
    try {
      bool all = true;
      if (drv.empty()) all = store.valid(w.path);
      else {
        for (auto &t : targets(w, false)) all &= placeOf(t).has_value();
        if (all) {
          if (size_t e = drv.rfind('!'); e != Str::npos) drv = store.builtPath(drv.substr(0, e), drv.substr(e + 1));
          for (auto &o : w.outs) r.outputs[o] = {store.realisationId(drv, o), o, store.builtPath(drv, o), {}};
          for (auto &[o, x] : r.outputs)
            if (auto y = store.realisation(x.id, o)) x.sigs = y->sigs;
        }
      }
      auto own = buildError(drv);
      if (all && (error.empty() || !own)) return r;   // of a check there can be an error although all is there
      r.outputs.clear();
      if (own) r.status = 3, r.error = *own;
      else r.status = 10, r.error = told ? "'" + (drv.empty() ? w.path : drv) + "' was not built because of the other errors" : error;
      if (r.error.empty()) r.error = "'" + w.text + "' was not built";
    } catch (Error &e) {
      r.outputs.clear(), r.status = 9, r.error = error.empty() ? e.what() : error;
    }
    told = true;
    return r;
  }

  // --- adding ---
  static PathInfo add(const Str &name, const Str &how, const StrSet &refs, Parts &from) {
    Str m = how, method = "flat";
    if (startsWith(m, "text:")) method = "text", m = m.substr(5);
    else if (startsWith(m, "fixed:git:")) throw Error("content addresses of Git's kind are not supported by nfcxx nix");
    else if (startsWith(m, "fixed:r:")) method = "nar", m = m.substr(8);
    else if (startsWith(m, "fixed:")) m = m.substr(6);
    else throw Error("unknown kind of content address '" + printable(m) + "'");
    checkName(name);
    for (auto &r : refs)
      if (!store.valid(r)) throw Error("cannot add '" + name + "' because the reference '" + r + "' is not valid");
    PathInfo i;
    i.refs = refs;
    TmpDir t;
    const Str f = t.path + "/x";
    Hasher h(m);
    if (method == "nar") narRestore([&](char *p, size_t n) { from.all(p, n), h.update(p, n); }, f);
    else {
      int fd = open(f.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
      if (fd < 0) sysErr("creating '" + f + "'");
      std::shared_ptr<void> end(nullptr, [fd](void *) { close(fd); });
      char b[65536];
      while (size_t n = from.some(b, sizeof b)) {
        h.update(b, n);
        for (size_t o = 0; o < n;) {
          ssize_t w = write(fd, b + o, n - o);
          if (w < 0 && errno != EINTR) sysErr("writing '" + f + "'");
          if (w > 0) o += (size_t)w;
        }
      }
    }
    Hash x = h.finish();
    i.path = makeCaPath(method, x, name, refs, false), i.ca = caText(method, x);
    temp.add(i.path);
    PathLock l(i.path);
    if (auto have = store.query(i.path)) return *have;
    if (endsWith(name, ".drv") && method == "text") store.checkOutputs(Derivation::parse(readFile(f), name.substr(0, name.size() - 4)));
    i.hash = narHash(f, &i.narSize);
    installPath(f, i.path);
    store.registerPaths({i});
    return *store.query(i.path);
  }
  void receive(PathInfo i, bool noSigs, bool repair, const Source &from) {
    if (!trusted) i.ultimate = false;
    mayAdd(i, !(trusted && noSigs));
    temp.add(i.path);
    uint64_t left = i.narSize;
    Source s = [&](char *p, size_t n) {
      if (n > left) throw Error("the archive of '" + i.path + "' is larger than announced");
      from(p, n), left -= n;
    };
    if (!repair || !store.valid(i.path)) return receivePath(i, s, false, true);
    TmpDir t;
    Hasher h("sha256");
    narRestore([&](char *p, size_t n) { s(p, n), h.update(p, n); }, t.path + "/x");
    if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("hash mismatch importing path '" + i.path + "'");
    checkContents(i, t.path + "/x");
    PathLock l(i.path);
    replacePath(t.path + "/x", i.path), store.update(i);
  }

  void options() {
    conf.keepFailed = in.num(), conf.keepGoing = in.num(), conf.fallback = in.num();
    uint64_t level = in.num(), jobs = in.num();
    conf.maxSilent = std::min<uint64_t>(in.num(), 1ull << 40);
    in.num(), in.num(), in.num(), in.num();
    uint64_t cores = in.num();
    conf.substitute = in.num();
    StrMap more;
    for (uint64_t n = in.num(); n; n--) {
      Str k = in.str(1024);
      more[k] = in.str(1 << 20);
    }
    begin();
    verbosity = level > 3 ? (int)std::min<uint64_t>(level - 3, 4) : 0;
    conf.maxJobs = (int)std::min<uint64_t>(jobs, 1024), conf.cores = (int)std::min<uint64_t>(cores, 1024);
    StrSet caches(conf.substituters.begin(), conf.substituters.end());
    for (auto &x : conf.items("trusted-substituters")) caches.insert(x.size() > 1 && x.back() == '/' ? x.substr(0, x.size() - 1) : x);
    for (auto &[k, v] : more) {
      // the features are the daemon's, as in stock Nix; what is no setting here is not known to set() either
      if (k == "experimental-features" || k == "extra-experimental-features" || k == "plugin-files" || startsWith(k, "trusted-users")) continue;
      try {
        if (trusted || k == "connect-timeout" || k == "timeout" || k == "max-silent-time" || k == "max-build-log-size" || (k == "builders" && trim(v).empty())) conf.set(k, v);
        else if (k == "substituters" || k == "extra-substituters") {   // those that the daemon has anyway
          Strs l;
          for (auto &x : words(v)) {
            while (x.size() > 1 && x.back() == '/') x.pop_back();
            if (caches.count(x)) l.push_back(x);
            else warnMsg("ignoring untrusted substituter '" + printable(x) + "', you are not a trusted user");
          }
          if (k[0] == 's') conf.substituters = l;
        } else warnMsg("ignoring the client-specified setting '" + printable(k) + "', because it is a restricted setting and you are not a trusted user");
      } catch (Error &e) {
        warnMsg(e.what());
      }
    }
    done();
  }

  void request(uint64_t op) {
    switch (op) {
      case 1: {   // is a path valid
        Str p = in.path();
        begin();
        bool r = store.valid(p);
        done().put((uint64_t)r);
        break;
      }
      case 3: case 32: {   // which of these has a cache
        StrSet ps = op == 3 ? StrSet{in.path()} : in.paths();
        begin();
        StrSet r;
        for (auto &[p, i] : offered(ps)) r.insert(p);
        if (op == 3) done().put((uint64_t)r.size());
        else done().putAll(r);
        break;
      }
      case 6: case 33: {   // what refers to a path; which derivations make it
        Str p = in.path();
        begin();
        StrSet r = op == 6 ? store.referrers(p) : store.derivers(p);
        done().putAll(r);
        break;
      }
      case 7: {   // contents, whose name is made of them
        Str name = in.str(4096), how = in.str(256);
        StrSet refs = in.paths();
        in.num();   // to repair it: what is there is only checked by "verify"
        begin();
        PathInfo i;
        parts([&](Parts &p) { i = add(name, how, refs, p); });
        done().put(i.path), putInfo(i);
        break;
      }
      case 9: case 46: {   // builds
        auto l = wants();
        uint64_t mode = in.num();
        begin();
        if (op == 9) {
          make(l, mode);
          done().put((uint64_t)1);
          break;
        }
        Str error;
        try {
          make(l, mode);
        } catch (Error &e) {
          error = e.what();
        }
        std::vector<BuildReply> r;
        bool told = false;
        for (auto &w : l) r.push_back(result(w, error, told));
        done().put(l.size());
        for (size_t i = 0; i < l.size(); i++) {
          out.put(l[i].text).put(r[i].status).put(r[i].error).put((uint64_t)(r[i].status == 0)).put((uint64_t)0).put((uint64_t)0).put((uint64_t)0);
          putOutputs(out, r[i]);
        }
        break;
      }
      case 10: {   // a path that a cache may have
        Str p = in.path();
        begin();
        temp.add(p);
        if (!store.valid(p)) substitutePaths({p});
        if (!store.valid(p)) throw Error("path '" + p + "' does not exist and cannot be created");
        done().put((uint64_t)1);
        break;
      }
      case 11: {
        Str p = in.path();
        begin();
        temp.add(p);
        done().put((uint64_t)1);
        break;
      }
      case 12: case 47: {   // a link that keeps a path: one that is there, and a new one
        Str target = op == 47 ? in.path() : "", l = in.str(4096);
        begin();
        if (op == 47) needTrust("create perm roots\n\nhint: you can just do this client-side without special privileges, and probably want to do that instead.");
        if (l.empty() || l[0] != '/' || l.find('\0') != Str::npos || canonPath(l) != l) throw Error("'" + printable(l) + "' is not a full path");
        if (op == 47) {
          if (startsWith(l, "/nix/store/") || startsWith(l, storeRoot + "/nix/store/")) throw Error("creating a garbage collector root in the store is not allowed");
          if (!store.valid(target)) throw Error("path '" + target + "' is not valid");
          store.addRoot(l, target);
          done().put(l);
          break;
        }
        Str r = "/nix/var/nix/gcroots/auto/" + toBase32(hashString("sha1", l).bytes), t = r + ".tmp-" + std::to_string(getpid());
        unlink(t.c_str());
        if (symlink(l.c_str(), t.c_str()) < 0 || rename(t.c_str(), r.c_str()) < 0) sysErr("creating '" + r + "'");
        done().put((uint64_t)1);
        break;
      }
      case 14: {
        begin();
        auto r = collectorRoots(lock);
        done().put(r.size());
        for (auto &[link, p] : r) out.put(link).put(p);
        break;
      }
      case 19: options(); break;
      case 20: {   // the garbage collector
        uint64_t what = in.num();
        StrSet ps = in.paths();
        bool ignore = in.num();
        uint64_t max = in.num();
        in.num(), in.num(), in.num();
        begin();
        if (what > 3) throw Error("unknown request to the garbage collector");
        if (ignore) throw Error("you are not allowed to ignore liveness");
        auto r = collectFor((Collect)what, ps, max == UINT64_MAX ? std::nullopt : std::optional(max), lock);
        done().putAll(r.paths).put(r.freed).put((uint64_t)0);
        break;
      }
      case 21: case 30: {   // what the caches say about paths
        StrSet ps;
        if (op == 21) ps = {in.path()};
        else
          for (uint64_t n = in.num(); n; n--) ps.insert(in.path()), in.str(4096);
        begin();
        auto r = offered(ps);
        done().put(r.size());
        for (auto &[p, i] : r) {
          if (op == 30) out.put(p);
          out.put(i.first.deriver).putAll(i.first.refs).put(i.second).put(i.first.narSize);
        }
        break;
      }
      case 23: {
        begin();
        StrSet r = store.allPaths();
        done().putAll(r);
        break;
      }
      case 26: {
        Str p = in.path();
        begin();
        auto i = store.query(p);
        done().put((uint64_t)i.has_value());
        if (i) putInfo(*i);
        break;
      }
      case 29: {
        Str h = in.str(256);
        begin();
        if (h.size() != 32 || !isStorePath(storeDir + "/" + h + "-x")) throw Error("invalid hash part");
        Str p = store.byHashPart(h);
        done().put(p);
        break;
      }
      case 31: {   // which of these are valid
        StrSet ps = in.paths(), r;
        bool substitute = in.num();
        begin();
        if (substitute) substitutePaths(ps);
        for (auto &p : ps)
          if (store.valid(p)) r.insert(p), temp.add(p);
        done().putAll(r);
        break;
      }
      case 34: begin(), optimiseStore(), done().put((uint64_t)1); break;
      case 35: {
        bool contents = in.num(), repair = in.num();
        begin();
        if (repair) needTrust("repair paths");
        bool bad = false;
        for (auto &p : store.allPaths()) {
          auto i = store.query(p);
          if (!i || (exists(p) && !contents)) continue;
          Str why;
          if (!exists(p)) why = "path '" + p + "' disappeared, but it is still valid!";
          else if (Hash h = narHash(p); !(h == i->hash))
            why = "path '" + p + "' was modified! expected hash 'sha256:" + i->hash.base32() + "', got 'sha256:" + h.base32() + "'";
          if (why.empty()) continue;
          tell(why);
          if (repair) try {
              repairPath(p);
              continue;
            } catch (Error &e) {
              warnMsg(e.what());
            }
          bad = true;
        }
        done().put((uint64_t)bad);
        break;
      }
      case 36: {   // a derivation as it is, whose inputs are paths
        Str drv = in.path(), n = storeName(drv);
        if (!endsWith(n, ".drv")) throw Error("'" + drv + "' is not a derivation");
        Derivation d = readDerivation(in, n.substr(0, n.size() - 4));
        uint64_t mode = in.num();
        begin();
        if (mode) throw Error("a derivation without its input derivations can only be built as usual");
        // the names of its outputs do not show whether it is the derivation that they are of
        if (!trusted && !d.fixed() && !d.floating()) throw Error("you are not privileged to build input-addressed derivations");
        conf.builders = "";   // it is this machine that was asked
        for (auto &p : d.inputSrcs) temp.add(p);
        BuildReply b = buildFor(drv, d);
        for (auto &[k, o] : d.outputs)
          if (!o.path.empty()) temp.add(o.path);
        for (auto &[k, r] : b.outputs) temp.add(r.path);
        done().put(b.status).put(b.error).put((uint64_t)(b.status == 0)).put((uint64_t)0).put((uint64_t)0).put((uint64_t)0);
        putOutputs(out, b);
        break;
      }
      case 37: {   // signatures; they count only where their key is trusted
        Str p = in.path();
        Strs s = in.strs();
        begin();
        for (auto &x : s)
          if (x.size() > 4096 || x.find(':') == Str::npos || x.find_first_of(Str(" \t\r\n\0", 5)) != Str::npos) throw Error("bad signature for '" + p + "'");
        store.addSigs(p, s);
        done().put((uint64_t)1);
        break;
      }
      case 38: {
        Str p = in.path();
        begin();
        if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
        done();
        gone = true;   // unless all of it is sent
        narDump(p, [&](const char *q, size_t n) { out.raw(q, n); });
        gone = false;
        break;
      }
      case 39: {
        PathInfo i = info(in);
        bool repair = in.num(), noSigs = in.num();
        begin();
        parts([&](Parts &p) {
          if (repair && !trusted) throw Error("repairing is not allowed because you are not in 'trusted-users'");
          receive(i, noSigs, repair, [&](char *q, size_t n) { p.all(q, n); });
        });
        done();
        break;
      }
      case 44: {   // many of these in one piece
        bool repair = in.num(), noSigs = in.num();
        begin();
        parts([&](Parts &p) {
          if (repair && !trusted) throw Error("repairing is not allowed because you are not in 'trusted-users'");
          Wire w;
          w.from = [&](char *q, size_t n) { return p.some(q, n); };
          w.kind = "request", w.ended = [] { return Str("the client's data ends early"); };
          for (uint64_t n = w.num(); n; n--) {
            w.taken = 0;
            PathInfo i = info(w);
            receive(i, noSigs, repair, [&](char *q, size_t k) { w.read(q, k); });
          }
        });
        done();
        break;
      }
      case 40: {   // what a build would do
        auto l = wants();
        begin();
        Missing m;
        StrSet all;
        for (auto &w : l) all.merge(targets(w, false));
        std::erase_if(all, [](auto &x) { return placeOf(x).has_value(); });
        if (!all.empty()) realise(all, {.dryRun = true, .missing = &m});
        done().putAll(m.build).putAll(m.copy).putAll(m.unknown).put(m.download).put(m.unpacked);
        break;
      }
      case 41: {   // the outputs of a derivation and, as far as they are known, their paths
        Str p = in.path();
        begin();
        if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
        StrMap r;
        for (auto &[k, o] : store.readDrv(p).outputs) r[k] = store.outputPath(p, k).value_or("");
        done().put(r.size());
        for (auto &[k, x] : r) out.put(k).put(x);
        break;
      }
      case 42: {   // what an output of a content-addressed derivation is
        auto r = Realisation::parse(Json::parse(in.str(1 << 20)));
        begin();
        needFeature("ca-derivations");
        if (!store.valid(r.path)) throw Error("cannot register realisation '" + r.id + "!" + r.out + "' because '" + r.path + "' is not valid");
        if (!trusted && !trustedRealisation(r))
          throw Error("cannot register realisation '" + r.id + "!" + r.out + "' ('" + r.path + "') because neither it nor its path has a signature by a trusted key");
        store.addRealisation(r);
        done();
        break;
      }
      case 43: {
        Str id = in.str(4096);
        begin();
        size_t e = id.find('!');
        if (e == Str::npos) throw Error("'" + printable(id) + "' does not name an output of a derivation");
        auto r = store.realisation(id.substr(0, e), id.substr(e + 1));
        done().put((uint64_t)r.has_value());
        if (r) put(*r);
        break;
      }
      case 45: {   // the log of a build that was done elsewhere
        Str p = storeDir + "/" + in.str(4096);
        begin();
        parts([&](Parts &from) {
          needTrust("add logs");
          if (p.find('\0') != Str::npos || !isStorePath(p) || !endsWith(p, ".drv")) throw Error("'" + printable(p) + "' is not a derivation");
          Str f = buildLogFile(p), text;
          mkdirs(dirName(f));
          TmpDir t;
          char b[65536];
          while (size_t n = from.some(b, sizeof b)) {
            if (text.size() + n > 1u << 30) throw Error("the log of '" + p + "' is too large");
            text.append(b, n);
          }
          writeFile(t.path + "/log", text, 0644);
          if (rename((t.path + "/log").c_str(), f.c_str()) < 0) sysErr("creating '" + f + "'");
        });
        done().put((uint64_t)1);
        break;
      }
      default: throw Error("invalid operation " + std::to_string(op) + ": the daemon of nfcxx nix does not have it");
    }
  }

  void error(const Str &text) {   // ends a request
    std::lock_guard<std::mutex> g(mu);
    talking = false;
    out.put(msgError).put(Str("Error")).put((uint64_t)0).put(Str("Error")).put(text).put((uint64_t)0).put((uint64_t)0).flush();
  }
  int serve() {
    if (in.num() != 0x6e697863) throw Error("this is not a client of the Nix daemon");
    out.put((uint64_t)0x6478696f).put(protocol).flush();
    uint64_t v = in.num();
    if (v >> 8 != 1 || (v & 255) < 32) throw Error("the client's version of the protocol is not supported: it needs Nix 2.4 or later");
    minor = std::min(v, protocol) & 255;
    if (in.num()) in.num();   // on which processor to run
    in.num();                 // how much space to leave free
    if (minor >= 33) out.put(Str("2.34.6"));
    if (minor >= 35) out.put((uint64_t)(trusted ? 1 : 2));
    out.put(msgLast).flush();
    if ((lock = open("/nix/var/nix/gc.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600)) < 0) sysErr("opening the garbage collector's lock");
    logSink = [this](const Str &m) {
      if (verbosity > 0 || startsWith(m, "warning: ")) tell(m);   // the rest the client says itself
    };
    watch = this;
    for (;;) {
      in.taken = 0;
      uint64_t op;
      try {
        op = in.num();
      } catch (Error &) {
        if (gone) return 0;
        throw;
      }
      flock(lock, LOCK_SH);
      try {
        request(op);
        out.flush();
      } catch (std::exception &e) {
        if (gone) return 1;
        bool whole = talking;   // else what is left of the request would be taken for the next one
        error(e.what());
        if (!whole) return 1;
      }
      flock(lock, LOCK_UN);
    }
  }
};

// one client, in a process of its own. Its end, or a signal, ends the work that is under way for it
int serveClient(int in, int out, bool trusted) {
  takeSignals({SIGTERM, SIGINT, SIGHUP});
  std::thread([out] {
    for (;;) {
      pollfd p[2] = {{out, 0, 0}, {wakeUp[0], POLLIN, 0}};
      if (poll(p, 2, -1) < 0) continue;
      if (p[0].revents || p[1].revents) break;
    }
    stopBuilds();
    usleep(100000);   // most builds end now, and what they have in the store's folders goes; the collector deletes the rest
    for (int i = 0; i < 20 && watch && static_cast<Client *>(watch)->talking; i++) usleep(100000);
    temp.end();
    _exit(1);
  }).detach();
  int r = 1;
  try {
    store.open();
    Client c(in, out, trusted);
    try {
      r = c.serve();
    } catch (Error &e) {
      if (!c.gone) logMsg(Str("error: ") + printable(e.what()));
    }
    watch = nullptr, logSink = nullptr;
    temp.end();
    fflush(stdout);
    _exit(r);
  } catch (std::exception &e) {
    logSink = nullptr;
    logMsg(Str("error: ") + e.what());
  }
  return r;
}

struct Listening {
  int s, lock;
  struct stat st;   // of the socket
};
Listening listenAt(const Str &path, mode_t mask) {
  UnixAddress a(path);
  auto used = [&](const char *by) { throw Error("the socket '" + hostPath(path) + "' is in use by another " + by); };
  // one of ours says so by a lock, also before it listens; another program by an answer
  mkdirs("/nix/var/nix/nfcxx-lock");
  int l = open(("/nix/var/nix/nfcxx-lock/daemon-" + hashString("sha256", path).base32()).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (l < 0) sysErr("opening the daemon's lock");
  if (flock(l, LOCK_EX | LOCK_NB) < 0) used("daemon");
  struct stat st;
  if (lstat(path.c_str(), &st) == 0) {
    if (!S_ISSOCK(st.st_mode)) throw Error("'" + hostPath(path) + "' exists and is not a socket");
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) sysErr("creating a socket");
    if (connect(s, (sockaddr *)&a.un, sizeof a.un) == 0 || errno != ECONNREFUSED) used("program");
    close(s);
    if (unlink(path.c_str()) < 0) sysErr("deleting the old socket '" + path + "'");
  }
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (s < 0) sysErr("creating a socket");
  mode_t m = umask(mask);
  int r = bind(s, (sockaddr *)&a.un, sizeof a.un);
  umask(m);
  if (r < 0) sysErr("binding the socket '" + path + "'");
  if (listen(s, 64) < 0) sysErr("listening on '" + path + "'");
  if (lstat(path.c_str(), &st) < 0) sysErr("getting status of '" + path + "'");
  return {s, l, st};
}
int listening() {
  const Str named = getEnv("NIX_DAEMON_SOCKET_PATH"), path = named.empty() ? "/nix/var/nix/daemon-socket/socket" : absPath(named);
  if (named.empty()) mkdirs(dirName(path));
  if (!isDir(dirName(path))) throw Error("there is no folder '" + dirName(path) + "' for the daemon's socket");
  const auto [s, l, st] = listenAt(path, 0177);
  takeSignals({SIGTERM, SIGINT, SIGHUP, SIGCHLD});
  logMsg("listening on '" + hostPath(path) + "'");

  std::set<pid_t> clients;
  auto reap = [&](int how) {
    for (pid_t p; !clients.empty() && ((p = waitpid(-1, nullptr, how)) > 0 || (p < 0 && errno == EINTR));) clients.erase(p);
  };
  for (bool end = false; !end;) {
    pollfd p[2] = {{s, POLLIN, 0}, {wakeUp[0], POLLIN, 0}};
    if (poll(p, 2, -1) < 0) continue;
    char c[64];
    if (p[1].revents)
      for (ssize_t n = read(wakeUp[0], c, sizeof c); n-- > 0;) end |= c[n] == 's';
    reap(WNOHANG);
    if (end || !p[0].revents) continue;
    int fd = accept4(s, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) {
      if (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == ENOBUFS) usleep(100000);
      continue;
    }
    ucred u{};
    socklen_t n = sizeof u;
    Str name;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &u, &n) < 0 || u.uid != getuid()) {   // the socket's mode keeps them out already
      logMsg("refused a connection from pid " + std::to_string(u.pid) + " of another user");
      close(fd);
      continue;
    }
    bool trusted = isTrusted(u.uid, name);
    logMsg("accepted connection from pid " + std::to_string(u.pid) + ", user " + name + (trusted ? " (trusted)" : ""));
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) logMsg(Str("error: fork: ") + strerror(errno));
    if (!pid) {
      prctl(PR_SET_PDEATHSIG, SIGTERM);
      if (getppid() != parent) _exit(1);
      signal(SIGCHLD, SIG_DFL);
      close(s), close(l);
      collectorClient = u.pid;
      _exit(serveClient(fd, fd, trusted));
    }
    if (pid > 0) clients.insert(pid);
    close(fd);
  }
  struct stat now;
  if (lstat(path.c_str(), &now) == 0 && now.st_ino == st.st_ino && now.st_dev == st.st_dev) unlink(path.c_str());
  close(s);
  for (pid_t p : clients) kill(p, SIGTERM);
  reap(0);
  return 0;
}
}  // namespace

void daemonArgs(Strs &in) {
  if (!in.empty() && in[0] == "nix-daemon") in[0] = "daemon";
}
bool daemonFlag(const Str &a) {
  if (a == "--stdio") return opts.stdio = true;
  if (a == "--force-trusted") return opts.trust = opts.always, true;
  if (a == "--force-untrusted") return opts.trust = opts.never, true;
  if (a == "--default-trust") return opts.trust = opts.usual, opts.given = true;
  return a == "--daemon" || a == "--process-ops";   // both are so here
}
// "store roots-daemon": who connects gets what running programs use, each path with a zero byte. For a collector that may not see the
// programs of others
static const char *const rootsSocket = "/nix/var/nix/gc-roots-socket/socket";
int rootsDaemon() {
  mkdirs(dirName(rootsSocket));
  const int s = listenAt(rootsSocket, 0111).s;
  takeSignals({SIGTERM, SIGINT, SIGHUP});
  logMsg("listening on '" + hostPath(rootsSocket) + "'");
  for (;;) {
    pollfd p[2] = {{s, POLLIN, 0}, {wakeUp[0], POLLIN, 0}};
    if (poll(p, 2, -1) < 0) continue;
    if (p[1].revents) break;
    int c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC);
    if (c < 0) continue;
    timeval patience{10, 0};   // for one that does not read
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof patience);
    try {
      Str all;
      for (auto &r : runningRoots()) all += r + '\0';
      for (size_t n = 0; n < all.size();) {
        ssize_t k = send(c, all.data() + n, all.size() - n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;   // it does not want them
        n += (size_t)k;
      }
    } catch (Error &e) {
      warnMsg(e.what());
    }
    close(c);
  }
  unlink(rootsSocket);
  return 0;
}
Strs rootsOfDaemon() {
  UnixAddress a(rootsSocket);
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) sysErr("creating a socket");
  if (connect(s, (sockaddr *)&a.un, sizeof a.un) < 0) sysErr("connecting to the roots daemon at '" + hostPath(rootsSocket) + "'");
  Str all;
  char b[65536];
  for (ssize_t n; (n = read(s, b, sizeof b)) != 0;)
    if (n > 0) all.append(b, (size_t)n);
    else if (errno != EINTR) sysErr("reading from the roots daemon");
  close(s);
  Strs r;
  for (size_t p = 0, e; (e = all.find('\0', p)) != Str::npos; p = e + 1) r.push_back(all.substr(p, e - p));
  return r;
}

int runDaemon(const Strs &pos) {
  if (!pos.empty()) throw Error("unexpected argument '" + pos[0] + "'");
  if (!opts.stdio) return listening();
  int out = fcntl(1, F_DUPFD_CLOEXEC, 10);
  if (out < 0 || dup2(2, 1) < 0) sysErr("serving the store");   // nothing else gets between the answers
  Str name;
  return serveClient(0, out, isTrusted(getuid(), name));
}
