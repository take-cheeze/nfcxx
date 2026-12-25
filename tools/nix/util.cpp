#include "util.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

int verbosity = 0;
Config conf;

void sysErr(const Str &what) { throw Error(what + ": " + strerror(errno)); }

std::function<void(const Str &)> logSink;
void logMsg(const Str &m) {
  if (logSink) return logSink(m);
  static std::mutex mu;
  std::lock_guard<std::mutex> g(mu);
  Str s = m + "\n";
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = write(2, s.data() + off, s.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    off += (size_t)n;
  }
}
bool inChild = false;
void warnMsg(const Str &m) { logMsg("warning: " + m); }

// --- strings ---
Strs splitStr(std::string_view s, char sep) {
  Strs r;
  for (size_t p = 0;;) {
    size_t e = s.find(sep, p);
    r.emplace_back(s.substr(p, e == s.npos ? s.npos : e - p));
    if (e == s.npos) return r;
    p = e + 1;
  }
}
Strs words(std::string_view s, const char *seps) {
  Strs r;
  size_t p = s.find_first_not_of(seps);
  while (p != s.npos) {
    size_t e = s.find_first_of(seps, p);
    r.emplace_back(s.substr(p, e == s.npos ? s.npos : e - p));
    p = e == s.npos ? e : s.find_first_not_of(seps, e);
  }
  return r;
}
Str joinStr(const Str &sep, const Strs &v) {
  Str r;
  for (size_t i = 0; i < v.size(); i++) r += (i ? sep : "") + v[i];
  return r;
}
Str trim(std::string_view s) {
  size_t a = s.find_first_not_of(" \t\n\r");
  if (a == s.npos) return "";
  return Str(s.substr(a, s.find_last_not_of(" \t\n\r") - a + 1));
}
bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool endsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }
Str replaceAll(Str s, const Str &from, const Str &to) {
  if (from.empty()) return s;
  for (size_t p = 0; (p = s.find(from, p)) != Str::npos; p += to.size()) s.replace(p, from.size(), to);
  return s;
}
Str shellQuote(const Str &s) { return "'" + replaceAll(s, "'", "'\\''") + "'"; }
Str printable(const Str &e) {
  Str r;
  for (size_t i = 0; i < e.size(); i++) {
    unsigned char c = (unsigned char)e[i];
    if (c == 27 && i + 1 < e.size() && e[i + 1] == '[')
      for (i += 2; i < e.size() && !(e[i] >= 64 && e[i] <= 126);) i++;
    else if (c == '\n' || c == '\t' || (c >= 32 && c != 127)) r += (char)c;
  }
  return trim(r);
}
static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
Str percentDecode(std::string_view s) {
  Str r;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
      r += (char)(hexVal(s[i + 1]) * 16 + hexVal(s[i + 2]));
      i += 2;
    } else r += s[i];
  }
  return r;
}
Str percentEncode(std::string_view s, const char *keep) {
  Str r;
  char b[4];
  for (unsigned char c : s) {
    if (isalnum(c) || strchr("-._~", c) || (c && strchr(keep, c))) r += (char)c;
    else snprintf(b, sizeof b, "%%%02X", c), r += b;
  }
  return r;
}
Str getEnv(const char *n, const Str &def) {
  const char *v = getenv(n);
  return v ? v : def;
}

