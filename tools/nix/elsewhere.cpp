// "--store URI" for a store that is not a directory of this host: the commands that can ask or change it (docs/notes/nix.md, "Stores
// elsewhere"). Evaluations and their derivations stay in the user's own store. Also here: nix nar, config, realisation, store copy-log and
// copy-sigs.
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "build.hpp"
#include "side.hpp"
#include "storecmd.hpp"

Str elsewhere;

// --- archives, without unpacking them ---
namespace {
struct Node {
  char type = 'r';   // r, d, l
  bool exec = false;
  uint64_t size = 0, at = 0;   // of the contents in the archive
  Str target;
  std::map<Str, Node> in;
};
struct Archive {
  const Source &src;
  uint64_t at = 0;
  const Strs *want = nullptr;   // the file, as the parts of its path, that goes to OUT
  Sink out;
  Strs here;
  void read(char *p, size_t n) { src(p, n), at += n; }
  uint64_t num() {
    unsigned char b[8];
    read((char *)b, 8);
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | b[i];
    return v;
  }
  Str str() {
    uint64_t n = num();
    if (n > 65536) throw Error("bad archive: a string is too long");
    Str s((n + 7) / 8 * 8, '\0');
    if (n) read(s.data(), s.size());
    s.resize(n);
    return s;
  }
  void expect(const char *s) {
    if (str() != s) throw Error(Str("bad archive: expected '") + s + "'");
  }
  Node node(int depth) {
    if (depth > 1000) throw Error("bad archive: nested too deeply");
    Node r;
    expect("("), expect("type");
    Str t = str();
    if (t == "symlink") {
      r.type = 'l';
      expect("target"), r.target = str(), expect(")");
    } else if (t == "regular") {
      Str k = str();
      if (k == "executable") expect(""), r.exec = true, k = str();
      if (k != "contents") throw Error("bad archive: expected 'contents'");
      r.size = num(), r.at = at;
      const bool show = want && here == *want;
      char b[65536];
      for (uint64_t left = r.size; left;) {
        size_t n = (size_t)std::min<uint64_t>(left, sizeof b);
        read(b, n), left -= n;
        if (show) out(b, n);
      }
      if (r.size % 8) read(b, 8 - r.size % 8);
      expect(")");
    } else if (t == "directory") {
      r.type = 'd';
      for (Str prev;;) {
        Str k = str();
        if (k == ")") break;
        if (k != "entry") throw Error("bad archive: expected 'entry'");
        expect("("), expect("name");
        Str n = str();
        if (n.empty() || n == "." || n == ".." || n.find('/') != Str::npos || n.find('\0') != Str::npos || n <= prev)
          throw Error("bad archive: invalid file name '" + n + "'");
        prev = n;
        expect("node");
        here.push_back(n);
        r.in[n] = node(depth + 1);
        here.pop_back();
        expect(")");
      }
    } else throw Error("bad archive: unknown file type '" + t + "'");
    return r;
  }
  Node all() { return expect("nix-archive-1"), node(0); }
};
Strs parts(const Str &p) {
  Strs r;
  for (auto &x : splitStr(p, '/'))
    if (!x.empty() && x != ".") r.push_back(x);
  return r;
}
void toStdout(const char *p, size_t n) {
  if (fwrite(p, 1, n, stdout) != n) throw Error(Str("writing the output: ") + strerror(errno));
}
Json nodeJson(const Node &n, bool in) {
  Json j = Json::object();
  j["type"] = Str(n.type == 'd' ? "directory" : n.type == 'l' ? "symlink" : "regular");
  if (n.type == 'l') j["target"] = n.target;
  else if (n.type == 'r') {
    j["size"] = Json(n.size), j["narOffset"] = Json(n.at);
    if (n.exec) j["executable"] = Json(true);
  } else {
    j["entries"] = Json::object();
    for (auto &[k, x] : n.in) j["entries"][k] = in ? nodeJson(x, true) : Json::object();
  }
  return j;
}
int list(const Node &root, const Str &path, const Str &rootName) {
  const Node *n = &root;
  for (auto &x : parts(path)) {
    auto i = n->in.find(x);
    if (i == n->in.end()) throw Error("path '" + path + "' does not exist");
    n = &i->second;
  }
  if (S.json) {
    if (S.directory) throw Error("'--directory' is useless with '--json'");
    puts(jsonText(nodeJson(*n, S.recursive)).c_str());
    return 0;
  }
  std::function<void(const Node &, const Str &, bool)> show = [&](const Node &x, const Str &name, bool in) {
    if (in && x.type == 'd') {
      for (auto &[k, y] : x.in) show(y, name + "/" + k, false);
      return;
    }
    if (S.longList) printf("%s %20llu ", x.type == 'd' ? "dr-xr-xr-x" : x.type == 'l' ? "lrwxrwxrwx" : x.exec ? "-r-xr-xr-x" : "-r--r--r--",
        (unsigned long long)x.size);
    printf("%s%s\n", name.c_str(), S.longList && x.type == 'l' ? (" -> " + x.target).c_str() : "");
    if (x.type == 'd' && S.recursive && !S.directory)
      for (auto &[k, y] : x.in) show(y, name + "/" + k, false);
  };
  Strs l = parts(path);
  show(*n, n->type == 'd' ? "." : l.empty() ? rootName : l.back(), !S.directory);
  return 0;
}
void cat(const Source &src, const Str &path, const Str &error) {
  Strs l = parts(path);
  Archive a{src, 0, &l, toStdout, {}};
  Node root = a.all();
  const Node *n = &root;
  for (auto &x : l) {
    auto i = n->in.find(x);
    if (i == n->in.end()) throw Error(error);
    n = &i->second;
  }
  if (n->type != 'r') throw Error(error);
}

Side &there() {
  static std::unique_ptr<Side> s = sideOf(elsewhere, elsewhere[0] == '/');
  return *s;
}
Str plainUri(const Str &u) { return u.substr(0, u.find('?')); }

std::map<Str, PathInfo> infosThere(const Strs &pos, bool closure, StrSet &top) {
  if (!S.all) top = installablePaths(pos, false, S.derivation, !S.fromStdin);
  else if (!pos.empty()) throw Error("'--all' does not expect arguments");
  else if (startsWith(elsewhere, "file://")) top = allOfCache(elsewhere);
  else if (isCache(elsewhere)) throw Error("'--all' is not possible with '" + there().name + "': it does not say what it has");
  auto r = there().infos(top, closure, S.all && !isCache(elsewhere));
  if (S.all || (S.recursive && !S.noRecursive))
    for (auto &[p, i] : r) top.insert(p);
  return r;
}
const PathInfo &one(const std::map<Str, PathInfo> &m, const Str &p) {
  auto i = m.find(p);
  if (i == m.end()) throw Error("path '" + p + "' is not valid in '" + there().name + "'");
  return i->second;
}
// what is read of an archive from elsewhere has to be what it was announced as
void archiveThere(const PathInfo &i, const std::function<void(const Source &)> &use) {
  there().get(i, [&](const Source &s) {
    Hasher h("sha256");
    use([&](char *p, size_t n) { s(p, n), h.update(p, n); });
    if (h.size != i.narSize || !(h.finish() == i.hash)) throw Error("hash mismatch in path '" + i.path + "' of '" + there().name + "'");
  });
}
int verifyThere(const Strs &pos) {
  StrSet ps;
  auto infos = infosThere(pos, S.recursive, ps);
  int rc = 0;
  for (auto &p : ps) try {
      const PathInfo &i = one(infos, p);
      if (verbosity) logMsg("checking '" + p + "'...");
      if (!S.noContents) try {
          Hasher h("sha256");
          there().give(i, [&](const char *q, size_t k) { h.update(q, k); });
          if (!(h.finish() == i.hash)) throw Error("path '" + p + "' was modified!");
        } catch (Error &e) {
          rc |= 1, logMsg(e.what());
        }
      if (!S.noTrust && !(i.ultimate && !S.sigsNeeded) && i.trustedSigs() < (size_t)std::max(1, S.sigsNeeded))
        rc |= 2, logMsg("path '" + p + "' is untrusted");
    } catch (std::exception &e) {
      rc |= 4, logMsg(Str("error: ") + e.what());
    }
  return rc;
}
int infoThere() {
  Json a;
  if (isCache(elsewhere)) {
    auto t = webGet(webCache(elsewhere), "nix-cache-info");
    if (!t) throw Error("'" + there().name + "' is not a binary cache: it has no 'nix-cache-info'");
    a = Json::object();
    if (S.json && startsWith(elsewhere, "file://")) a["trusted"] = Json(true);   // as stock Nix has it
  } else a = there().about();
  const Str url = isCache(elsewhere) ? there().name : plainUri(elsewhere);
  if (S.json) {
    a["url"] = url;
    puts(jsonText(a).c_str());
    return 0;
  }
  logMsg("Store URL: " + url);
  if (auto *v = a.get("version")) logMsg("Version: " + v->s);
  if (auto *v = a.get("trusted")) logMsg(Str("Trusted: ") + (v->b ? "1" : "0"));
  return 0;
}
}  // namespace

