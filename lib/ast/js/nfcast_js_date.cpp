// nfcast-js: Date (docs/notes/nfcast-js.md). There is no time zone database: local time is UTC.
#include <chrono>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

static void* num(std::intptr_t n) { return reinterpret_cast<void*>(n); }
static int which(void* data) { return static_cast<int>(reinterpret_cast<std::intptr_t>(data)); }

static const double kDay = 86400000.0;

// Days since 1970-01-01 of a civil date (the proleptic Gregorian calendar), and back.
static double days_from_civil(double y, int m, int d) {
  y -= m <= 2;
  double era = std::floor(y / 400);
  double yoe = y - era * 400;
  double doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  double doe = yoe * 365 + std::floor(yoe / 4) - std::floor(yoe / 100) + doy;
  return era * 146097 + doe - 719468;
}

static void civil_from_days(double z, double& y, int& m, int& d) {
  z += 719468;
  double era = std::floor(z / 146097);
  double doe = z - era * 146097;
  double yoe = std::floor((doe - std::floor(doe / 1460) + std::floor(doe / 36524) - std::floor(doe / 146096)) / 365);
  double doy = doe - (365 * yoe + std::floor(yoe / 4) - std::floor(yoe / 100));
  int mp = static_cast<int>(std::floor((5 * doy + 2) / 153));
  d = static_cast<int>(doy - std::floor((153.0 * mp + 2) / 5)) + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = yoe + era * 400 + (m <= 2);
}

// The fields of a time value: year, month (0-11), day, hours, minutes, seconds, milliseconds; and the weekday.
static void split(double t, double f[7], int* weekday = nullptr) {
  double days = std::floor(t / kDay), rest = t - days * kDay;
  int m, d;
  civil_from_days(days, f[0], m, d);
  f[1] = m - 1;
  f[2] = d;
  f[3] = std::floor(rest / 3600000);
  f[4] = std::floor(std::fmod(rest, 3600000) / 60000);
  f[5] = std::floor(std::fmod(rest, 60000) / 1000);
  f[6] = std::fmod(rest, 1000);
  if (weekday) {
    double w = std::fmod(days + 4, 7);
    *weekday = static_cast<int>(w < 0 ? w + 7 : w);
  }
}

static double make_day(double year, double month, double date) {
  if (!std::isfinite(year) || !std::isfinite(month) || !std::isfinite(date)) return NAN;
  double y = std::trunc(year), mo = std::trunc(month), dt = std::trunc(date);
  y += std::floor(mo / 12);
  double mn = std::fmod(mo, 12);
  if (mn < 0) mn += 12;
  if (std::fabs(y) > 400000) return NAN;
  return days_from_civil(y, static_cast<int>(mn) + 1, 1) + dt - 1;
}

static double make_time(double h, double m, double s, double ms) {
  if (!std::isfinite(h) || !std::isfinite(m) || !std::isfinite(s) || !std::isfinite(ms)) return NAN;
  return std::trunc(h) * 3600000 + std::trunc(m) * 60000 + std::trunc(s) * 1000 + std::trunc(ms);
}

static double make_date(double day, double time) {
  if (!std::isfinite(day) || !std::isfinite(time)) return NAN;
  double t = day * kDay + time;
  return std::isfinite(t) ? t : NAN;
}

static double time_clip(double t) {
  if (!std::isfinite(t) || std::fabs(t) > 8.64e15) return NAN;
  return std::trunc(t) + 0.0;
}

static double compose(const double f[7]) { return make_date(make_day(f[0], f[1], f[2]), make_time(f[3], f[4], f[5], f[6])); }

