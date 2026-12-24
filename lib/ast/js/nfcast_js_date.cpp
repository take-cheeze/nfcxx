// nfcast-js: Date (docs/notes/nfcast-js.md).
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

// How far local time is ahead of UTC, in milliseconds, at the time T.
static double local_offset(double t) { return static_cast<double>(tz_local_offset(static_cast<std::int64_t>(std::floor(t / 1000)))) * 1000; }

// The time at which local clocks show T. Of two the first; one that they skip is read as if they had not been put forward yet.
static double from_local(double t) {
  if (t != t || std::fabs(t) > 8.64e15 + kDay) return NAN;
  double before = local_offset(t - kDay), after = local_offset(t + kDay);
  if (before == after || local_offset(t - before) == before || local_offset(t - after) != after) return t - before;
  return t - after;
}

// 0: toString, 1: toDateString, 2: toTimeString, 3: toUTCString, 4: toISOString, 5 to 7: toLocale[Date|Time]String.
static std::string format(double t, int what) {
  if (t != t) return "Invalid Date";
  double f[7], off = what == 3 || what == 4 ? 0 : local_offset(t);
  int wd;
  split(t + off, f, &wd);
  char year[16], buf[96];
  int mo = static_cast<int>(f[1]), day = static_cast<int>(f[2]), h = static_cast<int>(f[3]), mi = static_cast<int>(f[4]), sec = static_cast<int>(f[5]);
  if (what == 4) {
    if (f[0] >= 0 && f[0] <= 9999) snprintf(year, sizeof year, "%04d", static_cast<int>(f[0]));
    else snprintf(year, sizeof year, "%c%06d", f[0] < 0 ? '-' : '+', static_cast<int>(std::fabs(f[0])));
    snprintf(buf, sizeof buf, "%s-%02d-%02dT%02d:%02d:%02d.%03dZ", year, mo + 1, day, h, mi, sec, static_cast<int>(f[6]));
    return buf;
  }
  if (what >= 5) {  // as en-US writes them
    std::string s;
    if (what != 7) {
      snprintf(buf, sizeof buf, "%d/%d/%d", mo + 1, day, static_cast<int>(f[0]));
      s = buf;
    }
    if (what != 6) {
      snprintf(buf, sizeof buf, "%s%d:%02d:%02d %s", what == 5 ? ", " : "", h % 12 ? h % 12 : 12, mi, sec, h < 12 ? "AM" : "PM");
      s += buf;
    }
    return s;
  }
  snprintf(year, sizeof year, "%s%04d", f[0] < 0 ? "-" : "", static_cast<int>(std::fabs(f[0])));
  char date[48], time[48];
  snprintf(date, sizeof date, "%s %s %02d %s", kDays[wd], kMonths[mo], day, year);
  if (what == 1) return date;
  snprintf(time, sizeof time, "%02d:%02d:%02d GMT", h, mi, sec);
  if (what == 3) {
    snprintf(buf, sizeof buf, "%s, %02d %s %s %s", kDays[wd], day, kMonths[mo], year, time);
    return buf;
  }
  int away = static_cast<int>(std::fabs(off) / 60000);
  snprintf(buf, sizeof buf, "%s%c%02d%02d", time, off < 0 ? '-' : '+', away / 60, away % 60);
  std::string s = buf, label = tz_local_label(static_cast<std::int64_t>(std::floor(t / 1000)));
  if (!label.empty()) s += " (" + label + ")";
  return what == 2 ? s : std::string(date) + " " + s;
}

