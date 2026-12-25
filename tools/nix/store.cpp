#include "store.hpp"
#include "storecmd.hpp"

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>

Store store;

// --- NAR ---
static void readAll(const Str &f, const Sink &k) {
  int fd = open(f.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) sysErr("opening file '" + f + "'");
  char b[65536];
  ssize_t n;
  while ((n = read(fd, b, sizeof b)) > 0 || (n < 0 && errno == EINTR))
    if (n > 0) k(b, (size_t)n);
  close(fd);
  if (n < 0) sysErr("reading file '" + f + "'");
}
static void narStr(const Sink &k, std::string_view s) {
  char len[8];
  uint64_t n = s.size();
  for (int i = 0; i < 8; i++) len[i] = (char)(n >> (8 * i));
  k(len, 8);
  if (n) k(s.data(), n);
  static const char zero[8] = {};
  if (n % 8) k(zero, 8 - n % 8);
}
static void dumpNode(const Str &path, const Sink &k, const PathFilter &filter) {
  struct stat st;
  if (lstat(path.c_str(), &st) < 0) sysErr("getting status of '" + path + "'");
  narStr(k, "(");
  narStr(k, "type");
  if (S_ISREG(st.st_mode)) {
    narStr(k, "regular");
    if (st.st_mode & S_IXUSR) narStr(k, "executable"), narStr(k, "");
    narStr(k, "contents");
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) sysErr("opening file '" + path + "'");
    uint64_t left = (uint64_t)st.st_size;
    char b[65536];
    for (int i = 0; i < 8; i++) b[i] = (char)(left >> (8 * i));
    k(b, 8);
    while (left) {
      ssize_t n = read(fd, b, std::min<uint64_t>(sizeof b, left));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) {
        close(fd);
        throw Error("file '" + path + "' changed while it was read");
      }
      k(b, (size_t)n);
      left -= (uint64_t)n;
    }
    close(fd);
    static const char zero[8] = {};
    if (st.st_size % 8) k(zero, (size_t)(8 - st.st_size % 8));
  } else if (S_ISDIR(st.st_mode)) {
    narStr(k, "directory");
    for (auto &n : listDir(path)) {
      Str p = path + "/" + n;
      if (filter) {
        struct stat s;
        if (lstat(p.c_str(), &s) < 0) sysErr("getting status of '" + p + "'");
        if (!filter(p, S_ISREG(s.st_mode) ? "regular" : S_ISDIR(s.st_mode) ? "directory" : S_ISLNK(s.st_mode) ? "symlink" : "unknown")) continue;
      }
      narStr(k, "entry"), narStr(k, "("), narStr(k, "name"), narStr(k, n), narStr(k, "node");
      dumpNode(p, k, filter);
      narStr(k, ")");
    }
  } else if (S_ISLNK(st.st_mode)) {
    narStr(k, "symlink"), narStr(k, "target"), narStr(k, readLink(path));
  } else throw Error("file '" + path + "' has an unsupported type");
  narStr(k, ")");
}
void narDump(const Str &path, const Sink &sink, const PathFilter &filter) {
  // gathered into larger pieces: most of a NAR's strings are short
  Str buf;
  Sink s = [&](const char *p, size_t n) {
    buf.append(p, n);
    if (buf.size() >= 65536) sink(buf.data(), buf.size()), buf.clear();
  };
  narStr(s, "nix-archive-1");
  dumpNode(path, s, filter);
  if (!buf.empty()) sink(buf.data(), buf.size());
}
Hash narHash(const Str &path, uint64_t *size, const PathFilter &filter) {
  Hasher h("sha256");
  narDump(path, [&](const char *p, size_t n) { h.update(p, n); }, filter);
  if (size) *size = h.size;
  return h.finish();
}
Hash gitHash(const Str &path, const Str &algo) {
  struct stat st;
  if (lstat(path.c_str(), &st) < 0) sysErr("getting status of '" + path + "'");
  auto object = [&](const char *type, const Str &data) { return hashString(algo, Str(type) + " " + std::to_string(data.size()) + Str(1, '\0') + data); };
  if (S_ISLNK(st.st_mode)) return object("blob", readLink(path));
  if (S_ISREG(st.st_mode)) {
    Hasher h(algo);
    Str head = "blob " + std::to_string(st.st_size) + Str(1, '\0');
    h.update(head.data(), head.size());
    const uint64_t want = head.size() + (uint64_t)st.st_size;
    readAll(path, [&](const char *p, size_t n) { h.update(p, n); });
    if (h.size != want) throw Error("file '" + path + "' changed while it was read");
    return h.finish();
  }
  if (!S_ISDIR(st.st_mode)) throw Error("file '" + path + "' has an unsupported type");
  StrMap in;   // in Git's order: a folder counts as its name with "/"
  for (auto &n : listDir(path)) {
    const Str f = path + "/" + n;
    if (lstat(f.c_str(), &st) < 0) sysErr("getting status of '" + f + "'");
    const bool dir = S_ISDIR(st.st_mode);
    in[dir ? n + "/" : n] = Str(dir ? "40000" : S_ISLNK(st.st_mode) ? "120000" : st.st_mode & S_IXUSR ? "100755" : "100644") + " " + n +
        Str(1, '\0') + gitHash(f, algo).bytes;
  }
  Str all;
  for (auto &[k, v] : in) all += v;
  return object("tree", all);
}
Hash hashPathBy(const Str &method, const Str &algo, const Str &path) {
  if (method == "git") return gitHash(path, algo);
  if (method != "nar") return hashFile(algo, path);
  Hasher h(algo);
  narDump(path, [&](const char *p, size_t n) { h.update(p, n); });
  return h.finish();
}
namespace {
struct NarReader {
  const Source &src;
  uint64_t num() {
    unsigned char b[8];
    src((char *)b, 8);
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | b[i];
    return v;
  }
  void pad(uint64_t n) {
    char b[8];
    if (n % 8) src(b, 8 - n % 8);
  }
  Str str() {
    uint64_t n = num();
    if (n > 65536) throw Error("bad archive: a string is too long");
    Str s(n, '\0');
    if (n) src(s.data(), n);
    pad(n);
    return s;
  }
  void expect(const char *s) {
    if (str() != s) throw Error(Str("bad archive: expected '") + s + "'");
  }
  void node(const Str &dest, int depth) {
    if (depth > 1000) throw Error("bad archive: nested too deeply");
    expect("(");
    expect("type");
    Str t = str();
    if (t == "regular") {
      Str k = str();
      bool exec = false;
      if (k == "executable") expect(""), exec = true, k = str();
      if (k != "contents") throw Error("bad archive: expected 'contents'");
      int fd = open(dest.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, exec ? 0777 : 0666);
      if (fd < 0) sysErr("creating file '" + dest + "'");
      uint64_t n = num(), left = n;
      char b[65536];
      try {
        while (left) {
          size_t c = (size_t)std::min<uint64_t>(left, sizeof b);
          src(b, c);
          for (size_t o = 0; o < c;) {
            ssize_t w = write(fd, b + o, c - o);
            if (w < 0 && errno == EINTR) continue;
            if (w < 0) sysErr("writing file '" + dest + "'");
            o += (size_t)w;
          }
          left -= c;
        }
      } catch (...) {
        close(fd);
        throw;
      }
      close(fd);
      pad(n);
      expect(")");
    } else if (t == "directory") {
      if (mkdir(dest.c_str(), 0777) < 0) sysErr("creating directory '" + dest + "'");
      Str prev;
      for (;;) {
        Str k = str();
        if (k == ")") break;
        if (k != "entry") throw Error("bad archive: expected 'entry'");
        expect("("), expect("name");
        Str n = str();
        // names come from the network: they may not leave the directory
        if (n.empty() || n == "." || n == ".." || n.find('/') != Str::npos || n.find('\0') != Str::npos)
          throw Error("bad archive: invalid file name '" + n + "'");
        if (n <= prev) throw Error("bad archive: directory is not sorted");
        prev = n;
        expect("node");
        node(dest + "/" + n, depth + 1);
        expect(")");
      }
    } else if (t == "symlink") {
      expect("target");
      if (symlink(str().c_str(), dest.c_str()) < 0) sysErr("creating symlink '" + dest + "'");
      expect(")");
    } else throw Error("bad archive: unknown file type '" + t + "'");
  }
};
}  // namespace
void narRestore(const Source &src, const Str &dest) {
  NarReader r{src};
  r.expect("nix-archive-1");
  r.node(dest, 0);
}
void copyTree(const Str &from, const Str &to, const PathFilter &filter) {
  struct stat st;
  if (lstat(from.c_str(), &st) < 0) sysErr("getting status of '" + from + "'");
  if (S_ISLNK(st.st_mode)) {
    if (symlink(readLink(from).c_str(), to.c_str()) < 0) sysErr("creating symlink '" + to + "'");
  } else if (S_ISDIR(st.st_mode)) {
    if (mkdir(to.c_str(), 0777) < 0) sysErr("creating directory '" + to + "'");
    for (auto &n : listDir(from)) {
      Str p = from + "/" + n;
      if (filter) {
        struct stat s;
        if (lstat(p.c_str(), &s) < 0) sysErr("getting status of '" + p + "'");
        if (!filter(p, S_ISREG(s.st_mode) ? "regular" : S_ISDIR(s.st_mode) ? "directory" : S_ISLNK(s.st_mode) ? "symlink" : "unknown")) continue;
      }
      copyTree(p, to + "/" + n, filter);
    }
  } else if (S_ISREG(st.st_mode)) {
    int a = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (a < 0) sysErr("opening file '" + from + "'");
    int b = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & S_IXUSR ? 0777 : 0666);
    if (b < 0) {
      close(a);
      sysErr("creating file '" + to + "'");
    }
    ssize_t n;
    while ((n = copy_file_range(a, nullptr, b, nullptr, 1 << 30, 0)) > 0) {}
    if (n < 0) {   // not between these file systems
      char buf[65536];
      while ((n = read(a, buf, sizeof buf)) > 0)
        if (write(b, buf, (size_t)n) != n) sysErr("writing file '" + to + "'");
    }
    close(a);
    close(b);
    if (n < 0) sysErr("copying file '" + from + "'");
  } else throw Error("file '" + from + "' has an unsupported type");
}
void canonicalise(const Str &path) {
  struct stat st;
  if (lstat(path.c_str(), &st) < 0) sysErr("getting status of '" + path + "'");
  if (S_ISDIR(st.st_mode)) {
    if ((st.st_mode & 0500) != 0500 && chmod(path.c_str(), st.st_mode = S_IFDIR | 0700) < 0) sysErr("changing mode of '" + path + "'");
    for (auto &n : listDir(path)) canonicalise(path + "/" + n);
  } else if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) throw Error("file '" + path + "' has an unsupported type");
  if (!S_ISLNK(st.st_mode)) {
    mode_t m = st.st_mode & S_IXUSR || S_ISDIR(st.st_mode) ? 0555 : 0444;
    if ((st.st_mode & 07777) != m && chmod(path.c_str(), m) < 0) sysErr("changing mode of '" + path + "'");
  }
  timespec t[2] = {{1, 0}, {1, 0}};
  utimensat(AT_FDCWD, path.c_str(), t, AT_SYMLINK_NOFOLLOW);
}