void elsewhereCan(const Str &command, const Strs &pos) {
  static const StrSet can{"copy", "path-info", "store info", "store ping", "store ls", "store cat", "store dump-path", "store verify", "store sign",
      "store copy-sigs", "store copy-log", "log", "build",
                          // these ask no store, or only the one of the evaluation
                          "eval", "flake", "hash", "key", "config", "nar", "search", "registry", "repl"};
  const Str c = command == "store" ? "store " + (pos.empty() ? "" : pos[0]) : command;
  if (elsewhere[0] == '/' && StrSet{"run", "shell", "develop", "print-dev-env"}.count(c)) return;   // main.cpp: thereInstead()
  if (elsewhere[0] == '/' && (c == "nix-build" || c == "nix-instantiate")) return;   // old.cpp
  if (elsewhere[0] == '/' && !can.count(c)) throw Error("'nix " + c + "' does not work with '--eval-store'");
  if (!can.count(c)) throw Error("'nix " + c + "' does not work with '--store " + plainUri(elsewhere) + "': only on a store in a directory");
}
std::optional<int> elsewhereCommand(const Str &c, const Strs &pos) {
  if (c == "store info" || c == "store ping") return infoThere();
  if (c == "store verify") return verifyThere(pos);
  if (c == "path-info") {
    StrSet ps;
    auto infos = infosThere(pos, S.recursive || S.closureSize, ps);
    return showPathInfo(ps, &infos);
  }
  if (c == "store sign") {
    if (S.keyFile.empty()) throw Error("required argument '--key-file' is missing");
    auto key = SecretKey::parse(readFile(absPath(S.keyFile)));
    StrSet ps;
    auto infos = infosThere(pos, S.recursive, ps);
    size_t n = 0;
    for (auto &p : ps) {
      const PathInfo &i = one(infos, p);
      if (Str s = key.sign(i.fingerprint()); std::find(i.sigs.begin(), i.sigs.end(), s) == i.sigs.end()) there().addSigs(i, {s}), n++;
    }
    logMsg("added " + std::to_string(n) + " signatures");
    return 0;
  }
  if (c == "store dump-path") {
    StrSet ps;
    auto infos = infosThere(pos, false, ps);
    if (ps.size() != 1) throw Error("this command requires exactly one store path");
    there().give(one(infos, *ps.begin()), toStdout);
    return 0;
  }
  if (c == "store ls" || c == "store cat") {
    if (pos.size() != 1) throw Error("this command needs exactly one argument: a path in the store");
    const Str p = canonPath(pos[0][0] == '/' ? pos[0] : throw Error("path '" + pos[0] + "' is not in the Nix store")), s = toStorePath(p);
    auto infos = there().infos({s}, false, false);
    const PathInfo &i = one(infos, s);
    const Str in = p.substr(s.size());
    int rc = 0;
    archiveThere(i, [&](const Source &src) {
      if (c == "store cat") return cat(src, in, "path '" + p + "' is not a regular file");
      Node n = Archive{src, 0, nullptr, {}, {}}.all();
      rc = list(n, in, baseName(s));
    });
    return rc;
  }
  return {};
}
void buildElsewhere(const Strs &want) {
  if (isCache(elsewhere)) throw Error("cannot build in the binary cache '" + there().name + "'");
  StrSet drvs, plain;
  for (auto &w : want)
    if (size_t e = w.find('!'); e != Str::npos) drvs.insert(w.substr(0, e));
    else plain.insert(w);
  for (auto &p : plain)
    if (store.valid(p)) drvs.insert(p);
  auto here = sideOf("", false);
  auto infos = here->infos(drvs, true, false);
  copyBetween(*here, there(), infos, "to '" + there().name + "'");
  there().build(want);
}
void rootElsewhere(const Str &link, const Str &path) { there().root(link, path); }
void profileElsewhere(const Str &at, const Str &path) { there().profile(at, path); }