// --- files ---
Str readFile(const Str &path) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) sysErr("opening file '" + path + "'");
  struct stat st;
  Str r;
  if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
    close(fd);
    throw Error("reading file '" + path + "': Is a directory");
  }
  r.reserve((size_t)st.st_size + 1);
  char buf[65536];
  ssize_t n;
  while ((n = read(fd, buf, sizeof buf)) > 0) r.append(buf, (size_t)n);
  close(fd);
  if (n < 0) sysErr("reading file '" + path + "'");
  return r;
}
void writeFile(const Str &path, std::string_view data, int mode) {
  int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
  if (fd < 0) sysErr("creating file '" + path + "'");
  while (!data.empty()) {
    ssize_t n = write(fd, data.data(), data.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) {
      close(fd);
      sysErr("writing file '" + path + "'");
    }
    data.remove_prefix((size_t)n);
  }
  close(fd);
}
bool exists(const Str &path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0;
}
bool isDir(const Str &path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
Str readLink(const Str &path) {
  char b[PATH_MAX];
  ssize_t n = readlink(path.c_str(), b, sizeof b);
  if (n < 0) sysErr("reading symbolic link '" + path + "'");
  return Str(b, (size_t)n);
}
void mkdirs(const Str &path) {
  if (path.empty() || path == "/" || isDir(path)) return;
  mkdirs(dirName(path));
  if (mkdir(path.c_str(), 0755) < 0 && errno != EEXIST) sysErr("creating directory '" + path + "'");
}
void removeAll(const Str &path) {
  struct stat st;
  if (lstat(path.c_str(), &st) < 0) return;
  if (S_ISDIR(st.st_mode)) {
    if ((st.st_mode & 0700) != 0700) chmod(path.c_str(), 0700);
    for (auto &n : listDir(path)) removeAll(path + "/" + n);
    if (rmdir(path.c_str()) < 0) sysErr("removing directory '" + path + "'");
  } else if (unlink(path.c_str()) < 0) sysErr("removing '" + path + "'");
}
Str canonPath(std::string_view path) {
  std::vector<std::string_view> parts;
  size_t p = 0;
  while (p < path.size()) {
    size_t e = path.find('/', p);
    if (e == path.npos) e = path.size();
    auto c = path.substr(p, e - p);
    if (c == "..") {
      if (!parts.empty()) parts.pop_back();
    } else if (!c.empty() && c != ".") parts.push_back(c);
    p = e + 1;
  }
  Str r;
  for (auto &c : parts) (r += '/') += c;
  return r.empty() ? "/" : r;
}
Str absPath(const Str &path) {
  if (!path.empty() && path[0] == '/') return canonPath(path);
  char b[PATH_MAX];
  if (!getcwd(b, sizeof b)) sysErr("getting the current directory");
  return canonPath(Str(b) + "/" + path);
}
Str baseName(std::string_view p) {
  if (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
  size_t s = p.rfind('/');
  return Str(s == p.npos ? p : p.substr(s + 1));
}
Str dirName(std::string_view p) {
  size_t s = p.rfind('/');
  return s == p.npos ? "." : s == 0 ? "/" : Str(p.substr(0, s));
}
Strs listDir(const Str &path) {
  DIR *d = opendir(path.c_str());
  if (!d) sysErr("opening directory '" + path + "'");
  Strs r;
  while (dirent *e = readdir(d)) {
    Str n = e->d_name;
    if (n != "." && n != "..") r.push_back(n);
  }
  closedir(d);
  std::sort(r.begin(), r.end());
  return r;
}
// temporary directories are beside the store: both this process and host programs reach them, and a rename into the store is
// possible
TmpDir::TmpDir() {
  parentOnly();
  Str base = "/nix/var/nix/tmp";
  mkdirs(base);
  Str t = base + "/t.XXXXXX";
  if (!mkdtemp(t.data())) sysErr("creating a temporary directory");
  path = t;
}
TmpDir::~TmpDir() {
  try {
    removeAll(path);
  } catch (std::exception &) {
  }
}
FileLock::FileLock(const Str &path) {
  mkdirs(dirName(path));
  for (;;) {
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) sysErr("opening lock file '" + path + "'");
    while (flock(fd, LOCK_EX) < 0)
      if (errno != EINTR) sysErr("locking '" + path + "'");
    return;
  }
}
FileLock::~FileLock() {
  if (fd >= 0) flock(fd, LOCK_UN), close(fd);   // unlocked: a forked process can have the descriptor too
}
PathLock::PathLock(const Str &storePath) : path(storePath + ".lock") {
  for (;;) {
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) sysErr("opening lock file '" + path + "'");
    while (flock(fd, LOCK_EX) < 0)
      if (errno != EINTR) sysErr("locking '" + path + "'");
    struct stat st;
    if (fstat(fd, &st) == 0 && !st.st_size && st.st_nlink) return;
    close(fd);   // its holder deleted it while we waited
  }
}
PathLock::~PathLock() {
  unlink(path.c_str());
  if (write(fd, "d", 1) < 0) {}   // tells who waits for this file that it is not the lock any more
  close(fd);
}

// --- hashes ---
static const char b32chars[] = "0123456789abcdfghijklmnpqrsvwxyz";
static const char b64chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