static double now_ms() {
  using namespace std::chrono;
  return static_cast<double>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

static const char* const kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// 0: toString, 1: toDateString, 2: toTimeString, 3: toUTCString, 4: toISOString.
static std::string format(double t, int what) {
  if (t != t) return "Invalid Date";
  double f[7];
  int wd;
  split(t, f, &wd);
  char year[16], buf[96];
  if (what == 4) {
    if (f[0] >= 0 && f[0] <= 9999) snprintf(year, sizeof year, "%04d", static_cast<int>(f[0]));
    else snprintf(year, sizeof year, "%c%06d", f[0] < 0 ? '-' : '+', static_cast<int>(std::fabs(f[0])));
    snprintf(buf, sizeof buf, "%s-%02d-%02dT%02d:%02d:%02d.%03dZ", year, static_cast<int>(f[1]) + 1, static_cast<int>(f[2]), static_cast<int>(f[3]), static_cast<int>(f[4]),
             static_cast<int>(f[5]), static_cast<int>(f[6]));
    return buf;
  }
  snprintf(year, sizeof year, "%s%04d", f[0] < 0 ? "-" : "", static_cast<int>(std::fabs(f[0])));
  char date[48], time[48];
  snprintf(date, sizeof date, "%s %s %02d %s", kDays[wd], kMonths[static_cast<int>(f[1])], static_cast<int>(f[2]), year);
  snprintf(time, sizeof time, "%02d:%02d:%02d GMT", static_cast<int>(f[3]), static_cast<int>(f[4]), static_cast<int>(f[5]));
  if (what == 1) return date;
  if (what == 2) return std::string(time) + "+0000 (Coordinated Universal Time)";
  if (what == 3) {
    snprintf(buf, sizeof buf, "%s, %02d %s %s %s", kDays[wd], static_cast<int>(f[2]), kMonths[static_cast<int>(f[1])], year, time);
    return buf;
  }
  return std::string(date) + " " + time + "+0000 (Coordinated Universal Time)";
}

namespace {

struct DateParser {
  const std::string& s;
  std::size_t i = 0;
  explicit DateParser(const std::string& str) : s(str) {}
  bool digits(int n, double& out) {
    double v = 0;
    for (int k = 0; k < n; k++) {
      if (i + k >= s.size() || s[i + k] < '0' || s[i + k] > '9') return false;
      v = v * 10 + (s[i + k] - '0');
    }
    i += n;
    out = v;
    return true;
  }
  bool eat(char c) {
    if (i < s.size() && s[i] == c) {
      i++;
      return true;
    }
    return false;
  }
  // The ISO format of the specification: YYYY[-MM[-DD]][THH:mm[:ss[.sss]][Z|+HH:mm]], years also as +YYYYYY / -YYYYYY.
  bool iso(double& out) {
    double f[7] = {0, 1, 1, 0, 0, 0, 0}, sign = 1, off = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
      sign = s[i++] == '-' ? -1 : 1;
      if (!digits(6, f[0])) return false;
      if (sign < 0 && f[0] == 0) return false;
      f[0] *= sign;
    } else if (!digits(4, f[0])) {
      return false;
    }
    if (eat('-')) {
      if (!digits(2, f[1])) return false;
      if (eat('-') && !digits(2, f[2])) return false;
    }
    if (eat('T')) {
      if (!digits(2, f[3]) || !eat(':') || !digits(2, f[4])) return false;
      if (eat(':')) {
        if (!digits(2, f[5])) return false;
        if (eat('.')) {
          std::size_t b = i;
          double frac = 0, scale = 100;
          while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            frac += (s[i++] - '0') * scale;
            scale /= 10;
          }
          if (i == b) return false;
          f[6] = std::floor(frac);
        }
      }
      if (eat('Z')) {
      } else if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        double sg = s[i++] == '-' ? -1 : 1, h = 0, m = 0;
        if (!digits(2, h) || !eat(':') || !digits(2, m)) return false;
        off = sg * (h * 60 + m) * 60000;
      }
    }
    if (i != s.size()) return false;
    if (f[1] < 1 || f[1] > 12 || f[2] < 1 || f[2] > 31 || f[3] > 24 || f[4] > 59 || f[5] > 59) return false;
    if (f[3] == 24 && (f[4] || f[5] || f[6])) return false;
    f[1] -= 1;
    out = compose(f) - off;
    return true;
  }
  // What toString and toUTCString write: "Tue Dec 23 2026 00:00:00 GMT+0000 (...)", "Tue, 23 Dec 2026 00:00:00 GMT".
  bool legacy(double& out) {
    std::vector<std::string> words;
    std::string cur;
    for (char c : s) {
      if (c == ' ' || c == ',') {
        if (!cur.empty()) words.push_back(cur);
        cur.clear();
      } else if (c == '(') {
        break;
      } else {
        cur.push_back(c);
      }
    }
    if (!cur.empty()) words.push_back(cur);
    double f[7] = {NAN, NAN, NAN, 0, 0, 0, 0}, off = 0;
    for (auto& w : words) {
      bool month = false;
      for (int m = 0; m < 12; m++)
        if (w.compare(0, 3, kMonths[m]) == 0 && w.size() == 3) f[1] = m, month = true;
      if (month) continue;
      bool day = false;
      for (const char* d : kDays) day |= w == d;
      if (day) continue;
      if (w.find(':') != std::string::npos) {
        int h = 0, mi = 0, sec = 0;
        if (sscanf(w.c_str(), "%d:%d:%d", &h, &mi, &sec) < 2) return false;
        f[3] = h, f[4] = mi, f[5] = sec;
        continue;
      }
      if (w.compare(0, 3, "GMT") == 0 || w.compare(0, 3, "UTC") == 0 || w == "Z") {
        if (w.size() >= 8 && (w[3] == '+' || w[3] == '-')) {
          int hh = (w[4] - '0') * 10 + (w[5] - '0'), mm = (w[6] - '0') * 10 + (w[7] - '0');
          off = (w[3] == '-' ? -1 : 1) * (hh * 60 + mm) * 60000.0;
        }
        continue;
      }
      char* end = nullptr;
      double v = strtod(w.c_str(), &end);
      if (*end) return false;
      bool signed_year = w[0] == '-' || w[0] == '+';
      if (f[2] != f[2] && !signed_year && w.size() <= 2) f[2] = v;
      else if (f[0] != f[0]) f[0] = v;
      else return false;
    }
    if (f[0] != f[0] || f[1] != f[1] || f[2] != f[2]) return false;
    out = compose(f) - off;
    return true;
  }
};

}  // namespace