namespace {

struct DateParser {
  const std::string& s;
  std::size_t i = 0;
  explicit DateParser(const std::string& str) : s(str) {}
  bool digit(std::size_t k) const { return k < s.size() && s[k] >= '0' && s[k] <= '9'; }
  bool digits(int n, double& out) {
    double v = 0;
    for (int k = 0; k < n; k++) {
      if (!digit(i + k)) return false;
      v = v * 10 + (s[i + k] - '0');
    }
    i += n;
    out = v;
    return true;
  }
  // As many digits as there are, up to 9; how many.
  int number(double& out) {
    int n = 0;
    for (out = 0; n < 9 && digit(i); n++) out = out * 10 + (s[i++] - '0');
    return n;
  }
  bool eat(char c) {
    if (i < s.size() && s[i] == c) {
      i++;
      return true;
    }
    return false;
  }
  // The digits after a decimal point, as milliseconds.
  bool fraction(double& out) {
    std::size_t b = i;
    double frac = 0, scale = 100;
    while (digit(i)) {
      frac += (s[i++] - '0') * scale;
      scale /= 10;
    }
    out = std::floor(frac);
    return i != b;
  }
  // The ISO format of the specification: YYYY[-MM[-DD]][THH:mm[:ss[.sss]][Z|+HH:mm]], years also as +YYYYYY / -YYYYYY.
  // A date is in UTC; with a time but no offset it is in local time.
  bool iso(double& out) {
    double f[7] = {0, 1, 1, 0, 0, 0, 0}, sign = 1, off = 0;
    bool local = false;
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
        if (eat('.') && !fraction(f[6])) return false;
      }
      if (eat('Z')) {
      } else if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        double sg = s[i++] == '-' ? -1 : 1, h = 0, m = 0;
        if (!digits(2, h) || (eat(':'), !digits(2, m))) return false;  // +0900 too, as browsers do
        off = sg * (h * 60 + m) * 60000;
      } else {
        local = true;
      }
    }
    if (i != s.size()) return false;
    if (f[1] < 1 || f[1] > 12 || f[2] < 1 || f[2] > 31 || f[3] > 24 || f[4] > 59 || f[5] > 59) return false;
    if (f[3] == 24 && (f[4] || f[5] || f[6])) return false;
    f[1] -= 1;
    out = local ? from_local(compose(f)) : compose(f) - off;
    return true;
  }
  // [+-]hh, hhmm or hh:mm, after the sign.
  bool offset(double sign, double& off) {
    double h, m = 0;
    int n = number(h);
    if (n == 4) m = std::fmod(h, 100), h = std::floor(h / 100);
    else if (n < 1 || n > 2) return false;
    if (n <= 2 && eat(':') && !digits(2, m)) return false;
    if (h > 23 || m > 59) return false;
    off = sign * (h * 60 + m) * 60000;
    return true;
  }
  // What browsers read beyond that: the parts of a date in the order of toString and toUTCString, "Dec 24, 2026 10:00 PM",
  // "2026/12/24 10:00", "12/24/2026", "24-Dec-2026", "2026-1-2 3:04"; in local time unless a zone is named.
  bool loose(double& out) {
    double part[3] = {0, 0, 0}, time[4] = {0, 0, 0, 0}, off = 0;
    int parts = 0, wide = -1, month = -1, noon = -1;  // WIDE: the part that can only be a year
    bool timed = false, zoned = false;
    while (i < s.size()) {
      char c = s[i];
      bool spaced = i == 0 || s[i - 1] == ' ';
      if (c == '(') {
        for (int depth = 0; i < s.size();) {
          depth += (s[i] == '(') - (s[i] == ')');
          i++;
          if (!depth) break;
        }
      } else if ((c == '+' || c == '-') && (timed || zoned)) {
        i++;
        if (!offset(c == '-' ? -1 : 1, off)) return false;
        zoned = true;
      } else if (digit(i) || ((c == '+' || c == '-') && spaced && digit(i + 1))) {
        double sign = 1, v;
        bool is_year = c == '+' || c == '-';
        if (is_year) sign = c == '-' ? -1 : 1, i++;
        int n = number(v);
        if (!is_year && i < s.size() && s[i] == ':') {
          if (timed || n > 2) return false;
          timed = true;
          time[0] = v;
          i++;
          int m = number(time[1]);
          if (m < 1 || m > 2) return false;
          if (eat(':')) {
            m = number(time[2]);
            if (m < 1 || m > 2 || (eat('.') && !fraction(time[3]))) return false;
          }
          continue;
        }
        if (parts == 3) return false;
        if (is_year || n > 2 || v > 31) {
          if (wide >= 0) return false;
          wide = parts;
        }
        if (!is_year && n <= 2 && wide == parts) v += v < 50 ? 2000 : 1900;
        part[parts++] = sign * v;
      } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
        std::string w;
        for (; i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z')); i++) w.push_back(static_cast<char>(s[i] | 0x20));
        eat('.');
        if (!word(w, month, noon, zoned, off)) return false;
      } else if (c == ' ' || c == ',' || c == '/' || c == '-') {
        i++;
      } else {
        return false;
      }
    }
    double f[7] = {0, 0, 1, time[0], time[1], time[2], time[3]};
    if (month >= 0) {
      if (parts == 1 && wide == 0) {
        f[0] = part[0];
      } else if (parts == 2) {
        f[0] = part[wide == 0 ? 0 : 1], f[2] = part[wide == 0 ? 1 : 0];
      } else {
        return false;
      }
      f[1] = month;
    } else {
      if (parts != 3 || wide == 1) return false;
      int y = wide == 0 ? 0 : 2;
      f[0] = part[y], f[1] = part[y ? 0 : 1] - 1, f[2] = part[y ? 1 : 2];
    }
    if (wide < 0 && f[0] >= 0) f[0] += f[0] < 50 ? 2000 : 1900;
    if (noon >= 0) {
      if (!timed || f[3] < 1 || f[3] > 12) return false;
      f[3] = std::fmod(f[3], 12) + noon;
    }
    if (f[1] < 0 || f[1] > 11 || f[2] < 1 || f[2] > 31 || f[3] > 24 || f[4] > 59 || f[5] > 59 || (f[3] == 24 && (f[4] || f[5] || f[6]))) return false;
    out = zoned ? compose(f) - off : from_local(compose(f));
    return true;
  }
  static bool word(const std::string& w, int& month, int& noon, bool& zoned, double& off) {
    static const char* const full[] = {"january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december",
                                       "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
    for (int k = 0; w.size() >= 3 && k < 19; k++)
      if (std::string(full[k]).compare(0, w.size(), w) == 0) {
        if (k >= 12) return true;
        if (month >= 0) return false;
        month = k;
        return true;
      }
    if (w == "am" || w == "pm") {
      if (noon >= 0) return false;
      noon = w == "pm" ? 12 : 0;
      return true;
    }
    static const struct {
      const char* name;
      int hours;
    } zones[] = {{"z", 0}, {"utc", 0}, {"gmt", 0}, {"ut", 0}, {"est", -5}, {"edt", -4}, {"cst", -6}, {"cdt", -5}, {"mst", -7}, {"mdt", -6}, {"pst", -8}, {"pdt", -7}};
    for (auto& z : zones)
      if (w == z.name && !zoned) {
        zoned = true;
        off = z.hours * 3600000.0;
        return true;
      }
    return false;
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
  DateParser loose(s);
  if (loose.loose(out)) return time_clip(out);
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
static bool from_fields(StateImpl& I, const CallArgs& a, double& out, bool local) {
  double f[7] = {NAN, 0, 1, 0, 0, 0, 0};
  for (int k = 0; k < 7 && k < a.argc; k++)
    if (!I.to_number(a.argv[k], f[k])) return false;
  if (std::isfinite(f[0])) {
    double y = std::trunc(f[0]);
    if (y >= 0 && y <= 99) f[0] = 1900 + y;
  }
  out = compose(f);
  if (local) out = from_local(out);
  out = time_clip(out);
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
    TRY(from_fields(I, a, t, true));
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
  TRY(from_fields(*S.I, a, t, false));
  return NRes::ret(Value::number(t));
}

static const int kLocal = 256;  // in `data`: the fields are the local time's

// data: 0-6 the field, 7 the weekday, 8 the time value, 9 the time zone offset, 10 getYear.
FN(date_get) {
  StateImpl& I = *S.I;
  double t = NAN;
  TRY(this_time(I, a, t));
  int what = which(data);
  if (what == 8 || t != t) return NRes::ret(Value::number(t));
  if (what == 9) return NRes::ret(Value::number(0 - local_offset(t) / 60000));
  if (what & kLocal) {
    t += local_offset(t);
    what &= ~kLocal;
  }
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
  bool local = code & kLocal;
  code &= ~kLocal;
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
  } else if (local) {
    t += local_offset(t);
  }
  double f[7];
  split(t, f);
  for (int k = 0; k < given; k++) f[start + k] = args[k];
  if (code == 65 && std::isfinite(f[0])) {
    double y = std::trunc(f[0]);
    if (y >= 0 && y <= 99) f[0] = 1900 + y;
  }
  t = compose(f);
  self->prim = Value::number(time_clip(local ? from_local(t) : t));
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
    def(p, (std::string("get") + g.name).c_str(), date_get, 0, num(g.code | kLocal));
    def(p, (std::string("getUTC") + g.name).c_str(), date_get, 0, num(g.code));
  }
  def(p, "getTime", date_get, 0, num(8));
  def(p, "valueOf", date_get, 0, num(8));
  def(p, "getTimezoneOffset", date_get, 0, num(9));
  def(p, "getYear", date_get, 0, num(10 | kLocal));
  struct {
    const char* name;
    int start, max;
  } setters[] = {{"FullYear", 0, 3}, {"Month", 1, 2}, {"Date", 2, 1}, {"Hours", 3, 4}, {"Minutes", 4, 3}, {"Seconds", 5, 2}, {"Milliseconds", 6, 1}};
  for (auto& s : setters) {
    def(p, (std::string("set") + s.name).c_str(), date_set, s.max, num(s.start | (s.max << 3) | kLocal));
    def(p, (std::string("setUTC") + s.name).c_str(), date_set, s.max, num(s.start | (s.max << 3)));
  }
  def(p, "setTime", date_set, 1, num(64));
  def(p, "setYear", date_set, 1, num(65 | kLocal));
  def(p, "toString", date_format, 0, num(0));
  def(p, "toLocaleString", date_format, 0, num(5));
  def(p, "toDateString", date_format, 0, num(1));
  def(p, "toLocaleDateString", date_format, 0, num(6));
  def(p, "toTimeString", date_format, 0, num(2));
  def(p, "toLocaleTimeString", date_format, 0, num(7));
  Value utc = ov(I.new_native("toUTCString", date_format, 0, num(3)));
  I.set_data(p, "toUTCString", utc);
  I.set_data(p, "toGMTString", utc);
  def(p, "toISOString", date_format, 0, num(4));
  def(p, "toJSON", date_toJSON, 1);
  I.add_prop(p, I.sym_toPrimitive, ov(I.new_native("[Symbol.toPrimitive]", date_toPrimitive, 1)), P_CONFIG);
}

}  // namespace js
}  // namespace nfcast
