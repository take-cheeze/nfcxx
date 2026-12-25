// The client's side of ssh:// (Nix's "serve" protocol, to "nix-store --serve --write") and ssh-ng:// (its worker protocol, to
// "nix-daemon --stdio"), both through the user's own ssh. What the other side sends is checked: sizes, names of paths, and hashes and
// signatures where a path is added to this store.
#include "helper.hpp"
#include "remote.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <thread>

#include "storecmd.hpp"

// --- the wire ---
void Wire::read(char *p, size_t n) {
  while (n) {
    if (at == rbuf.size()) {
      rbuf.resize(65536), at = 0;
      ssize_t k;
      if (from) k = (ssize_t)from(rbuf.data(), rbuf.size());
      else while ((k = ::read(in, rbuf.data(), rbuf.size())) < 0 && errno == EINTR) {}
      rbuf.resize(k > 0 ? (size_t)k : 0);
      if (k <= 0) throw Error(ended ? ended() : "the other side ended the connection");
    }
    size_t k = std::min(n, rbuf.size() - at);
    memcpy(p, rbuf.data() + at, k);
    p += k, n -= k, at += k;
  }
}
uint64_t Wire::num() {
  unsigned char b[8];
  read((char *)b, 8);
  uint64_t r = 0;
  for (int i = 7; i >= 0; i--) r = r << 8 | b[i];
  return r;
}
Str Wire::str(size_t max) {
  uint64_t n = num();
  if (n > max || (taken += n) > 1u << 30) throw Error("bad " + Str(kind) + " from the other side: a string of " + std::to_string(n) + " bytes");
  Str s;
  while (s.size() < n) {   // no memory for what does not come
    size_t k = (size_t)std::min<uint64_t>(n - s.size(), 1 << 20), o = s.size();
    s.resize(o + k);
    read(s.data() + o, k);
  }
  char pad[8];
  if (n % 8) read(pad, 8 - n % 8);
  return s;
}
Strs Wire::strs() {
  Strs r;
  for (uint64_t n = num(); n; n--) r.push_back(str()), taken += 32;
  return r;
}
Str Wire::path(bool mayBeEmpty) {
  Str p = str(4096);
  if (p.empty() && mayBeEmpty) return p;
  if (p.find('\0') != Str::npos || !isStorePath(p)) throw Error("bad " + Str(kind) + " from the other side: '" + p + "' is not a store path");
  return p;
}
StrSet Wire::paths() {
  StrSet r;
  for (uint64_t n = num(); n; n--) r.insert(path());
  return r;
}
Wire &Wire::put(uint64_t v) {
  char b[8];
  for (int i = 0; i < 8; i++) b[i] = (char)(v >> 8 * i);
  raw(b, 8);
  return *this;
}
Wire &Wire::put(const Str &s) {
  put((uint64_t)s.size());
  raw(s.data(), s.size());
  if (s.size() % 8) raw("\0\0\0\0\0\0\0", 8 - s.size() % 8);
  return *this;
}
void Wire::raw(const char *p, size_t n) {
  wbuf.append(p, n);
  if (wbuf.size() >= 65536) flush();
}
void Wire::flush() {
  for (size_t o = 0; o < wbuf.size();) {
    ssize_t w = write(out, wbuf.data() + o, wbuf.size() - o);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) {
      wbuf.clear();
      throw Error(ended ? ended() : "the other side ended the connection");
    }
    o += (size_t)w;
  }
  wbuf.clear(), taken = 0;
}
void putDerivation(Wire &w, const Derivation &d) {
  w.put(d.outputs.size());
  for (auto &[k, o] : d.outputs) w.put(k).put(o.path).put(o.hashAlgo).put(o.hash);
  w.putAll(d.inputSrcs).put(d.system).put(d.builder).putAll(d.args).put(d.env.size());
  for (auto &[k, v] : d.env) w.put(k).put(v);
}
Derivation readDerivation(Wire &w, const Str &name) {
  Derivation d;
  d.name = name;
  for (uint64_t n = w.num(); n; n--) {
    Str k = w.str(211);
    checkName(k);
    auto &o = d.outputs[k];
    o.path = w.path(true), o.hashAlgo = w.str(64), o.hash = w.str(256);
  }
  d.inputSrcs = w.paths(), d.system = w.str(4096), d.builder = w.str(), d.args = w.strs();
  for (uint64_t n = w.num(); n; n--) {
    Str k = w.str();
    d.env[k] = w.str();
  }
  return d;
}