static double parse_date(const std::u16string& w) {
  std::string s;
  std::size_t b = 0, e = w.size();
  while (b < e && w[b] == ' ') b++;
  while (e > b && w[e - 1] == ' ') e--;
  for (std::size_t k = b; k < e; k++) {
    if (w[k] >= 0x80) return NAN;
    s.push_back(static_cast<char>(w[k]));
  }
  double out;
  DateParser iso(s);
  if (iso.iso(out)) return time_clip(out);
  DateParser legacy(s);
  if (legacy.legacy(out)) return time_clip(out);
  return NAN;
}

static bool this_time(StateImpl& I, const CallArgs& a, double& t, Wrapper** self = nullptr) {
  if (a.this_val.t != T_OBJ || as_obj(a.this_val)->cls != C_DATE) return I.throw_type("this is not a Date object.");
  Wrapper* w = static_cast<Wrapper*>(as_obj(a.this_val));
  t = w->prim.n;
  if (self) *self = w;
  return true;
}

// The time value of (year, month[, date[, hours[, minutes[, seconds[, ms]]]]]) as the constructor and Date.UTC read them.
static bool from_fields(StateImpl& I, const CallArgs& a, double& out) {
  double f[7] = {NAN, 0, 1, 0, 0, 0, 0};
  for (int k = 0; k < 7 && k < a.argc; k++)
    if (!I.to_number(a.argv[k], f[k])) return false;
  if (std::isfinite(f[0])) {
    double y = std::trunc(f[0]);
    if (y >= 0 && y <= 99) f[0] = 1900 + y;
  }
  out = time_clip(compose(f));
  return true;
}