// --- store paths ---
bool inStore(const Str &p) { return startsWith(p, "/nix/store/") && p.size() > 11; }
void checkName(const Str &n) {
  if (n.empty()) throw Error("store path name must not be empty");
  if (n.size() > 211) throw Error("store path name '" + n + "' is longer than 211 characters");
  if (n == "." || n == ".." || startsWith(n, ".-") || startsWith(n, "..-")) throw Error("store path name '" + n + "' is not valid");
  for (char c : n)
    if (!isalnum((unsigned char)c) && !(c && strchr("+-._?=", c))) throw Error("name '" + n + "' contains illegal character '" + Str(1, c) + "'");
}
static bool validBase(const Str &b) {
  if (b.size() < 34 || b[32] != '-') return false;
  for (int i = 0; i < 32; i++)
    if (!strchr("0123456789abcdfghijklmnpqrsvwxyz", b[(size_t)i])) return false;
  for (size_t i = 33; i < b.size(); i++)
    if (!isalnum((unsigned char)b[i]) && !strchr("+-._?=", b[i])) return false;
  return true;
}
bool isStorePath(const Str &p) { return inStore(p) && p.find('/', 11) == Str::npos && validBase(p.substr(11)); }
Str toStorePath(const Str &p) {
  if (inStore(p)) {
    Str s = p.substr(0, p.find('/', 11));
    if (isStorePath(s)) return s;
  }
  throw Error("path '" + p + "' is not in the Nix store");
}
Str storeName(const Str &p) { return p.substr(11 + 33); }

Str hashPart(const Str &p) { return p.substr(11, 32); }

Str folded(const Hash &x) {
  Str c(20, '\0');
  for (size_t i = 0; i < x.bytes.size(); i++) c[i % 20] = (char)(c[i % 20] ^ x.bytes[i]);
  return c;
}
Str makeStorePath(const Str &type, const Hash &h, const Str &name) {
  checkName(name);
  Hash x = hashString("sha256", type + ":" + h.algo + ":" + h.hex() + ":" + storeDir + ":" + name);
  return storeDir + "/" + toBase32(folded(x)) + "-" + name;
}
Str outputName(const Str &name, const Str &out) { return out == "out" ? name : name + "-" + out; }
Str makeOutputPath(const Str &id, const Hash &h, const Str &name) { return makeStorePath("output:" + id, h, outputName(name, id)); }
static Str withRefs(Str type, const StrSet &refs, bool self) {
  for (auto &r : refs) type += ":" + r;
  return self ? type + ":self" : type;
}
Str makeFixedPath(bool rec, const Hash &h, const Str &name, const StrSet &refs, bool self) {
  if (rec && h.algo == "sha256") return makeStorePath(withRefs("source", refs, self), h, name);
  return makeStorePath("output:out", hashString("sha256", "fixed:out:" + Str(rec ? "r:" : "") + h.algo + ":" + h.hex() + ":"), name);
}
Str makeTextPath(const Str &name, const Hash &h, const StrSet &refs) { return makeStorePath(withRefs("text", refs, false), h, name); }