void putOutputs(Wire &w, const BuildReply &b) {
  w.put(b.outputs.size());
  for (auto &[k, r] : b.outputs) w.put(r.id + "!" + k).put(r.json().dump());
}

namespace {
void readOutputs(Wire &w, BuildReply &b) {
  for (uint64_t n = w.num(); n; n--) {
    w.str(4096);
    auto r = Realisation::parse(Json::parse(w.str(1 << 20)));
    b.outputs[r.out] = r;
  }
}
// --- ssh ---
// OPTIONS as a shell would split them, without its other expansions
Strs optionWords(const Str &t) {
  Strs r;
  Str w;
  bool some = false;
  char quote = 0;
  for (size_t i = 0; i < t.size(); i++) {
    char c = t[i];
    if (c == '\\' && quote != '\'' && i + 1 < t.size()) w += t[++i], some = true;
    else if (quote) {
      if (c == quote) quote = 0;
      else w += c;
    } else if (c == '"' || c == '\'') quote = c, some = true;
    else if (isspace((unsigned char)c)) {
      if (some) r.push_back(w);
      w.clear(), some = false;
    } else w += c, some = true;
  }
  if (quote) throw Error(Str("NIX_SSHOPTS has no closing ") + quote);
  if (some) r.push_back(w);
  return r;
}
struct SshTarget {
  Str user, host, port;
  explicit SshTarget(const Str &base) {
    Str a = base.substr(base.find("://") + 3);
    while (!a.empty() && a.back() == '/') a.pop_back();
    if (a.find('/') != Str::npos) throw Error("the store '" + base + "' has a path after its host: that is given by '?remote-store=...'");
    if (size_t at = a.rfind('@'); at != Str::npos) user = percentDecode(a.substr(0, at)), a = a.substr(at + 1), check(base, user, "user");
    size_t c = a.rfind(':');
    if (!a.empty() && a[0] == '[') {   // an IPv6 address
      size_t e = a.find(']');
      if (e == Str::npos || (e + 1 < a.size() && a[e + 1] != ':')) throw Error("bad host in the store '" + base + "'");
      c = e + 1 < a.size() ? e + 1 : Str::npos;
      host = a.substr(1, e - 1);
    } else {
      if (c != Str::npos && a.find(':') != c) throw Error("bad host in the store '" + base + "': an IPv6 address is written in [ ]");
      host = percentDecode(a.substr(0, c));
    }
    check(base, host, "host");
    if (c != Str::npos) {
      port = a.substr(c + 1);
      if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != Str::npos) throw Error("bad port in the store '" + base + "'");
    }
  }
  // ssh must take it for a name: no option, nothing that a ProxyCommand's shell would read
  static void check(const Str &base, const Str &s, const char *what) {
    bool bad = s.empty() || s[0] == '-';
    for (unsigned char c : s) bad |= c <= ' ' || c == 127 || strchr("'\"`$\\;&<>|(){}*?!#", c);
    if (bad) throw Error("bad " + Str(what) + " in the store '" + base + "'");
  }
  Str text() const { return (user.empty() ? "" : user + "@") + host; }
};
Str remoteWord(const Str &s) {   // for the shell there
  return s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./~+=:,@%") == Str::npos ? s : shellQuote(s);
}

