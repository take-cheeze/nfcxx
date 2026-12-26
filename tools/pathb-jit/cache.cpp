// The code cache: a context's objects in one file, whose name is a hash of what they were made of. The build of this library is a part of it.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "jit.h"

#ifndef PATHB_JIT_BUILD
#define PATHB_JIT_BUILD __DATE__ __TIME__
#endif

#if defined __APPLE__
#define MTIME st_mtimespec
#else
#define MTIME st_mtim
#endif

namespace pjit {

namespace {

constexpr char Suffix[] = ".pjc", Magic[8] = {'p', 'j', 'c', '1', 0, 0, 0, 0}, Hex[] = "0123456789abcdef";
constexpr uint64_t DefaultMax = 256ull << 20;
constexpr time_t TempAge = 24 * 3600;

struct Hash {
  uint64_t a = 0x9e3779b97f4a7c15ull, b = 0xc2b2ae3d27d4eb4full;
  static uint64_t mix(uint64_t x, uint64_t y) {
    unsigned __int128 m = (unsigned __int128)x * y;
    return (uint64_t)m ^ (uint64_t)(m >> 64);
  }
  void word(uint64_t v) {
    a = mix(a ^ v, 0xa0761d6478bd642full) + b;
    b = mix(b ^ (v << 32 | v >> 32), 0xe7037ed1a0b428dbull) + a;
  }
  void add(std::string_view s) {
    word(s.size());
    size_t k = 0;
    uint64_t v;
    for (; k + 8 <= s.size(); k += 8) memcpy(&v, s.data() + k, 8), word(v);
    if (k < s.size()) v = 0, memcpy(&v, s.data() + k, s.size() - k), word(v);
  }
  std::string text() const {
    std::string s;
    for (uint64_t v : {a, b})
      for (int k = 60; k >= 0; k -= 4) s += Hex[v >> k & 15];
    return s;
  }
};

struct Head {
  char magic[8];
  uint64_t objects, functions, bytes, sum[2];   // bytes: of what comes behind; sum: of that and of the two numbers
};
struct ObjectHead {
  uint64_t size;
  uint32_t unit, text;
};

uint64_t bound() {
  const char *s = getenv("PATHB_JIT_CACHE_MAX");
  if (!s || !*s) return DefaultMax;
  char *e;
  errno = 0;
  unsigned long long v = strtoull(s, &e, 10);
  if (errno || e == s) return DefaultMax;
  int shift = 0;
  switch (*e) {
    case 'k': case 'K': shift = 10, e++; break;
    case 'm': case 'M': shift = 20, e++; break;
    case 'g': case 'G': shift = 30, e++; break;
  }
  if (*e || (v << shift) >> shift != v) return DefaultMax;
  return v ? v << shift : UINT64_MAX;
}

bool readall(int fd, char *p, size_t n) {
  while (n) {
    ssize_t k = ::read(fd, p, n);
    if (k <= 0) return false;
    p += k, n -= (size_t)k;
  }
  return true;
}
bool writeall(int fd, const char *p, size_t n) {
  while (n) {
    ssize_t k = ::write(fd, p, n);
    if (k <= 0) return false;
    p += k, n -= (size_t)k;
  }
  return true;
}

}  // namespace

std::string cache_key(const std::vector<Unit> &units, const std::string &config) {
  Hash h;
  h.add(PATHB_JIT_BUILD);
  h.word(units.size());
  for (const Unit &u : units) h.add(u.text);
  if (!config.empty()) h.add(config);   // (none: the key that it was before there was one)
  return h.text() + Suffix;
}
std::string cache_digest(const std::string &text) {
  Hash h;
  h.add(text);
  return h.text();
}
std::string cache_key(const std::string &digest, const std::string &config) {
  Hash h;
  h.add(PATHB_JIT_BUILD), h.word(0);   // (no unit: a key of its own kind)
  h.add(digest), h.add(config);
  return h.text() + Suffix;
}

bool cache_load(const std::string &dir, const std::string &key, std::vector<Object> &objs, size_t *functions) {
  int fd = open((dir + "/" + key).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  Head h;
  std::string body;
  bool ok = !fstat(fd, &st) && readall(fd, (char *)&h, sizeof h) && !memcmp(h.magic, Magic, sizeof Magic) && h.bytes == (uint64_t)st.st_size - sizeof h;
  if (ok) {
    body.resize(h.bytes);
    ok = readall(fd, &body[0], body.size());
  }
  // (the file's time is that of its last use, to the hour)
  if (ok && time(nullptr) - st.st_mtime > 3600) futimens(fd, nullptr);
  close(fd);
  if (!ok) return false;
  Hash sum;
  sum.word(h.objects), sum.word(h.functions);
  sum.add(body);
  if (sum.a != h.sum[0] || sum.b != h.sum[1]) return false;
  size_t at = 0;
  std::vector<Object> all;
  for (uint64_t k = 0; k < h.objects; k++) {
    ObjectHead o;
    if (at + sizeof o > body.size()) return false;
    memcpy(&o, &body[at], sizeof o);
    at += sizeof o;
    if (o.size > body.size() - at) return false;
    all.push_back({body.substr(at, o.size), o.unit, o.text != 0});
    at += o.size;
  }
  objs = std::move(all);
  *functions = h.functions;
  return true;
}

// (a cache that cannot be written is one that is not there)
void cache_save(const std::string &dir, const std::string &key, const std::vector<Object> &objs, size_t functions, bool trim) {
  std::string body(sizeof(Head), 0);
  for (const Object &x : objs) {
    ObjectHead o{x.elf.size(), x.unit, x.text};
    body.append((const char *)&o, sizeof o);
    body += x.elf;
  }
  Hash sum;
  sum.word(objs.size()), sum.word(functions);
  sum.add(std::string_view(body).substr(sizeof(Head)));
  Head h{{}, objs.size(), functions, body.size() - sizeof h, {sum.a, sum.b}};
  memcpy(h.magic, Magic, sizeof Magic);
  memcpy(&body[0], &h, sizeof h);
  std::string to = dir + "/" + key, tmp = to + ".XXXXXX";
  int fd = mkstemp(&tmp[0]);
  if (fd < 0) return;
  bool ok = writeall(fd, body.data(), body.size());
  ok = !close(fd) && ok;
  if (!ok || rename(tmp.c_str(), to.c_str())) return (void)unlink(tmp.c_str());
  if (trim) cache_trim(dir.c_str(), 0, key.c_str());
}

// The key says everything that tier() decides by. SITES and CHANGED may have more than what it looks at: that is a miss then, never other code.
std::string Tier::key(const Config &cfg) const {
  std::string s = "tier ";
  auto num = [&](uint64_t v) { s += std::to_string(v) + ' '; };
  auto text = [&](const std::string &x) { num(x.size()), s += x; };
  text(cfg.key()), text(function), num(size), num((uint64_t)(block + 1)), num(self), num(sites.size());
  for (const auto &names : sites) {
    num(names.size());
    for (const std::string &n : names) text(n);
  }
  num(changed.size());
  for (const std::string &n : changed) text(n);
  return s;
}

// The second object of the file is no object: the numbers and names, each behind its length.
bool cache_load(const std::string &dir, const std::string &key, Object &o, Tier &t) {
  std::vector<Object> all;
  size_t functions;
  if (!cache_load(dir, key, all, &functions) || all.size() != 2) return false;
  const std::string &s = all[1].elf;
  size_t at = 0;
  std::vector<std::string> names;
  uint64_t n[2];
  if (s.size() < sizeof n) return false;
  memcpy(n, s.data(), sizeof n), at = sizeof n;
  while (at < s.size()) {
    uint64_t len;
    if (s.size() - at < sizeof len) return false;
    memcpy(&len, &s[at], sizeof len), at += sizeof len;
    if (len > s.size() - at) return false;
    names.push_back(s.substr(at, len)), at += len;
  }
  if (names.empty()) return false;
  t.calls = n[0], t.guards = n[1], t.symbol = std::move(names[0]);
  t.inlined.assign(std::make_move_iterator(names.begin() + 1), std::make_move_iterator(names.end()));
  o = std::move(all[0]);
  return true;
}

void cache_save(const std::string &dir, const std::string &key, const Object &o, const Tier &t) {
  const uint64_t n[2] = {t.calls, t.guards};
  Object x;
  x.elf.assign((const char *)n, sizeof n);
  auto name = [&](const std::string &s) {
    const uint64_t len = s.size();
    x.elf.append((const char *)&len, sizeof len), x.elf += s;
  };
  name(t.symbol);
  for (const std::string &s : t.inlined) name(s);
  cache_save(dir, key, {o, std::move(x)}, 1, false);
}

// KEEP: a file that stays. Other processes may be at the same files: that one is gone meanwhile is no error, and a file that is being written
// is removed when it is a day old.
int cache_trim(const char *dir, unsigned long long max, const char *keep) {
  if (!max) max = bound();
  DIR *d = opendir(dir);
  if (!d) return -1;
  struct File {
    std::string name;
    uint64_t size;
    struct timespec at;
  };
  std::vector<File> files;
  uint64_t total = 0;
  while (dirent *e = readdir(d)) {
    std::string_view n = e->d_name;
    constexpr size_t len = 32 + sizeof Suffix - 1;
    if (n.size() < len || n.find_first_not_of(Hex) != 32 || n.substr(32, sizeof Suffix - 1) != Suffix) continue;
    bool temp = n.size() > len;
    if (temp && (n[len] != '.' || n.size() != len + 7)) continue;
    struct stat st;
    if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
    if (temp && time(nullptr) - st.st_mtime > TempAge) {
      unlinkat(dirfd(d), e->d_name, 0);
      continue;
    }
    total += (uint64_t)st.st_size;
    if (!temp) files.push_back({std::string(n), (uint64_t)st.st_size, st.MTIME});
  }
  if (total > max) {
    std::sort(files.begin(), files.end(), [](const File &a, const File &b) {
      return a.at.tv_sec != b.at.tv_sec ? a.at.tv_sec < b.at.tv_sec : a.at.tv_nsec != b.at.tv_nsec ? a.at.tv_nsec < b.at.tv_nsec : a.name < b.name;
    });
    for (const File &f : files) {
      if (total <= max / 4 * 3) break;
      if (keep && f.name == keep) continue;
      if (!unlinkat(dirfd(d), f.name.c_str(), 0) || errno == ENOENT) total -= f.size;
    }
  }
  closedir(d);
  return 0;
}

}  // namespace pjit