Str makeCaPath(const Str &method, const Hash &h, const Str &name, const StrSet &refs, bool self) {
  if (method == "text") {
    if (self) throw Error("'" + name + "' is content-addressed as a text, so it may not refer to itself");
    if (h.algo != "sha256") throw Error("'" + name + "' is content-addressed as a text, so its hash must be SHA-256, not '" + h.algo + "'");
    return makeTextPath(name, h, refs);
  }
  if (method == "git") {
    if (h.algo != "sha1" && h.algo != "sha256") throw Error("Git file ingestion must use SHA-1 or SHA-256 hash, but instead using: " + h.algo);
    if (!refs.empty() || self) throw Error("the output '" + name + "' is not allowed to refer to other store paths or itself, because its hash is Git's");
    return makeStorePath("output:out", hashString("sha256", "fixed:out:git:" + h.algo + ":" + h.hex() + ":"), name);
  }
  bool rec = method == "nar";
  if ((!refs.empty() || self) && !(rec && h.algo == "sha256"))
    throw Error("the output '" + name + "' is not allowed to refer to other store paths or itself, because its hash is not that of a NAR by SHA-256"
        " (outputHashMode = \"recursive\" and outputHashAlgo = \"sha256\")");
  return makeFixedPath(rec, h, name, refs, self);
}
Str caText(const Str &method, const Hash &h) {
  return (method == "text" ? "text:" : method == "nar" ? "fixed:r:" : method == "git" ? "fixed:git:" : "fixed:") + h.algo + ":" + h.base32();
}

Str placeholder(const Str &out) { return "/" + hashString("sha256", "nix-output:" + out).base32(); }
static Hash upstreamHash(const Str &ref, const Str &out) {
  if (size_t e = ref.rfind('!'); e != Str::npos) {
    needFeature("dynamic-derivations");
    return hashString("sha256", "nix-computed-output:" + toBase32(folded(upstreamHash(ref.substr(0, e), ref.substr(e + 1)))) + ":" + out);
  }
  needFeature("ca-derivations");
  Str n = storeName(ref);
  return hashString("sha256", "nix-upstream-output:" + hashPart(ref) + ":" + outputName(n.substr(0, n.size() - 4), out));
}
Str upstreamPlaceholder(const Str &ref, const Str &out) { return "/" + upstreamHash(ref, out).base32(); }

// --- hash parts in files ---
void HashRewriter::flush(size_t keep) {
  for (auto &[a, b] : map)
    for (size_t p = 0; (p = buf.find(a, p)) != Str::npos; p += a.size()) buf.replace(p, a.size(), b);
  if (buf.size() <= keep) return;
  size_t n = buf.size() - keep;
  out(buf.data(), n);
  buf.erase(0, n);
}
void HashRewriter::add(const char *p, size_t n) {
  buf.append(p, n);
  if (buf.size() > 65536) flush(31);   // the start of another may be in the last 31
}
void HashRewriter::finish() { flush(0); }

Hash hashModulo(const Str &method, const Str &algo, const Str &f, const Str &self, const StrMap &rewrite) {
  if (method == "git") return gitHash(f, algo);   // such a path refers to nothing (makeCaPath)
  Hasher h(algo);
  HashRewriter r{rewrite, [&](const char *p, size_t n) { h.update(p, n); }, {}};
  if (!self.empty()) r.map[self] = Str(self.size(), '\0');
  Sink k = [&](const char *p, size_t n) { r.add(p, n); };
  if (method == "nar") narDump(f, k);
  else readAll(f, k);
  r.finish();
  return h.finish();
}
static Str rewritten(Str s, const StrMap &m) {
  for (auto &[a, b] : m) s = replaceAll(s, a, b);
  return s;
}
void rewriteTree(const Str &from, const Str &to, const StrMap &m) {
  struct stat st;
  if (lstat(from.c_str(), &st) < 0) sysErr("getting status of '" + from + "'");
  if (S_ISLNK(st.st_mode)) {
    if (symlink(rewritten(readLink(from), m).c_str(), to.c_str()) < 0) sysErr("creating symlink '" + to + "'");
  } else if (S_ISDIR(st.st_mode)) {
    if (mkdir(to.c_str(), 0777) < 0) sysErr("creating directory '" + to + "'");
    for (auto &n : listDir(from)) rewriteTree(from + "/" + n, to + "/" + rewritten(n, m), m);
  } else {
    int fd = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & S_IXUSR ? 0777 : 0666);
    if (fd < 0) sysErr("creating file '" + to + "'");
    HashRewriter r{m, [&](const char *p, size_t n) {
      while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno != EINTR) sysErr("writing file '" + to + "'");
        if (w > 0) p += w, n -= (size_t)w;
      }
    }, {}};
    readAll(from, [&](const char *p, size_t n) { r.add(p, n); });
    r.finish();
    close(fd);
  }
}

Str PathInfo::fingerprint() const {
  return "1;" + path + ";sha256:" + hash.base32() + ";" + std::to_string(narSize) + ";" + joinStr(",", Strs(refs.begin(), refs.end()));
}

// the method and the hash of a "ca"
static std::pair<Str, Hash> parseCa(const Str &c) {
  Str m = startsWith(c, "text:") ? "text" : startsWith(c, "fixed:r:") ? "nar" : startsWith(c, "fixed:git:") ? "git" : startsWith(c, "fixed:") ? "flat" : "";
  if (m.empty()) throw Error("unknown content address '" + c + "'");
  return {m, parseHash(c.substr(m == "text" ? 5 : m == "nar" ? 8 : m == "git" ? 10 : 6))};
}
bool PathInfo::contentAddressed() const {
  if (ca.empty()) return false;
  try {
    auto [m, h] = parseCa(ca);
    StrSet others = refs;
    bool self = others.erase(path);
    return makeCaPath(m, h, storeName(path), others, self) == path;
  } catch (Error &) {
    return false;
  }
}
// a content-addressed path is trusted without a signature, so its contents must be those that its address names
void checkContents(const PathInfo &i, const Str &file) {
  if (!i.contentAddressed()) return;
  auto [m, want] = parseCa(i.ca);
  if (!(hashModulo(m, want.algo, file, i.refs.count(i.path) ? hashPart(i.path) : "") == want))
    throw Error("content address mismatch importing path '" + i.path + "'");
}
static size_t countSigs(const Strs &sigs, const Str &fp) {
  StrSet by;
  for (auto &s : sigs) {
    size_t c = s.find(':');
    if (c == Str::npos) continue;
    for (auto &k : conf.trustedKeys) try {
        if (k.compare(0, c + 1, s, 0, c + 1)) continue;
        if (verifyEd25519(fromBase64(k.substr(c + 1)), fromBase64(s.substr(c + 1)), fp)) by.insert(s.substr(0, c));
      } catch (Error &) {
      }
  }
  return by.size();
}
size_t PathInfo::trustedSigs(bool byCa) const { return byCa && contentAddressed() ? SIZE_MAX : countSigs(sigs, fingerprint()); }