// --- logs and signatures ---
std::optional<Str> logElsewhere(const Str &drv) {
  if (!elsewhere.empty()) return there().log(drv);
  if (conf.substitute && !conf.offline)
    for (auto &c : conf.substituters)
      if (isCache(c)) try {
          if (auto l = webGet(webCache(c), "log/" + baseName(drv))) return l;
        } catch (Error &e) {
          warnMsg(e.what());
        }
  return {};
}
int copyLog(const Strs &pos) {
  if (S.from.empty() && S.to.empty() && elsewhere.empty()) throw Error("you must pass '--from' or '--to'");
  if (S.from.empty() && !S.to.empty()) S.from = elsewhere;
  else if (S.to.empty()) S.to = elsewhere;
  auto from = sideOf(S.from, false), to = sideOf(S.to, true);
  for (auto &d : installablePaths(pos, false, true, !S.fromStdin)) {
    if (!endsWith(d, ".drv")) throw Error("'" + d + "' has no derivation that is known here");
    auto l = from->log(d);
    if (!l) throw Error("build log for '" + d + "' is not available");
    to->putLog(d, *l);
  }
  return 0;
}
std::map<Str, Strs> signaturesFrom(const Str &uri, const StrSet &paths) {
  std::map<Str, Strs> r;
  for (auto &[p, i] : sideOf(uri, false)->infos(paths, false, false)) r[p] = i.sigs;
  return r;
}
int copySigs(const Strs &pos) {
  if (S.substituters.empty()) throw Error("you must specify at least one substituter using '-s'");
  Side &to = [&]() -> Side & {
    static std::unique_ptr<Side> here;
    if (!elsewhere.empty()) return there();
    return *(here = sideOf("", true));
  }();
  StrSet top;
  std::map<Str, PathInfo> infos;
  if (elsewhere.empty()) {
    top = selectedPaths(pos, false);
    infos = to.infos(top, false, false);
  } else infos = infosThere(pos, S.recursive, top);
  for (auto &p : top)
    if (!infos.count(p)) throw Error("path '" + p + "' is not valid");
  size_t n = 0;
  for (auto &uri : S.substituters) {
    auto from = sideOf(uri, false);
    for (auto &[p, x] : from->infos(top, false, false)) {
      PathInfo &i = infos.at(p);
      if (!(x.hash == i.hash) || x.narSize != i.narSize || x.refs != i.refs) {
        logMsg("'" + from->name + "' has different contents for path '" + p + "'");
        continue;
      }
      Strs add;
      for (auto &s : x.sigs)
        if (std::find(i.sigs.begin(), i.sigs.end(), s) == i.sigs.end()) add.push_back(s), i.sigs.push_back(s);
      if (!add.empty()) to.addSigs(i, add), n += add.size();
    }
  }
  logMsg("imported " + std::to_string(n) + " signatures");
  return 0;
}