FN(date_ctor) {
  StateImpl& I = *S.I;
  if (!a.is_construct()) return NRes::ret(sv(I.new_str_utf8(format(now_ms(), 0))));
  double t = NAN;
  if (a.argc == 0) {
    t = now_ms();
  } else if (a.argc == 1) {
    Value v = a.argv[0];
    if (v.t == T_OBJ && as_obj(v)->cls == C_DATE) {
      t = static_cast<Wrapper*>(as_obj(v))->prim.n;
    } else {
      TRY(I.to_primitive(v, 0, v));
      if (v.t == T_STR) {
        t = parse_date(as_str(v)->s);
      } else {
        TRY(I.to_number(v, t));
        t = time_clip(t);
      }
    }
  } else {
    TRY(from_fields(I, a, t));
  }
  Object* proto = proto_for(I, a, I.date_proto);
  if (!proto) return NRes::err();
  return NRes::ret(ov(I.new_wrapper(C_DATE, proto, Value::number(t))));
}

FN(date_now) { return NRes::ret(Value::number(now_ms())); }

FN(date_parse) {
  StateImpl& I = *S.I;
  Str* s;
  TRY(I.to_str(a[0], s));
  return NRes::ret(Value::number(parse_date(s->s)));
}

FN(date_utc) {
  double t = NAN;
  TRY(from_fields(*S.I, a, t));
  return NRes::ret(Value::number(t));
}

// data: 0-6 the field, 7 the weekday, 8 the time value, 9 the time zone offset, 10 getYear.
FN(date_get) {
  StateImpl& I = *S.I;
  double t = NAN;
  TRY(this_time(I, a, t));
  int what = which(data);
  if (what == 8 || t != t) return NRes::ret(Value::number(t));
  if (what == 9) return NRes::ret(Value::number(0));
  double f[7];
  int wd;
  split(t, f, &wd);
  if (what == 7) return NRes::ret(Value::number(wd));
  if (what == 10) return NRes::ret(Value::number(f[0] - 1900));
  return NRes::ret(Value::number(f[what]));
}

// data: the first field set (0-6) plus 8 times how many arguments it takes; 64: setTime; 65: setYear.
FN(date_set) {
  StateImpl& I = *S.I;
  double t = NAN;
  Wrapper* self = nullptr;
  TRY(this_time(I, a, t, &self));
  int code = which(data);
  if (code == 64) {
    double v;
    TRY(I.to_number(a[0], v));
    self->prim = Value::number(time_clip(v));
    return NRes::ret(self->prim);
  }
  int start = code == 65 ? 0 : code & 7, max = code == 65 ? 1 : code >> 3;
  double args[4] = {NAN, NAN, NAN, NAN};
  int given = a.argc < max ? (a.argc < 1 ? 1 : a.argc) : max;
  for (int k = 0; k < given; k++) TRY(I.to_number(a[k], args[k]));
  if (t != t) {
    if (start != 0) return NRes::ret(Value::number(NAN));
    t = 0;  // setFullYear and setYear give an invalid date a year
  }
  double f[7];
  split(t, f);
  for (int k = 0; k < given; k++) f[start + k] = args[k];
  if (code == 65 && std::isfinite(f[0])) {
    double y = std::trunc(f[0]);
    if (y >= 0 && y <= 99) f[0] = 1900 + y;
  }
  self->prim = Value::number(time_clip(compose(f)));
  return NRes::ret(self->prim);
}

FN(date_format) {
  StateImpl& I = *S.I;
  double t = NAN;
  TRY(this_time(I, a, t));
  int what = which(data);
  if (what == 4 && t != t) return S.error("RangeError", "Invalid time value");
  return NRes::ret(sv(I.new_str_utf8(format(t, what))));
}

FN(date_toJSON) {
  StateImpl& I = *S.I;
  Object* o;
  TRY(I.to_object(a.this_val, o));
  Value tv, f, r;
  TRY(I.to_primitive(ov(o), 1, tv));
  if (tv.t == T_NUM && !std::isfinite(tv.n)) return NRes::ret(Value::null());
  TRY(I.get(ov(o), I.intern_ascii("toISOString"), f));
  TRY(I.call(f, ov(o), nullptr, 0, r));
  return NRes::ret(r);
}