// --- realisations ---
Json Realisation::json() const {
  Json j = Json::object(), s = Json::array();
  for (auto &x : sigs) s.push(Json(x));
  j["dependentRealisations"] = Json::object(), j["id"] = id + "!" + out, j["outPath"] = baseName(path), j["signatures"] = s;
  return j;
}
Realisation Realisation::parse(const Json &j) {
  const Str &i = j.str("id");
  size_t e = i.find('!');
  Realisation r{i.substr(0, e), e == Str::npos ? "" : i.substr(e + 1), storeDir + "/" + j.str("outPath"), {}};
  if (r.out.empty() || !startsWith(r.id, "sha256:") || !isStorePath(r.path)) throw Error("bad realisation '" + i + "'");
  if (auto *s = j.get("signatures"))
    for (auto &x : s->a) r.sigs.push_back(x.s);
  return r;
}
Str Realisation::fingerprint() const {
  Json j = json();
  j.o.erase("signatures");
  return j.dump();
}
bool Realisation::trusted() const { return countSigs(sigs, fingerprint()) > 0; }

// --- derivations ---
static void aterm(Str &o, const Str &s) {
  o += '"';
  for (char c : s) switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default: o += c;
    }
  o += '"';
}
template <class C> static void atermList(Str &o, const C &c) {
  o += '[';
  bool first = true;
  for (auto &s : c) {
    if (!first) o += ',';
    first = false;
    aterm(o, s);
  }
  o += ']';
}
bool Derivation::dynamic() const {
  for (auto &[k, v] : inputDrvs)
    if (k.find('!') != Str::npos) return true;
  return false;
}
bool Derivation::needsResolve() const {
  if (deferred() || dynamic()) return true;
  return !inputDrvs.empty() && (floating() || (fixed() && (conf.features.count("ca-derivations") || conf.features.count("impure-derivations"))));
}
std::vector<std::pair<Str, bool>> inputNodes(const std::map<Str, StrSet> &in, const Str &above) {
  std::vector<std::pair<Str, bool>> r;
  for (auto it = above.empty() ? in.begin() : in.lower_bound(above + "!"); it != in.end(); ++it) {
    const Str &k = it->first;
    if (!above.empty() && !startsWith(k, above + "!")) break;
    size_t e = k.find('!', above.empty() ? 0 : above.size() + 1);
    Str n = k.substr(0, e);
    if (r.empty() || r.back().first != n) r.push_back({n, false});
    r.back().second |= e != Str::npos;
  }
  return r;
}
// the outputs of NODE and, if CHILDREN, what is wanted of the derivations that these are
static void atermNode(Str &o, const std::map<Str, StrSet> &in, const Str &node, bool children) {
  auto it = in.find(node);
  const StrSet &outs = it == in.end() ? StrSet() : it->second;
  if (!children) return atermList(o, outs);
  o += '(', atermList(o, outs), o += ",[";
  bool first = true;
  for (auto &[n, more] : inputNodes(in, node)) {
    if (!first) o += ',';
    first = false;
    o += '(', aterm(o, n.substr(node.size() + 1)), o += ',', atermNode(o, in, n, more), o += ')';
  }
  o += "])";
}
Str Derivation::unparse(bool mask, const std::map<Str, StrSet> *in) const {
  const auto &inputs = in ? *in : inputDrvs;
  Str o = dynamic() ? "DrvWithVersion(\"xp-dyn-drv\",[" : "Derive([";
  bool first = true;
  for (auto &[k, v] : outputs) {
    if (!first) o += ',';
    first = false;
    o += '(';
    aterm(o, k), o += ',', aterm(o, mask ? "" : v.path), o += ',', aterm(o, v.hashAlgo), o += ',', aterm(o, v.hash);
    o += ')';
  }
  o += "],[";
  first = true;
  for (auto &[k, more] : inputNodes(inputs, "")) {
    if (!first) o += ',';
    first = false;
    o += '(';
    aterm(o, k), o += ',', atermNode(o, inputs, k, more);
    o += ')';
  }
  o += "],";
  atermList(o, inputSrcs);
  o += ',', aterm(o, system), o += ',', aterm(o, builder), o += ',', atermList(o, args);
  o += ",[";
  first = true;
  for (auto &[k, v] : env) {
    if (!first) o += ',';
    first = false;
    o += '(';
    aterm(o, k), o += ',', aterm(o, mask && outputs.count(k) ? "" : v);
    o += ')';
  }
  return o + "])";
}
namespace {
struct DrvParser {
  const Str &s;
  size_t p = 0;
  [[noreturn]] void fail() { throw Error("error parsing derivation: unexpected text at byte " + std::to_string(p)); }
  void lit(const char *t) {
    size_t n = strlen(t);
    if (s.compare(p, n, t)) fail();
    p += n;
  }
  bool at(char c) { return p < s.size() && s[p] == c; }
  Str str() {
    lit("\"");
    Str r;
    for (;;) {
      size_t e = s.find_first_of("\"\\", p);
      if (e == Str::npos) fail();
      r.append(s, p, e - p);
      p = e + 1;
      if (s[e] == '"') return r;
      char c = s[p++];
      r += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
    }
  }
  template <class F> void list(F f) {
    lit("[");
    while (!at(']')) {
      f();
      if (at(',')) p++;
      else if (!at(']')) fail();
    }
    p++;
  }
};
}  // namespace
Derivation Derivation::parse(const Str &t, const Str &name) {
  Derivation d;
  d.name = name;
  DrvParser p{t};
  if (startsWith(t, "DrvWithVersion(")) {
    p.lit("DrvWithVersion(");
    if (Str v = p.str(); v != "xp-dyn-drv") throw Error("the derivation '" + name + "' has the unknown format '" + v + "'");
    p.lit(",");
  } else p.lit("Derive(");
  std::function<void(const Str &)> node = [&](const Str &k) {
    auto outs = [&] { p.list([&] { d.inputDrvs[k].insert(p.str()); }); };
    if (!p.at('(')) return d.inputDrvs[k], outs();
    p.lit("("), outs(), p.lit(",");
    p.list([&] {
      p.lit("(");
      Str n = k + "!" + p.str();
      p.lit(","), node(n), p.lit(")");
    });
    p.lit(")");
  };
  p.list([&] {
    p.lit("(");
    Str id = p.str();
    auto &o = d.outputs[id];
    p.lit(","), o.path = p.str(), p.lit(","), o.hashAlgo = p.str(), p.lit(","), o.hash = p.str(), p.lit(")");
  });
  p.lit(",");
  p.list([&] {
    p.lit("(");
    Str k = p.str();
    p.lit(","), node(k), p.lit(")");
  });
  p.lit(","), p.list([&] { d.inputSrcs.insert(p.str()); });
  p.lit(","), d.system = p.str(), p.lit(","), d.builder = p.str(), p.lit(",");
  p.list([&] { d.args.push_back(p.str()); });
  p.lit(",");
  p.list([&] {
    p.lit("(");
    Str k = p.str();
    p.lit(","), d.env[k] = p.str(), p.lit(")");
  });
  p.lit(")");
  return d;
}

