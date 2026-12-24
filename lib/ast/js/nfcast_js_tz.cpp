// nfcast-js: time zones (docs/notes/nfcast-js.md), read from the system's TZif files; without any, only UTC is known.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>

#if __has_include(<dirent.h>)
#include <dirent.h>
#define NFCAST_JS_ZONEINFO 1
#endif
#if __has_include(<unistd.h>)
#include <unistd.h>
#endif

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

static const std::int64_t kDaySecs = 86400;

// The TZ string at the end of a TZif file, for the time past its table: std offset [dst [offset],start[/time],end[/time]].
struct PosixRule {
  struct Turn {
    int kind = 'M', month = 0, week = 0, day = 0;  // Mm.w.d, Jn or n
    std::int64_t time = 7200;
  };
  bool dst = false;
  std::int64_t std_off = 0, dst_off = 0;
  Turn start, end;
};

struct Zone {
  std::vector<std::int64_t> at;   // transitions, in seconds since the epoch
  std::vector<std::int32_t> off;  // the offset from each on
  std::int32_t first = 0;         // and before the first
  bool rule = false;
  PosixRule posix;
};

static std::int64_t floor_div(std::int64_t a, std::int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); }

static std::int64_t civil_days(std::int64_t y, int m, int d) {
  y -= m <= 2;
  std::int64_t era = floor_div(y, 400), yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static std::int64_t year_of(std::int64_t secs) {
  std::int64_t days = floor_div(secs, kDaySecs), y = 1970 + floor_div(days * 400, 146097);
  while (civil_days(y, 1, 1) > days) y--;
  while (civil_days(y + 1, 1, 1) <= days) y++;
  return y;
}

// Local seconds since the epoch at which T happens in year Y.
static std::int64_t turn_at(const PosixRule::Turn& t, std::int64_t y) {
  std::int64_t day;
  bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  if (t.kind == 'M') {
    std::int64_t first = civil_days(y, t.month, 1), next = t.month == 12 ? civil_days(y + 1, 1, 1) : civil_days(y, t.month + 1, 1);
    int weekday = static_cast<int>(((first + 4) % 7 + 7) % 7);
    day = first + (t.day - weekday + 7) % 7 + 7 * (t.week - 1);
    while (day >= next) day -= 7;
  } else {
    day = civil_days(y, 1, 1) + t.day;
    if (t.kind == 'J') day += (leap && t.day >= 60) - 1;  // Jn: 1 to 365, never February 29
  }
  return day * kDaySecs + t.time;
}

static bool rule_time(const char*& p, std::int64_t& out) {
  int sign = 1;
  if (*p == '+' || *p == '-') sign = *p++ == '-' ? -1 : 1;
  if (*p < '0' || *p > '9') return false;
  std::int64_t part[3] = {0, 0, 0};
  for (int i = 0; i < 3; i++) {
    while (*p >= '0' && *p <= '9') part[i] = part[i] * 10 + (*p++ - '0');
    if (*p != ':') break;
    p++;
  }
  out = sign * (part[0] * 3600 + part[1] * 60 + part[2]);
  return true;
}
static bool rule_name(const char*& p) {
  const char* b = p;
  if (*p == '<') {
    while (*p && *p != '>') p++;
    if (*p) p++;
  } else {
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) p++;
  }
  return p > b;
}
static bool rule_turn(const char*& p, PosixRule::Turn& t) {
  if (*p++ != ',') return false;
  auto number = [&] {
    int n = 0;
    while (*p >= '0' && *p <= '9') n = n * 10 + (*p++ - '0');
    return n;
  };
  if (*p == 'M') {
    p++;
    t.month = number();
    if (*p++ != '.') return false;
    t.week = number();
    if (*p++ != '.') return false;
    t.day = number();
    if (t.month < 1 || t.month > 12 || t.week < 1 || t.week > 5 || t.day > 6) return false;
  } else {
    t.kind = *p == 'J' ? 'J' : 'n';
    if (*p == 'J') p++;
    t.day = number();
  }
  if (*p == '/') return rule_time(++p, t.time);
  return true;
}
static bool parse_rule(const char* p, PosixRule& r) {
  std::int64_t west;
  if (!rule_name(p) || !rule_time(p, west)) return false;
  r.std_off = -west;
  if (!*p) return true;
  r.dst = true;
  if (!rule_name(p)) return false;
  r.dst_off = r.std_off + 3600;
  if (*p != ',') {
    if (!rule_time(p, west)) return false;
    r.dst_off = -west;
  }
  return rule_turn(p, r.start) && rule_turn(p, r.end);
}