Str toHex(std::string_view s) {
  Str r;
  for (unsigned char c : s) (r += "0123456789abcdef"[c >> 4]) += "0123456789abcdef"[c & 15];
  return r;
}
Str toBase32(std::string_view s) {
  if (s.empty()) return "";
  size_t len = (s.size() * 8 - 1) / 5 + 1;
  Str r;
  for (size_t n = len; n-- > 0;) {
    size_t b = n * 5, i = b / 8, j = b % 8;
    unsigned c = (unsigned char)s[i] >> j;
    if (i + 1 < s.size()) c |= (unsigned)(unsigned char)s[i + 1] << (8 - j);
    r += b32chars[c & 31];
  }
  return r;
}
static Str fromBase32(std::string_view s, size_t size) {
  Str r(size, '\0');
  for (size_t n = 0; n < s.size(); n++) {
    const char *p = strchr(b32chars, s[s.size() - n - 1]);
    if (!p || !*p) throw Error("invalid base-32 hash '" + Str(s) + "'");
    unsigned digit = (unsigned)(p - b32chars);
    size_t b = n * 5, i = b / 8, j = b % 8;
    r[i] = (char)(r[i] | (digit << j));
    if (i + 1 < size) r[i + 1] = (char)(r[i + 1] | (digit >> (8 - j)));
    else if (digit >> (8 - j)) throw Error("invalid base-32 hash '" + Str(s) + "'");
  }
  return r;
}
Str toBase64(std::string_view s) {
  Str r;
  unsigned v = 0;
  int bits = 0;
  for (unsigned char c : s) {
    v = v << 8 | c;
    for (bits += 8; bits >= 6;) bits -= 6, r += b64chars[v >> bits & 63];
  }
  if (bits) r += b64chars[v << (6 - bits) & 63];
  while (r.size() % 4) r += '=';
  return r;
}
Str fromBase64(std::string_view s) {
  Str r;
  unsigned v = 0;
  int bits = 0;
  for (char c : s) {
    if (c == '=') break;
    const char *p = strchr(b64chars, c);
    if (!p || !c) throw Error("invalid base-64 string '" + Str(s) + "'");
    v = v << 6 | (unsigned)(p - b64chars);
    if ((bits += 6) >= 8) bits -= 8, r += (char)(v >> bits & 255);
  }
  return r;
}
Str Hash::hex() const { return toHex(bytes); }
Str Hash::base32() const { return toBase32(bytes); }
Str Hash::base64() const { return toBase64(bytes); }
size_t hashSize(const Str &algo) {
  if (algo == "md5") return 16;
  if (algo == "sha1") return 20;
  if (algo == "sha256") return 32;
  if (algo == "sha512") return 64;
  throw Error("unknown hash algorithm '" + algo + "', expect 'md5', 'sha1', 'sha256', or 'sha512'");
}
Hasher::Hasher(const Str &a) : ctx(EVP_MD_CTX_new()), algo(a) {
  hashSize(a);
  const EVP_MD *md = a == "md5" ? EVP_md5() : a == "sha1" ? EVP_sha1() : a == "sha256" ? EVP_sha256() : EVP_sha512();
  EVP_DigestInit_ex((EVP_MD_CTX *)ctx, md, nullptr);
}
Hasher::~Hasher() { EVP_MD_CTX_free((EVP_MD_CTX *)ctx); }
void Hasher::update(const char *p, size_t n) {
  size += n;
  EVP_DigestUpdate((EVP_MD_CTX *)ctx, p, n);
}
Hash Hasher::finish() {
  unsigned char b[EVP_MAX_MD_SIZE];
  unsigned n = 0;
  EVP_DigestFinal_ex((EVP_MD_CTX *)ctx, b, &n);
  return {algo, Str((char *)b, n)};
}
Hash hashString(const Str &algo, std::string_view s) {
  Hasher h(algo);
  h.update(s.data(), s.size());
  return h.finish();
}
Hash hashFile(const Str &algo, const Str &path) {
  Hasher h(algo);
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) sysErr("opening file '" + path + "'");
  char b[65536];
  ssize_t n;
  while ((n = read(fd, b, sizeof b)) > 0) h.update(b, (size_t)n);
  close(fd);
  if (n < 0) sysErr("reading file '" + path + "'");
  return h.finish();
}
Hash parseHash(const Str &in, const Str &algoArg) {
  Str s = in, algo = algoArg;
  bool sri = false;
  size_t c = s.find(':'), d = s.find('-');
  if (c != Str::npos || d != Str::npos) {
    size_t p = c != Str::npos ? c : d;
    Str a = s.substr(0, p);
    if (!algo.empty() && algo != a) throw Error("hash '" + in + "' should have type '" + algo + "'");
    sri = c == Str::npos;
    algo = a;
    s = s.substr(p + 1);
  }
  if (algo.empty()) throw Error("hash '" + in + "' does not include a type, nor is the type otherwise known from context");
  size_t n = hashSize(algo);
  Str bytes;
  if (!sri && s.size() == n * 2) {
    for (size_t i = 0; i < s.size(); i += 2) {
      int a = hexVal(s[i]), b = hexVal(s[i + 1]);
      if (a < 0 || b < 0) throw Error("invalid base-16 hash '" + in + "'");
      bytes += (char)(a * 16 + b);
    }
  } else if (!sri && s.size() == (n * 8 - 1) / 5 + 1) bytes = fromBase32(s, n);
  else if (sri || s.size() == (n + 2) / 3 * 4) {
    bytes = fromBase64(s);
    if (bytes.size() != n) throw Error("invalid " + Str(sri ? "SRI" : "base-64") + " hash '" + in + "'");
  } else throw Error("hash '" + in + "' has wrong length for hash algorithm '" + algo + "'");
  return {algo, bytes};
}
Hash parseHashAllowEmpty(const Str &s, const Str &algo) {
  if (!s.empty()) return parseHash(s, algo);
  if (algo.empty()) throw Error("empty hash requires explicit hash algorithm");
  Hash h{algo, Str(hashSize(algo), '\0')};
  warnMsg("found empty hash, assuming '" + h.sri() + "'");
  return h;
}
bool verifyEd25519(const Str &pub, const Str &sig, const Str &msg) {
  if (pub.size() != 32 || sig.size() != 64) return false;
  EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, (const unsigned char *)pub.data(), 32);
  if (!k) return false;
  EVP_MD_CTX *c = EVP_MD_CTX_new();
  bool ok = EVP_DigestVerifyInit(c, nullptr, nullptr, nullptr, k) == 1 &&
            EVP_DigestVerify(c, (const unsigned char *)sig.data(), 64, (const unsigned char *)msg.data(), msg.size()) == 1;
  EVP_MD_CTX_free(c);
  EVP_PKEY_free(k);
  return ok;
}