// --- nar, config, realisation ---
int cmdNar(const Strs &pos) {
  const Str s = pos.empty() ? "" : pos[0];
  auto args = [&](size_t n) {
    if (pos.size() < n + 1) throw Error("'nix nar " + s + "' needs " + (n == 1 ? "a path" : "an archive and a path in it"));
    if (pos.size() > n + 1) throw Error("unexpected argument '" + pos[n + 1] + "'");
  };
  if (s == "pack" || s == "dump-path") {
    args(1);
    narDump(absPath(pos[1]), toStdout);
    return 0;
  }
  if (s != "ls" && s != "cat") throw Error("supported 'nix nar' subcommands: cat, dump-path, ls, pack");
  args(2);
  FILE *f = fopen(absPath(pos[1]).c_str(), "re");
  if (!f) sysErr("opening file '" + pos[1] + "'");
  const Source src = [&](char *p, size_t n) {
    if (n && fread(p, 1, n, f) != n) throw Error("unexpected end of the archive '" + pos[1] + "'");
  };
  const Str p = "/" + joinStr("/", parts(pos[2]));
  if (s == "cat") return cat(src, p, "the archive has no regular file '" + p + "'"), 0;
  Node n = Archive{src, 0, nullptr, {}, {}}.all();
  return list(n, p, "");
}