struct Ssh {
  Str name;
  TmpDir dir;   // for the host's key
  int to = -1, errFd = -1;
  std::unique_ptr<HostPipe> p;
  std::thread logger;
  int status = -1;
  // the daemon of the host's own Nix, or of a socket: from outside of the namespace, where /nix is the host's
  Ssh(const UriParts &u, const std::function<void(const Str &)> &log) : name(u.base) {
    for (auto &[k, v] : u.params) throw Error("parameter '" + k + "' of '" + name + "' is not supported");
    Str socket = u.base == "daemon" ? getEnv("NIX_DAEMON_SOCKET_PATH", "/nix/var/nix/daemon-socket/socket") : u.base.substr(7);
    if (socket.empty() || socket[0] != '/') throw Error("the store '" + name + "' needs an absolute path");
    start({toolPath, "__relay", socket}, log);
  }
  Ssh(const UriParts &u, const Str &program, const Strs &args, const std::function<void(const Str &)> &log) : name(u.base) {
    SshTarget t(u.base);
    Str prog = program, there;
    Strs c{"ssh"};
    for (auto &x : optionWords(getEnv("NIX_SSHOPTS"))) c.push_back(x);
    c.push_back("-x");
    for (auto &[k, v] : u.params) {
      if (k == "remote-program") prog = v;
      else if (k == "remote-store") there = v;
      else if (k == "ssh-key") {
        if (!v.empty()) c.insert(c.end(), {"-i", v});
      } else if (k == "compress") {
        if (v == "true" || v == "1") c.push_back("-C");
        else if (v != "false" && v != "0") throw Error("parameter 'compress' of '" + name + "' has invalid value '" + v + "'");
      } else if (k == "base64-ssh-public-host-key") {
        if (v.empty()) continue;
        Str key = trim(fromBase64(v));
        if (key.empty() || key.find('\n') != Str::npos) throw Error("the public host key for '" + name + "' is not one line in base-64");
        writeFile(dir.path + "/known", t.host + " " + key + "\n");   // this key and no other
        c.insert(c.end(), {"-oUserKnownHostsFile=" + hostPath(dir.path + "/known"), "-oGlobalKnownHostsFile=/dev/null", "-oHostKeyAlias=" + t.host,
                           "-oStrictHostKeyChecking=yes"});
      } else if (k != "max-connections" && k != "priority" && k != "want-mass-query" && k != "path-info-cache-size")   // these change no result
        throw Error("parameter '" + k + "' of '" + name +
                    "' is not supported (only remote-program, remote-store, ssh-key, compress and base64-ssh-public-host-key)");
    }
    if (!t.port.empty()) c.insert(c.end(), {"-p", t.port});
    Strs command = words(prog);
    if (command.empty() || command[0][0] == '-') throw Error("bad 'remote-program' for '" + name + "'");
    for (auto &x : args) command.push_back(x);
    if (!there.empty()) command.insert(command.end(), {"--store", there});
    for (auto &x : command) x = remoteWord(x);
    c.insert(c.end(), {"--", t.text(), joinStr(" ", command)});
    if (conf.offline) throw Error("cannot connect to '" + name + "' with --offline");
    start(c, log);
  }
  void start(const Strs &c, const std::function<void(const Str &)> &log) {
    int in[2], err[2] = {-1, 2};
    if (pipe2(in, O_CLOEXEC) < 0 || (log && pipe2(err, O_CLOEXEC) < 0)) sysErr("creating a pipe");
    p = std::make_unique<HostPipe>(c, in[0], err[1]);
    close(in[0]), to = in[1];
    if (!log) return;
    close(err[1]), errFd = err[0];
    logger = std::thread([this, log] {
      Str line;
      char b[4096];
      for (;;) {
        ssize_t n = ::read(errFd, b, sizeof b);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (char ch : std::string_view(b, (size_t)n)) {
          if (ch == '\n') log(line), line.clear();
          else if (line.size() < 65536) line += ch;
        }
      }
      if (!line.empty()) log(line);
    });
  }
  int finish() {
    if (to >= 0) close(to), to = -1;
    if (status < 0) status = p->wait();
    if (logger.joinable()) logger.join();
    return status;
  }
  ~Ssh() { finish(), errFd >= 0 && close(errFd); }
};
Str why(const Str &e) {
  Str r = printable(e);
  return r.empty() ? "no reason given" : r;
}