static EVP_PKEY *privateKey(const Str &seed) {
  EVP_PKEY *k = seed.size() == 32 ? EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, (const unsigned char *)seed.data(), 32) : nullptr;
  if (!k) throw Error("secret key is not valid");
  return k;
}
SecretKey SecretKey::generate(const Str &name) {
  if (name.empty() || name.find_first_of(" \t\r\n") != Str::npos) throw Error("'" + name + "' is not a valid name for a key");
  SecretKey k{name, Str(32, '\0')};
  if (RAND_priv_bytes((unsigned char *)k.seed.data(), 32) != 1) throw Error("cannot get random bytes for a key");
  return k;
}
SecretKey SecretKey::parse(const Str &t) {   // its messages do not show the text
  Str s = trim(t), raw;
  size_t c = s.rfind(':');   // a name may have one too; base-64 does not
  if (c == Str::npos || !c) throw Error("secret key is corrupt");
  try {
    raw = fromBase64(std::string_view(s).substr(c + 1));
  } catch (Error &) {
  }
  if (raw.size() != 64) throw Error("secret key is not valid");
  return {s.substr(0, c), raw.substr(0, 32)};
}
Str SecretKey::pub() const {
  EVP_PKEY *k = privateKey(seed);
  Str r(32, '\0');
  size_t n = 32;
  bool ok = EVP_PKEY_get_raw_public_key(k, (unsigned char *)r.data(), &n) == 1;
  EVP_PKEY_free(k);
  if (!ok) throw Error("secret key is not valid");
  return r;
}
Str SecretKey::text() const { return name + ":" + toBase64(seed + pub()); }
Str SecretKey::publicText() const { return name + ":" + toBase64(pub()); }
Str SecretKey::sign(const Str &msg) const {
  EVP_PKEY *k = privateKey(seed);
  EVP_MD_CTX *c = EVP_MD_CTX_new();
  Str r(64, '\0');
  size_t n = 64;
  bool ok = EVP_DigestSignInit(c, nullptr, nullptr, nullptr, k) == 1 &&
            EVP_DigestSign(c, (unsigned char *)r.data(), &n, (const unsigned char *)msg.data(), msg.size()) == 1;
  EVP_MD_CTX_free(c);
  EVP_PKEY_free(k);
  if (!ok) throw Error("cannot sign with the key '" + name + "'");
  return name + ":" + toBase64(r);
}