// --- the database ---
namespace {
struct Stmt {
  sqlite3 *db;
  sqlite3_stmt *s = nullptr;
  int n = 0;
  Stmt(void *d, const char *sql) : db((sqlite3 *)d) {
    if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) throw Error(Str("store database: ") + sqlite3_errmsg(db) + " in " + sql);
  }
  ~Stmt() { sqlite3_finalize(s); }
  Stmt &operator()(const Str &v) { sqlite3_bind_text(s, ++n, v.data(), (int)v.size(), SQLITE_TRANSIENT); return *this; }
  Stmt &operator()(int64_t v) { sqlite3_bind_int64(s, ++n, v); return *this; }
  Stmt &null() { sqlite3_bind_null(s, ++n); return *this; }
  Stmt &opt(const Str &v) { return v.empty() ? null() : (*this)(v); }
  bool step() {
    int r = sqlite3_step(s);
    if (r == SQLITE_ROW) return true;
    if (r == SQLITE_DONE) return false;
    throw Error(Str("store database: ") + sqlite3_errmsg(db));
  }
  Str text(int c) {
    auto *t = (const char *)sqlite3_column_text(s, c);
    return t ? Str(t, (size_t)sqlite3_column_bytes(s, c)) : "";
  }
  int64_t num(int c) { return sqlite3_column_int64(s, c); }
};
}  // namespace
static void sql(void *db, const char *q) {
  parentOnly();
  char *e = nullptr;
  if (sqlite3_exec((sqlite3 *)db, q, nullptr, nullptr, &e) != SQLITE_OK) {
    Str m = e ? e : "error";
    sqlite3_free(e);
    throw Error("store database: " + m);
  }
}
// a connection of its own for a child process that only evaluates: one may not be used, nor closed, on both sides of a fork
static bool hasTable(void *db) { return Stmt(db, "select 1 from sqlite_master where type = 'table' and name = 'Realisations'").step(); }
void Store::reopen() {
  if (sqlite3_open_v2("/nix/var/nix/db/db.sqlite", (sqlite3 **)&db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) throw Error("cannot open the store's database");
  sqlite3_busy_timeout((sqlite3 *)db, 60000);
  realisations = hasTable(db);
}
static void makeSchema(void *db);
void Store::open() {
  Str d = "/nix/var/nix/db";
  mkdirs(d);
  for (auto *s : {"/nix/var/nix/gcroots/auto", "/nix/var/nix/profiles", "/nix/var/nix/temproots"}) mkdirs(s);
  Str schema = d + "/schema";
  FileLock l("/nix/var/nix/nfcxx-lock/db");
  // shared as long as this process runs: a newer Nix wants it alone to change the schema
  int big = ::open((d + "/big-lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (big < 0) sysErr("opening the store database's lock");
  if (flock(big, LOCK_SH | LOCK_NB) < 0) {
    logMsg("waiting for the store's database to be upgraded...");
    flock(big, LOCK_SH);
  }
  if (exists(schema) && trim(readFile(schema)) != "10") throw Error("the store's database has schema version " + trim(readFile(schema)) + ", not 10");
  sqlite3 *h;
  if (sqlite3_open_v2((d + "/db.sqlite").c_str(), &h, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK)
    throw Error(Str("cannot open the store database: ") + sqlite3_errmsg(h));
  db = h;
  sqlite3_busy_timeout(h, 60000);
  sql(db, "pragma foreign_keys = 1; pragma journal_mode = wal; pragma synchronous = normal;");
  if (!exists(schema)) {
    makeSchema(db);
    writeFile(schema, "10");
  }
  realisations = hasTable(db);
  if (realisations || !conf.features.count("ca-derivations")) return;
  // stock Nix adds these tables too, when the feature is first enabled
  sql(db, R"(
begin immediate;
create table if not exists Realisations (
    id integer primary key autoincrement not null,
    drvPath text not null,
    outputName text not null,
    outputPath integer not null,
    signatures text,
    foreign key (outputPath) references ValidPaths(id) on delete cascade
);
create index if not exists IndexRealisations on Realisations(drvPath, outputName);
create table if not exists RealisationsRefs (
    referrer integer not null,
    realisationReference integer,
    foreign key (referrer) references Realisations(id) on delete cascade,
    foreign key (realisationReference) references Realisations(id) on delete restrict
);
create trigger if not exists DeleteSelfRefsViaRealisations before delete on ValidPaths
  begin
    delete from RealisationsRefs where realisationReference in (
      select id from Realisations where outputPath = old.id
    );
  end;
create index if not exists IndexRealisationsRefsRealisationReference on RealisationsRefs(realisationReference);
create index if not exists IndexRealisationsRefs on RealisationsRefs(referrer);
create index if not exists IndexRealisationsRefsOnOutputPath on Realisations(outputPath);
insert or ignore into SchemaMigrations values ('20220326-ca-derivations');
commit;
)");
  realisations = true;
}
static void makeSchema(void *db) {
  sql(db, R"(
create table if not exists ValidPaths (
    id               integer primary key autoincrement not null,
    path             text unique not null,
    hash             text not null, -- base16 representation
    registrationTime integer not null,
    deriver          text,
    narSize          integer,
    ultimate         integer, -- null implies "false"
    sigs             text, -- space-separated
    ca               text -- if not null, an assertion that the path is content-addressed; see ValidPathInfo
);
create table if not exists Refs (
    referrer  integer not null,
    reference integer not null,
    primary key (referrer, reference),
    foreign key (referrer) references ValidPaths(id) on delete cascade,
    foreign key (reference) references ValidPaths(id) on delete restrict
);
create index if not exists IndexReferrer on Refs(referrer);
create index if not exists IndexReference on Refs(reference);
create trigger if not exists DeleteSelfRefs before delete on ValidPaths
  begin
    delete from Refs where referrer = old.id and reference = old.id;
  end;
create table if not exists DerivationOutputs (
    drv  integer not null,
    id   text not null, -- symbolic output id, usually "out"
    path text not null,
    primary key (drv, id),
    foreign key (drv) references ValidPaths(id) on delete cascade
);
create index if not exists IndexDerivationOutputs on DerivationOutputs(path);
create table if not exists SchemaMigrations (migration text primary key not null);
)");
}
bool Store::valid(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  return Stmt(db, "select 1 from ValidPaths where path = ?")(p).step();
}
std::optional<PathInfo> Store::query(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Stmt s(db, "select id, hash, deriver, narSize, ultimate, sigs, ca, registrationTime from ValidPaths where path = ?");
  if (!s(p).step()) return {};
  PathInfo i;
  i.path = p;
  i.hash = parseHash(s.text(1));
  i.deriver = s.text(2);
  i.narSize = (uint64_t)s.num(3);
  i.ultimate = s.num(4) == 1;
  i.sigs = words(s.text(5));
  i.ca = s.text(6);
  i.time = s.num(7);
  Stmt r(db, "select path from Refs join ValidPaths on reference = id where referrer = ?");
  r(s.num(0));
  while (r.step()) i.refs.insert(r.text(0));
  return i;
}
void Store::registerPaths(const std::vector<PathInfo> &infos, bool again) {
  static const bool optimise = conf.on("auto-optimise-store");
  registerAll(infos, again);
  if (!optimise) return;
  Strs paths;
  for (auto &i : infos) paths.push_back(i.path);
  optimisePaths(paths);
}
void Store::registerAll(const std::vector<PathInfo> &infos, bool again) {
  std::lock_guard<std::recursive_mutex> g(mu);
  sql(db, "begin immediate");
  try {
    std::map<Str, int64_t> ids;
    auto id = [&](const Str &p) {
      auto it = ids.find(p);
      if (it != ids.end()) return it->second;
      Stmt s(db, "select id from ValidPaths where path = ?");
      if (!s(p).step()) throw Error("path '" + p + "' is not valid");
      return ids[p] = s.num(0);
    };
    for (auto &i : infos) {
      if (again && valid(i.path)) update(i);
      Stmt s(db, "insert or ignore into ValidPaths (path, hash, registrationTime, deriver, narSize, ultimate, sigs, ca) values (?, ?, ?, ?, ?, ?, ?, ?)");
      s(i.path)("sha256:" + i.hash.hex())((int64_t)time(nullptr)).opt(i.deriver)((int64_t)i.narSize);
      if (i.ultimate) s(1);
      else s.null();
      s.opt(joinStr(" ", i.sigs)).opt(i.ca).step();
      if (endsWith(i.path, ".drv")) {
        Str n = storeName(i.path);
        for (auto &[k, o] : Derivation::parse(readFile(i.path), n.substr(0, n.size() - 4)).outputs)
          if (!o.path.empty()) Stmt(db, "insert or replace into DerivationOutputs (drv, id, path) values (?, ?, ?)")(id(i.path))(k)(o.path).step();
      }
    }
    for (auto &i : infos)
      for (auto &r : i.refs) Stmt(db, "insert or ignore into Refs (referrer, reference) values (?, ?)")(id(i.path))(id(r)).step();
    sql(db, "commit");
  } catch (...) {
    sqlite3_exec((sqlite3 *)db, "rollback", nullptr, nullptr, nullptr);
    throw;
  }
}
StrSet Store::referrers(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  StrSet r;
  Stmt s(db, "select path from Refs join ValidPaths on referrer = id where reference = (select id from ValidPaths where path = ?)");
  s(p);
  while (s.step()) r.insert(s.text(0));
  return r;
}
size_t Store::addSigs(const Str &p, const Strs &sigs) {
  std::lock_guard<std::recursive_mutex> g(mu);
  sql(db, "begin immediate");
  try {
    auto i = query(p);
    if (!i) throw Error("path '" + p + "' is not valid");
    size_t n = 0;
    for (auto &s : sigs)
      if (std::find(i->sigs.begin(), i->sigs.end(), s) == i->sigs.end()) i->sigs.push_back(s), n++;
    if (n) Stmt(db, "update ValidPaths set sigs = ? where path = ?")(joinStr(" ", i->sigs))(p).step();
    sql(db, "commit");
    return n;
  } catch (...) {
    sqlite3_exec((sqlite3 *)db, "rollback", nullptr, nullptr, nullptr);
    throw;
  }
}
void Store::update(const PathInfo &i) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Stmt s(db, "update ValidPaths set hash = ?, narSize = ?, ultimate = ?, sigs = ?, ca = ? where path = ?");
  s("sha256:" + i.hash.hex())((int64_t)i.narSize);
  if (i.ultimate) s(1);
  else s.null();
  s.opt(joinStr(" ", i.sigs)).opt(i.ca)(i.path).step();
}
void Store::remove(const StrSet &paths) {
  std::lock_guard<std::recursive_mutex> g(mu);
  sql(db, "begin immediate");
  for (auto &p : paths) Stmt(db, "delete from Refs where referrer = (select id from ValidPaths where path = ?)")(p).step();
  for (auto &p : paths) Stmt(db, "delete from ValidPaths where path = ?")(p).step();
  sql(db, "commit");
  for (auto &p : paths) removeAll(p);
}
StrSet Store::allPaths() {
  std::lock_guard<std::recursive_mutex> g(mu);
  StrSet r;
  Stmt s(db, "select path from ValidPaths");
  while (s.step()) r.insert(s.text(0));
  return r;
}
StrSet Store::closure(const StrSet &paths) {
  StrSet seen;
  Strs todo(paths.begin(), paths.end());
  while (!todo.empty()) {
    Str p = todo.back();
    todo.pop_back();
    if (!seen.insert(p).second) continue;
    auto i = query(p);
    if (!i) throw Error("path '" + p + "' is not valid");
    for (auto &r : i->refs)
      if (!seen.count(r)) todo.push_back(r);
  }
  return seen;
}
std::optional<Realisation> Store::realisation(const Str &id, const Str &out) {
  std::lock_guard<std::recursive_mutex> g(mu);
  if (!realisations) return {};
  Stmt s(db, "select v.path, r.signatures from Realisations r join ValidPaths v on r.outputPath = v.id"
             " where r.drvPath = ? and r.outputName = ? order by r.id");
  if (!s(id)(out).step()) return {};
  return Realisation{id, out, s.text(0), words(s.text(1))};
}
void Store::addRealisation(const Realisation &r) {
  std::lock_guard<std::recursive_mutex> g(mu);
  if (!realisations) return;
  if (auto old = realisation(r.id, r.out); old && (old->path != r.path || r.sigs.empty())) return;
  sql(db, "begin immediate");
  try {
    auto old = realisation(r.id, r.out);
    Strs sigs = old ? old->sigs : Strs{};
    for (auto &x : r.sigs)
      if (std::find(sigs.begin(), sigs.end(), x) == sigs.end()) sigs.push_back(x);
    if (!old) {
      if (!valid(r.path)) throw Error("path '" + r.path + "' is not valid");
      Stmt(db, "insert into Realisations (drvPath, outputName, outputPath, signatures) values (?, ?, (select id from ValidPaths where path = ?), ?)")
          (r.id)(r.out)(r.path)(joinStr(" ", sigs)).step();
    } else if (old->path == r.path)
      Stmt(db, "update Realisations set signatures = ? where drvPath = ? and outputName = ?")(joinStr(" ", sigs))(r.id)(r.out).step();
    sql(db, "commit");
  } catch (...) {
    sqlite3_exec((sqlite3 *)db, "rollback", nullptr, nullptr, nullptr);
    throw;
  }
}
Str Store::outputDeriver(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Stmt s(db, "select v.path from DerivationOutputs d join ValidPaths v on d.drv = v.id where d.path = ?");
  return s(p).step() ? s.text(0) : "";
}
StrSet Store::derivers(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Stmt s(db, "select v.path from DerivationOutputs d join ValidPaths v on d.drv = v.id where d.path = ?");
  StrSet r;
  for (s(p); s.step();) r.insert(s.text(0));
  return r;
}
Str Store::byHashPart(const Str &h) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Stmt s(db, "select path from ValidPaths where path >= ? order by path limit 1");
  return s(storeDir + "/" + h).step() && startsWith(s.text(0), storeDir + "/" + h) ? s.text(0) : "";
}

// puts PATH in place from TMP unless another process did
void installPath(const Str &tmp, const Str &path) {
  canonicalise(tmp);
  removeAll(path);   // left by an interrupted run: it is not valid
  // a directory's own mode must allow its ".." to change
  struct stat st;
  bool dir = lstat(tmp.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  if (dir) chmod(tmp.c_str(), 0755);
  if (rename(tmp.c_str(), path.c_str()) < 0) {
    if (errno != EXDEV) sysErr("moving '" + tmp + "' to '" + path + "'");
    TmpDir here;   // it was built in the folder that build-dir names
    copyTree(tmp, here.path + "/x");
    return installPath(here.path + "/x", path);
  }
  if (dir) {
    chmod(path.c_str(), 0555);
    timespec t[2] = {{1, 0}, {1, 0}};
    utimensat(AT_FDCWD, path.c_str(), t, AT_SYMLINK_NOFOLLOW);
  }
}
void replacePath(const Str &tmp, const Str &path) {
  canonicalise(tmp);
  TmpDir old;
  struct stat st;
  if (lstat(path.c_str(), &st) == 0) {
    if (S_ISDIR(st.st_mode)) chmod(path.c_str(), 0755);
    if (rename(path.c_str(), (old.path + "/x").c_str()) < 0) sysErr("moving '" + path + "' away");
  }
  installPath(tmp, path);
}
Str Store::addText(const Str &name, const Str &text, const StrSet &refs) {
  Hash h = hashString("sha256", text);
  Str p = makeTextPath(name, h, refs);
  if (valid(p)) return p;
  PathLock l(p);
  if (valid(p)) return p;
  TmpDir t;
  writeFile(t.path + "/x", text);
  installPath(t.path + "/x", p);
  PathInfo i;
  i.path = p;
  i.hash = narHash(p, &i.narSize);
  i.refs = refs;
  i.ca = "text:sha256:" + h.base32();
  registerPaths({i});
  return p;
}
// a folder with the store in it would be copied into itself without an end
static bool sameFile(const Str &a, const Str &b) {
  struct stat x, y;
  return stat(a.c_str(), &x) == 0 && stat(b.c_str(), &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
[[noreturn]] static void storeInside(const Str &src) {
  throw Error("cannot copy '" + src + "' to the store, because the store ('" + storeRoot + "') is inside it: use another folder for the store (--store, NFCXX_NIX_STORE)"
              " or, for a flake, keep it in a Git repository that does not track the store");
}
Str Store::addPath(const Str &name, const Str &src, bool rec, const Str &algo, const PathFilter &filter) {
  return addPathBy(rec ? "nar" : "flat", name, src, algo, filter);
}
Str Store::addPathBy(const Str &method, const Str &name, const Str &src, const Str &algo, const PathFilter &filter) {
  if (!filter) {
    for (Str d = storeRoot + "/nix/store";; d = dirName(d)) {
      if (sameFile(d, src)) storeInside(src);
      if (d == "/") break;
    }
  } else {
    auto keep = [&](const Str &p, const char *type) {
      if (!filter(p, type)) return false;
      if (!strcmp(type, "directory") && sameFile(p, storeDir)) storeInside(src);
      return true;
    };
    return addPathOnce(method, name, src, algo, keep);
  }
  // another process may write in the folder, as "nix flake lock" does: tried again
  for (int left = 4; left > 0; left--) try {
      return addPathOnce(method, name, src, algo, filter);
    } catch (Error &) {
      if (!exists(src)) throw;
      usleep(50000);
    }
  return addPathOnce(method, name, src, algo, filter);
}
Str Store::addPathOnce(const Str &method, const Str &name, const Str &src, const Str &algo, const PathFilter &filter) {
  // hashed first without a copy: a source that is already in the store costs one read
  PathInfo i;
  Hash nh = narHash(src, &i.narSize, filter);
  const bool rec = method != "flat";
  Hash h = method != "nar" ? hashPathBy(method, algo, src) : algo == "sha256" ? nh : [&] {
    Hasher x(algo);
    narDump(src, [&](const char *p, size_t n) { x.update(p, n); }, filter);
    return x.finish();
  }();
  Str p = makeCaPath(method, h, name, {}, false);
  if (valid(p)) return p;
  PathLock l(p);
  if (valid(p)) return p;
  TmpDir t;
  if (rec && !filter && startsWith(src, "/nix/var/nix/tmp/") && rename(src.c_str(), (t.path + "/x").c_str()) == 0) i.hash = nh;   // a download of ours: moved
  else {
    copyTree(src, t.path + "/x", filter);
    if (!rec) chmod((t.path + "/x").c_str(), 0444);
    i.hash = narHash(t.path + "/x", &i.narSize);
  }
  if (rec && !(i.hash == nh)) throw Error("path '" + src + "' changed while it was copied to the store");
  installPath(t.path + "/x", p);
  i.path = p;
  i.ca = caText(method, h);
  registerPaths({i});
  return p;
}
Str Store::addDerivation(const Derivation &d) {
  StrSet refs = d.inputSrcs;
  for (auto &[k, v] : d.inputDrvs) refs.insert(k.substr(0, k.find('!')));
  Str p = noDrvs ? makeTextPath(d.name + ".drv", hashString("sha256", d.unparse()), refs) : addText(d.name + ".drv", d.unparse(), refs);
  std::lock_guard<std::recursive_mutex> g(mu);
  drvs.emplace(p, d);
  return p;
}
const Derivation &Store::readDrv(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  auto it = drvs.find(p);
  if (it != drvs.end()) return it->second;
  if (!endsWith(p, ".drv")) throw Error("path '" + p + "' is not a derivation");
  Str n = storeName(p);
  Derivation d = Derivation::parse(readFile(p), n.substr(0, n.size() - 4));
  if (d.impure()) needFeature("impure-derivations");
  else if (d.floating()) needFeature("ca-derivations");
  if (d.dynamic()) needFeature("dynamic-derivations");
  for (auto &[k, o] : d.outputs)
    if (o.method() == "text") needFeature("dynamic-derivations", "text-hashed derivation output");
    else if (o.method() == "git") needFeature("git-hashing");
  return drvs.emplace(p, std::move(d)).first->second;
}
static Hash modulo(Store &s, const Derivation &d, bool mask, bool &deferred) {
  std::map<Str, StrSet> in;
  for (auto &[ref, outs] : d.inputDrvs) {
    const Str k = ref.substr(0, ref.find('!'));
    auto &h = s.drvHashes(k);
    deferred |= h.deferred;
    if (k != ref) continue;   // of a derivation that is not known yet: only the placeholders in D tell which
    for (auto &o : outs) {
      auto it = h.by.find("");
      if (it == h.by.end() && (it = h.by.find(o)) == h.by.end()) throw Error("derivation '" + k + "' does not have output '" + o + "'");
      in[it->second].insert(o);
    }
  }
  return hashString("sha256", d.unparse(mask, &in));
}
static Hash fixedHash(const DrvOutput &o) { return hashString("sha256", "fixed:out:" + o.hashAlgo + ":" + o.hash + ":" + o.path); }
const Store::DrvHashes &Store::drvHashes(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  auto it = hashes.find(p);
  if (it != hashes.end()) return it->second;
  const Derivation &d = readDrv(p);
  DrvHashes r;
  if (d.fixed())
    for (auto &[k, o] : d.outputs) r.by[k] = fixedHash(o).hex();
  else if (d.impure()) r.by[""] = hashString("sha256", "impure").hex(), r.deferred = true;
  else r.deferred = d.floating(), r.by[""] = modulo(*this, d, false, r.deferred).hex();
  return hashes.emplace(p, r).first->second;
}
void Store::fillOutputs(Derivation &d) {
  for (auto &[k, o] : d.outputs) d.env[k] = "", o = {};
  bool deferred = false;
  Hash h = modulo(*this, d, true, deferred);
  if (deferred) return;
  for (auto &[k, o] : d.outputs) d.env[k] = o.path = makeOutputPath(k, h, d.name);
}
void Store::checkOutputs(const Derivation &d) {
  if (d.outputs.empty()) throw Error("derivation '" + d.name + "' has no outputs");
  const auto &first = d.outputs.begin()->second;
  bool deferred = false;
  std::optional<Hash> h;
  for (auto &[k, o] : d.outputs) {
    checkName(k);
    const bool fixed = !o.hash.empty() && o.hash != "impure";
    if ((o.hashAlgo.empty() && !o.hash.empty()) || (fixed && d.outputs.size() > 1) || o.hashAlgo.empty() != first.hashAlgo.empty() ||
        (o.hash == "impure") != (first.hash == "impure"))
      throw Error("derivation '" + d.name + "' has outputs of different kinds");
    Str want;
    if (!o.hashAlgo.empty()) hashSize(o.algo());
    if (fixed) want = makeCaPath(o.method(), parseHash(o.hash, o.algo()), outputName(d.name, k), {}, false);
    else if (o.hashAlgo.empty()) {
      if (!h) h = modulo(*this, d, true, deferred);
      if (!deferred) want = makeOutputPath(k, *h, d.name);
    }
    auto e = d.env.find(k);
    if (o.path != want || (e != d.env.end() && !want.empty() && e->second != want))
      throw Error("derivation '" + d.name + "' has a wrong path for its output '" + k + "'");
  }
}
Str Store::realisationId(const Str &p, const Str &out) {
  std::lock_guard<std::recursive_mutex> g(mu);
  const Derivation &d = readDrv(p);
  if (d.fixed()) return "sha256:" + fixedHash(d.outputs.at(out)).hex();
  auto it = ids.find(p);
  bool x = false;
  if (it == ids.end()) it = ids.emplace(p, "sha256:" + modulo(*this, d, true, x).hex()).first;
  return it->second;
}
std::optional<Str> Store::outputPath(const Str &ref, const Str &out) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Str drv = ref;
  if (size_t e = ref.rfind('!'); e != Str::npos) {
    auto p = outputPath(ref.substr(0, e), ref.substr(e + 1));
    if (!p || !valid(*p)) return {};
    drv = *p;
  }
  const Derivation &d = readDrv(drv);
  auto it = d.outputs.find(out);
  if (it == d.outputs.end()) throw Error("derivation '" + drv + "' does not have wanted output '" + out + "'");
  if (!it->second.path.empty()) return it->second.path;
  if (d.impure()) {
    auto m = impureOutputs.find(drv + "!" + out);
    if (m == impureOutputs.end()) return {};
    return m->second;
  }
  auto r = realisation(realisationId(drv, out), out);
  if (!r) return {};
  return r->path;
}
Str Store::builtPath(const Str &ref, const Str &out) {
  auto p = outputPath(ref, out);
  if (!p) throw Error("cannot operate on output '" + out + "' of the unbuilt derivation '" + replaceAll(ref, "!", "^") + "'");
  return *p;
}
Str Store::resolveDrv(const Str &p) {
  std::lock_guard<std::recursive_mutex> g(mu);
  Derivation d = readDrv(p);
  StrMap to;
  for (auto &[k, outs] : d.inputDrvs)
    for (auto &o : outs) {
      Str x = builtPath(k, o);
      d.inputSrcs.insert(x);
      if (k.find('!') != Str::npos || readDrv(k).outputs.at(o).path.empty()) to[upstreamPlaceholder(k, o)] = x;
    }
  d.inputDrvs.clear();
  d.builder = rewritten(d.builder, to);
  for (auto &a : d.args) a = rewritten(a, to);
  StrMap env;
  for (auto &[k, v] : d.env) env[rewritten(k, to)] = rewritten(v, to);
  d.env = env;
  if (d.deferred()) fillOutputs(d);
  return addDerivation(d);
}
void Store::addRoot(const Str &link, const Str &target) {
  Str l = absPath(link), tmp = l + ".tmp-" + std::to_string(getpid());
  if (exists(l)) {
    struct stat st;
    lstat(l.c_str(), &st);
    if (!S_ISLNK(st.st_mode)) throw Error("cannot create symlink '" + l + "'; already exists");
  }
  unlink(tmp.c_str());
  mkdirs(dirName(l));
  // the link names the file's place on the host, so it also resolves outside the namespace
  if (symlink(hostPath(target).c_str(), tmp.c_str()) < 0 || rename(tmp.c_str(), l.c_str()) < 0) sysErr("creating symlink '" + l + "'");
  Str r = "/nix/var/nix/gcroots/auto/" + toBase32(hashString("sha1", l).bytes);
  unlink(r.c_str());
  if (symlink(l.c_str(), r.c_str()) < 0) sysErr("creating '" + r + "'");
}
