#include "util.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sys/file.h>
#include <sys/stat.h>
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
Str absPath(const Str &path) {
  if (!path.empty() && path[0] == '/') return canonPath(path);
  char b[PATH_MAX];
  if (!getcwd(b, sizeof b)) sysErr("getting the current directory");
  return canonPath(Str(b) + "/" + path);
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