// --- JSON ---
int jsonPretty = -1;
Str jsonText(const Json &j) { return j.dump((jsonPretty < 0 ? isatty(1) : jsonPretty) ? 2 : -1); }
static bool isUtf8(std::string_view s) {
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
    if (!n || i + n > s.size()) return false;
    for (size_t k = 1; k < n; k++)
      if (((unsigned char)s[i + k] & 0xc0) != 0x80) return false;
    unsigned char d = n > 1 ? (unsigned char)s[i + 1] : 0;
    if ((c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0) || (c == 0xf0 && d < 0x90) || (c == 0xf4 && d >= 0x90)) return false;
    i += n;
  }
  return true;
}
void jsonQuote(Str &out, std::string_view s) {
  if (!isUtf8(s)) throw Error("JSON serialization error: invalid UTF-8 in '" + Str(s.substr(0, 100)) + "'");
  out += '"';
  char b[8];
  for (unsigned char c : s) switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 32) snprintf(b, sizeof b, "\\u%04x", c), out += b;
        else out += (char)c;
    }
  out += '"';
}
Str jsonFloat(double d) {
  if (!std::isfinite(d)) return "null";
  char b[64];
  auto r = std::to_chars(b, b + sizeof b, d);
  Str s(b, r.ptr);
  // nlohmann::json's layout: plain digits for values from 1e-4 up to 1e15, and always a '.' or an exponent
  double a = std::fabs(d);
  if (a != 0 && (a >= 1e15 || a < 1e-4)) {
    r = std::to_chars(b, b + sizeof b, d, std::chars_format::scientific);
    s.assign(b, r.ptr);
  } else {
    r = std::to_chars(b, b + sizeof b, d, std::chars_format::fixed);
    s.assign(b, r.ptr);
    if (s.find('.') == Str::npos) s += ".0";
  }
  return s;
}
const Str &Json::str(const Str &k) const {
  auto *j = get(k);
  if (!j || j->kind != String) throw Error("JSON object lacks the string member '" + k + "'");
  return j->s;
}
Str Json::strOr(const Str &k, const Str &def) const {
  auto *j = get(k);
  return j && j->kind == String ? j->s : def;
}
Str Json::dump(int ind, int lv) const {
  Str r;
  Str nl = ind < 0 ? "" : "\n" + Str((size_t)(ind * (lv + 1)), ' ');
  Str end = ind < 0 ? "" : "\n" + Str((size_t)(ind * lv), ' ');
  switch (kind) {
    case Null: return "null";
    case Bool: return b ? "true" : "false";
    case Int: return std::to_string(i);
    case Float: return jsonFloat(d);
    case String: jsonQuote(r, s); return r;
    case Array:
      if (a.empty()) return "[]";
      for (auto &e : a) r += (r.empty() ? "[" : ",") + nl + e.dump(ind, lv + 1);
      return r + end + "]";
    case Object:
      if (o.empty()) return "{}";
      for (auto &[k, e] : o) {
        r += (r.empty() ? "{" : ",") + nl;
        jsonQuote(r, k);
        r += (ind < 0 ? ":" : ": ") + e.dump(ind, lv + 1);
      }
      return r + end + "}";
  }
  return r;
}
namespace {
struct JP {
  std::string_view s;
  size_t p = 0;
  int depth = 0;
  [[noreturn]] void fail(const char *m) { throw Error("error parsing JSON at byte " + std::to_string(p) + ": " + m); }
  void ws() { while (p < s.size() && strchr(" \t\r\n", s[p]) && s[p]) p++; }
  static void utf8(Str &r, unsigned c) {
    if (c < 0x80) r += (char)c;
    else if (c < 0x800) (r += (char)(0xc0 | c >> 6)) += (char)(0x80 | (c & 63));
    else if (c < 0x10000) ((r += (char)(0xe0 | c >> 12)) += (char)(0x80 | (c >> 6 & 63))) += (char)(0x80 | (c & 63));
    else (((r += (char)(0xf0 | c >> 18)) += (char)(0x80 | (c >> 12 & 63))) += (char)(0x80 | (c >> 6 & 63))) += (char)(0x80 | (c & 63));
  }
  unsigned hex4() {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
      int h = p < s.size() ? hexVal(s[p++]) : -1;
      if (h < 0) fail("bad \\u escape");
      v = v * 16 + (unsigned)h;
    }
    return v;
  }
  Str str() {
    Str r;
    for (p++;;) {
      if (p >= s.size()) fail("unterminated string");
      unsigned char c = (unsigned char)s[p++];
      if (c == '"') return r;
      if (c < 32) fail("control character in a string");
      if (c != '\\') { r += (char)c; continue; }
      if (p >= s.size()) fail("unterminated string");
      switch (s[p++]) {
        case 'n': r += '\n'; break;
        case 't': r += '\t'; break;
        case 'r': r += '\r'; break;
        case 'b': r += '\b'; break;
        case 'f': r += '\f'; break;
        case '/': r += '/'; break;
        case '\\': r += '\\'; break;
        case '"': r += '"'; break;
        case 'u': {
          unsigned v = hex4();
          if (v >= 0xd800 && v < 0xdc00) {
            if (s.substr(p, 2) != "\\u") fail("lone surrogate");
            p += 2;
            unsigned w = hex4();
            if (w < 0xdc00 || w > 0xdfff) fail("lone surrogate");
            v = 0x10000 + ((v - 0xd800) << 10) + (w - 0xdc00);
          } else if (v >= 0xdc00 && v < 0xe000) fail("lone surrogate");
          utf8(r, v);
          break;
        }
        default: fail("bad escape");
      }
    }
  }
  Json val() {
    if (++depth > 5000) fail("nested too deeply");
    ws();
    if (p >= s.size()) fail("unexpected end");
    Json j;
    char c = s[p];
    if (c == '{') {
      j.kind = Json::Object;
      p++, ws();
      if (p < s.size() && s[p] == '}') p++;
      else
        for (;;) {
          ws();
          if (p >= s.size() || s[p] != '"') fail("expected a member name");
          Str k = str();
          ws();
          if (p >= s.size() || s[p++] != ':') fail("expected ':'");
          j.o[k] = val();
          ws();
          if (p < s.size() && s[p] == ',') { p++; continue; }
          if (p < s.size() && s[p] == '}') { p++; break; }
          fail("expected ',' or '}'");
        }
    } else if (c == '[') {
      j.kind = Json::Array;
      p++, ws();
      if (p < s.size() && s[p] == ']') p++;
      else
        for (;;) {
          j.a.push_back(val());
          ws();
          if (p < s.size() && s[p] == ',') { p++; continue; }
          if (p < s.size() && s[p] == ']') { p++; break; }
          fail("expected ',' or ']'");
        }
    } else if (c == '"') j = Json(str());
    else if (s.substr(p, 4) == "true") p += 4, j = Json(true);
    else if (s.substr(p, 5) == "false") p += 5, j = Json(false);
    else if (s.substr(p, 4) == "null") p += 4;
    else {
      size_t b = p;
      if (s[p] == '-') p++;
      if (p >= s.size() || !isdigit((unsigned char)s[p])) fail("unexpected character");
      bool fl = false;
      while (p < s.size() && (isdigit((unsigned char)s[p]) || strchr(".eE+-", s[p])) && s[p]) fl |= !isdigit((unsigned char)s[p]), p++;
      auto t = s.substr(b, p - b);
      if (!fl) {
        auto r = std::from_chars(t.data(), t.data() + t.size(), j.i);
        if (r.ec == std::errc()) j.kind = Json::Int;
        else if (t[0] != '-' && [&] { uint64_t u; return std::from_chars(t.data(), t.data() + t.size(), u).ec == std::errc(); }())
          throw Error("unsigned json number " + Str(t) + " outside of Nix integer range");
        else fl = true;
      }
      if (fl) {
        j.kind = Json::Float;
        auto r = std::from_chars(t.data(), t.data() + t.size(), j.d);
        if (r.ptr != t.data() + t.size()) fail("bad number");
      }
    }
    depth--;
    return j;
  }
};
}  // namespace
Json Json::parse(std::string_view s) {
  JP p{s};
  Json j = p.val();
  p.ws();
  if (p.p != s.size()) p.fail("trailing characters");
  return j;
}