static bool read_all(const std::string& path, std::string& out, std::size_t limit) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[4096];
  std::size_t n;
  while (out.size() < limit && (n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return true;
}

static std::int64_t big_endian(const std::string& s, std::size_t at, int bytes) {
  std::uint64_t v = static_cast<unsigned char>(s[at]) & 0x80 ? ~std::uint64_t(0) : 0;
  for (int i = 0; i < bytes; i++) v = v << 8 | static_cast<unsigned char>(s[at + static_cast<std::size_t>(i)]);
  return static_cast<std::int64_t>(v);
}

static bool parse_tzif(const std::string& s, Zone& z) {
  std::size_t at = 0;
  int width = 4;
  for (int pass = 0; pass < 2; pass++) {
    if (s.size() < at + 44 || s.compare(at, 4, "TZif") != 0) return false;
    std::size_t n[6];  // isut, isstd, leap, time, type, char
    for (std::size_t i = 0; i < 6; i++) n[i] = static_cast<std::size_t>(big_endian(s, at + 20 + 4 * i, 4) & 0xffffffff);
    for (std::size_t c : n)
      if (c > s.size()) return false;
    std::size_t w = static_cast<std::size_t>(width), body = at + 44, end = body + n[3] * w + n[3] + n[4] * 6 + n[5] + n[2] * (w + 4) + n[1] + n[0];
    if (end > s.size()) return false;
    if (pass == 0 && s[4] >= '2') {  // the 64-bit block follows
      at = end;
      width = 8;
      continue;
    }
    std::size_t kinds = body + n[3] * w, types = kinds + n[3];
    auto type_off = [&](std::size_t t) { return static_cast<std::int32_t>(big_endian(s, types + 6 * t, 4)); };
    if (n[4] == 0) return false;
    z.first = type_off(0);
    for (std::size_t i = 0; i < n[3]; i++) {
      std::size_t type = static_cast<unsigned char>(s[kinds + i]);
      if (type >= n[4]) return false;
      std::int32_t o = type_off(type);
      if (o == (z.off.empty() ? z.first : z.off.back())) continue;  // only the name or the isdst flag changed
      z.at.push_back(big_endian(s, body + i * w, width));
      z.off.push_back(o);
    }
    if (width == 8 && end < s.size() && s[end] == '\n') {
      std::size_t stop = s.find('\n', end + 1);
      if (stop != std::string::npos && stop > end + 1) z.rule = parse_rule(s.substr(end + 1, stop - end - 1).c_str(), z.posix);
    }
    return true;
  }
  return false;
}

#ifdef NFCAST_JS_ZONEINFO
static const char* zone_dir() {
  const char* d = getenv("TZDIR");
  return d && *d ? d : "/usr/share/zoneinfo";
}

static std::string lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

// The name as the database spells it: NAME in any letter case.
static bool spell(const std::string& name, std::string& out) {
  std::string dir = zone_dir();
  std::size_t b = 0;
  while (b <= name.size()) {
    std::size_t e = name.find('/', b);
    if (e == std::string::npos) e = name.size();
    std::string want = lower(name.substr(b, e - b)), found;
    if (want.empty() || want[0] == '.') return false;
    DIR* d = opendir((dir + "/" + out).c_str());
    if (!d) return false;
    while (dirent* entry = readdir(d))
      if (lower(entry->d_name) == want) {
        found = entry->d_name;
        break;
      }
    closedir(d);
    if (found.empty()) return false;
    out += (out.empty() ? "" : "/") + found;
    b = e + 1;
  }
  return true;
}
#endif

// A process reads each zone once; names are kept as asked for (in lower case).
struct ZoneDb {
  struct Entry {
    std::string name;  // as the database spells it, empty: there is none
    Zone zone;
  };
  std::map<std::string, std::unique_ptr<Entry>> known;
  std::map<std::string, std::string> links;  // a name to the one it is another name of
  bool links_read = false;
  int local = 0;  // what LOCAL_NAME is: 0 not looked up, 1 the host's zone, 2 not in the database
  std::string local_name;
};
static ZoneDb& db() {
  static thread_local ZoneDb d;
  return d;
}

#ifdef NFCAST_JS_ZONEINFO
// Other names of zones, from the database's text form.
static const std::map<std::string, std::string>& links() {
  ZoneDb& d = db();
  if (d.links_read) return d.links;
  d.links_read = true;
  std::string text;
  if (read_all(std::string(zone_dir()) + "/tzdata.zi", text, 1 << 22))
    for (std::size_t b = 0; b < text.size();) {
      std::size_t e = text.find('\n', b);
      if (e == std::string::npos) e = text.size();
      if (text.compare(b, 2, "L ") == 0) {
        std::size_t sp = text.find(' ', b + 2);
        if (sp < e) d.links[text.substr(sp + 1, e - sp - 1)] = text.substr(b + 2, sp - b - 2);
      }
      b = e + 1;
    }
  return d.links;
}
#endif

static const ZoneDb::Entry& find_zone(const std::string& name) {
#ifdef NFCAST_JS_ZONEINFO
  std::string low = lower(name);
#else
  const std::string& low = name;
#endif
  std::unique_ptr<ZoneDb::Entry>& e = db().known[low];
  if (e) return *e;
  e.reset(new ZoneDb::Entry);
  if (low == "utc" || name == "UTC") {
    e->name = "UTC";
    return *e;
  }
#ifdef NFCAST_JS_ZONEINFO
  std::string spelled, data;
  if (low.find("posix") == 0 || low.find("right") == 0 || low == "localtime" || low == "factory" || low.size() > 255) return *e;
  if (spell(name, spelled) && read_all(std::string(zone_dir()) + "/" + spelled, data, 1 << 20) && parse_tzif(data, e->zone)) e->name = spelled;
  if (e->name.empty())  // an older name may be in the list of links without a file of its own
    for (auto& l : links())
      if (lower(l.first) == low) {
        e->zone = find_zone(l.second).zone;
        e->name = l.first;
        break;
      }
#endif
  return *e;
}

std::string tz_name(const std::string& name) { return find_zone(name).name; }

std::string tz_primary(const std::string& name) {
#ifdef NFCAST_JS_ZONEINFO
  std::string at = name;
  for (int hops = 0; hops < 8; hops++) {
    auto it = links().find(at);
    if (it == links().end()) break;
    at = it->second;
  }
  return at == "Etc/UTC" || at == "Etc/GMT" || at == "GMT" ? "UTC" : at;
#else
  return name;
#endif
}

std::int64_t tz_offset(const std::string& name, std::int64_t t) {
  const Zone& z = find_zone(name).zone;
  auto it = std::upper_bound(z.at.begin(), z.at.end(), t);
  if (it != z.at.end() || !z.rule) return it == z.at.begin() ? z.first : z.off[static_cast<std::size_t>(it - z.at.begin()) - 1];
  const PosixRule& r = z.posix;
  if (!r.dst) return r.std_off;
  std::int64_t y = year_of(t + r.std_off), start = turn_at(r.start, y) - r.std_off, end = turn_at(r.end, y) - r.dst_off;
  bool dst = start < end ? t >= start && t < end : t >= start || t < end;
  return dst ? r.dst_off : r.std_off;
}

bool tz_transition(const std::string& name, std::int64_t t, bool next, std::int64_t& out) {
  const Zone& z = find_zone(name).zone;
  bool turns = z.rule && z.posix.dst && z.posix.dst_off != z.posix.std_off;
  std::int64_t last = z.at.empty() ? INT64_MIN : z.at.back();
  auto by_rule = [&](std::int64_t y, bool& any) {  // the nearest of the year's two, on the side asked for
    const std::int64_t two[2] = {turn_at(z.posix.start, y) - z.posix.std_off, turn_at(z.posix.end, y) - z.posix.dst_off};
    for (std::int64_t c : two)
      if (c > last && (next ? c > t && (!any || c < out) : c < t && (!any || c > out))) out = c, any = true;
  };
  if (next) {
    auto it = std::upper_bound(z.at.begin(), z.at.end(), t);
    if (it != z.at.end()) return out = *it, true;
    bool any = false;
    if (turns)
      for (std::int64_t y = year_of(std::max(t, last)) - 1, k = 0; k < 4 && !any; k++) by_rule(y + k, any);
    return any;
  }
  if (turns && t > last) {
    bool any = false;
    for (std::int64_t y = year_of(t) + 1, k = 0; k < 4 && !any; k++) by_rule(y - k, any);
    if (any) return true;
  }
  auto it = std::lower_bound(z.at.begin(), z.at.end(), t);
  if (it == z.at.begin()) return false;
  return out = *(it - 1), true;
}

// The host's zone: $TZ, else what /etc/localtime links to. Empty: the database has no such zone.
static std::string find_local() {
  const char* tz = getenv("TZ");
  if (tz && *tz) return tz_name(*tz == ':' ? tz + 1 : tz);
#if defined(NFCAST_JS_ZONEINFO) && !defined(_WIN32) && !defined(__EMSCRIPTEN__) && __has_include(<unistd.h>)
  char buf[512];
  ssize_t n = readlink("/etc/localtime", buf, sizeof buf - 1);
  if (n > 0) {
    std::string path(buf, static_cast<std::size_t>(n));
    std::size_t at = path.find("zoneinfo/");
    if (at != std::string::npos) return tz_name(path.substr(at + 9));
  }
#endif
  return "";
}

static const std::string* local_zone() {
  ZoneDb& d = db();
  if (!d.local) {
    d.local_name = find_local();
    d.local = d.local_name.empty() ? 2 : 1;
  }
  return d.local == 1 ? &d.local_name : nullptr;
}

std::string tz_local() {
  const std::string* n = local_zone();
  return n ? *n : "UTC";
}

static bool c_local(std::int64_t t, std::tm& out) {
  std::time_t c = static_cast<std::time_t>(t);
  if (c != t) return false;
#ifdef _WIN32
  return localtime_s(&out, &c) == 0;
#else
  return localtime_r(&c, &out) != nullptr;
#endif
}

// The C library knows the local time where there is no database to read (a browser, Windows, Android).
std::int64_t tz_local_offset(std::int64_t t) {
  if (const std::string* n = local_zone()) return *n == "UTC" ? 0 : tz_offset(*n, t);
  std::tm f;
  if (!c_local(t, f)) return 0;
  return civil_days(f.tm_year + std::int64_t(1900), f.tm_mon + 1, f.tm_mday) * kDaySecs + f.tm_hour * 3600 + f.tm_min * 60 + std::min(f.tm_sec, 59) - (t - (f.tm_sec > 59));
}

std::string tz_local_label(std::int64_t t) {
  std::tm f;
  char buf[64];
  std::size_t n = c_local(t, f) ? strftime(buf, sizeof buf, "%Z", &f) : 0;
  std::string s(buf, n);
  for (char c : s)
    if (c < ' ' || c > '~') return "";  // in the locale's encoding
  return s == "UTC" ? "Coordinated Universal Time" : s;
}

}  // namespace js
}  // namespace nfcast