struct Connection : RemoteStore {
  std::unique_ptr<Ssh> ssh;
  Wire w;
  bool up = false, broken = false;
  Connection(const UriParts &u, const Str &program, const Strs &args, const std::function<void(const Str &)> &log) {
    name = u.base;
    const bool local = !startsWith(u.base, "ssh");
    ssh = local ? std::make_unique<Ssh>(u, log) : std::make_unique<Ssh>(u, program, args, log);
    w.in = ssh->p->fd, w.out = ssh->to;
    auto p = u.params.find("remote-program");
    w.ended = [this, local, prog = p == u.params.end() ? program : p->second] {
      broken = true;
      int s = ssh->finish();
      Str end = s ? " (exit code " + std::to_string(s) + ")" : "";
      if (!up) return "cannot connect to '" + name + "'" + (local ? "" : s == 255 ? " by ssh" : ": '" + prog + "' did not answer there") + end;
      return "the connection to '" + name + "' ended early" + end;
    };
  }
  void usable() {
    if (broken) throw Error("the connection to '" + name + "' is gone after an earlier error");
  }
  // what follows on the wire is this archive and no more
  void archive(const PathInfo &i, const std::function<void(const Source &)> &use) {
    uint64_t left = i.narSize;
    broken = true;   // unless all of it is read
    use([&](char *b, size_t n) {
      if (n > left) throw Error("the archive of '" + i.path + "' from '" + name + "' is larger than announced");
      w.read(b, n), left -= n;
    });
    if (left) throw Error("the archive of '" + i.path + "' from '" + name + "' is smaller than announced");
    broken = false;
  }
  void sized(const PathInfo &i, const std::function<void(const Sink &)> &give, const Sink &to) {
    uint64_t n = 0;
    broken = true;
    give([&](const char *p, size_t k) {
      if ((n += k) > i.narSize) throw Error("the contents of path '" + i.path + "' have changed since it was registered");
      to(p, k);
    });
    if (n != i.narSize) throw Error("the contents of path '" + i.path + "' have changed since it was registered");
    broken = false;
  }
};

// --- "nix-store --serve" ---
struct Serve : Connection {
  uint64_t minor = 0;
  Serve(const UriParts &u, const std::function<void(const Str &)> &log) : Connection(u, "nix-store", {"--serve", "--write"}, log) {
    w.put(serveMagic1).put(serveVersion).flush();
    if (w.num() != serveMagic2) throw Error("'" + name + "' does not answer as 'nix-store --serve' does (does its shell print something at login?)");
    uint64_t v = w.num();
    if (v >> 8 != 2 || (v & 255) < 5) throw Error("'" + name + "' has an unsupported version of 'nix-store --serve'");
    minor = std::min(v, serveVersion) & 255;
    up = true;
  }
  void limits() {   // then: rebuilds, and whether they must agree; keep a failed build's directory
    w.put(conf.maxSilent).put(conf.timeout).put(conf.maxLog).put((uint64_t)0).put((uint64_t)0);
    if (minor >= 7) w.put((uint64_t)conf.keepFailed);
  }
  StrSet have(const StrSet &paths, bool substitute) override {
    usable();
    w.put((uint64_t)1).put((uint64_t)1).put((uint64_t)substitute).putAll(paths).flush();
    return w.paths();
  }
  std::map<Str, PathInfo> infos(const StrSet &paths, bool closure) override {
    usable();
    w.put((uint64_t)2).putAll(paths).flush();
    std::map<Str, PathInfo> r;
    for (;;) {
      PathInfo i;
      i.path = w.path(true);
      if (i.path.empty()) break;
      i.deriver = w.path(true), i.refs = w.paths(), w.num(), i.narSize = w.num();
      i.hash = parseHash(w.str(256)), i.ca = w.str(4096), i.sigs = w.strs();
      if (i.hash.algo != "sha256") throw Error("bad answer from '" + name + "': the hash of '" + i.path + "' is not SHA-256");
      if (!paths.count(i.path)) throw Error("bad answer from '" + name + "': nobody asked for '" + i.path + "'");
      r[i.path] = i;
    }
    if (!closure || r.empty()) return r;
    StrSet there;
    for (auto &[p, i] : r) there.insert(p);
    w.put((uint64_t)7).put((uint64_t)0).putAll(there).flush();
    return infos(w.paths(), false);
  }
  void get(const PathInfo &i, const std::function<void(const Source &)> &use) override {
    usable();
    w.put((uint64_t)3).put(i.path).flush();
    archive(i, use);
  }
  void put(const PathInfo &i, const std::function<void(const Sink &)> &give) override {
    usable();
    w.put((uint64_t)9).put(i.path).put(i.deriver).put(i.hash.hex()).putAll(i.refs).put((uint64_t)i.time).put(i.narSize).put((uint64_t)0);
    w.putAll(i.sigs).put(i.ca);
    sized(i, give, [&](const char *p, size_t n) { w.raw(p, n); });
    w.flush();
    if (w.num() != 1) throw Error("'" + name + "' did not take the path '" + i.path + "'");
  }
  BuildReply build(const Str &drv, const Derivation &d) override {
    usable();
    w.put((uint64_t)8).put(drv);
    putDerivation(w, d);
    limits();
    w.flush();
    BuildReply r;
    r.status = w.num(), r.error = why(w.str());
    for (int i = 0; i < 4; i++) w.num();   // times built, not deterministic, start, stop
    if (minor >= 6) readOutputs(w, r);
    return r;
  }
  void buildAll(const Strs &want) override {
    usable();
    w.put((uint64_t)6).putAll(want);
    limits();
    w.flush();
    if (w.num()) throw Error("'" + name + "' says: " + why(w.str()));
  }
};