// --- configuration ---
// "auto" and unset both mean a few parallel builds; each may use all cores (NIX_BUILD_CORES)
static int someJobs() { return (int)std::min(4u, std::max(1u, std::thread::hardware_concurrency())); }
void Config::set(Str k, const Str &v) {
  auto flag = [&] {
    if (v == "true" || v == "yes" || v == "1") return true;
    if (v == "false" || v == "no" || v == "0") return false;
    throw Error("Boolean setting '" + k + "' has invalid value '" + v + "'");
  };
  auto num = [&] {
    if (v == "auto") return 0;
    try {
      return std::stoi(v);
    } catch (std::exception &) {
      throw Error("setting '" + k + "' has invalid value '" + v + "'");
    }
  };
  auto count = [&](uint64_t max) -> uint64_t {
    if (v.empty() || v.size() > 18 || v.find_first_not_of("0123456789") != Str::npos || std::stoull(v) > max)
      throw Error("setting '" + k + "' has invalid value '" + v + "'");
    return std::stoull(v);
  };
  bool extra = startsWith(k, "extra-") && k != "extra-platforms";
  if (extra) k = k.substr(6);
  static const StrMap others{{"binary-caches", "substituters"}, {"binary-cache-public-keys", "trusted-public-keys"}, {"build-max-jobs", "max-jobs"},
      {"build-cores", "cores"}, {"build-use-sandbox", "sandbox"}, {"build-sandbox-paths", "sandbox-paths"}, {"build-timeout", "timeout"},
      {"build-max-silent-time", "max-silent-time"}, {"build-max-log-size", "max-build-log-size"}, {"build-use-substitutes", "substitute"},
      {"build-fallback", "fallback"}, {"gc-keep-outputs", "keep-outputs"}, {"gc-keep-derivations", "keep-derivations"}};
  if (auto o = others.find(k); o != others.end()) k = o->second;
  auto list = [&](Strs &l) {
    if (!extra) l.clear();
    for (auto &w : words(v)) {
      Str x = w;
      if (&l == &substituters)
        while (x.size() > 1 && x.back() == '/') x.pop_back();
      if (std::find(l.begin(), l.end(), x) == l.end()) l.push_back(x);
    }
  };
  if (k == "substituters") list(substituters);
  else if (k == "trusted-public-keys") list(trustedKeys);
  else if (k == "trusted-users") list(trustedUsers);
  else if (k == "extra-platforms") extraPlatforms = words(v);
  else if (k == "sandbox-paths") list(sandboxPaths);
  else if (k == "experimental-features") {
    if (!extra) features.clear();
    for (auto &w : words(v)) features.insert(w);
  } else if (k == "system") system = v;
  else if (k == "flake-registry") flakeRegistry = v;
  else if (k == "use-registries") useRegistries = flag();
  else if (k == "netrc-file") {
    if (!v.empty() && v[0] != '/') throw Error("setting 'netrc-file' needs an absolute path, not '" + v + "'");
    netrcFile = v;
  } else if (k == "access-tokens") {
    if (!extra) accessTokens.clear();
    for (auto &w : words(v))
      if (size_t e = w.find('='); e != Str::npos && e && e + 1 < w.size()) accessTokens[w.substr(0, e)] = w.substr(e + 1);
      else warnMsg("ignoring an entry of 'access-tokens' that is not HOST=TOKEN");   // it may be a token: not shown
  }
  else if (k == "max-jobs") maxJobs = v == "auto" ? someJobs() : std::max(0, num());
  else if (k == "builders") builders = v;
  else if (k == "builders-use-substitutes") buildersUseSubstitutes = flag();
  else if (k == "cores") cores = num();
  else if (k == "max-substitution-jobs") downloads = std::max(1, num());
  else if (k == "require-sigs") requireSigs = flag();
  else if (k == "sandbox") sandbox = v == "relaxed" || flag();
  else if (k == "substitute") substitute = flag();
  else if (k == "fallback") fallback = flag();
  else if (k == "keep-going") keepGoing = flag();
  else if (k == "keep-failed") keepFailed = flag();
  else if (k == "timeout") timeout = count(UINT32_MAX);
  else if (k == "max-silent-time") maxSilent = count(UINT32_MAX);
  else if (k == "max-build-log-size") maxLog = count(UINT64_MAX);
  else if (k == "log-lines") logLines = (int)count(100000);
  else if (k == "tarball-ttl") tarballTtl = (int)count(INT32_MAX);
  else if (k == "connect-timeout") connectTimeout = (int)count(86400);
  else if (k == "download-attempts") attempts = std::max(1, (int)count(1000));
  else if (k == "http-connections") connections = (int)count(1000);
  else if (k == "http2") http2 = flag();
  else if (k == "ssl-cert-file") caFile = v;
  else if (k == "keep-outputs") keepOutputs = flag();
  else if (k == "keep-derivations") keepDerivations = flag();
  else if (k == "secret-key-files") list(secretKeys);
  else if (k == "post-build-hook") postBuildHook = v;
  else if (k == "commit-lock-file-summary") commitSummary = v;
  else if (k == "bash-prompt") bashPrompt = v.empty() ? std::nullopt : std::optional<Str>(v);
  else if (k == "bash-prompt-prefix") bashPromptPrefix = v;
  else if (k == "bash-prompt-suffix") bashPromptSuffix = v;
  else if (k == "warn-dirty") warnDirty = flag();
  else if (k == "accept-flake-config") acceptFlakeConfig = flag();
  else if (k == "allow-import-from-derivation") allowIfd = flag();
  else if (k == "pure-eval") pure = flag();
  else if (k == "experimental-features") {
    if (!extra) features.clear();
    for (auto &w : words(v)) features.insert(w);
  } else if (k == "system-features") {
    if (!extra) systemFeatures.clear();
    for (auto &w : words(v)) systemFeatures.insert(w);
  }
}
std::vector<std::pair<Str, Json>> Config::show() const {
  auto list = [](const auto &l) {
    Json j = Json::array();
    for (auto &x : l) j.push(Json(Str(x)));
    return j;
  };
  Json tokens = Json::object();
  for (auto &[k, v] : accessTokens) tokens[k] = "(hidden)";
  auto n = [](auto x) { return Json((int64_t)x); };
  return {{"accept-flake-config", Json(acceptFlakeConfig)}, {"access-tokens", tokens}, {"allow-import-from-derivation", Json(allowIfd)},
          {"bash-prompt", Json(bashPrompt.value_or(""))}, {"bash-prompt-prefix", Json(bashPromptPrefix)}, {"bash-prompt-suffix", Json(bashPromptSuffix)},
          {"builders", Json(builders)}, {"builders-use-substitutes", Json(buildersUseSubstitutes)}, {"commit-lock-file-summary", Json(commitSummary)},
          {"connect-timeout", n(connectTimeout)}, {"cores", n(cores)}, {"download-attempts", n(attempts)}, {"experimental-features", list(features)},
          {"extra-platforms", list(StrSet(extraPlatforms.begin(), extraPlatforms.end()))}, {"fallback", Json(fallback)},
          {"flake-registry", Json(flakeRegistry)}, {"http-connections", n(connections)}, {"http2", Json(http2)}, {"keep-derivations", Json(keepDerivations)}, {"keep-failed", Json(keepFailed)},
          {"keep-going", Json(keepGoing)}, {"keep-outputs", Json(keepOutputs)}, {"log-lines", n(logLines)}, {"max-build-log-size", n(maxLog)},
          {"max-jobs", n(maxJobs)}, {"max-silent-time", n(maxSilent)}, {"max-substitution-jobs", n(downloads)}, {"netrc-file", Json(netrcFile)},
          {"post-build-hook", Json(postBuildHook)}, {"pure-eval", Json(pure)}, {"require-sigs", Json(requireSigs)}, {"sandbox", Json(Str(sandbox ? "true" : "false"))},
          {"sandbox-paths", list(StrSet(sandboxPaths.begin(), sandboxPaths.end()))}, {"secret-key-files", list(secretKeys)}, {"show-trace", Json(showTrace)}, {"ssl-cert-file", Json(caFile)},
          {"substitute", Json(substitute)}, {"substituters", list(substituters)}, {"system", Json(system)}, {"system-features", list(systemFeatures)},
          {"tarball-ttl", n(tarballTtl)}, {"timeout", n(timeout)}, {"trusted-public-keys", list(trustedKeys)}, {"use-registries", Json(useRegistries)},
          {"warn-dirty", Json(warnDirty)}};
}
void needFeature(const Str &f, const Str &why) {
  if (!conf.features.count(f)) throw Error("experimental Nix feature '" + f + "' is disabled" + (why.empty() ? "" : " (" + why + ")") +
      "; add '--extra-experimental-features " + f + "' to enable it");
}
// the certificates to trust, unless the setting ssl-cert-file names others
static Str systemCerts() {
  for (auto *v : {"NIX_SSL_CERT_FILE", "SSL_CERT_FILE", "CURL_CA_BUNDLE"})
    if (Str f = getEnv(v); !f.empty()) return f;
  struct stat st;   // of the link itself: one into the host's /nix/store can be followed by the download process only
  for (auto *f : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem",
                  "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"})
    if (lstat(f, &st) == 0) return f;
  return "";
}
void Config::load() {
  caFile = systemCerts();
  utsname u;
  uname(&u);
  Str m = u.machine;
  system = (m == "arm64" ? "aarch64" : m == "armv8l" ? "armv7l" : m) + "-linux";
  if (m == "x86_64") extraPlatforms = {"i686-linux"};
  if (access("/dev/kvm", R_OK | W_OK) == 0) systemFeatures.insert("kvm");
  cores = 0;
  maxJobs = someJobs();
  std::function<void(const Str &, const Str &, int)> parse = [&](const Str &text, const Str &dir, int depth) {
    for (auto line : splitStr(text, '\n')) {
      line = trim(line.substr(0, line.find('#')));
      auto w = words(line);
      if (w.size() == 2 && (w[0] == "include" || w[0] == "!include") && !dir.empty() && depth < 10) {
        Str f = w[1][0] == '/' ? w[1] : dir + "/" + w[1];
        if (w[0] == "include" || access(f.c_str(), R_OK) == 0) parse(readFile(f), dirName(f), depth + 1);
        continue;
      }
      size_t e = line.find('=');
      if (e != Str::npos) set(trim(line.substr(0, e)), trim(line.substr(e + 1)));
    }
  };
  Str home = getEnv("HOME");
  // a system file written for a daemon may name stores and users this program does not have: only what set() knows is used
  for (auto &f : {getEnv("NIX_CONF_DIR", "/etc/nix") + "/nix.conf", getEnv("XDG_CONFIG_HOME", home + "/.config") + "/nix/nix.conf"})
    if (access(f.c_str(), R_OK) == 0) parse(readFile(f), dirName(f), 0);
  parse(getEnv("NIX_CONFIG"), "", 0);
}

void parallelFor(size_t n, int threads, const std::function<void(size_t)> &f) {
  std::atomic<size_t> next{0};
  std::exception_ptr err;
  std::mutex mu;
  auto work = [&] {
    for (size_t i; (i = next++) < n;) try {
        f(i);
      } catch (...) {
        std::lock_guard<std::mutex> g(mu);
        if (!err) err = std::current_exception();
        next = n;
      }
  };
  std::vector<std::thread> t;
  for (size_t k = 1; k < std::min(n, (size_t)threads); k++) t.emplace_back(work);
  work();
  for (auto &x : t) x.join();
  if (err) std::rethrow_exception(err);
}