FN(date_toPrimitive) {
  StateImpl& I = *S.I;
  if (a.this_val.t != T_OBJ) return S.error("TypeError", "Date.prototype[Symbol.toPrimitive] called on a non-object");
  if (a[0].t != T_STR) return S.error("TypeError", "Invalid hint");
  const std::u16string& h = as_str(a[0])->s;
  bool number = h == u"number";
  if (!number && h != u"string" && h != u"default") return S.error("TypeError", "Invalid hint: " + utf16_to_utf8(h));
  Str* order[2] = {number ? I.a_valueOf : I.a_toString, number ? I.a_toString : I.a_valueOf};
  for (Str* name : order) {
    Value f, r;
    TRY(I.get(a.this_val, name, f));
    if (!I.is_callable(f)) continue;
    TRY(I.call(f, a.this_val, nullptr, 0, r));
    if (r.t != T_OBJ) return NRes::ret(r);
  }
  return S.error("TypeError", "Cannot convert object to primitive value");
}

void init_lib_date(StateImpl& I) {
  auto def = [&](Object* o, const char* name, NativeFn fn, int length, void* data = nullptr) {
    I.set_data(o, name, ov(I.new_native(name, fn, length, data)), P_WRITABLE | P_CONFIG);
  };
  I.date_proto = I.new_object();
  Function* date = def_ctor(I, "Date", date_ctor, 7, I.date_proto);
  def(date, "now", date_now, 0);
  def(date, "parse", date_parse, 1);
  def(date, "UTC", date_utc, 7);
  Object* p = I.date_proto;
  struct {
    const char* name;
    int code;
  } getters[] = {{"FullYear", 0}, {"Month", 1}, {"Date", 2}, {"Hours", 3}, {"Minutes", 4}, {"Seconds", 5}, {"Milliseconds", 6}, {"Day", 7}};
  for (auto& g : getters) {
    def(p, (std::string("get") + g.name).c_str(), date_get, 0, num(g.code));
    def(p, (std::string("getUTC") + g.name).c_str(), date_get, 0, num(g.code));
  }
  def(p, "getTime", date_get, 0, num(8));
  def(p, "valueOf", date_get, 0, num(8));
  def(p, "getTimezoneOffset", date_get, 0, num(9));
  def(p, "getYear", date_get, 0, num(10));
  struct {
    const char* name;
    int start, max;
  } setters[] = {{"FullYear", 0, 3}, {"Month", 1, 2}, {"Date", 2, 1}, {"Hours", 3, 4}, {"Minutes", 4, 3}, {"Seconds", 5, 2}, {"Milliseconds", 6, 1}};
  for (auto& s : setters) {
    def(p, (std::string("set") + s.name).c_str(), date_set, s.max, num(s.start | (s.max << 3)));
    def(p, (std::string("setUTC") + s.name).c_str(), date_set, s.max, num(s.start | (s.max << 3)));
  }
  def(p, "setTime", date_set, 1, num(64));
  def(p, "setYear", date_set, 1, num(65));
  def(p, "toString", date_format, 0, num(0));
  def(p, "toLocaleString", date_format, 0, num(0));
  def(p, "toDateString", date_format, 0, num(1));
  def(p, "toLocaleDateString", date_format, 0, num(1));
  def(p, "toTimeString", date_format, 0, num(2));
  def(p, "toLocaleTimeString", date_format, 0, num(2));
  Value utc = ov(I.new_native("toUTCString", date_format, 0, num(3)));
  I.set_data(p, "toUTCString", utc);
  I.set_data(p, "toGMTString", utc);
  def(p, "toISOString", date_format, 0, num(4));
  def(p, "toJSON", date_toJSON, 1);
  I.add_prop(p, I.sym_toPrimitive, ov(I.new_native("[Symbol.toPrimitive]", date_toPrimitive, 1)), P_CONFIG);
}

}  // namespace js
}  // namespace nfcast