// --- "nix-daemon --stdio", or a daemon's socket ---
struct Worker : Connection {
  static const uint64_t version = 0x123;   // 1.35: before feature sets, and what every Nix since 2.13 speaks
  uint64_t minor = 0;
  Json said;
  Json about() override { return said; }
  std::function<void(const Str &)> log;
  Worker(const UriParts &u, const std::function<void(const Str &)> &l) : Connection(u, "nix-daemon", {"--stdio"}, l), log(l) {
    w.put((uint64_t)0x6e697863).flush();
    if (w.num() != 0x6478696f) throw Error("'" + name + "' does not answer as 'nix-daemon --stdio' does (ssh:// may work)");
    uint64_t v = w.num();
    if (v >> 8 != 1 || (v & 255) < 32) throw Error("the Nix of '" + name + "' is too old for ssh-ng:// here: use ssh://");
    minor = std::min(v, version) & 255;
    w.put(version).put((uint64_t)0).put((uint64_t)0).flush();
    Str nix = minor >= 33 ? w.str() : "";
    uint64_t trusted = minor >= 35 ? w.num() : 0;
    said = Json::object();
    if (!nix.empty()) said["version"] = why(nix);
    if (trusted) said["trusted"] = Json(trusted == 1);
    answer();
    up = true;
    if (!conf.maxSilent && !conf.timeout && !conf.maxLog) return;
    // options: keep-failed, keep-going, fallback, verbosity, jobs, silence, (hook), verbose builds, (2 unused), cores, substitute; others by name
    w.put((uint64_t)19);
    for (uint64_t x : {(uint64_t)conf.keepFailed, (uint64_t)conf.keepGoing, (uint64_t)conf.fallback, (uint64_t)3, (uint64_t)conf.maxJobs, conf.maxSilent,
                       (uint64_t)1, (uint64_t)0, (uint64_t)0, (uint64_t)0, (uint64_t)conf.cores, (uint64_t)conf.substitute})
      w.put(x);
    w.put((uint64_t)2).put(Str("timeout")).put(std::to_string(conf.timeout)).put(Str("max-build-log-size")).put(std::to_string(conf.maxLog)).flush();
    answer();
  }
  void fields() {
    for (uint64_t n = w.num(); n; n--)
      if (w.num()) w.str();
      else w.num();
  }
  // messages up to the end of the request's work
  void answer() {
    for (;;) {
      w.taken = 0;
      uint64_t m = w.num();
      if (m == 0x616c7473) return;                       // the last
      if (m == 0x6f6c6d67) tell(printable(w.str()));         // a line of the log
      else if (m == 0x53545254) {                        // an activity starts
        w.num(), w.num(), w.num();
        w.str();
        fields();
        w.num();
      } else if (m == 0x53544f50) w.num();               // and stops
      else if (m == 0x52534c54) {                        // what comes of it
        w.num();
        uint64_t type = w.num(), n = w.num();
        for (uint64_t k = 0; k < n; k++)
          if (w.num()) {
            Str s = w.str();
            if (type == 101 && !k) tell(s);              // a line of a build
          } else w.num();
      } else if (m == 0x63787470) {                      // an error
        w.str(), w.num(), w.str();
        Str text = w.str();
        w.num();
        for (uint64_t n = w.num(); n; n--) w.num(), w.str();
        throw Error("'" + name + "' says: " + why(text));
      } else throw Error("bad answer from '" + name + "'");
    }
  }
  void tell(const Str &s) {
    if (log) log(s);
    else logMsg(s);
  }
  StrSet ask(uint64_t op, const StrSet *paths, int flag = -1) {
    usable();
    w.put(op);
    if (paths) w.putAll(*paths);
    if (flag >= 0) w.put((uint64_t)flag);
    w.flush();
    answer();
    return w.paths();
  }
  StrSet have(const StrSet &paths, bool substitute) override { return ask(31, &paths, substitute); }
  StrSet all() override { return ask(23, nullptr); }
  std::map<Str, PathInfo> infos(const StrSet &paths, bool closure) override {
    usable();
    std::map<Str, PathInfo> r;
    Strs todo(paths.begin(), paths.end());
    StrSet seen = paths;
    while (!todo.empty()) {
      PathInfo i;
      i.path = todo.back();
      todo.pop_back();
      w.put((uint64_t)26).put(i.path).flush();
      answer();
      if (!w.num()) continue;
      i.deriver = w.path(true), i.hash = parseHash(w.str(256), "sha256"), i.refs = w.paths(), w.num(), i.narSize = w.num(), w.num();
      i.sigs = w.strs(), i.ca = w.str(4096);
      if (closure)
        for (auto &x : i.refs)
          if (seen.insert(x).second) todo.push_back(x);
      r[i.path] = i;
    }
    return r;
  }
  void get(const PathInfo &i, const std::function<void(const Source &)> &use) override {
    usable();
    w.put((uint64_t)38).put(i.path).flush();
    answer();
    archive(i, use);
  }
  void put(const PathInfo &i, const std::function<void(const Sink &)> &give) override {
    usable();
    w.put((uint64_t)39).put(i.path).put(i.deriver).put(i.hash.hex()).putAll(i.refs).put((uint64_t)i.time).put(i.narSize).put((uint64_t)0);
    w.putAll(i.sigs).put(i.ca).put((uint64_t)0).put((uint64_t)(noSigs || !conf.requireSigs));
    Str part;   // the archive goes in parts, each after its size
    auto send = [&] {
      w.put((uint64_t)part.size()).raw(part.data(), part.size());
      part.clear();
    };
    sized(i, give, [&](const char *p, size_t n) {
      part.append(p, n);
      if (part.size() >= 32768) send();
    });
    if (!part.empty()) send();
    w.put((uint64_t)0).flush();
    answer();
  }
  BuildReply build(const Str &drv, const Derivation &d) override {
    usable();
    w.put((uint64_t)36).put(drv);
    putDerivation(w, d);
    w.put((uint64_t)0).flush();
    answer();
    BuildReply r;
    r.status = w.num(), r.error = why(w.str());
    for (int i = 0; i < 4; i++) w.num();
    readOutputs(w, r);
    return r;
  }
  void buildAll(const Strs &want) override {
    usable();
    w.put((uint64_t)9).putAll(want).put((uint64_t)0).flush();
    answer(), w.num();
  }
  void addSigs(const Str &path, const Strs &sigs) override {
    usable();
    w.put((uint64_t)37).put(path).putAll(sigs).flush();
    answer(), w.num();
  }
  void putLog(const Str &drv, const Str &text) override {
    usable();
    w.put((uint64_t)45).put(baseName(drv));
    for (size_t o = 0; o < text.size(); o += 32768) {   // in parts, each after its size
      size_t n = std::min<size_t>(text.size() - o, 32768);
      w.put((uint64_t)n).raw(text.data() + o, n);
    }
    w.put((uint64_t)0).flush();
    answer(), w.num();
  }
  std::optional<Realisation> realisation(const Str &id, const Str &out) override {
    usable();
    w.put((uint64_t)43).put(id + "!" + out).flush();
    answer();
    std::optional<Realisation> r;
    for (uint64_t n = w.num(); n; n--) r = Realisation::parse(Json::parse(w.str(1 << 20)));
    if (r && (r->id != id || r->out != out)) throw Error("bad answer from '" + name + "': nobody asked for realisation '" + r->id + "!" + r->out + "'");
    return r;
  }
  bool addRealisation(const Realisation &r) override {
    usable();
    w.put((uint64_t)42).put(r.json().dump()).flush();
    answer();
    return true;
  }
};
}  // namespace

bool isRemoteUri(const Str &uri) {
  return startsWith(uri, "ssh://") || startsWith(uri, "ssh-ng://") || uri == "daemon" || startsWith(uri, "unix://");
}
std::unique_ptr<RemoteStore> connectRemote(const Str &uri, const std::function<void(const Str &)> &log) {
  UriParts u = parseStoreUri(uri);
  if (!startsWith(u.base, "ssh://")) return std::make_unique<Worker>(u, log);
  return std::make_unique<Serve>(u, log);
}