static Str settingText(const Json &v) {
  if (v.kind == Json::Bool) return v.b ? "true" : "false";
  if (v.kind == Json::Int) return std::to_string(v.i);
  Strs l;
  for (auto &x : v.a) l.push_back(x.s);
  for (auto &[k, x] : v.o) l.push_back(k + "=" + x.s);
  return v.kind == Json::String ? v.s : joinStr(" ", l);
}
int cmdConfig(const Strs &pos) {
  const Str s = pos.empty() ? "" : pos[0];
  if (s == "check") {
    if (pos.size() > 1) throw Error("unexpected argument '" + pos[1] + "'");
    int rc = 0;
    auto check = [&](bool good, const Str &yes, const Str &no, bool needed) {
      printf("[%s] %s\n", good ? "PASS" : needed ? "FAIL" : "INFO", (good ? yes : no).c_str());
      if (!good && needed) rc = 2;
    };
    printf("Running checks against the store: %s\n", (elsewhere.empty() ? storeRoot : plainUri(elsewhere)).c_str());
    check(true, "User namespaces are allowed.", "", true);
    if (elsewhere.empty()) check(access(storeDir.c_str(), W_OK) == 0, "The store can be written.", "The store cannot be written.", true);
    else infoThere();
    auto have = [](const Str &p) {
      for (auto &d : splitStr(getEnv("PATH"), ':'))
        if (!d.empty() && access((d + "/" + p).c_str(), X_OK) == 0) return true;
      return false;
    };
    for (auto &[p, why] : std::vector<std::pair<Str, Str>>{{"git", "Git inputs"}, {"tar", "archives"}, {"xz", "archives"},
             {"unzip", "zip archives"}, {"ssh", "ssh:// and ssh-ng:// stores"}, {"hg", "Mercurial inputs"}})
      check(have(p), "'" + p + "' is there.", "There is no '" + p + "' for " + why + ".", p == "tar" || p == "git");
    check(!hostHasStore, "The host has no /nix/store of its own.", "The host has a /nix/store of its own; '--store daemon' is that one.", false);
    return rc;
  }
  if (s != "show") throw Error("supported 'nix config' subcommands: check, show");
  if (pos.size() > 2) throw Error("unexpected argument '" + pos[2] + "'");
  if (pos.size() == 2) {
    if (S.json) throw Error("'--json' is not supported when specifying a setting name");
    for (auto &[k, v] : conf.show())
      if (k == pos[1]) return puts(settingText(v).c_str()), 0;
    throw Error("could not find setting '" + pos[1] + "'");
  }
  for (auto &[k, v] : conf.show())
    if (!S.json) printf("%s = %s\n", k.c_str(), settingText(v).c_str());
  if (S.json) puts(jsonText(conf.describe()).c_str());
  return 0;
}
int cmdRealisation(const Strs &pos) {
  if (pos.empty() || pos[0] != "info") throw Error("'nix realisation' has one command: 'nix realisation info'");
  needFeature("ca-derivations");
  StrSet ps = installablePaths(Strs(pos.begin() + 1, pos.end()), false, false, !S.fromStdin);
  Json all = Json::array();
  for (auto &r : topRealisations) {
    const Str id = r.id + "!" + r.out;
    ps.erase(r.path);
    if (S.json) {
      Json j = Json::object();
      j["id"] = id, j["outPath"] = baseName(r.path), j["signatures"] = Json::array(), j["dependentRealisations"] = Json::object();
      for (auto &x : r.sigs) j["signatures"].push(Json(x));
      all.push(j);
    } else printf("%s %s\n", id.c_str(), r.path.c_str());
  }
  for (auto &p : ps)   // no output of a derivation that is known here
    if (S.json) {
      Json j = Json::object();
      j["opaquePath"] = baseName(p), all.push(j);
    } else puts(p.c_str());
  if (S.json) puts(jsonText(all).c_str());
  return 0;
}

// --- the host's daemon ---
int relay(const Str &path) {
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  if (path.size() >= sizeof a.sun_path) return logMsg("error: the socket's path '" + path + "' is too long"), 1;
  memcpy(a.sun_path, path.data(), path.size());
  if (s < 0 || connect(s, (sockaddr *)&a, sizeof a) < 0) {
    if (errno == ENOENT && path == "/nix/var/nix/daemon-socket/socket") {   // a Nix without a daemon: this one asks its store itself
      execlp("nix-daemon", "nix-daemon", "--stdio", (char *)nullptr);
      execl("/nix/var/nix/profiles/default/bin/nix-daemon", "nix-daemon", "--stdio", (char *)nullptr);
      return logMsg("error: the host has no Nix: there is neither '" + path + "' nor a 'nix-daemon'"), 1;
    }
    return logMsg("error: cannot connect to socket at '" + path + "': " + strerror(errno)), 1;
  }
  pollfd f[2] = {{0, POLLIN, 0}, {s, POLLIN, 0}};
  char b[65536];
  for (;;) {
    if (poll(f, 2, -1) < 0) {
      if (errno == EINTR) continue;
      return 1;
    }
    for (int k = 0; k < 2; k++) {
      if (!(f[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
      ssize_t n = read(f[k].fd, b, sizeof b);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) {
        if (k) return 0;
        shutdown(s, SHUT_WR), f[0].fd = -1;
        continue;
      }
      for (ssize_t o = 0; o < n;) {
        ssize_t w = write(k ? 1 : s, b + o, (size_t)(n - o));
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 1;
        o += w;
      }
    }
  }
}
